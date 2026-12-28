# Raspberry Pi 3B+ / 3A+ / 3B Port (`vesc-display`)

Full port of **Super VESC Display** (LVGL 8.3.10, 800×480) to **Raspberry Pi 3 Model B+, 3 Model A+, and 3 Model B** (`BCM2837`, AArch64, Cortex-A53) running Buildroot Linux (`6.18.x`) over MIPI DSI `/dev/fb0` + `raspberrypi-ts` (`evdev`).

## Features

- **VESC Dashboard & Tools**: All five dashboard themes (**Cockpit**, **Classic Max**, **Cockpit Amber**, **Twin Arc**, **SPS HUD**), Orbitron-styled Settings, VESC Config, Realtime telemetry, on-device + web LISP Editor (`LV_USE_LARGE_COORD`), Quick Actions drawer, Trip Statistics, and File Browser.
- **VESC Transports**:
  - **SocketCAN** (`MCP2515` on SPI0, 8 MHz / 16 MHz crystal support) with automatic bus-off / RX-stall recovery watchdog, CAN bus scanner, CAN debug analyzer, and paced multi-frame TX for reliable LISP/config uploads.
  - **USB VESC** (`/dev/ttyACM*`) and **BLE VESC** (Nordic UART Service).
- **Native Wireless Android Auto**:
  - Hardware **VideoCore IV H.264** decoding (`h264_v4l2m2m` via `/dev/video10` / `bcm2835-codec`, with multi-threaded FFmpeg SW fallback).
  - **5 GHz SoftAP** (`channel 36`) on dual-band Pi 3B+/3A+ with automatic 2.4 GHz fallback.
  - BlueZ Classic BT RFCOMM + HFP-HF SDP profile, Just-Works pairing, and dedicated **`Connect`** / **`Pair`** buttons on the AA idle screen (BR/EDR scan gating keeps the phone from being spammed while idle or in Wi-Fi Debug mode).
  - **2-finger multi-touch** (pinch-to-zoom in Google Maps / Waze), **top-edge swipe-down exit bar** (`Dashboard` / `Disconnect AA`), **3-finger tap** (`AA ↔ VESC` toggle), and bottom VESC HUD overlay.
- **BLE Peripheral & Central (BlueZ D-Bus)**:
  - GATT server: VESC Tool NUS bridge, Notification/Media/Clock Bridge (`VESC Display Bridge`), OTA info, and 3D Navigator feed.
  - GATT central: **JK-BMS** battery monitor, **PAS** cadence sensor, **BLE CSC** wheel speed sensor, and BLE VESC adapter, with fast auto-reconnect and stuck-connect recovery.
- **3D Navigator**: Tilted perspective camera, PopkaMaps styles (`Classic`, `Neon`, `Roadster`), **512 RAM tile slots**, persistent NVT1 vector tile disk cache (`/vescfs/navtiles`), `OP_TILE_CHECK` cache sync, and HTTP `/navtiles/*` endpoints.
- **Wi-Fi Client (Debug) Mode & OTA**:
  - Toggle Wi-Fi Client in *Settings → System* to join a home/hotspot network for SSH and HTTP OTA (`http://<ip>/ota`). An amber banner notes that AA Wireless is disabled while Wi-Fi Client is active; turning it off restores the AA SoftAP without a reboot.
  - HTTP + BLE OTA with A/B rollback and an 800×480 `SUPER VESC` boot splash (`S00splash`).

## Directory Structure

- `rpi3a/app/` — Linux AArch64 application (`vesc-display`):
  - `main.c` — entry point, monotonic tick, LVGL main loop
  - `rpi_fbdev.c/.h`, `rpi_video.c`, `rpi_h264_pipe.c` — `/dev/fb0` accelerated blit, VideoCore IV H.264 decode, AA video + HUD/exit-bar compositor
  - `rpi_evdev.c/.h`, `rpi_touch_bridge.c` — `evdev` multi-touch driver, 2-finger AA multitouch, top-edge exit bar swipe, 3-finger mode toggle
  - `rpi_aa_server.c/.h`, `rpi_aa_bt.c/.h`, `rpi_aa_overlay.c/.h`, `aa_stub.c/.h` — AAP TLS/TCP `:5288` server, Classic BT RFCOMM/HFP-HF + `Pair`/`Connect` gate, AA HUD & exit bar
  - `rpi_vesc.c/.h`, `rpi_backend.c` — SocketCAN + USB + BLE VESC transport, CAN watchdog, LISP/Config/Realtime/PAS/Speed/Trip backend
  - `rpi_ble_gatt.c/.h`, `rpi_ble_central.c/.h`, `rpi_ble_nav.c` — BlueZ D-Bus GATT server & central, navigator tile cache
  - `rpi_wifi_sta.c/.h`, `rpi_http.c/.h`, `rpi_ota.c/.h`, `rpi_settings.c/.h` — Wi-Fi STA/AP switching, HTTP server (`/ota`, `/files`, `/lisp`, `/navtiles/*`), A/B OTA, persisted settings
- `rpi3a/buildroot/` — Reproducible Buildroot board, kernel, overlays, and rootfs config:
  - `configs/raspberrypi3a_plus_64_defconfig` — AArch64 Cortex-A53 Buildroot defconfig
  - `board/raspberrypi3a-plus/` — `config.txt`, `cmdline.txt`, `linux.config`, `post-build.sh`, `post-image.sh`, `rootfs-overlay/` (`S00splash`, `S85rpi-wireless`, `S90vesc-display`, `hostapd-aa.conf`, `dnsmasq-aa.conf`, Wi-Fi/BT firmware)
- `rpi3a/scripts/`:
  - `build.sh` — cross-compile `vesc-display` in WSL using Buildroot's AArch64 toolchain
  - `deploy.sh` — deploy binary and init scripts to a live Pi over SSH
  - `sync_to_buildroot.sh` — sync `rpi3a/buildroot/` into `~/buildroot` in WSL
  - `build_sdcard_img.sh` — build a flashable `sdcard.img`
- [`3d-model/rpi-5inch/`](../3d-model/rpi-5inch/) — 3D-printable enclosure STEP & STL files for Raspberry Pi with a 5" 800×480 DSI display

## Quick Start (WSL Ubuntu)

```bash
# 1. Cross-compile vesc-display for AArch64
bash rpi3a/scripts/build.sh

# 2. Push OTA update to a Pi in Wi-Fi Client (Debug) mode (or over SoftAP 192.168.4.1)
curl -f --data-binary @/home/$USER/pi-vesc-display-build/bin/vesc-display http://<pi-ip>/ota

# 3. Sync Buildroot configs & overlays into ~/buildroot and build sdcard.img
bash rpi3a/scripts/sync_to_buildroot.sh
bash rpi3a/scripts/build_sdcard_img.sh
```
