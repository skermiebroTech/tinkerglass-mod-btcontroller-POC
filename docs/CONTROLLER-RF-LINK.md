# The controller radio link, and emulating it

[DJI-CONTROLLER.md](DJI-CONTROLLER.md) follows the sticks from the air down to the 37-byte `0x1c01`
datagram this mod reads. This page describes the **radio link itself** — how the DJI controller
reaches the goggles over the air — and asks whether that link could be **emulated** by an outside
radio, so a different transmitter could stand in for the DJI controller.

Found by read-only inspection of the goggles' GFSK agent and its configuration (DJI Goggles 3).
**Nothing here writes to the flight path.** Emulation, if anyone pursues it, is a **separate
external device**, not part of this mod and not a change to the goggles. This mod stays read-only.

## Summary

- The controller talks to the goggles over a **2.4 GHz GFSK** link on **Nordic nRF52810** radios.
  It is DJI's own protocol on standard radio hardware, not Bluetooth.
- The link **hops** across a small set of narrow 2.4 GHz channels, chosen by region, and is
  **bound to one controller** by its serial number.
- Flying from a non-DJI transmitter by injecting inside the goggles is not a path: the downstream
  modem link is encrypted (see [O4-UPLINK.md](O4-UPLINK.md)). The realistic direction is to
  **emulate the controller's radio** from outside.
- That looks plausible with common hardware — a Semtech **SX1280** (the radio in ELRS 2.4 GHz gear)
  as the transceiver and a small MCU as the brain — but one layer, the over-air PHY, lives in the
  nRF chip's own firmware and must still be recovered by RF capture.

## The radio

Two nRF52810 radio chips sit on the goggles, reached over SPI as `/dev/master_nrf52810_rx` and
`/dev/slave_nrf52810_rx`. On the goggles they only receive; [DJI-CONTROLLER.md](DJI-CONTROLLER.md)
covers which node carries the controller data. The band is 2.4 GHz, and the agent's configuration
holds the channel plan.

## The channel plan (hopping)

The link does not sit on one frequency. The configuration lists narrow channels across roughly
**2401–2474 MHz** and groups them into **modes**. Each **region** (for example FCC, CE, and others)
selects **three** modes as its working set and leaves a gap to stay clear of Wi-Fi. Several modes
are **dual-band**: they pair a low channel near **2405 MHz** with a high channel near **2471 MHz**,
for diversity across the band. One mode spans the whole band and looks like a scan or pairing mode.

So an emulator must know the region's three modes and the dwell and hop timing, and follow the same
hop pattern the goggles expect.

## The transport

Above the raw radio, the link runs a small **reliable protocol** with acknowledgements and
retransmission (two variants, a "v1" path and a "wl" path, with short ack windows), and protects
frames with **CRC** (8- and 16-bit). Received frames split by type; one type carries the sticks.

## The stick content

The over-air stick message is compact — on the order of a dozen bytes carrying the four sticks
(each an 11-bit value), the arm and mode switches, and a few flags. The agent unpacks it and
repacks it as the **37-byte `0x1c01` datagram** that [DJI-CONTROLLER.md](DJI-CONTROLLER.md)
documents in full (the stick bit offsets, centre 1024, range 364–1684, and the switch bytes). An
emulator would build the compact over-air form; the 37-byte frame is downstream of it.

## Pairing and binding

The controller and goggles **pair** through a short handshake: a user-started action, a monitor
timeout, and an acknowledgement. After pairing, the goggles record the controller's **serial
number** and an identity hash, and then accept only that controller. (The serial is not reproduced
here.) An emulator must either run that pairing as a new controller, or present the serial of an
already-bound one.

## Why emulation, not injection

[O4-UPLINK.md](O4-UPLINK.md) shows that the control stream to the O4 modem is **encrypted**, so you
cannot craft or inject a flight command at the modem. The plaintext that this mod reads is the
controller's own uplink, upstream of that. Rather than fight the encrypted downstream, the cleaner
idea is to **reproduce the controller's radio from outside the goggles**: transmit the same GFSK the
goggles already accept from the real controller, with sticks sourced from a different radio. That
stays entirely outside the goggles' firmware.

## Can common hardware do it

- **The transceiver.** The DJI link is 2.4 GHz GFSK. A Semtech **SX1280** — the radio in ELRS
  2.4 GHz receivers and modules — has a GFSK modem whose bitrate (0.25–2 Mb/s), sync word, CRC and
  whitening are all configurable, plus a Bluetooth-compatible mode. That range covers what an
  nRF52810 link needs, so an SX1280 is a credible candidate for both **sniffing** the real
  controller and later **transmitting** the emulated link. A spare ELRS 2.4 GHz receiver (for
  example an EP2) is a reflashable SX1280.
- **The brain and the sticks.** A small MCU (for example an ESP32-C5) can read a pilot's sticks and
  drive the SX1280 over SPI. The sticks can come from any radio: an ELRS receiver bound to the
  pilot's transmitter outputs them as **CRSF** over a serial line (420000 baud), which a USB-serial
  adapter reads straight onto a host for prototyping. The goggles' **BLE Joystick** input this mod
  already reads is another source.

### The gap that still has to be closed

The goggles' software gives the frequencies, the transport, the stick layout, and the pairing
model. It does **not** give the **over-air PHY**: the exact data rate, the addressing, the whitening
scheme and seed, the CRC parameters, the framing, and the hop timing. The nRF chips do that work in
their own firmware and hand the agent already-decoded packets. Two unknowns follow:

1. The PHY parameters above, which an emulator must match exactly.
2. Whether the payload is **encrypted or scrambled** on the air. No cipher was seen in the agent,
   but the nRF firmware could add one.

Both can only be settled off the goggles, by **capturing the real controller's RF** (an nRF-class
sniffer or an SDR), or by dumping the nRF chip's firmware.

## Suggested order of work (an external project)

1. **Capture** the real controller on the region's channels with an SX1280, an nRF-class sniffer, or
   an SDR; recover the PHY and check for encryption. This settles the make-or-break unknown at the
   lowest cost.
2. If the air format is reproducible, **prototype a transmitter** (an SX1280 driven by the MCU) that
   matches one region's hop set and the compact stick message, and confirm the goggles accept it
   with the real controller off.
3. Only then, **map a source radio's sticks** (CRSF from an ELRS receiver, or the BLE Joystick this
   mod already reads) into the emulator.

This is a research direction, not a feature of this mod.
