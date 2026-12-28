# Head unit — User Guide

**Applies to firmware 1.4.14 and later · companion app 0.3.88 and later**
ESP32-P4 and Raspberry Pi 3B+ / 3A+ / 3B head units with an 800 × 480 touch display

This guide describes every screen of the head unit, the elements on it, and
the procedures that are easier to follow step by step: choosing a battery
source, pairing sensors, setting the odometer, and recovering when something
does not behave as expected.

The illustrations are screenshots of the device's own interface and show the
actual layout, typography and colours of each screen.

---

## Contents

1. Overview
2. Touch gestures
3. Dashboards
   - 3.1 Cockpit
   - 3.2 Classic Max
   - 3.3 Cockpit (Amber)
   - 3.4 Twin Arc
   - 3.5 SPS HUD
4. Settings
   - 4.1 Connection
   - 4.2 Display
   - 4.3 Bike
   - 4.4 System
   - 4.5 VESC link (CAN bus scan, Bluetooth)
5. Vehicle tools
   - 5.1 VESC Config
   - 5.2 Realtime
   - 5.3 LISP editor
   - 5.4 Quick actions
   - 5.5 Navigator (phone map)
6. Rides and history
   - 6.1 Trip statistics — list
   - 6.2 Trip statistics — detail
   - 6.3 Odometer dialog
7. Sensors and battery
   - 7.1 Pedal assist (PAS)
   - 7.2 Speed sensor
   - 7.3 Battery monitor (JK-BMS)
8. Utilities
   - 8.1 QR codes
   - 8.2 CAN debug
   - 8.3 Files
9. Common tasks
10. Troubleshooting
11. Abbreviations and units

---

## 1. Overview

The head unit is a touch display for an electric vehicle built around a VESC
controller. It runs a real-time dashboard (or Android Auto, when a phone is
connected), reads telemetry from the controller over CAN or Bluetooth, and can
take battery data from a BLE battery-management system. Settings are stored on
the device and applied immediately.

The interface is organised in three layers:

| Layer | What it contains |
| --- | --- |
| Dashboard | Live ride data. Five themes, one active at a time (§3). |
| Menus | Settings, VESC configuration, trip history, sensors, diagnostics. |
| Overlays | Quick actions, the odometer dialog, QR codes, the boot splash. |

There is no OK / Apply button anywhere: every switch and every number field is
saved the moment it is changed.

## 2. Touch gestures

| Gesture | Result |
| --- | --- |
| Tap the top-bar labels `VESC`, `STATISTICS`, `SETTINGS` | Open VESC Config (§5.1), trip history (§6.1) or Settings (§4) |
| Three-finger tap | Switch between the dashboard and the phone screen configured in Settings → Connection (§4.1) |
| Swipe down from the top edge (Android Auto on Raspberry Pi) | Open the 4.5 s exit bar with **`Dashboard`** (keep AA running in background) and **`Disconnect AA`** (send clean shutdown to the phone and return to the dashboard) |
| Two-finger pinch / zoom (Android Auto on Raspberry Pi) | Native multi-touch forwarded to Android Auto (e.g. pinch-to-zoom in Google Maps / Waze) |
| Swipe right from the left edge | Open Quick actions (§5.4) |
| Tap outside the Quick-actions drawer | Close it |
| Drag horizontally on the dashboard background | Adjust display brightness — only while **Brightness gesture** is enabled (§4.2) |
| Tap the battery percentage on the dashboard | Open the battery monitor (§7.3) |
| Tap the voltage number on the dashboard | Show the real pack voltage for 10 s while `Voltage multiplier` or `Voltage offset` is masking it (§4.3) |
| Tap anywhere outside a dialog | Close the dialog without saving |

> **Note.** While Android Auto is on screen, dashboard gestures (Quick actions,
> brightness drag) are disabled — touch goes to the phone, except for the
> three-finger mode switch and, on Raspberry Pi, the top-edge swipe-down exit bar
> and two-finger pinch-to-zoom.

---

## 3. Dashboards

The dashboard is the screen the rider sees while moving. One of the five themes
is active at a time; all of them show the same data and differ in layout and
colour. Choose the theme in **Settings → Display → Dashboard theme** (§4.2).

Three themes are designed for the 800 × 480 panel only. On the 480 × 480 ESP32-S3
board, Cockpit and Classic Max are available; Cockpit (Amber), Twin Arc and
SPS HUD are not compiled into that build.

### 3.1 Cockpit

![Cockpit dashboard](images/ui/dashboard-cockpit.png)

The default theme. It groups the ride into four areas: battery, speed, power and
a bottom telemetry strip.

| Element | Description |
| --- | --- |
| `VESC` | Opens VESC Config (§5.1) |
| `MODE n` | Active LISP speed profile reported by the controller |
| Uptime | Time since the controller was powered on |
| `STATISTICS` | Opens trip history (§6.1) |
| `BT` | Lit while a BLE peer — phone or sensor — is connected |
| `SETTINGS` | Opens Settings (§4) |
| `BATTERY` | State of charge, remaining capacity in Ah, and a level bar |
| `RANGE` | Estimated remaining distance, from the configured capacity and recent consumption |
| `SPEED` | Speed in the selected unit; `MAX 60` marks the top of the scale |
| `POWER` | Instantaneous power in kW, current in A, and a bar scaled to **Power Max** (§4.2) |
| Bottom strip | Pack voltage, trip distance, lifetime odometer, motor temperature, controller temperature |

The battery percentage is a tap target for the battery monitor (§7.3).

In `JK-BMS (BLE)` mode the percentage, remaining Ah and range come from the
battery pack itself. While the pack is offline they read `N/A`; the head unit
never substitutes an unrelated controller estimate.

### 3.2 Classic Max

![Classic Max dashboard](images/ui/dashboard-classic-max.png)

The Cockpit layout with session comparison values added:

| Element | Description |
| --- | --- |
| `P MAX` | Peak power for the current session |
| `V MAX` | Top speed for the current session |
| `RESET` | Zeroes the trip counters: distance, energy, time, peak power and top speed |

`RESET` does **not** touch the odometer. The odometer is the lifetime total and
is changed only through **Settings → Bike → Odometer → Set** (§6.3).

### 3.3 Cockpit (Amber)

![Cockpit Amber dashboard](images/ui/dashboard-amber.png)

The Cockpit layout in a warm amber palette: seven-segment numerals and amber
bars on black. Every element behaves exactly as in Cockpit (§3.1); only the
appearance changes.

The battery percentage remains a tap target for the battery monitor (§7.3).

### 3.4 Twin Arc

![Twin Arc dashboard](images/ui/dashboard-twin-arc.png)

Two mirrored 270° rings frame the ride: speed on the left, power on the right.
Both fill outwards from the gap at the bottom, so a low reading stays at the
outer edge and the pair reads symmetrically at any value. The centre column is
the battery block; the card below it shows the phone's now-playing track.

| Area | Contents |
| --- | --- |
| Top bar | `VESC`, `STATISTICS`, the phone's clock (pushed over BLE), `SETTINGS`, `BT` |
| Speed ring | `KM/H` or `MPH`, the speed digits, `SPEED` and `MODE n`; the ring fills against a 0–60 km/h scale. When cruise control is engaged, the green cruise icon and target speed appear just above the ring |
| Power ring | Instantaneous `kW`, `POWER`, current in A and the ring's full-scale `MAX n.n` (the same scale as Settings → Bike → `Power max`) |
| Centre column | Battery percentage, level bar, remaining Ah and estimated range |
| Now-playing card | Track title and artist from the phone |
| Bottom strip | Voltage, trip, ride time, odometer, motor temperature, controller temperature |

The clock is the companion app's time over BLE. It hides itself after 30 s
without a fresh push (phone gone or BLE dropped); the ride time in the bottom
strip is the controller's persisted uptime, so it keeps counting regardless.

The battery percentage opens the battery monitor (§7.3). In `JK-BMS (BLE)` mode
an offline pack reads `N/A`.

An animated preview of the rings and the now-playing card is available in
[`twin-arc-demo.gif`](images/ui/twin-arc-demo.gif).

### 3.5 SPS HUD

![SPS HUD dashboard](images/ui/dashboard-sps-hud.png)

A motorsport-style 800 × 480 HUD built with Orbitron typography on an OLED-black
canvas. Designed for high-contrast glanceability on both single- and dual-motor
builds.

| Area | Contents |
| --- | --- |
| Top bar | Mode pill (`E`/`N`/`S`), `BT` icon, cruise badge, BLE phone clock, `VESC` / `TRIPS` links, `RANGE`, voltage (tap to reveal real pack voltage), battery % + level bar (tap → JK-BMS), settings gear |
| Left column (`DRIVE` / `REAR`) | Four live cards: phase current (`PH A`), battery current (`BAT A`), controller temp (`CTRL °C`), motor temp (`MTR °C`, highlights red on overheat), paired with a vertical load bar and `OK`/`ERR` badge |
| Center stage | Status banner (`REGEN`, `STOP`, `WARN`, `CRUISE`), giant 120 px speed readout, bordered power box (`+ kW` / `- kW`) with horizontal bar, 2 × 2 `TRIP` / `TIME` / `USED` / `ODO` grid (tap → Trip Statistics), and a bottom slot for now-playing media or turn-by-turn cues |
| Right column (`PEAK` / `FRONT`) | In single-head mode: session peaks (`MAX KM/H`, `MAX KW`, `BAT V`, `USED AH`). In dual-head mode: live front controller telemetry (`FRONT`) plus its own vertical load bar |

---

## 4. Settings

Settings is a single screen with four tabs. Every change is applied and stored
immediately.

### 4.1 Connection

![Settings — Connection](images/ui/settings-connection.png)

| Element | Description |
| --- | --- |
| `VESC link → Open` | Transport screen (§4.5): CAN or Bluetooth to the controller, target controller, CAN bus scan and debug, VESC Express pairing, live link state |
| `Phone screen (3-finger)` | What the three-finger gesture shows: `Android Auto` (phone projection) or `Navigator` (the companion app's map over BLE, §5.5) |
| `AA Auto-Connect` | Let the BT agent page the last paired phone at power-on. **Off by default.** With it off, the connection is started from the phone or with the manual **Connect** / **Pair** buttons on the AA idle screen (`Pair` opens a 60 s Bluetooth pairing window; BR/EDR scanning stays off while idle or in Wi-Fi Debug mode) |

Manual connection is always available regardless of this setting. Enabling it
only adds the automatic reconnection at boot.

### 4.2 Display

![Settings — Display](images/ui/settings-display.png)

| Element | Description |
| --- | --- |
| `Dashboard theme` | `Cockpit`, `Classic Max`, `Cockpit (Amber)`, `Twin Arc` or `SPS HUD`; switches without a reboot. The last three are 800 × 480 builds only |
| `Boot splash repeats` | Number of times the boot animation plays (`Off` … `5`) |
| `Flip screen 180` | For an upside-down installation; takes effect after a reboot |
| `Power Max (kW)` | Full scale of the power bar and the `MAX` label |
| `Brightness gesture` | Enables the invisible full-screen brightness slider (horizontal drag on the dashboard) |
| `Music widget` | Show the now-playing card (album art, track title and artist) on the dashboard when the phone reports media |
| `Music buttons` | Show the prev / play-pause / next buttons on the music card |
| `Units (miles)` | `Off` = km and km/h; `On` = miles and mph. Applies live to the dashboard, trip history and odometer dialog |
| `Temperature (F)` | `Off` = °C; `On` = °F |

### 4.3 Bike

![Settings — Bike](images/ui/settings-bike.png)

| Element | Description |
| --- | --- |
| `Battery Capacity (Ah)` | Pack size used for the percentage and range estimate |
| `Voltage offset (V)` | Volts subtracted from the scaled voltage drawn on the dashboard; 0 = off. Set 20 to show a 65 V pack as 45 V (with multiplier 1.00); tapping the voltage readout on the dashboard shows the real value for 10 s (§2). Only the display is affected — the VESC, BMS and trip log keep the true voltage |
| `Voltage multiplier` | Scales the voltage drawn on the dashboard, step 0.01 (1.00 = unchanged, 0.10–10.00). Shown voltage = real voltage × multiplier − offset; set 0.70 to show a 65 V pack as 45.5 V. Masking is off when multiplier is 1.00 and offset is 0. Only the display is affected |
| `Battery Calculation` | `Direct from Controller` — use the VESC's own percentage; `Smart Calculation` — count Ah in and out against the capacity, with charge detection; `JK-BMS (BLE)` — read SOC, remaining Ah and range from a paired Jikong pack |
| `Battery monitor (JK-BMS) → Open` | Battery pack screen: live state, cells, temperatures and Bluetooth pairing (§7.3) |
| `Pedal assist (PAS) → Open` | Pedal-assist screen (§7.1) |
| `Speed sensor → Open` | Wheel-sensor screen (§7.2) |
| `Odometer → Set` | Re-base the lifetime total (§6.3). The total is checkpointed every 10 s, so a key-off never loses the end of a ride |

### 4.4 System

![Settings — System](images/ui/settings-system.png)

| Element | Description |
| --- | --- |
| `Demo mode` | Drive the dashboard with synthetic values for demonstration |
| `VESC Emulator` | Simulate a controller on the bus; requires a restart |
| `Previous firmware: <version>` | The other OTA slot, when it holds bootable firmware. `Switch` arms on the first tap (`Tap to reboot`), then switches the boot slot and restarts on the second tap; the armed state expires after 5 s |
| `Reset trip` | Same as the dashboard's `RESET` (§3.2): zeroes trip counters without touching settings |
| `Files` | On-device file browser (§8.3) |
| `QR codes` | Wi-Fi and firmware-OTA codes for the phone (§8.1) |
| `Reset all` | Restore all settings to defaults. The odometer, paired sensors and trip log survive by design |
| `Wi-Fi Client (Debug)` *(Raspberry Pi)* | Join a home or hotspot Wi-Fi network for SSH and HTTP OTA (`http://<ip>/ota`) and show the live IP address. Android Auto Wireless SoftAP is disabled while Wi-Fi Client is on (an amber warning is shown); turning it off restores the AA SoftAP without a reboot |

Below the buttons the screen reports the firmware versions (host; BT agent and C6
Wi-Fi module on the P4 boards), whether the P4 coredump partition is present, and
live CAN bus health (error count and bus-off recoveries).

### 4.5 VESC link

**To open:** Settings → Connection → `VESC link → Open`.

Everything about reaching the motor controller lives on this screen: the
transport, which controller node to poll, the CAN bus settings and scanning,
and — in Bluetooth mode — adapter pairing and addressing.

![VESC link](images/ui/vesc-link.png)

| Element | Description |
| --- | --- |
| `Talk to the VESC over` | `CAN bus` — wired TWAI link; `Bluetooth` — BLE GATT central speaking the Nordic UART Service to a VESC Express or a controller with a BLE/UART module. Applies immediately |
| `Target VESC ID` | Controller node polled for telemetry (1–254), stepped with `−` / `+`. All pollers re-point to this node and resume immediately |
| `Second head` / `Second head ID` | Optional second controller; only adds its temperatures. With it on, the dashboard treats a silent second head as a dead link — leave it off unless there really are two controllers |

#### CAN bus and device scan

![VESC link — CAN scan](images/ui/vesc-link-scan.png)

| Element | Description |
| --- | --- |
| `This display's CAN ID` | The head unit's own node id on the bus (1–254). It must be free — VESC Tool lists this node as "Super VESC Display" |
| `Bus speed (kbps)` | `125`, `250`, `500` or `1000`; must match the controllers on the bus |
| `Scan bus` | Sweeps 125 / 250 / 500 / 1000 kbps and CAN IDs 1–254 with VESC CAN-PING, then asks every answering node for `COMM_FW_VERSION`. While it runs, the button reads `Stop`; polling pauses and the configured bus speed is restored afterwards |
| Scan results | One row per device: node id, hardware name (for example `VESC 6 MkVI`), firmware version and bitrate (`500k`). Tap a row to set it as **Target VESC ID** and **Bus speed** in one step. A node that does not answer the firmware query falls back to its hardware type (`VESC`, `VESC BMS`, `Custom module`) |
| `CAN debug` | Opens the live CAN analyzer (§8.2): error counters and the raw frames going out and coming in |

Scan only works while the link is set to `CAN bus`; in Bluetooth mode the
status line asks to switch the transport first.

#### Bluetooth adapter and addressing

![VESC link — Bluetooth](images/ui/vesc-link-bluetooth.png)

| Element | Description |
| --- | --- |
| `Status` | `Connected`, `Reconnecting...`, `Searching...` or `Not paired` |
| `Answered / sent` | Requests answered vs. requests written to the adapter. A growing gap with `Connected` means the link carries nothing — check `Other end` and the addressing mode |
| `Other end` | What the link found: the motor controller and its node id, an adapter forwarding over CAN, or a node that answers nothing |
| `Round trip` | Last request-to-reply time in milliseconds |
| `Drops / timeouts / stale` | Link drops / unanswered requests / stale motor setpoints dropped |
| `Packet size (MTU)` | Negotiated ATT MTU |
| `Search` | Scan for BLE VESC adapters advertising the Nordic UART Service; tap a result to pair |
| `Forget` | Remove the paired adapter |
| `Reach the controller` | `Automatic` asks the peer which CAN node it is, sends directly when it is the controller and wraps other targets in `COMM_FORWARD_CAN`; `Direct` and `Via the adapter` force the routing if the automatic answer is wrong |

Only one device can hold a VESC Express link at a time — disconnect VESC Tool on
the phone first. The quick-action drawer and the cruise/profile readout need the
LISP script from this firmware's `lisp/main.lisp` (2026-09 or newer) on the
controller; older scripts only answer over CAN.

---

## 5. Vehicle tools

### 5.1 VESC Config

![VESC Config](images/ui/vesc-config.png)

**To open:** tap `VESC` in the dashboard's top bar.

The controller's own configuration, edited from the panel without a laptop. The
title shows the controller firmware version.

| Element | Description |
| --- | --- |
| `Motor` / `App` | Select the parameter set |
| Two dropdowns | Select the group and sub-group (`General`, `Current`, `Speed`, …) |
| Parameter rows | One row per VESC parameter — switches, dropdowns and number fields — generated from the VESC Tool description |
| `Read` | Load the configuration from the controller |
| `Write` | Push the edited configuration back |
| `Defaults` | Load the controller's default values |
| `Detect` | Start the FOC detection wizard |
| `Restore` | Bring back the last backup |
| `LISP` / `Realtime` | Jump to the LISP editor (§5.3) or the live telemetry screen (§5.2) |

The status line at the bottom confirms the result of the last operation
(`Read OK`, `Write OK`, and so on).

### 5.2 Realtime

![Realtime](images/ui/realtime.png)

**To open:** VESC Config → `Realtime`.

A live telemetry read-out straight from the controller: input voltage, battery
current, motor current, power, duty cycle, ERPM, speed, temperatures and the
remaining values. Use it when the dashboard tiles do not show enough detail.
The list scrolls; `Back` returns to VESC Config.

### 5.3 LISP editor

![LISP editor](images/ui/lisp-editor.png)

**To open:** VESC Config → `LISP`.

A small editor for LISP scripts that run on the controller.

| Element | Description |
| --- | --- |
| `Open…` | Pick a script already stored on the device |
| `New` | Clear the buffer for a new script |
| Text area | Editable with the on-screen keyboard (tap the area to raise it) |
| `Save` | Write `<name>.lisp` to the device storage |
| `Read VESC` | Pull the script currently stored on the controller into the editor |
| `Upload+Run` | Erase the controller's script, write this buffer and start it |
| `Stop` | Halt the running script |

The `.lisp` suffix is added to the name automatically.

Scripts are not limited to the editor: the Quick-actions drawer (§5.4) is built
from the UI descriptor of the master script running on the controller.

### 5.4 Quick actions

![Quick actions](images/ui/quick-actions.png)

**To open:** swipe right from the left edge of the dashboard.

A drawer over the dashboard, so ride data stays visible while a setting is
changed. Tap anywhere outside it to close.

| Element | Description |
| --- | --- |
| `Cruise control` | Toggle cruise control |
| `Lights` | Toggle the lighting output |
| `Reset trip counters` | Zero the trip counters |
| `Assist level` | Stepper for the assist level |
| `Current limit` | Stepper for the current limit |
| Motor temperature | Live value at the bottom of the drawer |

The contents are **not hard-coded**: the drawer renders the UI descriptor
declared by the master LISP script running on the VESC. Editing the script
changes the controls that appear here.

### 5.5 Navigator (phone map)

![Navigator — Neon 3D perspective](images/ui/navigator-neon.png)

![Navigator — Roadster 3D perspective](images/ui/navigator-roadster.png)

**To open:** set **Settings → Connection → Phone screen (3-finger)** to
`Navigator`, then use the three-finger tap (§4.1).

The Navigator screen shows the map the companion app composes on the phone and
streams over BLE, with the head unit's own speed and battery HUD on top. A short
activity line reports waits and map activity (no phone, phone search, map
upload, SD map loading, missing tiles, errors).

| Element | Description |
| --- | --- |
| Map | Drag to pan; zoom with `+` / `−`; `AUTO` follows the GPS heading in 3D tilted perspective, tap to switch to `NORTH`-up; `STYLE` cycles **Classic**, **Neon** and **Roadster** (PopkaMaps) palettes |
| `GPS` | Appears after the map was dragged away; brings the camera back to the rider |
| `FIND` | Opens the search overlay: type a street or place (with `123` and Cyrillic layouts), tap a result to send it to the phone as a destination |
| Turn cue and remaining distance | Top-left turn arrow with distance and the remaining route distance while a route is active; a checkered finish flag marks the destination |
| Speed / battery / phone battery | Bottom Orbitron glass HUD: current speed, bike pack charge and the phone's charge; `CC` badge when cruise control is active |

Vector tiles (`NVT1`) received from **VESC Display Navigator** (Cycleway) are
cached on disk (`/vescfs/navtiles`) and checked via `OP_TILE_CHECK` so
previously visited areas load without re-downloading over BLE. Map tiles, route
colours and the BLE protocol are described in
[`navigation-display.md`](navigation-display.md).

---

## 6. Rides and history

### 6.1 Trip statistics — list

![Trip statistics — list](images/ui/trips-list.png)

**To open:** tap `STATISTICS` in the dashboard's top bar.

| Element | Description |
| --- | --- |
| Rows | One row per trip, newest first. `*` marks the trip still being recorded |
| Columns | Distance, duration, average speed, energy in Wh |
| Footer | Totals for everything the trip-log partition still holds — about 11 days of powered-on time at the 10 s sample rate |
| `Back` | Return to the dashboard |

### 6.2 Trip statistics — detail

![Trip statistics — detail](images/ui/trips-detail.png)

**To open:** tap any row in the trip list.

The header summarises the trip: distance, duration, average and maximum speed,
energy and charge (Wh / Ah), efficiency (Wh per km or mile) and the lowest pack
voltage.

| Element | Description |
| --- | --- |
| `Speed` `Power` `Voltage` `Temp` `Batt` | Metric tabs — each redraws the chart for the same trip. A second temperature tab appears when a second head is enabled |
| `X÷` / `X+` | Zoom the time axis |
| Drag on the chart | Pan left and right once zoomed |
| `Delete` | Delete the trip after confirmation. The trip still being recorded (`*`) cannot be deleted |

### 6.3 Odometer dialog

![Set odometer](images/ui/odometer-dialog.png)

**To open:** Settings → Bike → `Odometer → Set`.

A modal dialog with a numeric keypad, used when the lifetime total no longer
matches reality — after a controller replacement, a frame swap, or a firmware
flash that reset the controller's counter.

- The value is entered in the current display units (km or miles).
- `,` is the decimal separator; the value is converted before it is stored.
- `Save` writes the new total; `Cancel` or the keypad's `✕` leaves it unchanged.

The dialog edits whichever odometer the dashboard is showing: the VESC mirror,
or the BLE wheel sensor's when that is the selected speed source. The
dashboard's `ODO` field and this dialog always show the same number.

---

## 7. Sensors and battery

### 7.1 Pedal assist (PAS)

![Pedal assist](images/ui/pas.png)

**To open:** Settings → Bike → `Pedal assist → Open`.

The pedal-assist feature runs entirely on the head unit; no phone is involved.

| Element | Description |
| --- | --- |
| `Cadence sensor` | Status, battery, live cadence in RPM, rotation direction and the assist current it requests |
| `Search` / `Forget` | Pair or unpair a BLE cadence sensor |
| `Throttle / assist enabled` | Master switch for pedal assist |
| `Reverse rotation` | For a sensor mounted on the opposite side |
| `Assist level` | Amount of assistance |
| `Max current` | Upper current limit |
| `Mode` | Assist strategy, for example `Proportional to cadence` |
| `Advanced` | Start delay, start current and the remaining ramp parameters |

Any standard BLE cadence sensor can be used. The companion project
[cadence-for-ebike](https://github.com/payalneg/cadence-for-ebike) provides an
open custom firmware for the COOSPO BK6LS sensor: it keeps the standard Cycling
Speed & Cadence profile and adds a service that streams signed RPM — with the
rotation direction — every 100 ms.

### 7.2 Speed sensor

![Speed sensor](images/ui/speed-sensor.png)

**To open:** Settings → Bike → `Speed sensor → Open`.

| Element | Description |
| --- | --- |
| `Dashboard speed from` | `VESC` — speed from the controller's ERPM; `BLE wheel sensor` — speed from the paired sensor |
| `Wheel sensor` | Status, battery, live speed, trip and odometer |
| `Search` / `Forget` | Pair or unpair a BLE CSC sensor |
| `Wheel diameter` | Outer tyre diameter in millimetres; also used by the controller's speed calculation helper |

With the wheel sensor selected, speed, trip and the odometer all come from it
and are kept on this display.

### 7.3 Battery monitor (JK-BMS)

![Battery monitor](images/ui/bms.png)

**To open:** Settings → Bike → `Battery monitor (JK-BMS) → Open`, or tap the
battery percentage on any dashboard.

The screen reads a Jikong (JK-BMS) pack over Bluetooth LE. It has two tabs —
`Pack` (summary) and `Cells` (individual cell voltages).

**Pack tab**

| Element | Description |
| --- | --- |
| `Status` | `Connected`, `Searching…` or `Not paired` |
| State of charge | The pack's own SOC, in large digits |
| `Remaining` / `Full capacity` | Pack Ah counters — not a controller estimate |
| `Voltage` / `Current` / `Power` | Values reported by the BMS. Motor current and power still come from the VESC |
| Temperatures | MOSFET, T1 and T2 probes |
| Cell range | Lowest and highest cell voltage, and the delta between them |
| `Cycles` / `MOSFETs` / `Model` | Cycle count, state of health, charge and discharge FET state, and the pack model string |

![Battery monitor — Cells tab](images/ui/bms-cells.png)

**Cells tab.** One tile per cell with its number and voltage. The header shows
the cell count and the delta in millivolts; the lowest cell is highlighted amber
and the highest blue, so an imbalance is visible at a glance.

![JK-BMS pairing](images/ui/bms-pairing.png)

**Pairing.** `Search` scans for JK-BMS packs; tap a result to bind it, `Forget`
drops the binding. A BMS accepts only one BLE connection at a time, so close the
phone app before pairing. The selected pack is saved and re-bound at the next
boot.

Select `JK-BMS (BLE)` under **Battery Calculation** to use the pack for the
dashboard, the Android Auto HUD and the range estimate. If the selected pack is
offline or its data is stale, SOC, remaining Ah and range read `N/A` rather than
an unrelated controller value.

---

## 8. Utilities

### 8.1 QR codes

![QR codes](images/ui/qr-codes.png)

**To open:** Settings → System → `QR codes`.

Two codes for the phone:

| Code | Purpose |
| --- | --- |
| Wi-Fi | The head unit's access point, so the companion app can join it and transfer firmware over HTTP. The caption states whether the access point is running |
| Firmware OTA | The URL of the on-device OTA page. The caption states whether the HTTP server is running |

### 8.2 CAN debug

![CAN debug](images/ui/can-debug.png)

**To open:** Settings → Connection → `VESC link → Open` → `CAN debug`.

A live monitor for the CAN side of the VESC link:

| Element | Description |
| --- | --- |
| Status line | Bitrate, own CAN ID and TWAI state (`running`, `stopped`, `BUS-OFF`, `recovering`, `driver off`) |
| `Errors: bus … / txerr … / rxerr … / recov …` | Cumulative bus errors, TX/RX error counters and completed bus-off recoveries |
| `Failed … / arblost … / missed … / overrun …` | Failed transmissions, lost arbitration, RX queue misses and RX FIFO overruns |
| `Frames: RX … / TX …` | Total frames received and sent since boot |
| Traffic log | Newest first: inter-frame time in ms, direction (`TX` sent by the display, `RX` received), extended CAN ID in hex, DLC and raw data bytes. The id is VESC-CAN's `[packet type << 8 | node]`; the low byte is the node id (destination on TX, sender on broadcast STATUS frames) |

The log keeps the last 64 frames and refreshes four times a second, so the
screen also works as a quick CAN analyzer: watch which nodes answer, which
commands go out and whether errors grow.

### 8.3 Files

![Files](images/ui/files.png)

**To open:** Settings → System → `Files`.

The on-device file browser. The root lists the two drives: `vescfs` (internal
LittleFS) and `sdcard` when a microSD card is mounted.

| Element | Description |
| --- | --- |
| Path line | The current directory (`/` at the drive list, then `/vescfs/...` or `/sdcard/...`) |
| Rows | Folders first, then files with their size. `Up one level` goes back |
| Tap a folder | Open it |
| Tap a file | Opens the action sheet: for images `View image` and `Set as boot splash` (copies the file to `/vescfs/splash.gif`); for other files `Open as text` (text preview, or a hex view for binary). Every file also has `Rename`, `Move`, `Info` and `Delete` |
| `Move` | Enters `Pick destination`: navigate to the target folder and tap `Move here`; `Close` cancels the move |
| `Delete` | Confirms before permanently deleting |
| `Close` | Returns to Settings |

`/vescfs` holds the saved LISP scripts (`lisp/`), trip log data (`trips/`),
the optional boot splash (`splash.gif`) and saved crash reports (`crashes/`,
`.txt` plus a raw `.elf` coredump when present — also listed in the companion
app's crash-reports screen).

---

## 9. Common tasks

### Choose the battery source

1. Open **Settings → Bike**.
2. Set **Battery Capacity (Ah)** — the pack's usable capacity.
3. Choose **Battery Calculation**:
   - `Direct from Controller` — the VESC's own percentage;
   - `Smart Calculation` — Ah counting with charge detection;
   - `JK-BMS (BLE)` — the pack's own SOC and remaining capacity.
4. For `JK-BMS (BLE)`, open **Battery monitor (JK-BMS)** and pair the pack
   (§7.3).

### Pair a BLE sensor

1. Open the sensor's screen: **Settings → Bike → Pedal assist** (§7.1) or
   **Speed sensor** (§7.2).
2. Tap `Search`; the screen lists the sensors in range.
3. Tap the required sensor to bind it.
4. `Forget` removes the binding.

### Find a controller on the CAN bus

1. Open **Settings → Connection → VESC link → Open** (§4.5).
2. Make sure `Talk to the VESC over` is `CAN bus`.
3. Tap `Scan bus`; wait for the results to appear.
4. Tap the controller row — `Target VESC ID` and `Bus speed` are set to the
   device automatically. If nothing is found, open `CAN debug` (§8.2) and check
   the error counters and bus speed.

### Connect through a BLE VESC adapter

1. Open **Settings → Connection → VESC link → Open** (§4.5).
2. Set `Talk to the VESC over` to `Bluetooth`.
3. In **Bluetooth adapter** tap `Search`, wait for the adapter to appear and tap
   it to pair.
4. Check `Status` is `Connected` and `Other end` identifies the controller or
   adapter. Keep `Reach the controller` on `Automatic` unless that answer is
   wrong.

### Set or re-base the odometer

1. Open **Settings → Bike → Odometer → Set**.
2. Enter the new total in the current display units.
3. Tap `Save`.

### Change the dashboard theme

1. Open **Settings → Display**.
2. Choose one of the themes under **Dashboard theme**.
3. The dashboard changes immediately; `Back` returns to it.

### Change units

Open **Settings → Display** and set **Units (miles)** and **Temperature (F)**.
Both apply immediately to the dashboard, trip history and dialogs.

### Reset the counters without losing the total

Use `RESET` on the Classic Max dashboard (§3.2), **Settings → System → Reset
trip**, or `Reset trip counters` in Quick actions (§5.4). A factory reset
(**Settings → System → Reset all**) restores the settings but keeps the odometer,
the paired sensors and the trip log.

---

## 10. Troubleshooting

| Symptom | What to check |
| --- | --- |
| The dashboard is blank or frozen | Confirm the firmware is 1.4.2 or later. Power-cycle the unit; if the screen stays blank, open **Settings → System → Files → `vescfs` → `crashes`** on a working screen for saved crash reports, or pull the logs over the debug bridge |
| The dashboard does not refresh after switching themes | Update to 1.4.2 or later; if it still happens, note the active theme and check the crash reports in `vescfs/crashes` |
| CAN scan finds no devices / the dashboard shows no data over CAN | Check the wiring and 120 Ω termination, that the controller is powered and that `This display's CAN ID` does not collide with it. Open `CAN debug` (§8.2): growing bus errors or `BUS-OFF` point to a speed mismatch or a physical bus problem; `Bus speed` must match the controller |
| VESC link says `Connected` over Bluetooth but `Answered / sent` stays at zero | `Other end` shows what the peer is. If it is an adapter or a controller behind an adapter, leave `Reach the controller` on `Automatic`; if the probe got it wrong, try `Direct` or `Via the adapter` |
| `N/A` instead of battery percentage, Ah and range | In `JK-BMS (BLE)` mode the selected pack is offline or its data is stale. Open **Battery monitor (JK-BMS)**, check the status and the pairing. Note that a VESC Express carries only one BLE link — if VESC Tool on the phone is using it, the display cannot connect to the controller. Alternatively select another **Battery Calculation** mode |
| The battery, a sensor or the Lite app connects only now and then | That is the BLE link budget: the phone app, VESC Tool, cadence, wheel speed, the VESC-Express adapter and the JK-BMS share six links, and the phone cannot queue. Update to the firmware whose C6 image is built for six links (it reflashes the C6 on first boot, "Don't power off"). To see who holds what, run `blelinks` on the debug bridge |
| A sensor is not found by `Search` | The sensor must be a BLE CSC (speed/cadence) device, awake, in range and not connected to another host |
| Speed and trip do not move | Check **Settings → Bike → Speed sensor**: the source must match the hardware. With `BLE wheel sensor` selected, the sensor has to be paired and connected |
| Android Auto does not connect at power-on | **AA Auto-Connect** is off by default (§4.1). Start the connection from the phone, or tap **Connect** on the idle screen |
| The trip counters reset unexpectedly | They are reset by `RESET`, **Reset trip**, Quick actions or the demo/emulator modes. The odometer is not affected |
| The display is upside down | Enable **Flip screen 180** in **Settings → Display** and reboot |
| A setting was changed by mistake | **Settings → System → Reset all** restores defaults. The odometer, paired sensors and trip log are preserved |

---

## 11. Abbreviations and units

| Term | Meaning |
| --- | --- |
| AA | Android Auto |
| AP | Wi-Fi access point |
| BLE | Bluetooth Low Energy |
| BMS | Battery management system |
| CAN | Controller Area Network — the wired link to the VESC |
| TWAI | Two-Wire Automotive Interface — ESP32's CAN controller/driver |
| CSC | Cycling Speed and Cadence — the standard BLE profile used by wheel and cadence sensors |
| ERPM | Electrical RPM — the controller's raw speed value |
| FET | Field-effect transistor — the switching devices inside the controller and the BMS |
| HUD | The status strip drawn over the Android Auto projection |
| JK-BMS | Jikong battery management system |
| LISP | The scripting language executed by the VESC controller |
| OTA | Over-the-air firmware update |
| PAS | Pedal assist system |
| RPM | Revolutions per minute |
| SOC / SOH | State of charge / state of health |
| VESC | The motor controller family this head unit is built around |
| Ah / Wh | Ampere-hours / watt-hours — charge and energy |
