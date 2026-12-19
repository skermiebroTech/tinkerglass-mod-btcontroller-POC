// SPDX-License-Identifier: AGPL-3.0-or-later
/* The DJI controller, read only.
 *
 * The goggles' own radio controller (DJI RC / motion controller) sends its
 * sticks and switches to the aircraft through the firmware. The nRF52810 radio
 * chips feed dji_gfsk_agent, which forwards a 37-byte DUSS datagram to dji_sys
 * (the O4 uplink). This module reads that datagram passively, with strace on the
 * agent's sendto, and decodes the sticks and switches. It writes nothing.
 *
 * Caution: strace single-steps the agent, so it slows the real uplink to about
 * 20 Hz while it runs (the stock rate is ~199 Hz). This is for the bench, not
 * for flight. See docs/DJI-CONTROLLER.md. */
#ifndef BTC_GFSK_H
#define BTC_GFSK_H

#include "att.h"   /* reuses att_state as the shared channel state */

/* Channels this module fills, in order (labels for the screen). */
enum { GFSK_ROLL, GFSK_PITCH, GFSK_THROTTLE, GFSK_YAW, GFSK_DIAL, GFSK_ARM, GFSK_MODE, GFSK_N };
extern const char *const gfsk_labels[GFSK_N];

/* Read the agent's uplink into `st` (chans[0..GFSK_N-1] normalized 0..32767)
 * until *stop != 0. Returns when stopped. Retries while the agent or the
 * controller is absent. */
void gfsk_run(att_state *st, volatile int *stop);

#endif
