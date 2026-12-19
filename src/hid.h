// SPDX-License-Identifier: AGPL-3.0-or-later
/* HID Report Map parser and decoder for Bluetooth HID-over-GATT controllers.
 *
 * The ELRS BLE Joystick sends a fixed layout (byte0 buttons, then little-endian
 * 16-bit channels). A standard HID gamepad instead exposes a Report Map
 * (GATT UUID 0x2a4b) that describes its input fields: report ID, bit offset,
 * size, logical range, and usage. This module parses that descriptor and decodes
 * each input report into the same channel and button values the screen draws. */
#ifndef BTC_HID_H
#define BTC_HID_H

#include <stdint.h>

#include "tg_skermiebrotech_btcontroller_contract.h"

typedef struct {
    int report_id;        /* 0 when the descriptor uses no report IDs */
    int bit_offset;       /* bit offset in the report payload (after any report ID byte) */
    int bit_size;         /* field width in bits */
    int is_button;        /* 1 for a button bit, 0 for an axis */
    int index;            /* channel index or button bit index */
    int log_min;
    int log_max;
} hid_field;

typedef struct {
    int uses_ids;         /* 1 when the descriptor declares report IDs */
    int primary_id;       /* report ID with the most input fields (0 without IDs) */
    int nfields;
    hid_field fields[TG_BTC_HID_MAX_FIELDS];
    int nchan;
    int nbuttons;
    char labels[TG_BTC_MAX_CHANNELS][12];
} hid_map;

/* Parse a HID Report Map. Returns 0 on success, -1 on a malformed or oversized
 * descriptor. */
int hid_parse(const uint8_t *desc, int len, hid_map *map);

/* Decode one input report into channels (normalized 0..32767) and a button
 * bitfield. Returns 1 when fields for this report matched, 0 when the report
 * ID is unknown or the report is too short. */
int hid_decode(const hid_map *map, const uint8_t *report, int len,
               int *chans, int *nchan, uint32_t *buttons, int *nbuttons);

#endif
