// SPDX-License-Identifier: AGPL-3.0-or-later
/* The link layer: bring the goggles' Bluetooth radio up as a standard kernel LE
 * controller (hci0), search for LE devices, and open / close a connection.
 *
 * Why this is not BlueZ: on this controller the kernel mgmt discovery used by
 * bluetoothd/btmgmt silently drops LE-only advertisers, and a bonded device
 * (e.g. the goggles' own paired headphones) holds the single LE-connection slot,
 * so an L2CAP socket connect returns EBUSY. Raw HCI scanning works, and a
 * direct-HCI LE Create Connection (hcitool lecc) made right after a clean
 * power-cycle gets a connected link that the ATT socket then reuses. This file
 * drives the firmware's own command-line tools for exactly those steps.
 * See docs/BLUETOOTH.md. */
#ifndef BTC_BLE_H
#define BTC_BLE_H

#include <stddef.h>

typedef struct {
    char addr[18];   /* AA:BB:CC:DD:EE:FF */
    char name[64];   /* empty when the device advertised none */
} ble_dev;

/* Bring the controller up: stop the firmware's Bluetooth daemon so it releases
 * the chip, load the radio driver and attach it to the kernel (hci0) if it is
 * not up yet. 0 on success, -1 with a sentence in err. Takes up to ~20 s. */
int ble_bringup(char *err, size_t cap);

/* Clean-slate the controller (mgmt power off then on) so a fresh LE connection
 * can be created without hitting a stale/pending connect. 0 or -1. */
int ble_reset(void);

/* Search for LE devices for `secs` seconds. Fills up to `max` unique entries,
 * named devices first. Returns the count, or -1. */
int ble_scan(ble_dev *out, int max, int secs);

/* Create the link to `addr` (addr_kind: 0 public, 1 random). Returns 0 once the
 * controller reports it connected, else -1. Run ble_reset() just before. */
int ble_connect(const char *addr, int addr_kind);

/* Drop any link to `addr`. */
void ble_disconnect(const char *addr);

/* 1 when `t` has the form AA:BB:CC:DD:EE:FF. */
int ble_address_ok(const char *t);

#endif
