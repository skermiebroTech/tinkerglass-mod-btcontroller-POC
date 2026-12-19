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

After this the kernel has a standard BlueZ `hci0` (BlueZ 5.37, BR/EDR + LE). On this chip LE is
**off in the management layer** after the attach (`btmgmt info` shows `br/edr` only), so `ble_bringup`
then enables it (see "Connecting"). The mod does these steps itself in `src/ble.c` (`ble_bringup`),
skipping any step already done. `hci0` stays up until the goggles restart.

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

## Connecting — the kernel must manage LE for pairing to run

The link itself comes up fine: `hcitool lecc <ADDR>` sends an HCI create-connection, the controller
answers, and a healthy LE link exists (feature exchange, parameter negotiation, data-length
extension all succeed). But the **encrypted** ATT channel would not form — the link stayed up with
no pairing and no GATT, then closed.

An HCI capture (`btmon`) showed why: after the link came up, the kernel sent **no SMP pairing
request at all**. The reason is in `btmgmt info` — after the attach the adapter's current settings
are `br/edr` only, with **LE off in the management layer**. Raw HCI (`lecc`) can still make a link,
but the kernel only drives LE pairing (SMP) when LE is enabled in `mgmt`. With LE off, no pairing
runs, so the encrypted channel HID-over-GATT needs never opens.

The fix is to enable LE in `mgmt` and make the adapter pair with Just Works, once at bring-up:

```sh
btmgmt power off </dev/null
btmgmt le on </dev/null          # the key step: let the kernel manage LE and run SMP
btmgmt bondable on </dev/null    # allow bonding
btmgmt io-cap 3 </dev/null       # NoInputNoOutput -> Just Works pairing
btmgmt power on </dev/null
```

These settings persist across later power-cycles. `ble_bringup` runs them (`le_mgmt_setup`). After
that the connect is ordinary:

```sh
btmgmt power off </dev/null ; btmgmt power on </dev/null   # clean slate (ble_reset)
hcitool lecc <ADDR>                                        # create the link (ble_connect)
# open the L2CAP ATT socket with BT_SECURITY_MEDIUM; the kernel now runs Just Works SMP,
# the link becomes AUTH ENCRYPT, and GATT enumeration proceeds
```

The mod does the power-cycle in `ble_reset` and the `lecc` in `ble_connect`. The controller that
was tested used a **public** address (type 1); a random address (type 2) timed out for it. The
mod's **Address kind** option covers both.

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
channel (CID 4) and asks for encryption; the kernel then does the Just-Works SMP pairing itself
(this works only because bring-up enabled LE in `mgmt` and made the adapter bondable — see
"Connecting"):

```c
int fd = socket(AF_BLUETOOTH, SOCK_SEQPACKET, BTPROTO_L2CAP);   /* AF_BLUETOOTH = 31 */
struct bt_security sec = { BT_SECURITY_MEDIUM, 0 };             /* level 2 */
setsockopt(fd, SOL_BLUETOOTH, BT_SECURITY, &sec, sizeof sec);   /* SOL_BLUETOOTH = 274 */
/* bind a sockaddr_l2 with l2_cid = 4 (local public), then connect to the device, cid 4 */
```

The NDK ships no `<bluetooth/*.h>`, so `src/att.c` defines the few structs and constants it needs
(`struct sockaddr_l2`, `BT_SECURITY`, the ATT opcodes).

Once the channel is up and encrypted, the mod:

1. **enumerates** the attribute handles with ATT *Find Information* requests (`0x04`/`0x05`),
   collecting every CCC descriptor and characteristic declaration;
2. **reads the HID Report Map** (`0x2a4b`) when the controller has one, using *Read Request*
   (`0x0a`) and *Read Blob Request* (`0x0c`) for long values;
3. **enables notifications** by writing `0x0001` to every CCC descriptor (*Write Request* `0x12`);
4. **reads** the input-report stream from *Handle Value Notification* PDUs (`0x1b`).

### A gotcha: notifications during setup

A controller that was bonded before keeps its CCC subscription, so it begins sending
notifications the instant the link comes up — **before** setup finishes. A naive enumerator does
`send(Find Info); recv()` and treats the first non-response PDU as "end of list". If a
notification arrives first, it ends enumeration at zero handles and never enables anything.

The mod's `recv_response` folds any notification or indication away during setup: it decodes the
report into the shared state and keeps reading until the real response arrives. So setup is robust
whether or not the controller is already streaming, and no early reports are lost.

## The report on the screen

If the controller has a HID Report Map, the mod parses its input items (`src/hid.c`). It tracks the
report ID, bit offset, field width, logical range and usage of each input field. On each
notification it decodes the matching report ID into axis channels (normalized to 0..32767) and a
button bitfield. Generic Desktop usages give the labels (`X`, `Y`, `Z`, `Rx`, `Ry`, `Rz`, `Slider`,
`Dial`, `Wheel`, `Hat`); an unknown axis or an array field shows as `ch N`. The view shows up to 16
axes and 32 buttons. When a controller has several input reports, the mod decodes the report with
the most axes (then buttons); secondary notifications do not reset the view.

When the controller has no Report Map, or the map cannot be parsed, the mod uses the ELRS joystick
layout. On the ELRS BLE Joystick that was tested, each notification is a 17-byte HID input report
on one handle (`0x0027`):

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
