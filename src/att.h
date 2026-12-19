// SPDX-License-Identifier: AGPL-3.0-or-later
/* A tiny BLE ATT/GATT client over a kernel L2CAP socket (fixed CID 4). It opens
 * the ATT channel to a controller whose ACL link ble_connect() already made,
 * lets the kernel do Just-Works encryption (HID-over-GATT requires it),
 * discovers the attribute handles, reads the HID Report Map when present,
 * enables notifications on every Client Characteristic Configuration descriptor,
 * and reads the HID input report stream. A controller with a Report Map is
 * decoded by its descriptor (hid.c); otherwise the ELRS joystick layout (byte0
 * + N little-endian 16-bit channels) is used. */
#ifndef BTC_ATT_H
#define BTC_ATT_H

#include <pthread.h>

#include "hid.h"
#include "tg_skermiebrotech_btcontroller_contract.h"

typedef struct {
    pthread_mutex_t lock;
    int connected;                       /* 1 while the ATT channel is open and encrypted */
    int nchan;                           /* decoded channel count */
    int chans[TG_BTC_MAX_CHANNELS];      /* 0..32767 per channel (center ~16384) */
    unsigned int buttons;                /* button bitfield */
    int nbuttons;                        /* meaningful button bits */
    unsigned char byte0;                 /* report byte 0 (legacy button bitfield) */
    int report_len;                      /* raw report length */
    unsigned char report[TG_BTC_REPORT_MAX_BYTES];
    unsigned long count;                 /* notifications received */
    int report_handle;                   /* handle the reports arrive on */
    int have_map;                        /* 1 when hid_map was parsed from the controller */
    hid_map hid;                         /* parsed HID Report Map */
    char labels[TG_BTC_MAX_CHANNELS][12];/* axis labels from the HID descriptor */
    char err[96];                        /* last failure, for the screen */
} att_state;

void att_state_init(att_state *st);

/* Open the ATT channel to `addr` (addr_kind: 0 public, 1 random), set it up and
 * read reports into `st` until *stop != 0 or the link drops. Returns 0 on a
 * clean stop, -1 if the channel could not be opened (err set in st). */
int att_run(const char *addr, int addr_kind, att_state *st, volatile int *stop);

#endif
