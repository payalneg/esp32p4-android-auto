🇬🇧 **English** | 🇷🇺 [Русский](README.ru.md)

# VESC Dashboard for ESP32-P4 & Raspberry Pi 🛴⚡

[![ESP-IDF](https://img.shields.io/badge/ESP--IDF-v5.5%2B-blue)](https://github.com/espressif/esp-idf)
[![Target](https://img.shields.io/badge/target-ESP32--P4%20%7C%20RPi%203B%2B%2F3A%2B-red)](https://www.espressif.com/en/products/socs/esp32-p4)
[![License](https://img.shields.io/badge/license-GPL--3.0-green)](LICENSE)
[![Board](https://img.shields.io/badge/board-Waveshare%204.3%22%20%7C%20JC4880%20%7C%20RPi%203-orange)](https://www.waveshare.com/esp32-p4-wifi6-touch-lcd-4.3.htm)
[![VESC](https://img.shields.io/badge/VESC-CAN%20%7C%20BLE%20%7C%20USB-success)]()

Open-source **800×480 touch dashboard for VESC-powered e-vehicles** —
electric skateboards, e-bikes, scooters, DIY EVs. Runs on **ESP32-P4**
(Waveshare 4.3", Guition JC4880P443C) and **Raspberry Pi 3B+ / 3A+ / 3B**
(Buildroot Linux, [`rpi3a/README.md`](rpi3a/README.md)). Live battery percent,
speed, motor / controller temps, voltage, current, odometer — straight off
the VESC CAN bus (or USB / BLE). Acts as a BLE bridge to VESC Tool so you can
tune the controller while the dashboard is running.

**Bonus**: the same device also speaks the native **Android Auto Wireless**
protocol — pair your phone over Bluetooth and Google Maps / Spotify /
Cycleway projects onto the same screen. No phone app required.

**Firmware 1.4.14 / VESC Display Bridge 0.3.88:** release artifacts live in
[release/](release/) and detailed history in [CHANGELOG.md](CHANGELOG.md).
**ESP32-S3 support is temporarily paused**; its sources and explicit developer
build remain available.

Waveshare and the JC4880P443C each have separate P4 v1.x (`waveshare`,
`jc4880`) and v3.x / v3.2 (`waveshare-rev3`, `jc4880-rev3`) images. The app
selects the image using the board's reported profile.
See [v3.2 recovery instructions](docs/esp32p4-rev3.md).
The Twin Arc white-screen freeze is fixed and verified on hardware in 1.3.42;
the new dashboards and the JK-BMS path still need validation on a real vehicle,
and the limitations below remain.

## Hardware validation and remaining limitations

Navigation was tested through a **Samsung phone and a JC4880 over real BLE**.
On matching instrumented route intervals, map updates rose from **4.7 to 6.7/s**;
backward camera steps fell from **11/180 to 0/182**. Simulated arrival and a
head-unit restart/reconnect passed. See the [phone test report](docs/navigation-phone-test-report.md)
for inputs, measurements and limits. This is not an LCD refresh-rate, vehicle
or overnight endurance test.

- The live overnight replay stopped after three Bluetooth timeouts.
- Simulated arrival now publishes zero speed. Position prediction is bounded
  to 1.5 seconds, but repeated VIEW messages can still hide stale GPS input
  from the activity caption.
- The CAN/NUS bridge changes need hardware verification. The earlier S3 CAN
  investigation saw no acknowledged frames despite checking wiring, termination,
  bitrate and controller ID; do not assume that board communicates with a VESC.
- Other board profiles, the newer dashboards and the JK-BMS path still need
  vehicle validation. The earlier Twin Arc white-screen fix was verified on a
  Waveshare bench board.

See [release notes](release/README.md) for the exact validation scope and
[the changelog](CHANGELOG.md) for the changes.

![VESC dashboard — battery, speed, voltage, odometer, motor / controller temps](docs/images/hero.jpg)

> 🎬 Short ride demo: [`docs/demo.mp4`](docs/demo.mp4) · [`docs/demo-2.mp4`](docs/demo-2.mp4) · [`docs/demo-3.mp4`](docs/demo-3.mp4)

---

## ✨ Features

### 🛴 Primary — VESC dashboard
- **Live CAN telemetry**: battery %, speed, voltage, current draw, motor
  and FET temperatures, odometer, trip, range estimate, cruise indicator.
- **Five dashboard themes** — **Cockpit**, **Classic Max**, **Cockpit
  (Amber)**, **Twin Arc** and **SPS HUD** (motorsport 800×480 HUD with
  Orbitron typography and single/dual-motor telemetry columns); the three wide
  layouts use the full 800×480 canvas. Switch live in *Settings → Display*.
  The square S3 panel keeps Cockpit and Classic Max.

![SPS HUD — motorsport 800×480 dashboard theme](docs/images/ui/dashboard-sps-hud.png)
- **JK-BMS battery source** — a Jikong pack over BLE supplies SOC, remaining Ah
  and range (*Settings → Bike → Battery Calculation → `JK-BMS (BLE)`*). Tap the
  battery percentage for live pack state, cells, temperatures and pairing; an
  offline pack reads `N/A` instead of a controller estimate.
- **Trip tracking** — on-screen trip statistics window (distance, Wh,
  efficiency, charts) + a **Reset trip** button, backed by a raw circular
  trip log on a dedicated `triplog` flash partition that survives reboots.
- **On-device VESC Tool config menu** — read / write the controller's motor
  and app config straight from the dashboard screen, run FOC detection, keep
  config / trip backups — no laptop required. Parameter tables are
  code-generated from the VESC Tool XML.
- **BLE NUS bridge** — VESC Tool over Bluetooth Low Energy talks straight
  to the controller through this dashboard, no extra adapter needed.
- **Settings UI** on the device: CAN bitrate, controller ID, persisted
  units / preferences, in-PSRAM ring buffer log viewer, and an odometer
  editor (the lifetime total is kept on the display and checkpointed every
  10 s, so a key-off never loses the end of a ride).
- **HTTP OTA** with on-screen progress (`scripts/ota_push.sh`).

### 📺 Bonus — Wireless Android Auto
- Native **Android Auto Wireless** projection on the same 800×480 panel —
  no `Wireless Helper` APK, no developer-mode tricks. Tap **Pair** once to
  pair over Classic BT, then connect via **Connect** (or enable auto-reconnect).
- **ESP32-P4**: H.264 video decode via `esp_h264` (SW decoder) + PPA-accelerated
  YUV420 → RGB565 shuffle (~10–15 fps).
- **Raspberry Pi 3B+ / 3A+ / 3B**: hardware **VideoCore IV H.264** decode
  (`h264_v4l2m2m`), **5 GHz SoftAP** (`ch 36` with 2.4 GHz fallback),
  **2-finger multi-touch** (pinch-to-zoom in Google Maps / Waze), and a
  **top-edge swipe-down exit bar** (`Dashboard` / `Disconnect AA`).
- Touch input forwarded to the phone + live VESC HUD strip overlaid on AA video.
- UI beeps / click feedback (System audio channel — required by Gearhead).

![Android Auto Cycleway navigation projected on the same screen](docs/images/aa-bonus.jpg)

### 🧭 Bonus — 3D navigator without Android Auto
- **VESC Display Navigator** (Cycleway) pushes **vector/raster map tiles,
  position, route and the next manoeuvre over BLE**, and the head unit renders
  a **3D tilted perspective map** with glowing neon route, checkered destination
  flag and Orbitron glass HUD — with the phone in a pocket.
- **Three map styles (`STYLE` button)** — **Classic**, **Neon** and
  **Roadster** (PopkaMaps).
- **Persistent vector tile cache**: `NVT1` vector tiles are cached in RAM (up to
  512 slots on Raspberry Pi) and on disk (`/vescfs/navtiles` or microSD), synced
  via `OP_TILE_CHECK` so revisited areas load instantly without re-downloading.
- Destination can be picked on the panel — tap the map, or type an address
  with the on-screen keyboard and let the phone answer from its offline
  index.
- **Maps follow the rider.** See
  [`docs/navigator-offline-maps.md`](docs/navigator-offline-maps.md).

![3D Navigator — Neon perspective view with glowing route and Orbitron HUD](docs/images/ui/navigator-neon.png)

### 📱 Companion apps (optional)
- **VESC Display Bridge** ([`flutter-application/`](flutter-application/)) —
  Flutter app over BLE (independent of Android Auto): notifications & media
  metadata / album art, `HH:MM` wall clock, WiFi / BLE / USB firmware updates,
  device file manager (`/vescfs` + microSD) and crash-report viewer.
- **VESC Display Navigator** (Cycleway) — offline maps, routing and BLE map
  streaming for the on-device 3D navigator.

### 🗂️ On-device file browser + boot splash
- **File browser** on the head unit itself (*Settings → Files*) — touch-driven,
  browses `/vescfs` (internal) and `/sdcard` (microSD): folders, sizes, image
  preview, rename / move / delete.
- **Boot splash** — drop an animated `splash.gif` into `/vescfs` and it plays
  full-screen during boot, then hands off to the dashboard. Absent → normal boot.

### 📦 Under the hood
- **Embedded co-firmwares**: ESP32-C6 (`esp-hosted` WiFi slave) and the
  D1 Mini Bluetooth agent are bundled inside the main binary and auto-flashed
  over SDIO / UART on version mismatch.
- **Dual-OTA** layout in 32 MB flash (both slots below the 16 MB boundary),
  plus a dedicated ~12 MB `triplog` partition above it for the raw trip log.

---

## 🔧 Hardware

| Part | Used for | Notes |
|---|---|---|
| **Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3** | always | [Shop](https://www.waveshare.com/esp32-p4-wifi6-touch-lcd-4.3.htm). Main brain — ESP32-P4 + on-board ESP32-C6 WiFi, 800×480 ST7701 MIPI-DSI, GT911 touch. |
| **Guition JC4880P443C** | alternative to the above | Same 800×480 picture on a 16 MB board; pick it with `scripts/build_board.sh jc4880` (`jc4880-rev3` on P4 v3.x / v3.2 silicon). Its OTA slot is 5 MB, so watch the image size. |
| **Raspberry Pi 3B+ / 3A+ / 3B** + 800×480 DSI + MCP2515 CAN | alternative (Linux, HW H.264 AA) | Full Buildroot Linux AArch64 port: hardware VideoCore IV H.264 Android Auto Wireless (5 GHz SoftAP on 3B+/3A+, 2-finger multitouch, top-swipe exit bar), SocketCAN + USB + BLE VESC, BlueZ BLE Central/Peripheral, A/B OTA. See [`rpi3a/README.md`](rpi3a/README.md). |
| **Waveshare ESP32-S3-Touch-LCD-4** | alternative, dashboard only | Square 480×480 panel on an ESP32-S3: dashboard, VESC, BLE, PAS, trip stats and the navigator, but **no Android Auto** — that needs the P4's video path and the external BT agent. Build with `scripts/build_board.sh s3touch4`; see [`docs/board_s3touch4.md`](docs/board_s3touch4.md). Check the board revision before flashing — the wrong one gives a black screen. |
| **VESC controller with CAN out** | VESC dashboard | Any rev with CAN. This is the whole point. |
| **TJA1051 CAN transceiver** (prefer `T/3`) | VESC dashboard | 5V → 3.3V CAN level translation |
| **DC-DC step-down 12V → 5V** (≥1 A) | VESC dashboard | Power from VESC / vehicle battery |
| **ESP32-WROOM-32 module** (or any dev board with one) | Android Auto bonus | A bare WROOM-32 module soldered to the P4 board works fine — flip `BT_AGENT_OTA_ENABLED=y` in `idf.py menuconfig` and the P4 flashes it itself over the UART + RST/BOOT lines, no USB-to-serial needed. A D1 Mini ESP32 (or any USB-C ESP32 dev board with Classic BT) works too if you'd rather flash it directly. ESP32-P4 / C6 don't have BT Classic. ~$2–3. |
| Jumper wires, USB-C cables | always | |

If you don't care about Android Auto, you can drop the WROOM entirely —
the dashboard works standalone. With nothing connected on UART and
`BT_AGENT_OTA_ENABLED` left at its default `n`, the P4 silently no-ops
the BT path on every boot.

---

## 🔌 Wiring

<!-- TODO: close-up photo of the J3 header with VESC + D1 Mini wired in -->

**Pinout depends on the board.** The diagrams below are drawn for the
**Waveshare 4.3"** (the default board). For the **Guition JC4880P443C** take the
numbers from the JC4880 column; power, signal directions and the CAN RX divider
are the same on both boards.

| Signal | Waveshare 4.3" | JC4880P443C |
|---|---|---|
| CAN TX → transceiver TXD | GPIO 48 | GPIO 51 |
| CAN RX ← transceiver RXD | GPIO 47 | GPIO 52 |
| BT agent: P4 TX → WROOM RX | GPIO 22 | GPIO 33 |
| BT agent: P4 RX ← WROOM TX | GPIO 21 | GPIO 31 |
| BT agent RST → WROOM EN | GPIO 24 | GPIO 30 |
| BT agent IO0 → WROOM GPIO 0 | GPIO 25 | GPIO 29 |

### 1. Power chain

```text
 12 V battery        ┌────────────┐       ┌──────────────────┐        ┌────────────┐
 (VESC bus)  ───────▶│   DC-DC    │──────▶│  ESP32-P4 board  │───────▶│ WROOM 3V3  │
              +12 V  │ 12 V → 5 V │ +5 V  │  USB-C / 5V pin  │  3V3   │ (optional) │
                     │   ≥ 1 A    │       │  (on-board LDO)  │  (J3)  └────────────┘
                     └────────────┘       └──────────────────┘
```

> ⚠️ If you wire up a D1 Mini for the AA bonus, **power it from the P4's
> 3V3 rail, not from 5V**. The D1 Mini's on-board AMS1117 will burn the
> extra volt as heat for no reason — the P4 board already gives you clean
> 3.3 V on the J3 header.

### 2. VESC CAN bus (primary)

```text
  ESP32-P4                        TJA1051 (prefer T/3)        CAN bus
 ┌─────────────────┐            ┌───────────────┐
 │                 │            │               │
 │ GPIO 48 (TX) ───┼───────────▶│ TXD           │           ┌─────────────┐
 │                 │            │               │           │             │
 │ GPIO 47 (RX) ◀──┼─┬─[1.8kΩ]──┤ RXD      CANH ├─────┬─────┤ CANH        │
 │                 │ │          │               │  [120 Ω]  │    VESC     │
 │                 │[3.3kΩ]     │          CANL ├─────┴─────┤ CANL        │
 │                 │ │          │               │           │             │
 │            GND ─┼─┴──────────┤ GND           │           └─────────────┘
 │                 │            │               │
 │             5V ─┼───────────▶│ VCC           │
 └─────────────────┘            └───────────────┘
```

Pin direction is from the MCU's perspective (NXP convention): on the
TJA1051, **TXD is an input** (MCU drives it), **RXD is an output**
(transceiver drives the MCU).

- **Divider values on RXD**: 1.8 kΩ (series) + 3.3 kΩ (to GND) — or 10 kΩ + 18 kΩ.
  The TJA1051 runs off 5 V, so its RXD swings to 5 V — the divider brings it
  down to a P4-safe 3.3 V. TXD needs nothing: 3.3 V from the P4 drives it fine.
- **120 Ω terminator** across CANH ↔ CANL is **required** — a CAN bus without
  termination works flaky or not at all. Most TJA1051 breakout modules already
  have it soldered on board (look for a resistor marked `121` between the CANH
  and CANL terminals, or measure CANH↔CANL with the module unpowered: ~120 Ω =
  present, open = missing). If your module doesn't have it, **solder a 120 Ω
  resistor across CANH ↔ CANL** as shown in the diagram.
- **TJA1051 vs TJA1051T/3**: if you can choose, get the **T/3** variant — it
  has a dedicated `VIO` pin you can tie to 3.3 V and you can skip the divider
  entirely on RXD.
- Default CAN bitrate is **500 kbps**, controller ID **2** — both configurable
  in `idf.py menuconfig` under *VESC CAN* (`VESC_CAN_SPEED_KBPS`,
  `VESC_CAN_CONTROLLER_ID`).

#### Dual-motor (two-head) boards

Dual ESCs (Flipsky Dual, Spintend UBOX, MakerX dual, …) are **two VESC nodes on
one CAN bus**, each with its own controller ID. To use both heads:

1. In **Settings → Second head**, turn the toggle on and set **Second head ID**
   to the second controller's CAN ID (the primary is the usual *Target VESC ID*).
2. On **both** heads, in VESC Tool enable **App → General → Send status over CAN**
   with status messages **1–5** at **50 Hz** (the default rate when enabled), and
   give the two heads **distinct CAN IDs** (e.g. 0 and 1).

The 50 Hz status rate is required, not optional: the master VESC only folds a
peer into its combined totals while that peer's CAN status is **< 100 ms old**,
and the dashboard reads the second head's temperatures from those same status
frames. At a low status rate the combined Ah/Wh/power readout flickers.

What you get on a dual board:

- **Temperatures** show both heads as `h1/h2` (e.g. `34/37`); falls back to a
  single value if the second head's status isn't seen.
- **Battery / Ah / Wh / power** are the **combined** totals of both motors — the
  master VESC sums them itself (we just read its *setup* values), so no extra
  CAN polling is added.
- **Speed, distance and voltage** are taken from the primary head.
- **ESC NOT CONNECTED** shows if *either* head goes silent.
- The **VESC config menu** gains a **Head 1 / Head 2** selector so you can read
  and write each head's MCCONF/APPCONF independently.

### 3. D1 Mini ESP32 ↔ P4 (only for the AA bonus)

The P4 board exposes a `J3` header on the bottom edge with the free expansion
pins. The USB-C debug console (GPIO 37/38) stays usable while this is wired up.

```text
  ESP32-P4 (J3 header)             ESP32-WROOM-32 / D1 Mini
 ┌─────────────────────┐          ┌─────────────────────────┐
 │ GPIO 22 (UART1 TX) ─┼─────────▶│ GPIO 3 (RX0)            │
 │ GPIO 21 (UART1 RX) ◀┼──────────┤ GPIO 1 (TX0)            │
 │ GPIO 24 ────────────┼─────────▶│ EN     — chip reset     │
 │ GPIO 25 ────────────┼─────────▶│ GPIO 0 — boot select    │
 │ 3V3 (out) ──────────┼─────────▶│ 3V3    — power in       │
 │ GND ────────────────┼──────────┤ GND                     │
 └─────────────────────┘          └─────────────────────────┘
```

`EN` / `GPIO 0` are the standard ESP32 reset + boot-mode pins — same combo
the `esp_serial_flasher` uses on any ESP32 chip; on D1 Mini dev boards
they're already broken out to the `EN` and `D3` (= GPIO 0) headers
respectively.

The RST/BOOT lines let the main P4 firmware automatically re-flash the BT
agent over UART when their versions diverge — you only ever flash the D1 Mini
manually once.

---

## 🚀 Build & Flash

**ESP32-P4 v3.x / v3.2:** use the separate `*-rev3` profile — `waveshare-rev3`
for the Waveshare 4.3", `jc4880-rev3` for the Guition JC4880P443C:
`scripts\build_board.bat jc4880-rev3 build` (Windows) or
`scripts/build_board.sh waveshare-rev3 build` (Linux/macOS).
A v1.x image cannot run on v3.x silicon and vice versa.
Do not use `--force`. See [recovery and esptool requirements](docs/esp32p4-rev3.md).

### Prerequisites

- **ESP-IDF v5.5.6** (the 5.5 branch with P4 v3.2 fixes).
- Install both targets — `esp32p4` is mandatory, `esp32` only if you want
  the Android Auto bonus.

```bash
git clone --recursive https://github.com/espressif/esp-idf.git
cd esp-idf && ./install.sh esp32,esp32p4
. ./export.sh
```

### 1. Main firmware — ESP32-P4 (dashboard + AA)

```bash
cd esp32p4-android-auto
idf.py set-target esp32p4
idf.py -p /dev/cu.usbmodem* flash monitor
```

A plain `idf.py` build targets the **Waveshare 4.3"** board (the default).

> The ESP32-C6 WiFi co-firmware (`network_adapter.bin`) is bundled into the
> main binary via `EMBED_FILES` and pushed to the C6 over SDIO on boot when
> versions don't match — you don't flash the C6 separately.

#### Multiple boards

The firmware supports more than one board — and not all of them are ESP32-P4.
Pick the board with `scripts/build_board.sh <board> <idf.py args…>`, which uses
a per-board build directory and layers the matching
`sdkconfig.defaults.<board>` overlay:

| Board | Slug | Chip | Panel | Flash | Notes |
|---|---|---|---|---|---|
| Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 (P4 v1.x) | `waveshare` | ESP32-P4 | 800×480 | 32 MB | default (also what plain `idf.py` builds) |
| Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 (P4 v3.x / v3.2) | `waveshare-rev3` | ESP32-P4 | 800×480 | 32 MB | separate silicon profile, see [docs/esp32p4-rev3.md](docs/esp32p4-rev3.md) |
| Guition JC4880P443C_I_W (P4 v1.x) | `jc4880` | ESP32-P4 | 800×480 | 16 MB | ST7701S, smaller partition table (`partitions_16mb.csv`) |
| Guition JC4880P443C_I_W (P4 v3.x / v3.2) | `jc4880-rev3` | ESP32-P4 | 800×480 | 16 MB | v1.x image is incompatible; same 16 MB layout |
| Waveshare ESP32-S3-Touch-LCD-4 | `s3touch4` | ESP32-S3 | 480×480 | 16 MB | **VESC dashboard only, no Android Auto** — see [docs/board_s3touch4.md](docs/board_s3touch4.md) |

```bash
scripts/build_board.sh                              # build firmware for ALL boards
scripts/build_board.sh waveshare flash monitor
scripts/build_board.sh jc4880 -p /dev/cu.usbmodem* flash monitor
scripts/build_board.sh jc4880-rev3 -p /dev/cu.usbmodem* flash monitor
scripts/build_board.sh s3touch4 -p /dev/cu.usbmodem* flash monitor
```

Run with no board (or `all`) to build every board's image in one go.

What differs between the two P4 boards (everything else — WiFi/SDIO→C6, touch
I2C, SD, most of the I2S bus — is shared): MIPI-DSI panel timing + vendor init,
LCD backlight/reset pins, the BT-agent UART pins, the CAN RX/TX pins, flash
size and the partition table. The board is chosen by the Kconfig `BOARD_MODEL`
choice (`CONFIG_BOARD_WAVESHARE_43` / `CONFIG_BOARD_JC4880P443C` /
`CONFIG_BOARD_S3_TOUCH_LCD_4`); see the `#if CONFIG_BOARD_JC4880P443C`
branches in the BSP and `main/bt_link.h`.

The ESP32-S3 board is a bigger step sideways: its Wi-Fi and BLE are on the
chip itself (no ESP32-C6), its panel is a square 480×480 RGB one, and it has
no PPA blitter, no hardware JPEG and no external BT agent — so the whole
Android Auto side is compiled out (`CONFIG_AA_ENABLE`, ESP32-P4 only) and what
remains is the dashboard with CAN, BLE, pedal assist, trip history, the web UI
and OTA. It has its own 480×480 GUI Guider project (`Super_VESC_Display_480/`)
and its own BSP; `scripts/build_board.sh` switches `IDF_TARGET` for it.

The pins you actually wire (CAN transceiver and BT agent) are in the table under
**🔌 Wiring** above. JC4880's internal panel pins (LCD backlight `23`, reset `5`)
are set in the BSP — you don't solder those.
The 16 MB layout fits two 5 MB OTA slots + 1 MB storage + ~4.9 MB trip log —
the app image (~3.8 MB) has ~1.2 MB (24%) of headroom in each slot, so watch
the size as the firmware grows.

### 2. (Optional) BT agent firmware — D1 Mini ESP32

Only needed if you want the Android Auto bonus. Two ways to do it:

**A. Let the P4 flash it (best for a bare soldered WROOM).** Enable
`BT_AGENT_OTA_ENABLED=y` in `idf.py menuconfig` (under
*Project → BT Agent OTA*) and rebuild. On every boot the P4 checks the
agent's `BT-VER:` line over UART and reflashes it from the firmware blob
embedded in `components/bt_agent_fw/` if the version doesn't match. So a
bare soldered WROOM-32 comes up fully provisioned the first time you power
on. (Default is `n` — without it the BT path is a no-op even if a WROOM
is wired up.)

**B. Flash it yourself.** Plug a dev board with USB into your laptop:

```bash
cd tools/bt_agent
idf.py set-target esp32
idf.py -p /dev/cu.usbserial-* flash monitor
```

See [`tools/bt_agent/README.md`](tools/bt_agent/README.md) for the full agent
boot log walkthrough and what the SSP pairing dialogue looks like.

### 3. VESC LISP script — for cruise control + speed profiles

[`lisp/main.lisp`](lisp/main.lisp) runs on the **VESC controller** (not on
the P4). It adds cruise control via the PPM `RX` pin and three speed-profile
presets via `TX`, plus exposes the cruise state to the dashboard's LISP
poll channel — that's what drives the cruise indicator on screen.

Open *VESC Tool → VESC Packages → Lisp Scripting*, load `lisp/main.lisp`,
**Upload** → **Activate** → save to flash. See [`lisp/README.md`](lisp/README.md)
for details and how to customise the speed presets.

Without this script the dashboard still shows live telemetry — only the
cruise indicator and profile-switch beeps are lost.

### 4. OTA updates after the first flash

Once the head unit is on its SoftAP (default IP `192.168.4.1`), push new
firmware over HTTP from any laptop joined to the same AP:

```bash
scripts/ota_push.sh 192.168.4.1
```

You'll see a progress bar on the device screen, then it reboots into the new
slot.

---

## 📱 Using it

### Dashboard mode (default)

Power up. The dashboard comes up immediately on the screen showing whatever
the VESC is reporting over CAN — battery, speed, temps, etc. Pick a dashboard
theme in *Settings → Display*, and tap the battery percentage for the JK-BMS
pack screen. Transport, CAN bus speed, controller ID, device scanning and the
CAN debug analyzer live in **Settings → Connection → VESC link**.

While the dashboard is running, **VESC Tool can connect over Bluetooth LE**
(NUS bridge) just like to any other VESC adapter.

📖 **[Screen-by-screen guide](docs/ui-guide.md)** — all five dashboard themes
(including SPS HUD), the JK-BMS pack screen and every menu, each with a fresh
screenshot and what its controls do ([по-русски](docs/ui-guide.ru.md)).

### Switching between modes

**Three-finger tap** (any three fingers on the screen for ~100 ms) toggles
between the **VESC dashboard** and the **Android Auto projection**. The
gesture works in either direction, in both modes, and only fires once per
gesture — your fingers have to lift before it can fire again, so it won't
leak through to the phone as a stray touch.

### Android Auto bonus (after flashing the BT agent)

1. The screen also shows **"Waiting for phone"** in a corner with the SoftAP
   SSID / IP.
2. On the phone: *Settings → Bluetooth → Pair new device → **ESP32-P4 AA***.
3. Accept the SSP pairing prompt.
4. The phone joins the head unit's WiFi automatically and launches Android
   Auto. The screen flips to AA projection; the VESC dashboard runs on as
   an overlay (battery %, speed) on top of the AA video.

After the first pairing the head unit remembers the phone, and every
subsequent power-on auto-reconnects without prompts.

### Companion app (notifications, media, clock, WiFi / BLE / USB flashing)

Optional Android app in [`flutter-application/`](flutter-application/). Build
and install:

```bash
cd flutter-application
flutter build apk --release
adb install -r build/app/outputs/flutter-apk/app-release.apk
```

- **Pair**: open the app → it scans for the head unit over BLE → tap to
  connect. Auto-reconnects after that.
- **Notifications / media**: grant the notification-access permission when
  prompted; phone notifications + now-playing info appear on the dashboard.
  The dashboard clock starts showing `HH:MM` once the app is connected.
- **Update firmware over WiFi**: *Home → Update head unit firmware*. The app
  reads the SoftAP credentials over BLE (or you scan / type them), joins that
  WiFi and uploads the firmware bundled in the APK. The head unit verifies and
  reboots onto the new version — keep it powered throughout. The bundled image
  is staged from `build/` by [`scripts/stage_firmware_asset.sh`](scripts/stage_firmware_asset.sh).
- **Update firmware over USB**: the same screen has a *USB cable* method. With
  a USB-C OTG adapter the phone talks to the head unit's USB port (native
  USB-Serial/JTAG) or UART port (CH343) using the ESP ROM loader protocol, so it
  works even when the firmware no longer boots. It flashes either the image
  bundled in the APK (a full recovery image: bootloader + partition table + app)
  or any `.bin` you pick: a merged image is written at 0x0, an application-only
  image at the offset you enter (0x20000 by default on this project's P4
  boards). The chip and P4 silicon revision (v1.x/v3.x) are checked before the
  first erase and the flash is MD5-verified afterwards. Use a data cable and
  make sure the board is powered — a powered USB hub is advisable. CH343 is
  supported by the vendored/patched `usb_serial` plugin in
  [`flutter-application/packages/usb_serial`](flutter-application/packages/usb_serial).
  Step-by-step instructions and troubleshooting:
  [`docs/usb-flashing.md`](docs/usb-flashing.md).

### Device files & boot splash GIF

Two ways to manage files on the head unit:

- **On device**: *Settings → Files* — a touch file browser over `/vescfs`
  (internal storage) and `/sdcard` (microSD if inserted). Browse, preview
  images, rename / move / delete.
- **From the phone**: *Home → Device files* (shown when connected to firmware
  that supports it) — list folders, download to the phone, upload from the
  phone, rename, delete, mkdir.
- **From a browser**: `http://android-auto.local/files` (or the SoftAP gateway
  IP) — the same browse / preview / upload / rename / move / delete over both
  drives.

### Web LISP editor

`http://android-auto.local/lisp` — a full LispBM editor for the script running
on the VESC, from any browser on the same network (the phone joins the head
unit's SoftAP anyway):

- syntax highlighting, line numbers, rainbow + matching parens, find/replace,
  block indent, auto-close;
- a linter for the mistakes that cost the most time here: paren balance,
  unterminated strings, `@const-start` / `@const-end` pairing, defuns left
  outside the const block, and threads started before the function they run
  is defined;
- the on-device script library (`/vescfs/lisp` and microSD) with open, save,
  rename / move, delete, mkdir and upload;
- **Read VESC** / **Upload** / **Upload + Run** / **Start** / **Stop** over CAN
  with a progress bar (the transfer runs asynchronously, so the rest of the
  server stays responsive);
- a live console of the script's `(print ...)` output, plus a REPL line for
  evaluating an expression without reflashing the script;
- LISP stats (CPU / heap / memory / stack and exported variables), polled only
  while that tab is open.

Turn it off with `CONFIG_LISP_HTTP_ENABLED=n` (costs ~15 KiB of flash).
`scripts/lisp_web_mock.py` serves the same page against a fake device, for
working on the editor without a board.

**Set a startup GIF**: upload an animated GIF to `/vescfs` via *Device files*
and name it **`splash.gif`** (upload it already named that, or rename it after
upload). On the next boot it plays full-screen, then the dashboard takes over.
Keep it small — `/vescfs` is ~4 MB on the Waveshare board, ~1 MB on jc4880.

---

## 🗺️ Roadmap / Status

| Area | Status | Notes |
|---|---|---|
| VESC RT data over CAN | ✅ | Battery %, speed, voltage, current, temps, odometer |
| Trip statistics window + persistent trip log | ✅ | Per-trip metrics / charts + Reset trip; raw circular log on the `triplog` partition |
| On-device VESC Tool config menu + FOC detection | ✅ | Read / write controller config from the screen; param tables generated from the VESC Tool XML |
| VESC LISP poll | ✅ | Cruise indicator + custom stats (requires [`lisp/main.lisp`](lisp/main.lisp) on the controller) |
| BLE NUS bridge (VESC Tool over BLE) | ✅ | Works concurrently with AA |
| Companion app — notifications / media / clock bridge | ✅ | Flutter `aa_bridge` over BLE |
| Companion app — firmware update over WiFi / BLE / USB | ✅ | Bundled image POSTed to the SoftAP OTA endpoint, streamed over the BLE link, or written to the chip's flash from the phone's USB host port (ROM loader protocol) |
| On-device file browser (`/vescfs` + microSD) | ✅ | Touch UI in *Settings → Files*; image preview, rename / move / delete |
| Companion app — file manager over BLE | ✅ | Browse / download / upload / rename / delete the head unit's storage from the phone |
| Boot splash GIF | ✅ | Animated `/vescfs/splash.gif` shown during boot (upload via the app's file manager) |
| Settings UI + PSRAM log viewer | ✅ | Logs survive resets, viewable on device |
| HTTP OTA + on-screen progress | ✅ | `scripts/ota_push.sh` |
| (Bonus) AA Wireless video (H.264) | ✅ | Native 800×480: SW decode (~10–15 fps) on ESP32-P4; HW VideoCore IV (`h264_v4l2m2m`) + 5 GHz SoftAP on Raspberry Pi |
| (Bonus) Touch input & exit controls | ✅ | GT911 / `evdev` → AA `TouchEvent`; 2-finger multitouch (pinch-to-zoom) & top-swipe exit bar (`Dashboard` / `Disconnect AA`) on Raspberry Pi |
| (Bonus) 3D Navigator + NVT1 disk cache | ✅ | Tilted 3D camera, Classic/Neon/Roadster styles, persistent `/vescfs/navtiles` cache + `OP_TILE_CHECK` sync |
| Raspberry Pi 3B+ / 3A+ / 3B port | ✅ | Buildroot AArch64 Linux, SocketCAN watchdog, BlueZ GATT server/central, Wi-Fi Client (Debug), A/B OTA ([`rpi3a/README.md`](rpi3a/README.md)) |
| (Bonus) System audio channel | ✅ | UI beeps; required by Gearhead to project at all |
| (Bonus) Auto-reconnect to last phone | ✅ | Bonded list in NVS on the BT agent |
| Media / Speech audio channels | 🟡 | Dropped on purpose — no audio sink |
| Pure BT Classic on P4 (no D1 Mini) | ❌ | Not possible — ESP32-P4 has no BT Classic radio |

---

## 🖨️ 3D-printable enclosure

STL / STEP files for the cases live in [`3d-model/`](3d-model/):
- [`3d-model/esp32-p4-wifi6-waveshare/`](3d-model/esp32-p4-wifi6-waveshare/) — Waveshare ESP32-P4 4.3"
- [`3d-model/esp32-p4-wifi6-guiton-800x480/`](3d-model/esp32-p4-wifi6-guiton-800x480/) — Guition JC4880P443C 4.3"
- [`3d-model/rpi-5inch/`](3d-model/rpi-5inch/) — Raspberry Pi 3B+/3A+ with 5" 800×480 DSI display

<!-- TODO: render or photo of the printed enclosure -->

---

## 📁 Repository layout

```
.
├── main/                       # ESP32-P4 firmware — VESC, UI, AA stack, OTA, BLE
├── components/
│   ├── pal/                    # Platform Abstraction Layer shared by ESP32-P4 and Raspberry Pi Linux
│   ├── esp32_p4_wifi6_touch_lcd_4_3/  # Waveshare BSP (LVGL, ST7701 DSI, GT911 touch)
│   ├── vesc_can/               # CAN driver for VESC (RT data + LISP poll)
│   ├── vesc_ui/                # Dashboard UI — thin wrapper; real UI source is globbed from Super_VESC_Display/{generated,custom}/
│   ├── vesc_config/            # On-device VESC Tool config menu (param tables from XML, FOC detection)
│   ├── trip_log/               # Raw circular trip log on the dedicated triplog partition
│   ├── dev_settings/           # Settings screen + persisted prefs
│   ├── log_capture/            # PSRAM ring-buffer logger
│   ├── bt_agent_fw/            # Embeddable bt_agent firmware blob (AA bonus)
│   ├── c6_ota_partition/       # Embedded ESP32-C6 firmware (network_adapter.bin)
│   └── qr_info/                # QR code with WiFi creds for the phone
├── Super_VESC_Display/         # NXP GUI Guider project — the dashboard UI source (generated/ + custom/), compiled into the firmware via vesc_ui
├── rpi3a/                      # Raspberry Pi 3B+ / 3A+ / 3B Buildroot Linux port (HW H.264 AA, SocketCAN, BlueZ, OTA)
├── tools/
│   ├── bt_agent/               # D1 Mini ESP32 firmware (Classic BT + SPP)
│   ├── c6_slave_fw/            # Sources of the bundled C6 firmware (gitignored, see CLAUDE.md)
│   └── c6_ota_flasher/         # Standalone fallback C6 flasher
├── scripts/                    # capture.sh (Wireshark), ota_push.sh, extract_yuv.py, release.sh
├── lisp/                       # VESC LISP script (cruise + speed profiles) — runs on the VESC, not the P4
├── 3d-model/                   # STL / STEP files for the printed enclosure
├── release/                    # Versioned release artifacts (P4 .bin + companion .apk)
├── docs/images/                # Photos / screenshots used by this README
├── research/                   # Reference upstream sources (gitignored)
├── partitions.csv              # Dual-OTA layout (both slots below 16 MB) + triplog partition
├── CLAUDE.md                   # Original architecture notes / design history
└── README.md
```

---

## 🙏 Credits & references

- The **[VESC project](https://vesc-project.com/)** by *Benjamin Vedder* —
  the open-source motor controller this dashboard is built around.
- [**aasdk**](https://github.com/f1xpl/aasdk) and [**openauto**](https://github.com/f1xpl/openauto) by *f1xpl* — the AA Wireless protocol reference for the bonus mode.
- [**headunit-revived**](https://github.com/andreknieriem/headunit-revived) by *andreknieriem* — wireless-mode reference.
- [**esp-h264**](https://github.com/espressif/esp-h264) and [**esp-hosted**](https://github.com/espressif/esp-hosted) by *Espressif*.
- [**Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 wiki**](https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-4.3) — board BSP and example code.

---

## 📜 License

Released under the **GNU General Public License v3.0** — see [`LICENSE`](LICENSE).
