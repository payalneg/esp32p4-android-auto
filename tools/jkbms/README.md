# JK-BMS over BLE — PC probe

Read the state of a **JK-BMS** (Jikong) battery over Bluetooth LE from a
computer, before touching the head-unit firmware. This is the "does the
protocol work on my pack?" tool: it scans, connects, requests a status frame,
verifies the checksum, and prints SOC / remaining Ah / voltage / current /
temperatures / cell extremes.

Tested against a **JK-B2A24S15P** frame layout; the decoder also handles the
32-cell `JK_PB...` variant and the older `JK04` (float) protocol. The
24S/32S layout is auto-detected - see `detect_variant()` in `jkbms.py`.
The target pack in this project is a **JK-BD6A24S6PD (V20)**: 7-24 Li-ion
cells, 60 A continuous / 100 A peak, 0.6 A active balancer, three temperature
sensors (JIKONG manual V2.1, tables 1-2). Even with a 16S pack it uses the
**32-cell frame layout**, with cells 17..32 empty - see the real-pack notes
below.

## Install

Python 3.9+ and [bleak](https://github.com/hbldh/bleak):

```bash
python -m pip install bleak
```

On Windows this uses the native WinRT BLE stack; on Linux BlueZ; on macOS
CoreBluetooth. No pairing or PIN is needed for read-only status frames.

## Use

```bash
# 1. find the pack
python read_bms.py --scan

# 2. read it (address copied from the scan)
python read_bms.py --address AA:BB:CC:DD:EE:FF

# follow live, once a second, with every cell voltage
python read_bms.py --address AA:BB:CC:DD:EE:FF --watch 1 --cells

# model / firmware / serial
python read_bms.py --address AA:BB:CC:DD:EE:FF --device-info

# GATT tree + which characteristic actually answers (start here when the
# head unit says "Connected" and nothing else happens)
python jk_gatt_dump.py --address AA:BB:CC:DD:EE:FF

# machine-readable
python read_bms.py --address AA:BB:CC:DD:EE:FF --json
```

Typical output:

```
JK-BMS JK02_24S (JK-B2A24S15P)
  SOC              : 84 %
  Capacity         : 68.49 Ah / 81.00 Ah
  Voltage          : 53.25 V
  Current          : -4.12 A (discharge)
  Power            : -219.4 W
  Temperatures     : MOS 21.0 C, T1 19.0 C, T2 19.1 C
  Cells            : 3.327 .. 3.329 V (delta 2 mV)
  Status           : cycles 0, SOH 100%, charge MOS on, discharge MOS on
```

## Real-pack notes (JK-BD6A24S6PD V20)

The target BD6A24S6PD reports 16 cells but packs them in the **32-cell frame
layout**: the cell array is followed by 16 empty slots, so cell 28's slot is
zero. The old "is bytes 60..61 a real voltage?" shortcut then picked 24S and
decoded voltage/SOC/capacity from the wrong offsets. Both the PC decoder and
the firmware now validate each layout's enabled-cell bitmask, average voltage
and delta against the populated cells (24S at 54/58/60, 32S at 70/74/76) and
pick the matching one. A captured 16S/32S frame is in `test_jkbms.py`.

## A 20S pack in the 32S layout, 289 mV out of balance

Another JK-BD6A20S15P (hw `20H`, sw `20.25`, 20S / 50 Ah) packs 20 cells into
the 32-cell layout and reported a real **289 mV** delta. The detector used to
reject any delta above **250 mV**, so the 32S summary block was refused; both
layouts then "failed" and the fallback probed cell 28 (`d[60..61]`), which is
zero for any pack below 32 cells, so 24S was chosen and the frame decoded with
24S offsets (0.372 V, 0 Ah) and was dropped as implausible.

- the delta bound is now 2000 mV — the mask/mean/delta cross-checks already
  identify the layout, and a pack may legitimately be far out of balance;
- the fallback compares each layout's enabled-cell bitmask with the number of
  live cells instead of probing cell 28.

`test_jkbms.py` has this frame as a regression test: it must decode as
`JK02_32S` (79.37 V, 85 %, 42.70/50.00 Ah, 101 cycles, cells 3.790..4.079 V).
The same numbers appear in the head-unit log once the frame is accepted.

The pack also ignores a cell-info request sent immediately after connecting:
it first dumps settings/device info. `jkbms.py` now sends 0x97, waits two
seconds, then starts 0x96 polling; the firmware's 2 s poll loop recovers on
its own.

On the head-unit side, the BMS does not answer the ATT *Find Information*
walk for the 0xFFE1 descriptor range, so `ble_bms_client.c` writes the CCCD
directly at `notify_handle + 1` (0x000F on this pack) instead of doing
descriptor discovery. That makes notifications start and the dashboard shows
the pack's SOC/Ah/range once the battery source is set to BMS. The descriptor
walk is kept as a fallback (it runs when that write is rejected), and a
watchdog reconnects if a subscribed link stays silent for 4.5 s.

## Two BLE modules, one 0xFFE1

The GATT table is **not** the same on every JK-BMS. From `jk_bms_ble.cpp` in
syssi/esphome-jk-bms, and reproduced on hardware:

```
Old BLE module (C8:47:8C:xx:xx:xx, e.g. JK-BD6A20S15P):
  Service 0xFFE0, handles 0x0E..0x13
    chr 0xFFE2  value=0x10  props=0x04  write-no-response       <- decoy
    chr 0xFFE1  value=0x12  props=0x1C  write|write-no-rsp|notify
    CCCD 0x2902 handle=0x13

New BLE module (20:21:11:xx:xx:xx):
  Service 0xFFE0
    chr 0xFFE1  value=0x03  props=0x0C  write|write-no-rsp   (requests)
    chr 0xFFE1  value=0x05  props=0x12  read|notify          (replies)
    CCCD 0x2902 handle=0x06
```

The old module lists 0xFFE2 *before* 0xFFE1, so "use the first writable
characteristic of the service" picks 0xFFE2: requests disappear, notifications
on 0xFFE1 never fire, and the client looks connected while nothing arrives.
Both `jkbms.py` (`pick_characteristics()`) and the firmware now **prefer
0xFFE1 but never insist**: if a module serves one direction from another
characteristic in the same service, that channel is used instead of ending up
with no channel at all.

Use `jk_gatt_dump.py` to see which characteristic actually answers:

```bash
python jk_gatt_dump.py --address AA:BB:CC:DD:EE:FF
```

It prints the GATT tree with handles/properties and sends 0x96 to the old
"first writable" target (A) and to 0xFFE1 (B), counting valid frames for each:

```
A) firmware choice: write 0x96 to 0xFFE2 0x0010 ... valid frames: 0
B) 0xFFE1 target:   write 0x96 to 0xFFE1 0x0012 ... valid frames: 1
CONFIRMED: 0xFFE1 answers, the firmware's first-writable characteristic does not.
```

A completed subscription is not proof of a working link: the screen says
"Connected" only after a valid 300-byte frame has arrived, and the firmware
logs `subscribed but silent for N ms — re-discovering CCCD` (then re-runs the
whole service discovery, then reconnects) when it does not.

### Newer packs (software 11.x and up)

The pack generation matters for the frame layout, and the **hardware** version
string does not tell you which one it is:

- Software **11.x and newer** uses the `JK02_32S` layout, older JK02 firmware
  uses `JK02_24S` (syssi/esphome-jk-bms switches on the software version for
  exactly this reason). The head unit validates each frame's own enabled-cell
  bitmask/average/delta instead, so both layouts decode without a config, and
  the log now prints the model **and** the software version:
  `BMS model: JK-BD6A20S15P (sw 15.32)`.
- Every command is acknowledged with a 20-byte
  `AA 55 90 EB C8 <status> <command> ...` frame; status `0x01` means accepted.
  A reply can be **320 bytes**: the 300-byte frame with that acknowledgement
  appended, so the parser consumes 300 bytes and drops the tail. A rejection
  now shows up in the log as `BMS rejected command 0x96 (ack status 0x02)`.
- Requests are sent as a **Write Command (no response)** when the
  characteristic allows it — that is what the phone app and esphome do, and it
  cannot stall the ATT server of a module that never answers a Write Request.
- Frames that arrive but cannot be decoded are no longer silent:
  `cell-info frame dropped: <reason> (v1 / v2)` (rate-limited) plus the first
  raw notification, `first notification: N bytes, starts 55 AA EB 90 ...`.

`jk_gatt_dump.py --listen` shows the same thing from the PC without flashing —
GATT tree, one 0x96, then raw notifications with their handles and whether they
form valid frames, and finally the decoded state of the last cell-info frame:

```bash
python jk_gatt_dump.py --address AA:BB:CC:DD:EE:FF --listen 8
python jk_gatt_dump.py --address AA:BB:CC:DD:EE:FF --no-write   # tree only
```

A silent pack answers nothing at all (asleep, or the phone app still holds the
link); a different protocol generation answers with bytes that never form a
300-byte frame; a layout mismatch answers with valid frames that the decoder
rejects.

The firmware also decodes the older **JK04** frame layout (24 IEEE-754 float
cell voltages, no SOC/Ah block), so an old pack shows cell voltages instead of
nothing.

The scripts must be run from this directory (they import `jkbms.py`).

## If it does not connect

- **Close the JK-BMS phone app first.** The BMS accepts one BLE connection;
  while the phone holds it, every other client is refused or sees "service not
  found".
- The BMS stops advertising after a while when idle. Press the button / wake it
  (or plug in a charger) and scan again.
- Windows: if the device was previously paired at OS level, BLE can still work,
  but "Remove device" in Bluetooth settings is the clean reset.
- `--all-devices` stops the JK/BMS name filter and lists everything in range.

## Password / PIN

The official JIKONG app asks for a password on its first connection:

- **BLE password: `1234`** (default; the app remembers it afterwards).
- **Internal configuration password: `123456`** (protected settings only).

That password is an app-level gate, not BLE pairing and not authentication on
the GATT link. The open-source JK-BMS implementation reports that the password
is carried in the device-info frame and is only compared by the app, and its
BLE client reads/writes with `ESP_GATT_AUTH_REQ_NONE` — so no PIN is needed for
monitoring. This tool and the head-unit firmware therefore connect without
asking for one; a changed app password does not lock them out. See the
maintenance manual, section 5.3.1.1 ("Device connection"), and
syssi/esphome-jk-bms issue #139.

The device name can be changed in the app (English/numbers only). That only
changes the advertised name — the service UUID `0xFFE0` and MAC address stay
the same.

## Protocol summary

Service `0000ffe0-…`, characteristic `0000ffe1-…` (one write-only and one
notify-only instance on some units; the client picks the 0xFFE1 instances and
ignores any higher 0xFFEx characteristic in the same service).

Request (20 bytes):

```
AA 55 90 EB 96 00 00 00 00 00 00 00 00 00 00 00 00 00 00 10   cell info
AA 55 90 EB 97 00 00 00 00 00 00 00 00 00 00 00 00 00 00 11   device info
```

Reply (300 bytes, split over several BLE notifications):

```
55 AA EB 90 <type> <counter> <payload…> <crc>
```

`type` 0x01 settings, 0x02 cell info, 0x03 device info. `crc` is the 8-bit sum
of the first 299 bytes. Key offsets in a 0x02 frame (24-cell layout):

| Offset | Field | Scale |
|---|---|---|
| 6 + 2·i | cell i voltage | 0.001 V |
| 118 | pack voltage (u32) | 0.001 V |
| 126 | current (i32, + = charge) | 0.001 A |
| 130 / 132 | temperature 1 / 2 (i16) | 0.1 °C |
| 134 | MOSFET temperature (i16) | 0.1 °C |
| 141 | SOC | 1 % |
| 142 | remaining capacity (u32) | 0.001 Ah |
| 146 | full charge capacity (u32) | 0.001 Ah |
| 150 | cycle count (u32) | 1 |
| 158 | SOH | 1 % |
The 32-cell (`JK_PB...`) layout is the same shifted by +32 bytes from the
cell array onward: cells at 6, enabled mask at 70, average at 74, delta at 76,
voltage at 150, current at 158, temperatures at 162/164, SOC at 173,
remaining/full Ah at 174/178, cycles at 182, SOH at 190 and MOSFET bits at
198/199. The BD6A24S6PD V20 uses this layout even with 16 cells.
temperature lives at 144 and its error bitmask where 24S puts the MOSFET
temperature.

## Sources / prior art

- [JIKONG BMS maintenance manual V2.1](https://jikongbms.com/wp-content/uploads/2024/07/Jikong-BMS-JKBMS-Maintenance-instruction-of-Smart-BMS-with-Active-Balancer-V2.1.pdf)
  — BD6A…-6P/8P/10P/15P/20P series; default PINs, APP flow, status fields.
- [syssi/esphome-jk-bms](https://github.com/syssi/esphome-jk-bms) — the
  reference open-source implementation (MIT). This tool's frame layouts,
  checksum, BLE UUIDs and 24S/32S/JK04 distinctions come from
  `components/jk_bms_ble/jk_bms_ble.cpp`, including the captured sample frames
  used in `test_jkbms.py`.
- [jblance/mpp-solar](https://github.com/jblance/mpp-solar) — earlier
  protocol notes for the JK BMS serial/BLE frames.
- [Louisvdw/dbus-serialbattery](https://github.com/Louisvdw/dbus-serialbattery)
  — independently maintained JK-BMS implementation and field notes.

## Tests

`test_jkbms.py` decodes real captured frames (no hardware required):

```bash
python -m unittest -v
```
