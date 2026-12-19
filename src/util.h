// SPDX-License-Identifier: AGPL-3.0-or-later
/* Shared helpers: logging to the mod's run-dir log file. */
#ifndef BTC_UTIL_H
#define BTC_UTIL_H

#include <stddef.h>

/* Append one line to the mod's log (run/<id>/btcontroller.log). Defined in main.c. */
void btc_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Spawn argv[0] (found on the default exec path), with its stdout on the
 * returned read fd; stdin and stderr go to /dev/null, fds 3+ are closed and
 * LD_PRELOAD is cleared. Returns the read fd, or -1. Sets *child to the pid.
 * Used instead of popen, whose shell cannot resolve the tools under the mod's
 * launch environment (execvp falls back to the system default path; sh does not). */
int btc_spawn(char *const argv[], int *child);

/* Run argv to completion and capture its stdout into buf (NUL-terminated).
 * Returns the byte count, or -1. For short commands (pidof, hcitool con). */
int btc_capture(char *const argv[], char *buf, size_t cap);

#endif
