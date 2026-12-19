# Bluetooth controller POC for tinkerglass

A proof-of-concept mod for DJI Goggles 3 with
[tinkerglass](https://github.com/tinkerglass-org/tinkerglass). It shows a controller's channels
live on the goggles' screen. It has two read-only views:

- **Bluetooth LE controller** — bring the goggles' own Bluetooth radio up as a standard BLE
  controller, connect a BLE gamepad or radio (for example an ELRS radio in **BLE Joystick**
  mode), and read its HID-over-GATT report.
- **DJI controller (sticks)** — read the goggles' own radio controller. The mod watches the
  firmware's stick uplink passively and shows the sticks and switches.

Both views **read only**. Neither sends anything to a controller or an aircraft, and neither
writes into the firmware's uplink.

| Bluetooth LE view | DJI controller view |
|---|---|
| ![BLE view](docs/live.png) | ![DJI view](docs/dji-live.png) |

The mod is in development (maturity: alpha). "Validation" says what ran on hardware.

Mod ID: `skermiebrotech_btcontroller`. Licence: AGPL-3.0-or-later.

## Contents

- [Requirements](#requirements)
- [Use](#use)
- [The Bluetooth LE view](#the-bluetooth-le-view)
- [The DJI controller view](#the-dji-controller-view)
- [Limits](#limits)
- [Development](#development)
- [Validation](#validation)
- [Documentation](#documentation)
- [Credits](#credits)
- [Open items](#open-items)

## Requirements

- tinkerglass on DJI Goggles 3.
- For the **Bluetooth** view: a BLE controller that advertises and accepts Just-Works pairing.
- For the **DJI** view: the goggles' own radio controller, turned on and linked to the goggles.
  No aircraft is needed for the sticks; the switches and dial only carry data while an aircraft
  is connected.

## Use

1. Open **Bluetooth controller** in the tinkerglass menu. The first screen is a menu with the two
   views. Use **up**/**down** and **OK**.
2. **BACK** returns to the menu. **Hold BACK** exits.

## The Bluetooth LE view

1. The screen shows "Starting the Bluetooth radio", then "Searching for controllers".
2. A list shows the BLE devices that were found, named devices first. **Up**/**down** to move,
   **OK** to connect.
3. The screen shows the channels live, one bar each, with the controller's button bits below.
   If the controller sends a HID Report Map, the mod parses it, labels the axes by usage (for
   example `X`, `Y`, `Rz`, `Hat`) and shows the buttons from the descriptor. A controller without
   a usable map falls back to the ELRS joystick layout, with generic labels (`ch 0`, `ch 1`, …).

To skip the search, set the controller on the mod's page:

- **Controller address** — for example `AA:BB:CC:DD:EE:FF`. The mod connects straight to it and
  opens this view at once.
- **Address kind** — `public` for most controllers; try `random` if a direct connect times out.

When a controller is pinned this way, press **OK** on the live view to **forget** it: the mod
unpairs it, clears the saved address, and returns to the menu, so the next launch starts at the
menu instead of reconnecting.

While this view runs, the firmware's own Bluetooth daemon is stopped, so Bluetooth audio does not
work until the goggles restart. For a controller with a HID Report Map, the axis labels come from
the descriptor's usages. For the fallback layout the labels are generic (`ch 0`, `ch 1`, …),
because the meaning of each channel depends on the radio and its mix. Full detail is in
**[docs/BLUETOOTH.md](docs/BLUETOOTH.md)**.

## The DJI controller view

This view reads the goggles' own radio controller. The sticks show as **Roll**, **Pitch**,
**Throttle** and **Yaw**; the recentring **Dial** and the two flight switches (**Arm**, **Mode**)
show below them.

The mod reads the controller passively, with `strace` on the firmware's uplink program. There is
a cost: `strace` single-steps that program, so it slows the real control uplink from about 199 Hz
to about 20 Hz while the view is open. The screen shows a caution. **Use this on the bench, not in
flight.** Close the view (BACK) to return the uplink to full rate.

The mod only reads. It does not write into the uplink and cannot command an aircraft. The format
of the uplink, the stick and switch bytes, and the read method are in
**[docs/DJI-CONTROLLER.md](docs/DJI-CONTROLLER.md)**.

## Limits

- One view at a time.
- **Bluetooth:** the controller must accept Just-Works pairing. On this chip LE is off in the
  management layer after bring-up, so the mod enables it (`btmgmt le on`, bondable, Just Works);
  without that the kernel never runs pairing and the encrypted link never forms. The kernel's own
  LE discovery (`btmgmt`/`bluetoothd`) also drops LE-only advertisers, so the search uses raw HCI
  scanning; a controller that advertises rarely may need a second search. While in use, Bluetooth
  audio stops.
- **DJI:** the sticks and switches only carry data while the controller, and for the switches an
  aircraft, are connected. The `strace` read slows the control link, so it is for the bench.
- Both views read only. The mod sends nothing to a controller and nothing to an aircraft.

## Development

```sh
# from the tinkerglass checkout, with this repo under mods-external/btcontroller
./tg dev build --only=skermiebrotech_btcontroller     # NDK build + contract header
./tg dev push skermiebrotech_btcontroller             # RAM install (reboot undoes it)
./tg logs --mod=skermiebrotech_btcontroller
./tg dev snap --scale=2                               # screenshot the goggles
```

One `bin` (`btmon`) that uses the UI toolkit. The sources:

- `src/main.c` — the app: the menu, the two views, the reader threads, the live-axis drawing, and
  the status file.
- `src/ble.c` / `ble.h` — the Bluetooth link layer: bring-up, reset, scan, connect, disconnect.
- `src/att.c` / `att.h` — a small ATT/GATT client over an L2CAP socket: enumeration, Report Map
  read, notification setup, and the live report decode.
- `src/hid.c` / `hid.h` — the HID Report Map parser and report decoder for standard BLE HID
  gamepads.
- `tests/hid_test.c` — a host test for the Report Map parser and decoder.
- `src/gfsk.c` / `gfsk.h` — the DJI reader: `strace` on the uplink program, with the stick and
  switch decode.
- `contract.json` → `gen/tg_skermiebrotech_btcontroller_contract.h` — device paths, the firmware
  tools, and the BLE/HID/stick constants. The build regenerates the header; it is committed.

The program only needs `libc`, `libm` and `libdl`, so you can also test it on its own, without a
full install: build, push `bin/btmon` to `/data/local/tmp/`, and run it with `TG_RUN_DIR` and
`TG_CONFIG_FILE` set, as a menu launch would.

Run the host test for the HID parser with:

```sh
cc -I gen -I src tests/hid_test.c src/hid.c -o /tmp/hid_test && /tmp/hid_test
```

## Validation

Ran on hardware (DJI Goggles 3, firmware `10.00.67.17`, platform `zv902`):

- **Bluetooth, with an ELRS radio in BLE Joystick mode:** bring-up from a stock boot; direct
  connect; GATT encrypted; 4 CCC descriptors enumerated; 8 channels updating live at the report
  rate. The sticks moved the first bars and the switches stepped the later ones.
- **DJI, with the goggles' radio controller on:** the uplink program was traced; the view showed
  7 channels live (four sticks, the dial, and the two switches) at the strace-limited frame rate.

Not yet validated on hardware:

- The on-screen Bluetooth **device picker** (the scan is proven; selecting a device with the
  goggles' buttons was driven over ADB in this test, not with the physical buttons).
- A standard BLE HID gamepad with a HID Report Map (the parser and decoder pass the host test).
- Bluetooth controllers other than the ELRS BLE Joystick.
- The DJI switch/dial bytes while an aircraft is connected (the sticks were confirmed).

## Documentation

- **[docs/BLUETOOTH.md](docs/BLUETOOTH.md)** — the goggles' Bluetooth stack: the radio chip, the
  two stacks, the bring-up, scanning, the connect recipe, and HID-over-GATT.
- **[docs/DJI-CONTROLLER.md](docs/DJI-CONTROLLER.md)** — the DJI controller uplink: the path, the
  37-byte message, the stick and switch bytes, and the read method.
- **[docs/O4-UPLINK.md](docs/O4-UPLINK.md)** — where the sticks go to the aircraft: the USB path to
  the O4 modem, the `0xe07` heartbeat, and why the modem link is encrypted. Read-only research, with
  the tools in [research/](research).

## Credits

- **[tinkerglass](https://github.com/tinkerglass-org/tinkerglass)** — the platform this mod runs
  on, its SDK and UI toolkit, and the shared build and release workflows this repo uses.
- **[tinkerglass-mod-jellyfin](https://github.com/skermiebroTech/tinkerglass-mod-jellyfin)** — the
  Bluetooth bring-up approach (stop the firmware's Bluetooth daemon, then `hciattach` the chip as
  a standard controller) comes from this audio mod.
- **[BlueZ](http://www.bluez.org/)** — the Linux Bluetooth stack and tools (`hciattach`,
  `hcitool`, `btmgmt`, `bluetoothd`) the mod drives; shipped in the goggles' firmware.
- **[ELRS](https://www.expresslrs.org/)** and **[EdgeTX](https://edgetx.org/)** — the radio
  firmware of the controller used to test the Bluetooth view (ELRS **BLE Joystick** mode).
- The Bluetooth radio is a UNISOC **UWE5622** combo chip; the DJI controller link is received by a
  Nordic **nRF52810**. These are the goggles' own hardware, documented in `docs/`.

## Open items

- Drive and validate the Bluetooth picker with the physical buttons.
- Validate a standard BLE HID gamepad on hardware.
- Confirm the DJI switch and dial bytes on a connected aircraft, and label the momentary buttons.
- Output — forwarding a controller's inputs over the goggle link to fly an aircraft — is a
  **separate mod**, not this one. This mod stays read-only.
