// SPDX-License-Identifier: AGPL-3.0-or-later
#include "ble.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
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
    char buf[256];
    char *argv[] = { "pidof", (char *)TG_BTC_DJI_BT_APP, NULL };
    if (btc_capture(argv, buf, sizeof buf) <= 0) return;
    for (char *p = buf, *end; ; p = end) {
        long pid = strtol(p, &end, 10);
        if (end == p) break;
        if (pid > 0) kill((pid_t)pid, SIGTERM);
    }
}

/* The kernel only drives LE pairing (SMP) when LE is enabled in the management
 * layer. Without it the link still comes up, but no pairing request is ever sent
 * and the encrypted GATT channel never forms. Also make the adapter bondable with
 * a Just Works IO capability. These settings persist across the power-cycles in
 * ble_reset, so set them once at bring-up. */
static void le_mgmt_setup(void) {
    char secs[] = "4";
    char *off[]   = { (char *)TG_BTC_TOOL_TIMEOUT, secs, (char *)TG_BTC_TOOL_BTMGMT, "power", "off", NULL };
    char *le[]    = { (char *)TG_BTC_TOOL_TIMEOUT, secs, (char *)TG_BTC_TOOL_BTMGMT, "le", "on", NULL };
    char *bond[]  = { (char *)TG_BTC_TOOL_TIMEOUT, secs, (char *)TG_BTC_TOOL_BTMGMT, "bondable", "on", NULL };
    char *iocap[] = { (char *)TG_BTC_TOOL_TIMEOUT, secs, (char *)TG_BTC_TOOL_BTMGMT, "io-cap", (char *)TG_BTC_IO_CAP, NULL };
    char *on[]    = { (char *)TG_BTC_TOOL_TIMEOUT, secs, (char *)TG_BTC_TOOL_BTMGMT, "power", "on", NULL };
    run_wait(off);
    run_wait(le);
    run_wait(bond);
    run_wait(iocap);
    run_wait(on);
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
    le_mgmt_setup();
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
    char buf[1024];
    char *argv[] = { (char *)TG_BTC_TOOL_HCITOOL, "con", NULL };
    if (btc_capture(argv, buf, sizeof buf) <= 0) return;
    char up[18] = "";
    for (int i = 0; i < 17 && addr[i]; i++) up[i] = (char)toupper((unsigned char)addr[i]);
    for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
        if (!strstr(line, up) && !strstr(line, addr)) continue;
        char *h = strstr(line, "handle ");
        if (!h) continue;
        char hs[16]; snprintf(hs, sizeof hs, "%d", atoi(h + 7));
        char *dc[] = { (char *)TG_BTC_TOOL_HCITOOL, "ledc", hs, NULL };
        run_wait(dc);
    }
}

void ble_unpair(const char *addr) {
    if (!addr || !addr[0]) return;
    char *cmd[] = { (char *)TG_BTC_TOOL_BTMGMT, "unpair", (char *)addr, NULL };
    run_wait(cmd);
}

/* Parse one "AA:BB:CC:DD:EE:FF <name>" scan line into out/n (deduplicated). */
static void scan_add(ble_dev *out, int *n, int max, char *line) {
    if (strlen(line) < 18 || line[17] != ' ') return;   /* not "ADDR <name>" */
    char addr[18];
    memcpy(addr, line, 17); addr[17] = 0;
    if (!ble_address_ok(addr)) return;
    char *name = line + 18;
    name[strcspn(name, "\r\n")] = 0;
    int unknown = (strcmp(name, "(unknown)") == 0);
    int at = -1;
    for (int i = 0; i < *n; i++) if (strcasecmp(out[i].addr, addr) == 0) { at = i; break; }
    if (at < 0) {
        if (*n >= max) return;
        at = (*n)++;
        snprintf(out[at].addr, sizeof out[at].addr, "%s", addr);
        out[at].name[0] = 0;
    }
    if (!unknown && out[at].name[0] == 0)
        snprintf(out[at].name, sizeof out[at].name, "%s", name);
}

int ble_scan(ble_dev *out, int max, int secs) {
    le_scan_off();         /* clear any stuck scan state so lescan can start */
    wait_ms(300);
    /* Spawn hcitool directly (not via popen/sh: the shell cannot find the tools
     * under the mod's launch environment). Read for `secs`, then stop it. */
    char *argv[] = { (char *)TG_BTC_TOOL_HCITOOL, "lescan", "--duplicates", NULL };
    int child = 0;
    int fd = btc_spawn(argv, &child);
    if (fd < 0) { le_scan_off(); return -1; }
    fcntl(fd, F_SETFL, O_NONBLOCK);

    int n = 0, accn = 0;
    char acc[8192];
    long elapsed = 0;
    while (elapsed < (long)secs * 1000) {
        struct pollfd pf = { fd, POLLIN, 0 };
        int r = poll(&pf, 1, 200);
        elapsed += 200;
        if (r <= 0) continue;
        int k = (int)read(fd, acc + accn, sizeof acc - 1 - accn);
        if (k <= 0) { if (k == 0) break; continue; }
        accn += k;
        char *start = acc, *nl;
        while ((nl = memchr(start, '\n', (size_t)(acc + accn - start)))) {
            *nl = 0;
            scan_add(out, &n, max, start);
            start = nl + 1;
        }
        accn -= (int)(start - acc);
        memmove(acc, start, (size_t)accn);
        if (accn >= (int)sizeof acc - 1) accn = 0;
    }
    close(fd);
    kill((pid_t)child, SIGTERM);
    for (int i = 0; i < 10 && waitpid((pid_t)child, NULL, WNOHANG) == 0; i++) wait_ms(50);
    kill((pid_t)child, SIGKILL);
    waitpid((pid_t)child, NULL, 0);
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
