// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ble.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "util.h"
#include "tg_skermiebrotech_btcontroller_contract.h"

static void wait_ms(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/* Run a tool to completion with no terminal and our fds closed; its name is
 * resolved on PATH. Returns the exit code, or -1 if it could not run. Long
 * tools are wrapped with the firmware's `timeout`, so this never hangs. */
static int run_wait(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int null = open("/dev/null", O_RDWR);
        if (null >= 0) { dup2(null, 0); dup2(null, 1); dup2(null, 2); }
        for (int fd = 3; fd < 64; fd++) close(fd);
        unsetenv("LD_PRELOAD");
        execvp(argv[0], argv);
        _exit(127);
    }
    int st = 0;
    if (waitpid(pid, &st, 0) < 0) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* Start a tool that must keep running after we return (hciattach). Double-fork
 * so it is reparented to init and outlives this process. */
static int spawn_detached(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid > 0) { int st; waitpid(pid, &st, 0); return 0; }
    setsid();
    if (fork()) _exit(0);
    int null = open("/dev/null", O_RDWR);
    if (null >= 0) { dup2(null, 0); dup2(null, 1); dup2(null, 2); }
    for (int fd = 3; fd < 64; fd++) close(fd);
    signal(SIGHUP, SIG_IGN);
    unsetenv("LD_PRELOAD");
    execvp(argv[0], argv);
    _exit(127);
}

int ble_address_ok(const char *t) {
    if (!t || strlen(t) != 17) return 0;
    for (int i = 0; i < 17; i++) {
        char c = t[i];
        if (i % 3 == 2) { if (c != ':') return 0; }
        else if (!isxdigit((unsigned char)c)) return 0;
    }
    return 1;
}

static int has_path(const char *p) { return access(p, F_OK) == 0; }

/* Stop the firmware's own Bluetooth daemon so the chip is free for the kernel. */
static void stop_dji_bt(void) {
    FILE *f = popen("pidof " TG_BTC_DJI_BT_APP " 2>/dev/null", "r");
    if (!f) return;
    char line[256] = "";
    if (fgets(line, sizeof line, f)) {
        for (char *p = line, *end; ; p = end) {
            long pid = strtol(p, &end, 10);
            if (end == p) break;
            if (pid > 0) kill((pid_t)pid, SIGTERM);
        }
    }
    pclose(f);
}

int ble_bringup(char *err, size_t cap) {
    if (cap) err[0] = 0;
    stop_dji_bt();
    wait_ms(300);
    if (!has_path(TG_BTC_BT_HCI)) {
        if (!has_path(TG_BTC_BT_TTY)) {
            char *insmod[] = { (char *)TG_BTC_TOOL_INSMOD, (char *)TG_BTC_BT_MODULE, NULL };
            run_wait(insmod);
            for (int i = 0; i < 12 && !has_path(TG_BTC_BT_TTY); i++) wait_ms(250);
            if (!has_path(TG_BTC_BT_TTY)) { snprintf(err, cap, "The radio driver did not load"); return -1; }
        }
        char *attach[] = { (char *)TG_BTC_TOOL_HCIATTACH, "-n", (char *)TG_BTC_BT_TTY,
                           (char *)TG_BTC_BT_TTY_TYPE, (char *)TG_BTC_BT_TTY_SPEED, NULL };
        spawn_detached(attach);
        for (int i = 0; i < 60 && !has_path(TG_BTC_BT_HCI); i++) wait_ms(250);
        if (!has_path(TG_BTC_BT_HCI)) { snprintf(err, cap, "The Bluetooth radio did not start"); return -1; }
    }
    btc_log("bring-up ok (hci up)");
    return 0;
}

/* Turn LE scan off at the HCI level (Set Scan Enable: enable 0, filter_dup 0).
 * A `timeout`-killed `hcitool lescan` leaves scan enabled on this controller,
 * and a later lescan then fails silently and finds nothing; a power-cycle does
 * not always clear it. So clear it explicitly before and after a scan. */
static void le_scan_off(void) {
    char *cmd[] = { (char *)TG_BTC_TOOL_HCITOOL, "cmd", "0x08", "0x000C", "00", "00", NULL };
    run_wait(cmd);
}

int ble_reset(void) {
    char secs[] = "4";
    char *off[] = { (char *)TG_BTC_TOOL_TIMEOUT, secs, (char *)TG_BTC_TOOL_BTMGMT, "power", "off", NULL };
    char *on[]  = { (char *)TG_BTC_TOOL_TIMEOUT, secs, (char *)TG_BTC_TOOL_BTMGMT, "power", "on", NULL };
    le_scan_off();
    run_wait(off);
    wait_ms(800);
    run_wait(on);
    wait_ms(800);
    le_scan_off();
    return 0;
}

int ble_connect(const char *addr, int addr_kind) {
    if (!ble_address_ok(addr)) return -1;
    le_scan_off();   /* an active scan blocks a direct connect on this controller */
    char to[] = "12";
    char *pub[] = { (char *)TG_BTC_TOOL_TIMEOUT, to, (char *)TG_BTC_TOOL_HCITOOL, "lecc", (char *)addr, NULL };
    char *rnd[] = { (char *)TG_BTC_TOOL_TIMEOUT, to, (char *)TG_BTC_TOOL_HCITOOL, "lecc", "--random", (char *)addr, NULL };
    int rc = run_wait(addr_kind ? rnd : pub);
    if (rc == 0) { btc_log("lecc %s ok", addr); return 0; }
    btc_log("lecc %s failed rc=%d", addr, rc);
    return -1;
}

void ble_disconnect(const char *addr) {
    /* Find the ACL handle of this address and drop it. */
    char cmd[128];
    snprintf(cmd, sizeof cmd, "%s con 2>/dev/null", TG_BTC_TOOL_HCITOOL);
    FILE *f = popen(cmd, "r");
    if (!f) return;
    char line[256], want[18];
    snprintf(want, sizeof want, "%s", addr);
    while (fgets(line, sizeof line, f)) {
        char up[18] = "";
        for (int i = 0; i < 17 && addr[i]; i++) up[i] = (char)toupper((unsigned char)addr[i]);
        if (!strstr(line, up) && !strstr(line, want)) continue;
        char *h = strstr(line, "handle ");
        if (!h) continue;
        int handle = atoi(h + 7);
        char hs[16]; snprintf(hs, sizeof hs, "%d", handle);
        char *dc[] = { (char *)TG_BTC_TOOL_HCITOOL, "ledc", hs, NULL };
        run_wait(dc);
    }
    pclose(f);
}

int ble_scan(ble_dev *out, int max, int secs) {
    le_scan_off();   /* clear any stuck scan state so lescan can start */
    char cmd[160], ss[8];
    snprintf(ss, sizeof ss, "%d", secs);
    snprintf(cmd, sizeof cmd, "%s %s %s lescan --duplicates 2>/dev/null",
             TG_BTC_TOOL_TIMEOUT, ss, TG_BTC_TOOL_HCITOOL);
    FILE *f = popen(cmd, "r");
    if (!f) { le_scan_off(); return -1; }
    int n = 0;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        /* a scan line is "AA:BB:CC:DD:EE:FF <name>"; check only the 17-char prefix
         * (ble_address_ok needs an exact length, so test a copy of the prefix) */
        if (strlen(line) < 18 || line[17] != ' ') continue;
        char addr[18];
        memcpy(addr, line, 17); addr[17] = 0;
        if (!ble_address_ok(addr)) continue;
        char *name = line + 18;
        name[strcspn(name, "\r\n")] = 0;
        int unknown = (strcmp(name, "(unknown)") == 0);
        int at = -1;
        for (int i = 0; i < n; i++) if (strcasecmp(out[i].addr, addr) == 0) { at = i; break; }
        if (at < 0) {
            if (n >= max) continue;
            at = n++;
            snprintf(out[at].addr, sizeof out[at].addr, "%s", addr);
            out[at].name[0] = 0;
        }
        if (!unknown && out[at].name[0] == 0)
            snprintf(out[at].name, sizeof out[at].name, "%s", name);
    }
    pclose(f);
    le_scan_off();   /* leave scan off so the following connect is not blocked */
    /* stable partition: named devices first, order preserved within each group */
    ble_dev tmp[64];
    int m = n < 64 ? n : 64, k = 0;
    for (int i = 0; i < m; i++) if (out[i].name[0]) tmp[k++] = out[i];
    for (int i = 0; i < m; i++) if (!out[i].name[0]) tmp[k++] = out[i];
    for (int i = 0; i < k; i++) out[i] = tmp[i];
    btc_log("scan found %d device(s)", n);
    return n;
}
