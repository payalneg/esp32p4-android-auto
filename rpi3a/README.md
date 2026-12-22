# Raspberry Pi 3 Model A+ Port (`vesc-display`)

Port of **Super VESC Display** (LVGL 8.3.10, 800×480) to **Raspberry Pi 3 Model A+ (BCM2837, AArch64, Cortex-A53)** running Buildroot Linux (`6.18.66-v8`) over MIPI DSI `/dev/fb0` (32 bpp) + `raspberrypi-ts` (`evdev`).

Android Auto is currently a **stub** (`rpi3a/app/aa_stub.c`) triggered by a **3-finger hold (600 ms)** on the touchscreen (matching the ESP32-P4 gesture).

## Directory Structure

- `rpi3a/app/` — Linux AArch64 LVGL 8.3.10 application (`vesc-display`):
  - `main.c` — entry point, monotonic tick, main loop
  - `rpi_fbdev.c/.h` — `/dev/fb0` 32 bpp mmap framebuffer driver (double-buffered in RAM)
  - `rpi_evdev.c/.h` — `evdev` multitouch/single-touch driver with auto-detection of `raspberrypi-ts` and 3-finger hold gesture
  - `aa_stub.c/.h` — Android Auto stub overlay
  - `lv_conf.h` — LVGL 8.3.10 configuration (32 bpp, 1 MB heap, custom monotonic tick)
  - `Makefile` — cross-compiles `Super_VESC_Display` (all themes including SPS HUD, Settings, VESC Config, PAS, Speed, LISP, BMS, Files) with `aarch64-linux-gcc`
- `rpi3a/buildroot/` — Reproducible Buildroot board & config files (for Buildroot `033496e3b62610954466909ced2ed6f010da45e2`):
  - `configs/raspberrypi3a_plus_64_defconfig` — AArch64 Cortex-A53 defconfig with custom `linux.config`
  - `board/raspberrypi3a-plus/config.txt` — DMA DTB, mini-UART console overlay, `dwc2` peripheral mode
  - `board/raspberrypi3a-plus/cmdline.txt` — single-line kernel cmdline (`8250.nr_uarts=1`, `vt.global_cursor_default=0`)
  - `board/raspberrypi3a-plus/linux.config` — working kernel configuration (`CONFIG_USB_DWC2_PERIPHERAL=y`, `CONFIG_USB_ETH=y`, `CONFIG_USB_ETH_RNDIS=y`)
  - `board/raspberrypi3a-plus/post-build.sh` — installs `vesc-display`, `rpi-ft5406.dtbo`, disables `tty1` getty, fixes `.ssh` permissions
  - `board/raspberrypi3a-plus/post-image.sh` — compiles `pi3a-mini-uart-console.dtbo`, patches `/soc/dma-ranges` in `bcm2837-rpi-3-a-plus-sd-dma.dtb`, runs `genimage`
  - `board/raspberrypi3a-plus/rootfs-overlay/etc/init.d/S90vesc-display` — SysVinit auto-start script (mounts `configfs`, loads `raspberrypi-ts`, applies `rpi-ft5406.dtbo`, starts `/usr/bin/vesc-display`)
- `rpi3a/scripts/`:
  - `build.sh` — cross-compile `vesc-display` in WSL using Buildroot's AArch64 toolchain
  - `deploy.sh` — deploy binary, `rpi-ft5406.dtbo`, and `/etc/init.d/S90vesc-display` to live Pi (`192.168.7.2`) and start the service
  - `sync_to_buildroot.sh` — sync `rpi3a/buildroot/` into `~/buildroot` in WSL

## Quick Start (WSL Ubuntu)

```bash
# 1. Cross-compile vesc-display for AArch64
bash rpi3a/scripts/build.sh

# 2. Deploy & enable auto-start on the connected Pi 3A+ (192.168.7.2)
bash rpi3a/scripts/deploy.sh

# 3. Sync Buildroot fixes + auto-start into ~/buildroot (test new image on a spare SD card)
bash rpi3a/scripts/sync_to_buildroot.sh
```
