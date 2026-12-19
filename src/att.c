// SPDX-License-Identifier: AGPL-3.0-or-later
#include "att.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "util.h"

/* Bluetooth socket constants (the NDK ships no bluetooth headers). */
#define AF_BT          31
#define BTPROTO_L2CAP  0
#define SOL_BT         274
#define BT_SECURITY    4
#define BT_SEC_LOW     1
#define BT_SEC_MEDIUM  2

typedef struct { uint8_t b[6]; } bdaddr_t;
struct sockaddr_l2 {
    unsigned short l2_family;
    unsigned short l2_psm;
    bdaddr_t       l2_bdaddr;
    unsigned short l2_cid;
    uint8_t        l2_bdaddr_type;
};
struct bt_security { uint8_t level, key_size; };

/* ATT opcodes */
#define OP_ERROR         0x01
#define OP_FIND_INFO_REQ 0x04
#define OP_FIND_INFO_RSP 0x05
#define OP_READ_REQ      0x0a
#define OP_READ_RSP      0x0b
#define OP_READ_BLOB_REQ 0x0c
#define OP_READ_BLOB_RSP 0x0d
#define OP_WRITE_REQ     0x12
#define OP_WRITE_RSP     0x13
#define OP_NOTIFY        0x1b
#define OP_INDICATE      0x1d
#define OP_CONFIRM       0x1e

#define UUID_CCC        0x2902
#define UUID_CHAR_DECL  0x2803
#define UUID_REPORT_MAP 0x2a4b

void att_state_init(att_state *st) {
    memset(st, 0, sizeof *st);
    pthread_mutex_init(&st->lock, NULL);
}

static void decode(att_state *st, const uint8_t *p, int n);

/* Receive one ATT PDU, but fold away any notification/indication that arrives
 * first (the controller may already be streaming before we finish setup) by
 * decoding it into st and reading on. Returns the length of the first non-report
 * PDU (a response or error), or <= 0 on timeout / closed link. */
static int recv_response(int fd, uint8_t *buf, int cap, att_state *st) {
    for (;;) {
        int n = recv(fd, buf, cap, 0);
        if (n <= 0) return n;
        if ((buf[0] == OP_NOTIFY || buf[0] == OP_INDICATE) && n >= 3) {
            uint16_t h = (uint16_t)(buf[1] | (buf[2] << 8));
            pthread_mutex_lock(&st->lock); st->report_handle = h; pthread_mutex_unlock(&st->lock);
            decode(st, buf + 3, n - 3);
            if (buf[0] == OP_INDICATE) { uint8_t c = OP_CONFIRM; send(fd, &c, 1, 0); }
            continue;
        }
        return n;
    }
}

static void parse_mac(const char *s, bdaddr_t *a) {
    unsigned v[6] = { 0 };
    sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]);
    for (int i = 0; i < 6; i++) a->b[i] = (uint8_t)v[5 - i];   /* LSB first */
}

static void decode(att_state *st, const uint8_t *p, int n) {
    int chans[TG_BTC_MAX_CHANNELS];
    int nch;
    unsigned int buttons;
    int nbuttons;
    int ok = 0;

    pthread_mutex_lock(&st->lock);
    if (st->have_map) {
        memset(chans, 0, sizeof chans);
        ok = hid_decode(&st->hid, p, n, chans, &nch, &buttons, &nbuttons);
    } else {
        nch = (n - 1) / 2;
        if (nch > TG_BTC_MAX_CHANNELS) nch = TG_BTC_MAX_CHANNELS;
        if (nch < 0) nch = 0;
        buttons = p[0];
        nbuttons = 8;
        for (int i = 0; i < nch; i++)
            chans[i] = p[1 + 2 * i] | (p[2 + 2 * i] << 8);
        ok = 1;
    }
    if (!ok) {
        pthread_mutex_unlock(&st->lock);
        return;   /* a notification that does not belong to the input report */
    }
    st->byte0 = p[0];
    st->buttons = buttons;
    st->nbuttons = nbuttons;
    st->nchan = nch;
    memcpy(st->chans, chans, sizeof chans);
    st->report_len = n < TG_BTC_REPORT_MAX_BYTES ? n : TG_BTC_REPORT_MAX_BYTES;
    memcpy(st->report, p, (size_t)st->report_len);
    st->count++;
    pthread_mutex_unlock(&st->lock);
}

/* Read one attribute value (short read). Returns bytes read, or -1. */
static int att_read(int fd, uint16_t handle, uint8_t *out, int cap, att_state *st) {
    uint8_t req[3] = { OP_READ_REQ, (uint8_t)handle, (uint8_t)(handle >> 8) };
    if (send(fd, req, 3, 0) < 0) return -1;
    uint8_t buf[600];
    int n = recv_response(fd, buf, sizeof buf, st);
    if (n < 1 || buf[0] != OP_READ_RSP) return -1;
    int len = n - 1;
    if (len > cap) len = cap;
    memcpy(out, buf + 1, (size_t)len);
    return len;
}

/* Read a long attribute value with Read Blob requests until the server returns
 * a short chunk or an error. Returns total bytes, or -1. */
static int att_read_long(int fd, uint16_t handle, uint8_t *out, int cap, att_state *st) {
    int total = att_read(fd, handle, out, cap, st);
    if (total <= 0) return total;
    int prev = total;
    while (total < cap) {
        uint8_t req[5] = { OP_READ_BLOB_REQ, (uint8_t)handle, (uint8_t)(handle >> 8),
                           (uint8_t)total, (uint8_t)(total >> 8) };
        if (send(fd, req, 5, 0) < 0) break;
        uint8_t buf[600];
        int n = recv_response(fd, buf, sizeof buf, st);
        if (n < 1 || buf[0] != OP_READ_BLOB_RSP) break;
        int len = n - 1;
        if (len <= 0) break;
        if (len > cap - total) len = cap - total;
        memcpy(out + total, buf + 1, (size_t)len);
        total += len;
        if (len < prev) break;
        prev = len;
    }
    return total;
}

/* Open an encrypted ATT (L2CAP CID 4) channel to addr. Returns the fd, or -1 with
 * st->err set. A failed connect leaves the socket unusable, so each try uses a
 * fresh socket. */
static int att_connect(const char *addr, int addr_kind, int level, att_state *st) {
    int fd = socket(AF_BT, SOCK_SEQPACKET, BTPROTO_L2CAP);
    if (fd < 0) { snprintf(st->err, sizeof st->err, "socket: %s", strerror(errno)); return -1; }

    struct bt_security sec = { (uint8_t)level, 0 };
    setsockopt(fd, SOL_BT, BT_SECURITY, &sec, sizeof sec);

    struct sockaddr_l2 src;
    memset(&src, 0, sizeof src);
    src.l2_family = AF_BT; src.l2_cid = TG_BTC_ATT_CID; src.l2_bdaddr_type = 1;  /* local public */
    if (bind(fd, (struct sockaddr *)&src, sizeof src) < 0) {
        snprintf(st->err, sizeof st->err, "bind: %s", strerror(errno)); close(fd); return -1;
    }

    struct sockaddr_l2 dst;
    memset(&dst, 0, sizeof dst);
    dst.l2_family = AF_BT; dst.l2_cid = TG_BTC_ATT_CID;
    dst.l2_bdaddr_type = (uint8_t)(addr_kind ? 2 : 1);   /* 1 public, 2 random */
    parse_mac(addr, &dst.l2_bdaddr);
    if (connect(fd, (struct sockaddr *)&dst, sizeof dst) < 0) {
        snprintf(st->err, sizeof st->err, "connect: %s", strerror(errno)); close(fd); return -1;
    }
    return fd;
}

int att_run(const char *addr, int addr_kind, att_state *st, volatile int *stop) {
    /* Right after the ACL link comes up, the encrypted channel can be refused for
     * a moment while security is set up; retry a few times before giving up. If an
     * encrypted channel is refused outright (e.g. a stale bond on the peer), fall
     * back to an unencrypted one, which is enough for a controller that does not
     * encrypt its reports. */
    int fd = -1, level = BT_SEC_MEDIUM;
    for (int tries = 0; tries < 6 && !*stop; tries++) {
        if (tries == 4) level = BT_SEC_LOW;   /* last resort after MEDIUM keeps failing */
        fd = att_connect(addr, addr_kind, level, st);
        if (fd >= 0) break;
        struct timeval d = { 0, 400000 };
        select(0, NULL, NULL, NULL, &d);
    }
    if (fd < 0) return -1;   /* st->err set by att_connect */
    btc_log("att connected to %s (%s)", addr, level == BT_SEC_LOW ? "no encryption" : "encrypted");

    /* A timeout so setup never blocks forever if the server goes quiet. */
    struct timeval tv = { 2, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    uint8_t buf[600];
    int n;

    /* Enumerate handles; collect the CCC descriptors and characteristic
     * declarations (the latter identify the HID Report Map value handle). */
    uint16_t ccc[32]; int nccc = 0;
    uint16_t decl[64]; int ndecl = 0;
    uint16_t start = 0x0001;
    while (start) {
        uint8_t req[5] = { OP_FIND_INFO_REQ, (uint8_t)start, (uint8_t)(start >> 8), 0xff, 0xff };
        if (send(fd, req, 5, 0) < 0) break;
        n = recv_response(fd, buf, sizeof buf, st);
        if (n < 2 || buf[0] != OP_FIND_INFO_RSP) break;   /* OP_ERROR at the end */
        int fmt = buf[1], step = (fmt == 1) ? 4 : 18;
        uint16_t last = 0;
        for (int i = 2; i + step <= n; i += step) {
            uint16_t h = (uint16_t)(buf[i] | (buf[i + 1] << 8));
            last = h;
            if (fmt == 1) {
                uint16_t uuid = (uint16_t)(buf[i + 2] | (buf[i + 3] << 8));
                if (uuid == UUID_CCC && nccc < 32) ccc[nccc++] = h;
                else if (uuid == UUID_CHAR_DECL && ndecl < 64) decl[ndecl++] = h;
            }
        }
        if (!last || last == 0xffff) break;
        start = (uint16_t)(last + 1);
    }
    btc_log("att enumerated, %d CCC descriptor(s), %d characteristic(s)", nccc, ndecl);

    /* Find the HID Report Map characteristic and parse its descriptor. */
    pthread_mutex_lock(&st->lock);
    st->have_map = 0;
    memset(st->labels, 0, sizeof st->labels);
    pthread_mutex_unlock(&st->lock);
    uint16_t map_handle = 0;
    for (int i = 0; i < ndecl && !map_handle; i++) {
        uint8_t d[32];
        int dn = att_read(fd, decl[i], d, sizeof d, st);
        if (dn < 5) continue;
        uint8_t props = d[0];
        uint16_t vh = (uint16_t)(d[1] | (d[2] << 8));
        uint16_t uuid = (uint16_t)(d[3] | (d[4] << 8));
        if (uuid == UUID_REPORT_MAP && (props & 0x02)) map_handle = vh;
    }
    if (map_handle) {
        uint8_t desc[TG_BTC_HID_MAP_MAX_BYTES];
        int dlen = att_read_long(fd, map_handle, desc, sizeof desc, st);
        hid_map map;
        if (dlen > 0 && hid_parse(desc, dlen, &map) == 0) {
            pthread_mutex_lock(&st->lock);
            st->hid = map;
            st->have_map = 1;
            st->nbuttons = map.nbuttons;
            memcpy(st->labels, map.labels, sizeof st->labels);
            pthread_mutex_unlock(&st->lock);
            btc_log("hid report map parsed: %d byte(s), %d channel(s), %d button(s)",
                    dlen, map.nchan, map.nbuttons);
        } else {
            btc_log("hid report map rejected (%d byte(s)); using ELRS layout", dlen);
        }
    } else {
        btc_log("no HID report map; using ELRS layout");
    }

    /* Enable notifications on every CCC. */
    for (int i = 0; i < nccc; i++) {
        uint8_t w[5] = { OP_WRITE_REQ, (uint8_t)ccc[i], (uint8_t)(ccc[i] >> 8), 0x01, 0x00 };
        if (send(fd, w, 5, 0) < 0) break;
        recv_response(fd, buf, sizeof buf, st);   /* the Write Response (or an error) */
    }

    pthread_mutex_lock(&st->lock);
    st->connected = 1; st->err[0] = 0;
    pthread_mutex_unlock(&st->lock);

    /* Read the report stream; a shorter receive timeout lets us check *stop. */
    tv.tv_sec = 0; tv.tv_usec = 300000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    while (!*stop) {
        n = recv(fd, buf, sizeof buf, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
            break;   /* link dropped */
        }
        if (n == 0) break;
        if ((buf[0] == OP_NOTIFY || buf[0] == OP_INDICATE) && n >= 3) {
            uint16_t h = (uint16_t)(buf[1] | (buf[2] << 8));
            pthread_mutex_lock(&st->lock);
            st->report_handle = h;
            pthread_mutex_unlock(&st->lock);
            decode(st, buf + 3, n - 3);
            if (buf[0] == OP_INDICATE) { uint8_t c = OP_CONFIRM; send(fd, &c, 1, 0); }
        }
    }

    pthread_mutex_lock(&st->lock);
    st->connected = 0;
    pthread_mutex_unlock(&st->lock);
    close(fd);
    btc_log("att link closed");
    return 0;
}
