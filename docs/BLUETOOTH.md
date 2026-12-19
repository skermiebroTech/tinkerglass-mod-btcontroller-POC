# The goggles' Bluetooth stack

How DJI Goggles 3 carry Bluetooth, and how this mod brings a standard BLE stack up and reads a
controller over GATT. All of this was found on hardware (firmware `10.00.67.17`, platform
`zv902`). The mod drives the firmware's own tools; it ships no Bluetooth stack of its own.

## The radio chip

The goggles use a UNISOC **UWE5622** "Marlin3Lite" combo chip (Wi-Fi + Bluetooth), chip id
`0x2355B001`, on an SDIO bus. The kernel module `uwe5622_bsp_sdio` drives the chip. A second
module, `sprdbt_tty.ko`, exposes the Bluetooth side as a serial line at `/dev/ttyBT0`.

## Two stacks, and why there is no HCI by default

The firmware does **not** give the kernel an HCI Bluetooth controller. Instead DJI's own daemon,
`bt_light_bluez_app`, drives the chip over a private DJI socket bus (`@/dsock/...`) and keeps the
Bluetooth function to itself. So on a stock boot:

- there is no `hci0`;
- `btmgmt`, `hcitool` and `bluetoothd` see an empty controller list;
- a normal BLE device cannot be used.

To get a standard stack, the chip must be attached to the kernel as an HCI controller, and DJI's
daemon must let go of it.

## Bring-up (the "headphone way")

This is the same bring-up the
[Jellyfin audio mod](https://github.com/skermiebroTech/tinkerglass-mod-jellyfin) uses for
headphones:

```sh
# 1. free the chip: stop DJI's Bluetooth daemon (it does not respawn)
kill $(pidof bt_light_bluez_app)

# 2. load the serial-line module if /dev/ttyBT0 is absent
insmod /system/lib/modules/sprdbt_tty.ko

# 3. attach the line to the kernel as an HCI controller
hciattach -n /dev/ttyBT0 sprd 3000000
```

After this the kernel has a standard BlueZ `hci0` (BlueZ 5.37, BR/EDR + LE, LE enabled). The mod
does these steps itself in `src/ble.c` (`ble_bringup`), skipping any step already done. `hci0`
stays up until the goggles restart.

## Scanning

The kernel's management (`mgmt`) LE discovery, used by `btmgmt find` and `bluetoothd`, is broken
on this controller: it reports dual-mode devices (such as AirPods) but **drops LE-only
advertisers**, which is exactly what most controllers are. Raw HCI scanning works:

```sh
hcitool lescan --duplicates      # prints "ADDR name" lines; LE-only devices show up
```

So the mod scans with `hcitool lescan` and parses the address and name (`ble_scan`). Two notes:

- a scan killed by `timeout` can leave LE scan enabled; clear it with HCI
  `cmd 0x08 0x000C 00 00` if a later connect misbehaves;
- `btmgmt` and `hciconfig -a` hang if run without `</dev/null`.

## Connecting — the busy-slot problem

A direct L2CAP connect often failed with `EBUSY` and emitted no HCI connect. The cause: the single
LE-connection slot was held by a **pending background auto-connect** to a bonded device (the
goggles' own paired headphones were bonded to the adapter). The fix is to make the link with a
**direct** HCI create connection, after a clean power-cycle, and then let the ATT socket reuse the
link that already exists:

```sh
btmgmt power off </dev/null ; btmgmt power on </dev/null   # clean slate
hcitool lecc <ADDR>                                        # direct HCI create-connection
hcitool con                                                # expect: state 7 (connected)
# now open the L2CAP ATT socket; it reuses the connected link instead of starting a new create
```

The mod does this in `ble_reset` (power-cycle) and `ble_connect` (`hcitool lecc`). The controller
that was tested used a **public** address (type 1); a random address (type 2) timed out for it.
The mod's **Address kind** option covers both.

## Reading — HID over GATT (HOGP)

A HID controller exposes its inputs through the GATT HID service:

| What | UUID |
|---|---|
| HID service | `0x1812` |
| Report Map | `0x2a4b` |
| Report value (the input) | `0x2a4d` |
| Client Characteristic Configuration (CCC) | `0x2902` |
| Protocol Mode | `0x2a4e` |

HOGP **requires an encrypted link**. The mod opens the ATT channel on the kernel's fixed L2CAP
channel (CID 4) and asks for encryption; the kernel then does the Just-Works SMP pairing itself:

```c
int fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET, BTPROTO_L2CAP);   /* AF_BLUETOOTH = 31 */
struct bt_security sec = { BT_SECURITY_MEDIUM, 0 };             /* level 2 */
setsockopt(fd, SOL_BLUETOOTH, BT_SECURITY, &sec, sizeof sec);   /* SOL_BLUETOOTH = 274 */
/* bind a sockaddr_l2 with l2_cid = 4 (local public), then connect to the device, cid 4 */
```

The NDK ships no `<bluetooth/*.h>`, so `src/att.c` defines the few structs and constants it needs
(`struct sockaddr_l2`, `BT_SECURITY`, the ATT opcodes).

Once the channel is up and encrypted, the mod:

1. **enumerates** the attribute handles with ATT *Find Information* requests (`0x04`/`0x05`);
2. **enables notifications** by writing `0x0001` to every CCC descriptor (*Write Request* `0x12`);
3. **reads** the input-report stream from *Handle Value Notification* PDUs (`0x1b`).

### A gotcha: notifications during setup

A controller that was bonded before keeps its CCC subscription, so it begins sending
notifications the instant the link comes up — **before** setup finishes. A naive enumerator does
`send(Find Info); recv()` and treats the first non-response PDU as "end of list". If a
notification arrives first, it ends enumeration at zero handles and never enables anything.

The mod's `recv_response` folds any notification or indication away during setup: it decodes the
report into the shared state and keeps reading until the real response arrives. So setup is robust
whether or not the controller is already streaming, and no early reports are lost.

## The report on the screen

On the ELRS BLE Joystick that was tested, each notification is a 17-byte HID input report on one
handle (`0x0027`):

- **byte 0** — a bitfield of momentary buttons (the `buttons` row on the screen);
- **bytes 1..16** — eight 16-bit little-endian channels, value about 19..32767, centre near
  16384. On that radio the sticks were the first channels and the switches the later ones, but
  that order is specific to the radio and its mix, so the mod shows the raw channels and leaves
  the naming to you.

## Tools used, all from the firmware

`hciattach`, `hcitool`, `btmgmt`, `bluetoothd-main`, `insmod`. The mod runs these; it adds no
Bluetooth binaries of its own.

## What this does to the goggles

- `bt_light_bluez_app` is stopped, so **Bluetooth audio stops** until the goggles restart.
- `hci0` is created and stays up until the goggles restart.
- Nothing is written to `/system` or to any DJI configuration. A restart returns the goggles to
  the stock Bluetooth state.
