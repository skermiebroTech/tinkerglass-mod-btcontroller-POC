# Where the sticks go to the aircraft (the O4 uplink)

[DJI-CONTROLLER.md](DJI-CONTROLLER.md) ends at `dji_sys`, the program that receives the 37-byte
stick datagram. This page follows the sticks from `dji_sys` to the aircraft. Found on hardware
(DJI Goggles 3, firmware `10.00.67.17`) by **read-only** tracing and memory reads, with an aircraft
linked and the real controller moving the sticks.

**All of the work here only reads. It writes nothing into the flight path.** The injection and
freeze experiments that this research also needed are deliberately **not** in this repository; this
mod and this page stay read-only.

## Correction to the simple path

[DJI-CONTROLLER.md](DJI-CONTROLLER.md) draws the downstream path as
`dji_sys → dji_sdrs_agent (O4 radio) → aircraft`. That is a simplification. The real route is:

```
dji_gfsk_agent ──0x1c01 (37-byte sticks, plaintext)──► dji_sys ──┬──0x1c00──► dji_glasses   (OSD / UI; sticks verbatim)
   (sends to nothing else)                                       │
                                                                 ├──0xe07───► dji_wlm        (a heartbeat counter, NOT sticks)
                                                                 │
                                                                 └──USB bulk EP 0x05────────► /dev/bus/usb/002/002 (the O4 modem) ──► aircraft
```

- `dji_gfsk_agent` sends the sticks to **one** place: `dji_sys` (DUSS mailbox `0x1c01`). So `dji_sys`
  is the single point that distributes them.
- `dji_sys → dji_glasses` (`0x1c00`) is the **OSD/UI** copy. It carries the sticks verbatim, in the
  same 37-byte format. This mod reads the equivalent frame; it is a local UI copy, not the flight
  link.
- `dji_sys → dji_wlm` (`0xe07`) is **not** the sticks (see below).
- The flight uplink leaves `dji_sys` as **USB traffic to the O4 modem**, not as a DUSS datagram.

## `0xe07` is a heartbeat, not the control stream

The high-rate `dji_sys → dji_wlm` traffic looks like a candidate control stream, but it is a sync
counter. The dominant 35-byte frame has one field that changes: bytes 12–13, a little-endian value
that increments by one every ~30 ms (about 33 Hz). A correlation of every 11-bit window of the
`0xe07` frames (lengths 33, 35 and 128 bytes) against the known sticks found only noise. No stick
field exists on `0xe07`.

## The real uplink: DUML frames over USB to the O4 modem

`dji_sys` holds the O4 modem open as a USB device, `/dev/bus/usb/002/002`, and submits frames to it
with `ioctl(USBDEVFS_SUBMITURB)` on a bulk **OUT** endpoint (`0x05`) at about **60 Hz**. The frames
are DUML packets (start-of-frame `0x55`):

| Bytes | Meaning |
|---|---|
| 0 | SOF `0x55` |
| 1 | length (low byte) |
| 2 | length high + version |
| 3 | header CRC-8 |
| 4 | sender |
| 5 | receiver |
| 6..7 | sequence (little-endian) |
| 8 | command set |
| 9 | command id |
| 10..n-3 | payload |
| n-2..n-1 | CRC-16 |

The 64 KB **IN** endpoints (`0x85`, `0x89`) are the downlink (video and telemetry).

## How the uplink was read (read-only)

The submit passes only a pointer to the `usbdevfs_urb` struct, so `strace` alone cannot show the
payload. The tool [`research/urbread.c`](../research/urbread.c) solves this without stopping the
process:

- It reads `strace`'s `ioctl` lines from a pipe. For each `USBDEVFS_SUBMITURB`, it reads the fresh
  `usbdevfs_urb` and its buffer from `/proc/<dji_sys>/mem` with `pread` (a privileged reader reads
  another process's memory live; no `ptrace` stop).
- It also parses the `0x1c00` `sendto` frames for **stick ground truth**, and stamps both streams
  with one clock, so they can be paired offline.
- Trace only the two worker threads that submit (not `-f` over all ~145 threads); `-f` drops about
  78% of frames and starves the submit path. A third thread sends the `0x1c00` ground truth.

```sh
strace -y -xx -s 80 -e trace=ioctl,sendto -p <submit-tid> -p <submit-tid> -p <ui-tid> \
  | urbread trace <dji_sys-pid>
```

Offline, [`research/urb_decode.py`](../research/urb_decode.py) pairs each USB frame with the nearest
ground-truth frame and scans every 11-bit and 16-bit window of each frame type for a field that
tracks each stick.

## Result: the control payload is encrypted

With an aircraft linked (the UI frame's bytes 30–36 held the connected baseline `07 40 00 0c 00 0c
04`) and the sticks swept through full range, an exhaustive correlation found **no stick field in
any uplink frame**:

- The frequent frames (`cmdset 00 / cmdid 51`, `cmdset 40 / cmdid 06`, and the rest) have
  **constant payloads** — only the CRC changes. They are keepalive and status.
- The only payloads that change are **high-entropy**: whole blocks of bytes that range across the
  full 0–255, with no smooth or bounded field (`cmdset 00 / cmdid 11`, length 97, and the nonce
  bytes of the handshake frame that also carries the goggles serial in ASCII — the serial is
  redacted from this repository).

Plaintext framing with a high-entropy, unstructured control block is the signature of an
**encrypted** O4 air interface. The plaintext DUML to the modem is only handshake, keepalive and
status.

## What this means for flying by an external controller

- **You cannot craft or inject a flight frame at the modem / USB layer.** The control payload is
  encrypted; that needs DJI's keys.
- The only plaintext point is **upstream**, at `0x1c01` (the agent → `dji_sys` datagram that
  [DJI-CONTROLLER.md](DJI-CONTROLLER.md) describes). `dji_sys` ingests the raw sticks there and then
  encrypts and submits them to the modem.
- Whether `dji_sys` also encrypts and forwards an **injected** `0x1c01` frame to the modem is the
  one open question. It cannot be confirmed by reading the USB payload, because that payload is
  encrypted — only by the aircraft responding, which is a flight-risk test and is out of scope for
  this read-only mod.

## The analysis tools

Under [`research/`](../research), all read-only:

- `urbread.c` — reads a `usbdevfs_urb` and its buffer from `/proc/<pid>/mem` (`scan`, `poll`,
  `rawpoll`, `trace` modes). Build with the NDK for `aarch64`.
- `urb_decode.py` — pairs USB frames with stick ground truth and scans for a stick field.
- `e07_capture.sh`, `e07_decode.py`, `e07_decode2.py`, `e07_diag.py` — capture and analyse the
  `dji_sys → dji_wlm` (`0xe07`) stream; these show it is the heartbeat counter.
