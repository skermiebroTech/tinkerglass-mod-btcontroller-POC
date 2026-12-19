// SPDX-License-Identifier: AGPL-3.0-or-later
#include "gfsk.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "util.h"
#include "tg_skermiebrotech_btcontroller_contract.h"

const char *const gfsk_labels[GFSK_N] = {
    "Roll", "Pitch", "Throttle", "Yaw", "Dial", "Arm (sw2)", "Mode (sw1)"
};

/* Stick bit offsets inside the 37-byte message (byte 25 on, 11-bit LSB-first),
 * confirmed on hardware; see docs/DJI-CONTROLLER.md. */
#define OFF_ROLL 200
#define OFF_PITCH 211
#define OFF_THROTTLE 222
#define OFF_YAW 233

static int field11(const uint8_t *p, int bitstart) {
    int v = 0;
    for (int i = 0; i < 11; i++) {
        int bp = bitstart + i, b = bp / 8, bit = bp % 8;
        if (b < TG_BTC_GFSK_LEN) v |= ((p[b] >> bit) & 1) << i;
    }
    return v;
}

static int norm_stick(int v) {
    if (v < TG_BTC_STICK_LO) v = TG_BTC_STICK_LO;
    if (v > TG_BTC_STICK_HI) v = TG_BTC_STICK_HI;
    return (v - TG_BTC_STICK_LO) * 32767 / (TG_BTC_STICK_HI - TG_BTC_STICK_LO);
}

static int hexv(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Decode one strace line: sendto(13, "\xHH...", 37, ...). Updates st on a match. */
static void parse_line(const char *line, att_state *st) {
    const char *s = strstr(line, "sendto(");
    if (!s) return;
    s += 7;
    int fd = 0;
    while (*s >= '0' && *s <= '9') fd = fd * 10 + (*s++ - '0');
    if (fd != TG_BTC_GFSK_FD) return;
    const char *q = strchr(s, '"');
    if (!q) return;
    q++;
    uint8_t p[64];
    int n = 0;
    while (*q && *q != '"' && n < 64) {
        if (q[0] == '\\' && q[1] == 'x') {
            int hi = hexv(q[2]), lo = hexv(q[3]);
            if (hi < 0 || lo < 0) break;
            p[n++] = (uint8_t)(hi << 4 | lo);
            q += 4;
        } else {
            q++;   /* a non-hex escape should not appear with -x; skip defensively */
        }
    }
    if (n < TG_BTC_GFSK_LEN) return;
    /* class 0x1c, sender 0x0e03: the stick/switch uplink to dji_sys */
    if (!(p[6] == 0x00 && p[7] == 0x1c && p[8] == 0x03 && p[9] == 0x0e)) return;

    int roll = norm_stick(field11(p, OFF_ROLL));
    int pitch = norm_stick(field11(p, OFF_PITCH));
    int throttle = norm_stick(field11(p, OFF_THROTTLE));
    int yaw = norm_stick(field11(p, OFF_YAW));
    int dial = (p[30] | (p[31] << 8)) / 2;                 /* bytes 30-31, ~16-bit -> 0..32767 */
    int arm = (p[34] > 128 ? 128 : p[34]) * 32767 / 128;   /* 0x00/0x40/0x80 */
    int mode = (p[36] & 0x0c) * 32767 / 12;                /* bits 2-3: 0x04/0x08 */

    pthread_mutex_lock(&st->lock);
    st->chans[GFSK_ROLL] = roll;
    st->chans[GFSK_PITCH] = pitch;
    st->chans[GFSK_THROTTLE] = throttle;
    st->chans[GFSK_YAW] = yaw;
    st->chans[GFSK_DIAL] = dial;
    st->chans[GFSK_ARM] = arm;
    st->chans[GFSK_MODE] = mode;
    st->nchan = GFSK_N;
    st->byte0 = p[12];   /* sequence counter, shown as activity */
    st->report_len = TG_BTC_GFSK_LEN;
    memcpy(st->report, p, TG_BTC_GFSK_LEN);
    st->connected = 1;
    st->count++;
    pthread_mutex_unlock(&st->lock);
}

static pid_t get_agent_pid(void) {
    char cmd[128];
    snprintf(cmd, sizeof cmd, "pidof %s 2>/dev/null", TG_BTC_GFSK_AGENT);
    FILE *f = popen(cmd, "r");
    if (!f) return 0;
    char buf[64] = "";
    pid_t pid = (fgets(buf, sizeof buf, f)) ? (pid_t)atoi(buf) : 0;
    pclose(f);
    return pid;
}

/* fork strace on the agent; return its stdout+stderr read fd, set *child. */
static int start_strace(pid_t agent, pid_t *child) {
    int fds[2];
    if (pipe(fds) < 0) return -1;
    char pids[16];
    snprintf(pids, sizeof pids, "%d", (int)agent);
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return -1; }
    if (pid == 0) {
        dup2(fds[1], 1); dup2(fds[1], 2);
        close(fds[0]); close(fds[1]);
        for (int fd = 3; fd < 64; fd++) close(fd);
        unsetenv("LD_PRELOAD");
        char *argv[] = { (char *)TG_BTC_TOOL_STRACE, "-f", "-p", pids,
                         "-e", "trace=sendto", "-x", "-s", "800", NULL };
        execvp(argv[0], argv);
        _exit(127);
    }
    close(fds[1]);
    *child = pid;
    return fds[0];
}

static int alive(pid_t pid) {
    if (pid <= 0) return 0;
    if (waitpid(pid, NULL, WNOHANG) == pid) return 0;
    return kill(pid, 0) == 0;
}

void gfsk_run(att_state *st, volatile int *stop) {
    while (!*stop) {
        pid_t agent = get_agent_pid();
        if (!agent) {
            pthread_mutex_lock(&st->lock);
            st->connected = 0;
            snprintf(st->err, sizeof st->err, "dji_gfsk_agent is not running");
            pthread_mutex_unlock(&st->lock);
            for (int i = 0; i < 8 && !*stop; i++) usleep(250000);
            continue;
        }
        pthread_mutex_lock(&st->lock);
        st->err[0] = 0;
        pthread_mutex_unlock(&st->lock);

        pid_t child = 0;
        int rd = start_strace(agent, &child);
        if (rd < 0) { usleep(500000); continue; }
        fcntl(rd, F_SETFL, O_NONBLOCK);
        btc_log("gfsk strace on dji_gfsk_agent pid %d", (int)agent);

        char acc[8192];
        int accn = 0;
        while (!*stop) {
            struct pollfd pf = { rd, POLLIN, 0 };
            int r = poll(&pf, 1, 300);
            if (r <= 0) { if (!alive(child)) break; continue; }
            int k = (int)read(rd, acc + accn, sizeof acc - 1 - accn);
            if (k <= 0) { if (k == 0) break; continue; }
            accn += k;
            char *start = acc, *nl;
            while ((nl = memchr(start, '\n', (size_t)(acc + accn - start)))) {
                *nl = 0;
                parse_line(start, st);
                start = nl + 1;
            }
            accn -= (int)(start - acc);
            memmove(acc, start, (size_t)accn);
            if (accn >= (int)sizeof acc - 1) accn = 0;   /* overlong line: drop */
        }
        close(rd);
        if (alive(child)) { kill(child, SIGKILL); waitpid(child, NULL, 0); }
        pthread_mutex_lock(&st->lock);
        st->connected = 0;
        pthread_mutex_unlock(&st->lock);
        btc_log("gfsk strace ended");
    }
}
