# Research tools (read-only)

Bench reverse-engineering tools used to map where the sticks travel after `dji_sys`, toward the
aircraft. See [../docs/O4-UPLINK.md](../docs/O4-UPLINK.md) for the findings.

**These tools only observe. They do not write to the flight path.** The injection and freeze
experiments that the research also used are not in this repository, by design. Any of these tools
slows the program it traces (`strace` single-steps it), so use them on the bench, never in flight.

## Tools

- `urbread.c` — reads a `usbdevfs_urb` and its buffer from `/proc/<pid>/mem` with `pread` (a
  privileged reader, no `ptrace` stop). Modes: `scan` (dump named urb pointers), `poll` /
  `rawpoll` (sample a buffer over time), `trace` (read `strace` `ioctl` lines on stdin and dump
  each fresh submit buffer, plus the `0x1c00` stick ground truth, on one clock). Build for the
  goggles with the NDK:

  ```sh
  aarch64-linux-android30-clang -O2 -o urbread urbread.c
  ```

- `urb_decode.py` — pairs each captured USB frame with the nearest ground-truth stick frame and
  scans every 11-bit and 16-bit window of each frame type for a field that tracks a stick.

- `e07_capture.sh` — `strace`s `dji_sys` `sendto` for a few seconds (the real controller drives the
  sticks).
- `e07_decode.py`, `e07_decode2.py` — correlate the `dji_sys → dji_wlm` (`0xe07`) frames against the
  known `0x1c00` sticks.
- `e07_diag.py` — diff `0xe07` frames at stick extremes against a resting frame. These show that
  `0xe07` is a heartbeat counter, not the sticks.

## Capture recipe (uplink)

Trace only the submit threads and the UI thread, not all threads:

```sh
strace -y -xx -s 80 -e trace=ioctl,sendto -p <submit-tid> -p <submit-tid> -p <ui-tid> \
  | ./urbread trace <dji_sys-pid>
python3 urb_decode.py capture.txt
```
