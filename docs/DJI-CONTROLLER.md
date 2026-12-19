# The DJI controller uplink

How the goggles' own radio controller (the DJI RC / motion controller) carries its sticks and
switches, and how this mod reads them, read-only, to draw the live view. Found on hardware
(DJI Goggles 3, firmware `10.00.67.17`), by read-only tracing. **The mod only reads. It writes
nothing into this path and cannot command an aircraft.**

## Caution

The mod reads the uplink with `strace` on the firmware's forwarding program. `strace` single-steps
that program, so while the view is open the real control uplink drops from about **199 Hz** to
about **20 Hz**. That is fine on the bench; it is not fine in flight. The screen shows a caution,
and closing the view returns the uplink to full rate. Do not open this view while flying.

## The path of the sticks

```
2.4 GHz FPV controller
      │  (over the air, GFSK)
      ▼
nRF52810 radio chip  ──►  /dev/slave_nrf52810_rx     (the receiver char device)
      │
      ▼
dji_gfsk_agent        reads 1031-byte frames at ~200 Hz; the payload header 96 14
      │               sits at offset 32 (a 32-byte zero prefix precedes it)
      │  decodes sticks + switches, repacks as a 37-byte DUSS datagram
      ▼
dji_sys (DUSS mailbox 0x1c01)  ──►  dji_sdrs_agent (O4 radio)  ──►  aircraft
```

The nRF52810 is Bluetooth-class hardware, but it runs DJI's own GFSK protocol, not standard
Bluetooth. A normal Bluetooth gamepad cannot link to it. `/dev/slave_nrf52810_rx` is the first
place in userspace where the controller inputs appear; `dji_gfsk_agent` reads it (the agent also
opens `/dev/master_nrf52810_rx` but does not read it). The decoded inputs then travel to `dji_sys`
as a 37-byte DUSS datagram, which is the message this mod reads.

The last line of the diagram (`dji_sys → dji_sdrs_agent → aircraft`) is a simplification. The real
downstream route, and why you cannot inject a flight frame at the modem, are in
[O4-UPLINK.md](O4-UPLINK.md).

## The 37-byte uplink message

A DUSS datagram, class `0x1c`, sender `0x0e03`, to mailbox `0x1c01`. The agent sends it with
`sendto(fd 13)`. Header and fields:

| Bytes | Meaning |
|---|---|
| 0..11 | DUSS header `21 12 ad de 00 00 00 1c 03 0e 00 00` |
| 12 | sequence counter (increments every frame) |
| 25..29 | the four sticks, packed as 11-bit little-endian values |
| 30..31 | the recentring dial (analog, ~11–12 bit) |
| 34, 36 | the two flight switches |

### The sticks (bytes 25..29)

Four 11-bit values, LSB-first, packed contiguously from bit 200 (byte 25, bit 0). Centre 1024,
range 364..1684 (±660). All four confirmed on hardware:

| Stick | Bit offset | byte.bit |
|---|---|---|
| Roll | 200 | 25.0 |
| Pitch | 211 | 26.3 |
| Throttle | 222 | 27.6 |
| Yaw | 233 | 29.1 |

### The switches and dial

These carry data **only while an aircraft is connected**. With no aircraft, bytes 30..36 hold a
constant baseline (`07 40 00 0c 00 0c 04`), which is why a bench capture with no aircraft shows
them flat.

- **Dial** (recentring knob): bytes 30..31, analog.
- **Switch 2 (arm/disarm on the Avata):** byte 34, values `0x00` / `0x40` / `0x80`.
- **Switch 1 (manual mode on the Avata):** byte 36, bits 2–3 (`0x04` / `0x08`).

Bytes 34..36 are **time-multiplexed** — several fields share those slots and rotate frame to
frame, even at rest — so a held switch value only appears in a fraction of frames. Read a held
control over a window, not a single frame. The momentary buttons (C1, record, pause, start/stop)
ride the same multiplex and are not cleanly separated at the strace-limited rate; the mod does not
label them.

## How the mod reads it

`src/gfsk.c`:

```sh
strace -f -p $(pidof dji_gfsk_agent) -e trace=sendto -x -s 800
```

The mod forks this, reads the output, and keeps the lines that are `sendto(13, "...", 37, ...)`
whose payload begins with the class/sender tags (`… 00 1c 03 0e …`). For each frame it decodes
the four 11-bit sticks, the dial and the two switches, normalises each to 0..32767, and updates
the shared state the screen draws. On the screen the channels are labelled **Roll**, **Pitch**,
**Throttle**, **Yaw**, **Dial**, **Arm (sw2)**, **Mode (sw1)**.

The reader runs `strace` in its own child process and kills it when you leave the view, so the
uplink returns to full rate.

## Why strace, and not a direct read or a kernel tap

Two faster-looking routes were tried on hardware and rejected.

**A direct read of `/dev/slave_nrf52810_rx`.** The node is root-only; the mod runs as root, so it
can open it and read the `96 14` frames straight from the driver, with no `strace` slowdown. But
the node is a **shared, consuming queue**: each frame goes to exactly one reader, not a broadcast
copy. Two independent readers prove it — one reader drained 200 records in ~2.3 s, while two
readers at once took ~4.8 s each, so each got about half. `dji_gfsk_agent` is the other reader, so
a direct reader **steals the control frames the agent needs** — worse than `strace`, which leaves
every frame with the agent and only slows it. (`/dev/master_nrf52810_rx` reads return all-zero
records: the agent opens it but it carries no controller data.)

**An in-kernel tap (ftrace/kprobe) on the agent's `read`.** A kprobe would observe the bytes
without consuming them — the ideal non-stealing, full-rate monitor. This firmware's kernel does not
allow it: it is a `PREEMPT_RT` 5.4.123 build with the tracing infrastructure stripped out. There is
no `tracefs` (not in `/proc/filesystems`, and a manual mount fails), no `kprobe_events`, and
`/proc/kallsyms` is empty even with `kptr_restrict=0`. So no standard in-kernel tap is available
without shipping a custom kernel module, which this mod does not do.

So `strace` on the agent is the one method that reads every frame's data without stealing it. The
cost is the rate drop in the Caution above, which is why this view is for the bench.

## What is not here

- **No output.** Commanding an aircraft would mean *writing* a 37-byte frame to mailbox `0x1c01`
  with sender tag `0x0e03`, replacing the agent's own forward, plus a failsafe. That is a real
  flight command. Forwarding a controller's inputs over the goggle link is a **separate mod**,
  not this one; this mod stays read-only. [O4-UPLINK.md](O4-UPLINK.md) shows that the only plaintext
  injection point is this `0x1c01` datagram, because the modem link below it is encrypted.
- **No injection or hook.** The mod does not patch, preload or hook `dji_gfsk_agent` or `dji_sys`.
  It only observes.
