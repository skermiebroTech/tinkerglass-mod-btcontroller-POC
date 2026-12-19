// SPDX-License-Identifier: AGPL-3.0-or-later
/* btmon — the Bluetooth / DJI controller app.
 *
 * Two read-only live views of a controller's channels on the goggles' screen:
 *
 *   Bluetooth LE controller  — bring the radio up, search, connect a BLE gamepad
 *                              or radio, read its HID-over-GATT report (ble.c + att.c).
 *   DJI controller (sticks)  — read the goggles' own radio controller's uplink,
 *                              passively, and show its sticks and switches (gfsk.c).
 *
 * Neither view sends anything. A reader thread owns each source and fills a
 * shared att_state; the UI thread draws it. See docs/. */
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "att.h"
#include "ble.h"
#include "gfsk.h"
#include "tg_status.h"
#include "tg_ui.h"
#include "util.h"
#include "tg_skermiebrotech_btcontroller_contract.h"

#define MAX_DEV 24

/* ---- logging + status ------------------------------------------------- */

static char g_logpath[320], g_statuspath[320];

void btc_log(const char *fmt, ...) {
    if (!g_logpath[0]) return;
    struct stat s;
    const char *mode = (stat(g_logpath, &s) == 0 && s.st_size > TG_BTC_LOG_MAX_BYTES) ? "w" : "a";
    FILE *f = fopen(g_logpath, mode);
    if (!f) return;
    fprintf(f, "%lld ", (long long)time(NULL));
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static void status(const char *tone, const char *value, const char *detail) {
    if (!g_statuspath[0]) return;
    char text[640];
    int n = tg_status_self(text, sizeof text);
    snprintf(text + n, sizeof text - (size_t)n,
             "tone=%s\nvalue=%s\ndetail=%s\nshort=%s\n", tone, value, detail, value);
    tg_status_store(g_statuspath, text);
}

/* ---- config ----------------------------------------------------------- */

static char g_cfg_addr[18] = "";
static int  g_cfg_kind = 0;   /* 0 public, 1 random */

static void read_config(void) {
    const char *path = getenv("TG_CONFIG_FILE");
    if (!path) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = line, *val = eq + 1;
        val[strcspn(val, "\r\n")] = 0;
        if (!strcmp(key, "controller") && ble_address_ok(val))
            snprintf(g_cfg_addr, sizeof g_cfg_addr, "%s", val);
        else if (!strcmp(key, "address_kind"))
            g_cfg_kind = !strcmp(val, "random");
    }
    fclose(f);
}

/* Remove the saved controller from the config file so the mod stops auto-connecting
 * to it; any other settings stay. The mod runs as root and the file is root-owned. */
static void clear_saved_controller(void) {
    const char *path = getenv("TG_CONFIG_FILE");
    if (!path) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char keep[64][256]; int n = 0; char line[256];
    while (n < 64 && fgets(line, sizeof line, f)) {
        if (!strncmp(line, "controller=", 11) || !strncmp(line, "address_kind=", 13)) continue;
        snprintf(keep[n++], sizeof keep[0], "%s", line);
    }
    fclose(f);
    f = fopen(path, "w");
    if (!f) { btc_log("forget: could not write config"); return; }
    for (int i = 0; i < n; i++) fputs(keep[i], f);
    fclose(f);
    btc_log("forget: cleared saved controller");
}

/* ---- shared state ----------------------------------------------------- */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_phase[96] = "Starting the Bluetooth radio";
static char g_prep_err[96] = "";
static ble_dev g_devs[MAX_DEV];
static int g_ndev = -1;             /* -1 while the search runs */
static volatile int g_prep_done = 0;

static att_state g_ble;             /* BLE source */
static att_state g_dji;             /* DJI source */
static volatile int g_ble_stop = 0, g_dji_stop = 0;
static char g_target[18] = "";
static int  g_target_kind = 0;
static char g_target_name[64] = "";

static void set_phase(const char *p) {
    pthread_mutex_lock(&g_lock);
    snprintf(g_phase, sizeof g_phase, "%s", p);
    pthread_mutex_unlock(&g_lock);
}

/* ---- worker threads --------------------------------------------------- */

static void *prep_thread(void *arg) {
    (void)arg;
    char err[96] = "";
    set_phase("Starting the Bluetooth radio");
    if (ble_bringup(err, sizeof err) != 0) {
        pthread_mutex_lock(&g_lock);
        snprintf(g_prep_err, sizeof g_prep_err, "%s", err[0] ? err : "Bluetooth did not start");
        g_prep_done = 1;
        pthread_mutex_unlock(&g_lock);
        return NULL;
    }
    if (g_cfg_addr[0]) {   /* a controller is configured: connect to it, skip the search */
        pthread_mutex_lock(&g_lock);
        g_ndev = 0; g_prep_done = 1;
        pthread_mutex_unlock(&g_lock);
        return NULL;
    }
    ble_reset();
    set_phase("Searching for controllers");
    ble_dev devs[MAX_DEV];
    int n = ble_scan(devs, MAX_DEV, TG_BTC_SCAN_S);
    pthread_mutex_lock(&g_lock);
    if (n < 0) { snprintf(g_prep_err, sizeof g_prep_err, "The search failed"); n = 0; }
    g_ndev = n;
    for (int i = 0; i < n; i++) g_devs[i] = devs[i];
    g_prep_done = 1;
    pthread_mutex_unlock(&g_lock);
    return NULL;
}

/* Owns the BLE link: reset, connect, read reports, retry on drop until stopped. */
static void *ble_reader(void *arg) {
    (void)arg;
    while (!g_ble_stop) {
        ble_reset();
        if (g_ble_stop) break;
        if (ble_connect(g_target, g_target_kind) != 0) {
            pthread_mutex_lock(&g_ble.lock);
            snprintf(g_ble.err, sizeof g_ble.err, "Could not reach the controller");
            pthread_mutex_unlock(&g_ble.lock);
            for (int i = 0; i < 8 && !g_ble_stop; i++) usleep(250000);
            continue;
        }
        att_run(g_target, g_target_kind, &g_ble, &g_ble_stop);
        if (!g_ble_stop) for (int i = 0; i < 4 && !g_ble_stop; i++) usleep(250000);
    }
    ble_disconnect(g_target);
    return NULL;
}

static void *dji_reader(void *arg) {
    (void)arg;
    gfsk_run(&g_dji, &g_dji_stop);
    return NULL;
}

/* ---- drawing ---------------------------------------------------------- */

#define C_BG_TOP   0xff0d1117u
#define C_BG_BOT   0xff05070bu
#define C_TXT      0xffe6edf3u
#define C_MUT      0xff8b949eu
#define C_TRACK    0xff20262eu
#define C_FILL     0xff58a6ffu
#define C_MOVE     0xfff0883eu
#define C_OK       0xff3fb950u
#define C_WARN     0xffd29922u
#define C_SEL      0xff1f6febu

static int g_prev[TG_BTC_MAX_CHANNELS];

/* One live-axis view. labels may be NULL (then "ch N"). */
static void draw_axes(tg_ui *ui, att_state *src, const char *title, const char *sub,
                      const char *const *labels, const char *unit, const char *waiting,
                      const char *caution, const char *footer) {
    int connected, nchan, chans[TG_BTC_MAX_CHANNELS];
    unsigned int buttons; int nbuttons; unsigned long count; char err[96];
    char axis_labels[TG_BTC_MAX_CHANNELS][12];
    pthread_mutex_lock(&src->lock);
    connected = src->connected; nchan = src->nchan; count = src->count;
    buttons = src->buttons; nbuttons = src->nbuttons;
    memcpy(chans, src->chans, sizeof chans);
    memcpy(axis_labels, src->labels, sizeof axis_labels);
    snprintf(err, sizeof err, "%s", src->err);
    pthread_mutex_unlock(&src->lock);

    tg_ui_gradient(ui, C_BG_TOP, C_BG_BOT);
    tg_ui_text(ui, TG_FONT_TITLE, 80, 48, title, C_TXT);
    tg_ui_text(ui, TG_FONT_BODY, 80, 118, sub, C_MUT);

    char line[180];
    if (connected)
        snprintf(line, sizeof line, "Live  ·  %d channels  ·  %lu %s", nchan, count, unit);
    else
        snprintf(line, sizeof line, "%s%s%s", waiting, err[0] ? "  ·  " : "", err);
    tg_ui_text(ui, TG_FONT_STRONG, 80, 158, line, connected ? C_OK : C_MUT);

    int caution_rows = caution ? 1 : 0;
    int top = 230, left = 80, right = TG_UI_W - 80;
    int nch = nchan > 0 ? nchan : 0;
    int avail = 1080 - top - 120 - caution_rows * 44;
    int rowh = nch ? avail / nch : avail;
    if (rowh > 78) rowh = 78;
    if (rowh < 34) rowh = 34;
    int barx = left + 160, barw = right - barx - 150, barh = rowh - 20;

    for (int i = 0; i < nch; i++) {
        int y = top + i * rowh;
        char lbl[24];
        if (labels && i < 16) snprintf(lbl, sizeof lbl, "%s", labels[i]);
        else if (axis_labels[i][0]) snprintf(lbl, sizeof lbl, "%s", axis_labels[i]);
        else snprintf(lbl, sizeof lbl, "ch %d", i);
        tg_ui_text(ui, TG_FONT_MONO, left, y + (barh - tg_ui_line_height(ui, TG_FONT_MONO)) / 2, lbl, C_MUT);

        int v = chans[i];
        if (v < 0) v = 0; if (v > 32767) v = 32767;
        int moved = (i < TG_BTC_MAX_CHANNELS) && (abs(v - g_prev[i]) > 150);
        g_prev[i] = v;

        tg_ui_rect(ui, barx, y, barw, barh, barh / 2, C_TRACK);
        tg_ui_rect(ui, barx + barw / 2 - 1, y, 2, barh, 0, C_MUT);   /* center tick */
        int fw = (int)((long)v * barw / 32767);
        if (fw < 2) fw = 2;
        tg_ui_rect(ui, barx, y, fw, barh, barh / 2, moved ? C_MOVE : C_FILL);

        char val[16]; snprintf(val, sizeof val, "%5d", v);
        tg_ui_text(ui, TG_FONT_MONO, barx + barw + 18, y + (barh - tg_ui_line_height(ui, TG_FONT_MONO)) / 2, val,
                   moved ? C_MOVE : C_TXT);
    }

    int by = top + (nch ? nch * rowh : 0) + 10;
    if (!labels && by < 1080 - 96) {   /* BLE: show the button bitfield */
        char bits[64] = "buttons ";
        int p = (int)strlen(bits);
        int nb = nbuttons > 0 ? nbuttons : 8;
        if (nb > TG_BTC_HID_MAX_BUTTONS) nb = TG_BTC_HID_MAX_BUTTONS;
        for (int b = nb - 1; b >= 0 && p < 60; b--) bits[p++] = ((buttons >> b) & 1u) ? '1' : '0';
        bits[p] = 0;
        tg_ui_text(ui, TG_FONT_MONO, left, by, bits, buttons ? C_MOVE : C_MUT);
    }

    if (caution)
        tg_ui_text(ui, TG_FONT_SMALL, left, 1080 - 96, caution, C_WARN);
    tg_ui_text(ui, TG_FONT_SMALL, left, 1080 - 56,
               footer ? footer : "BACK  back to the menu     ·     hold BACK  exit", C_MUT);
}

static void draw_pick(tg_ui *ui, int sel, int ndev) {
    tg_ui_gradient(ui, C_BG_TOP, C_BG_BOT);
    tg_ui_text(ui, TG_FONT_TITLE, 80, 48, "Bluetooth controllers", C_TXT);
    char sub[96];
    snprintf(sub, sizeof sub, ndev ? "%d found  ·  pick one" : "None found", ndev);
    tg_ui_text(ui, TG_FONT_BODY, 80, 118, sub, C_MUT);

    int top = 210, rowh = 86, left = 80, right = TG_UI_W - 80;
    int maxrows = ((1080 - 130 - top) / rowh) + 1;
    if (maxrows < 1) maxrows = 1;
    int first = sel >= maxrows ? sel - maxrows + 1 : 0;
    for (int i = first; i < ndev && i < first + maxrows; i++) {
        int y = top + (i - first) * rowh;
        if (i == sel) tg_ui_rect(ui, left - 20, y - 10, right - left + 40, rowh - 12, 16, C_SEL);
        tg_ui_text(ui, TG_FONT_STRONG, left, y, g_devs[i].name[0] ? g_devs[i].name : "(no name)",
                   i == sel ? 0xffffffffu : C_TXT);
        tg_ui_text(ui, TG_FONT_MONO, left, y + 40, g_devs[i].addr, i == sel ? 0xffd0e2ffu : C_MUT);
    }
    tg_ui_text(ui, TG_FONT_SMALL, left, 1080 - 56,
               ndev ? "OK  connect     ·     BACK  menu     ·     hold BACK  exit"
                    : "BACK  menu     ·     hold BACK  exit", C_MUT);
}

static const char *const HOME_ROWS[] = { "Bluetooth LE controller", "DJI controller (sticks)" };
static const char *const HOME_SUB[]  = { "search and connect a BLE gamepad or radio",
                                         "read the goggles' own radio controller, read-only" };
#define HOME_N 2

static void draw_home(tg_ui *ui, int sel) {
    tg_ui_gradient(ui, C_BG_TOP, C_BG_BOT);
    tg_ui_text(ui, TG_FONT_TITLE, 80, 60, "Bluetooth controller POC", C_TXT);
    tg_ui_text(ui, TG_FONT_BODY, 80, 134, "Pick a source to watch live  ·  read-only", C_MUT);

    int top = 280, rowh = 150, left = 80, right = TG_UI_W - 80;
    for (int i = 0; i < HOME_N; i++) {
        int y = top + i * rowh;
        if (i == sel) tg_ui_rect(ui, left - 24, y - 24, right - left + 48, rowh - 28, 18, C_SEL);
        tg_ui_text(ui, TG_FONT_TITLE, left, y, HOME_ROWS[i], i == sel ? 0xffffffffu : C_TXT);
        tg_ui_text(ui, TG_FONT_BODY, left, y + 58, HOME_SUB[i], i == sel ? 0xffd0e2ffu : C_MUT);
    }
    tg_ui_text(ui, TG_FONT_SMALL, left, 1080 - 56,
               "OK  open     ·     hold BACK  exit", C_MUT);
}

/* ---- the app ---------------------------------------------------------- */

enum { S_HOME, S_PREP, S_PICK, S_LIVE, S_DJI };

static void start_prep(void) {
    pthread_mutex_lock(&g_lock);
    g_ndev = -1; g_prep_done = 0; g_prep_err[0] = 0;
    pthread_mutex_unlock(&g_lock);
}

int main(void) {
    const char *run = getenv("TG_RUN_DIR");
    if (run) {
        snprintf(g_logpath, sizeof g_logpath, "%s/%s", run, TG_BTC_LOG_FILE);
        snprintf(g_statuspath, sizeof g_statuspath, "%s/%s", run, TG_BTC_STATUS_FILE);
    }
    read_config();
    att_state_init(&g_ble);
    att_state_init(&g_dji);
    btc_log("btmon start (cfg addr=%s kind=%d)", g_cfg_addr[0] ? g_cfg_addr : "-", g_cfg_kind);

    tg_ui *ui = tg_ui_open("btmon");
    if (!ui) { btc_log("tg_ui_open failed"); return 1; }
    tg_ui_load_palette(ui);
    tg_ui_key_sounds(ui);

    int state, sel = 0, home_sel = 0;
    int ble_on = 0, dji_on = 0;
    pthread_t prep, ble_t, dji_t;

    if (g_cfg_addr[0]) {   /* a configured BLE address goes straight to the BLE flow */
        start_prep(); pthread_create(&prep, NULL, prep_thread, NULL);
        snprintf(g_target, sizeof g_target, "%s", g_cfg_addr);
        g_target_kind = g_cfg_kind;
        snprintf(g_target_name, sizeof g_target_name, "configured");
        state = S_PREP;
    } else {
        state = S_HOME;
    }
    status("blue", "Ready", "");

    for (;;) {
        /* draw */
        if (state == S_HOME) {
            draw_home(ui, home_sel);
        } else if (state == S_PREP) {
            pthread_mutex_lock(&g_lock);
            int done = g_prep_done;
            char phase[96], err[96];
            snprintf(phase, sizeof phase, "%s", g_phase);
            snprintf(err, sizeof err, "%s", g_prep_err);
            pthread_mutex_unlock(&g_lock);
            tg_ui_message(ui, "Bluetooth controller POC", err[0] ? err : phase);
            if (done) {
                pthread_join(prep, NULL);
                if (err[0]) { tg_ui_present(ui); tg_ui_key(ui, 2500); state = S_HOME; continue; }
                for (int i = 0; i < TG_BTC_MAX_CHANNELS; i++) g_prev[i] = 0;
                if (g_cfg_addr[0]) {
                    att_state_init(&g_ble);
                    g_ble_stop = 0; pthread_create(&ble_t, NULL, ble_reader, NULL); ble_on = 1;
                    state = S_LIVE;
                } else { sel = 0; state = S_PICK; }
                continue;
            }
        } else if (state == S_PICK) {
            pthread_mutex_lock(&g_lock);
            int ndev = g_ndev < 0 ? 0 : g_ndev;
            pthread_mutex_unlock(&g_lock);
            if (sel >= ndev) sel = ndev ? ndev - 1 : 0;
            draw_pick(ui, sel, ndev);
            status("amber", ndev ? "Pick a controller" : "None found", "");
        } else if (state == S_LIVE) {
            char sub[160];
            snprintf(sub, sizeof sub, "%s  ·  %s", g_target_name[0] ? g_target_name : "(no name)", g_target);
            draw_axes(ui, &g_ble, "Bluetooth controller", sub, NULL, "reports", "Connecting…", NULL,
                      g_cfg_addr[0] ? "OK  forget this controller     ·     hold BACK  exit" : NULL);
            pthread_mutex_lock(&g_ble.lock); int c = g_ble.connected; pthread_mutex_unlock(&g_ble.lock);
            status(c ? "green" : "amber", c ? "Live" : "Connecting", g_target_name);
        } else { /* S_DJI */
            draw_axes(ui, &g_dji, "DJI controller", "goggles uplink  ·  read-only", gfsk_labels,
                      "frames", "Waiting for the DJI controller",
                      "This slows the control link to about 20 Hz. Bench use only, not for flight.", NULL);
            pthread_mutex_lock(&g_dji.lock); int c = g_dji.connected; pthread_mutex_unlock(&g_dji.lock);
            status(c ? "green" : "amber", c ? "Live" : "Waiting", "DJI sticks");
        }
        tg_ui_present(ui);

        /* keys */
        int key = tg_ui_key(ui, 50);
        if (key == TG_UI_EXIT) break;

        if (state == S_HOME) {
            if (key == TG_UI_UP && home_sel > 0) home_sel--;
            else if (key == TG_UI_DOWN && home_sel + 1 < HOME_N) home_sel++;
            else if (key == TG_UI_BACK) break;
            else if (key == TG_UI_OK) {
                if (home_sel == 0) { start_prep(); pthread_create(&prep, NULL, prep_thread, NULL); state = S_PREP; }
                else {
                    att_state_init(&g_dji);
                    for (int i = 0; i < TG_BTC_MAX_CHANNELS; i++) g_prev[i] = 0;
                    g_dji_stop = 0; pthread_create(&dji_t, NULL, dji_reader, NULL); dji_on = 1;
                    state = S_DJI;
                }
            }
        } else if (state == S_PICK) {
            pthread_mutex_lock(&g_lock);
            int ndev = g_ndev < 0 ? 0 : g_ndev;
            pthread_mutex_unlock(&g_lock);
            if (key == TG_UI_UP && sel > 0) sel--;
            else if (key == TG_UI_DOWN && sel + 1 < ndev) sel++;
            else if (key == TG_UI_OK && ndev > 0) {
                snprintf(g_target, sizeof g_target, "%s", g_devs[sel].addr);
                snprintf(g_target_name, sizeof g_target_name, "%s", g_devs[sel].name);
                g_target_kind = g_cfg_kind;
                for (int i = 0; i < TG_BTC_MAX_CHANNELS; i++) g_prev[i] = 0;
                att_state_init(&g_ble);
                g_ble_stop = 0; pthread_create(&ble_t, NULL, ble_reader, NULL); ble_on = 1;
                state = S_LIVE;
            } else if (key == TG_UI_BACK) {
                state = S_HOME;
            }
        } else if (state == S_LIVE) {
            if (key == TG_UI_OK && g_cfg_addr[0]) {
                /* Forget the pinned controller: stop, unpair, clear the config, show the menu. */
                g_ble_stop = 1; if (ble_on) { pthread_join(ble_t, NULL); ble_on = 0; }
                ble_unpair(g_target);
                clear_saved_controller();
                att_state_init(&g_ble);
                g_cfg_addr[0] = 0; g_target[0] = 0; g_target_name[0] = 0;
                home_sel = 0; state = S_HOME;
            } else if (key == TG_UI_BACK) {
                g_ble_stop = 1; if (ble_on) { pthread_join(ble_t, NULL); ble_on = 0; }
                att_state_init(&g_ble);
                if (g_cfg_addr[0]) break;   /* configured mode has no menu to return to */
                state = S_HOME;
            }
        } else if (state == S_DJI) {
            if (key == TG_UI_BACK) {
                g_dji_stop = 1; if (dji_on) { pthread_join(dji_t, NULL); dji_on = 0; }
                state = S_HOME;
            }
        }
    }

    g_ble_stop = 1; if (ble_on) pthread_join(ble_t, NULL);
    g_dji_stop = 1; if (dji_on) pthread_join(dji_t, NULL);
    status("grey", "Off", "");
    btc_log("btmon exit");
    tg_ui_close(ui);
    return 0;
}
