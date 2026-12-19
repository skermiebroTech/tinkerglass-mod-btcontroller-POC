// SPDX-License-Identifier: AGPL-3.0-or-later
/* Shared helpers: logging to the mod's run-dir log file. */
#ifndef BTC_UTIL_H
#define BTC_UTIL_H

#include <stddef.h>

/* Append one line to the mod's log (run/<id>/btcontroller.log). Defined in main.c. */
void btc_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
