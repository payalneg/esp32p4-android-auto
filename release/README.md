# Firmware 1.3.56 / Android app 0.3.69

ESP-IDF 5.5.6; Flutter 3.29.3 / Dart 3.7.2; Android build 133, compile SDK 36.
The APK includes the three P4 OTA images below. S3 remains paused and is not
included in this release or the app bundle.

## Changes

This release collects three firmware drops — 1.3.54 (maps), 1.3.55 (VESC Tool)
and 1.3.56 (USB flashing, Wi-Fi debug) — since the last published one, 1.3.53.

### Flash the head unit from the phone over USB, and have it write

- The firmware screen has a third method next to Wi-Fi and Bluetooth: **USB
  cable**. The phone acts as a USB host and speaks the ESP ROM loader protocol
  to the head unit — the native USB-Serial/JTAG port or the CH343 UART bridge —
  so a unit whose firmware no longer boots can be revived without a PC.
- The USB path had never been exercised against a real board; it answered
  `reason 0x5` then `reason 0x6` on `FLASH_BEGIN` and never wrote a byte. Five
  defects were needed to make it work: the ROM takes **1 KB** blocks, not the
  stub's 16 KB; `SPI_SET_PARAMS` was missing, so the ROM thought the flash had
  size 0 and the erase died in 2 ms; the flash chip was never reset (0x66/0x99
  through the SPI `USR_COMMAND` path, plus a 0x9F id read); 921600 Bd does not
  survive USB-OTG + CH343 (460800 does); and a failed attempt leaked its baud
  rate, so `connect()` now tries 115200 / 460800 / 921600 and also recovers a
  unit left mid-write.
- `FLASH_END` only *asks* the ROM to reboot and USB-Serial/JTAG often ignores
  it, which is why a flash "worked but never restarted" — an EN pulse follows
  it. Every phase goes to logcat (`adb logcat -s flutter | grep usbflash`).
- The image bundled in the APK is written as a **full recovery image**
  (bootloader at 0x2000 + partition table at 0x8000 + app at 0x20000), with an
  **Application only** switch that writes just the app partition (and clears the
  OTA boot selector) while keeping NVS/settings. To keep the APK small only the
  first 0x20000 bytes (the "head") are bundled; the app part is appended at flash
  time.
- Any third-party `.bin` can be picked instead. Merged images are written at
  0x0; application-only images at an editable offset (0x20000 by default). The
  image header's chip id and P4 silicon revision range (v1.x vs v3.x) are
  checked before the first erase, and the ROM's MD5 is verified afterwards.
- `usb_serial` is vendored at `flutter-application/packages/usb_serial` and
  patched for the CH343/CH343P bridge.

### Debug the head unit over Wi-Fi, with no cable attached

- A second transport for the debug commands, next to the UART/USB console:
  **TCP on port 3333** (`CONFIG_DEBUG_WIFI_BRIDGE`, off in release builds). It
  streams the log live and runs the same `screenshot` / `tap` / `swipe` /
  `uimode` / `tasks` / `lvtimers` / `navstat` set, which now lives in one file
  (`main/debug_cmds.c`) shared by both bridges.
- Reachable at `192.168.4.1:3333` from the head unit's SoftAP; the firmware logs
  that line on boot. Logs come from the existing 1 MB PSRAM ring
  (`components/log_capture`) through a new cursor-based `log_capture_read()`, and
  the client is first sent the last 32 KB — the boot log is already in there.
- Host tools: `scripts/wifi_debug.py` for the head unit, and
  `scripts/phone_wifi.py` for ADB over Wi-Fi (pair/connect/discover/status/logs)
  — the only way to watch the phone while its USB port flashes the head unit.

### VESC Tool through the display works again

- The dashboard's own polls shared one request/reply rail with the phone's
  requests, so VESC Tool's requests could queue behind them and time out; the
  bridge also waited for each answer on the NimBLE host task, stalling the stack.
  Every phone request now marks the bridge active and caps the dashboard's polls
  at 1 Hz for two seconds; requests leave from a dedicated `nus_bridge` task and
  the queue is drained on disconnect and on an NUS ownership switch.
- The reply tag matches the **echoed mask**, not only the command byte, so the
  display's own `COMM_GET_VALUES_SELECTIVE` poll can no longer claim VESC Tool's
  answer (`COMM_GET_VALUES_SELECTIVE` and `COMM_GET_VALUES` are parsed too).

### Maps and the companion app

- **Map settings** screen: voice, haptics, track-up, simulator, ride profile,
  map style, region, region offers, area radius, tile budget/cache/route limits
  and the head-unit stream; the map-data screen keeps downloads, saved maps,
  imports and the tile cache.
- **Offline navigator**: region suggestions for a fix outside every downloaded
  map (download graph + tiles, or snooze), saved maps archived per region so
  returning is a switch instead of another download, offline vector rendering
  and the app/head-unit style switch.
- **Bike battery** in the app: the head unit exposes pack SOC, voltage and
  remaining Ah on the NotifBridge battery characteristic (`…000d`); the app
  caches the last reading and shows it in the navigator's app bar.
- **Firmware-available prompt**: the app tells the head unit a new firmware
  exists over BLE and the head unit offers Update / Later / Skip on its screen.

## Validation

All three P4 images were rebuilt in this release; the version string embedded in
each image is 1.3.56. The APK was built from the app sources of 0.3.69 (build
number 133) and carries the three images plus their 0x20000-byte heads. The
merged USB images were generated from each board's `flasher_args.json`.
`release/SHA256SUMS.txt` was regenerated from the seven published artifacts.
Release builds keep the UART and Wi-Fi debug bridges off.

The USB-flashing fixes were found and closed against a real board; the VESC Tool
bridge fix is built for all three boards and validated by its code paths, so
please report whether reads, the realtime page and a configuration write all
work through the display.

## Files and hardware

| Filename profile | Hardware |
| --- | --- |
| `waveshare` | Waveshare P4 4.3, silicon v1.x |
| `waveshare-rev3` | Waveshare P4 4.3, silicon v3.x / v3.2 |
| `jc4880` | Guition JC4880P443C, P4 v1.x |

- `*-1.3.56.bin`: application image for OTA.
- `*-1.3.56-merged.bin`: complete USB image, written at **0x0**.
- `aa_bridge-0.3.69.apk`: normal companion app, with no automatic test drive
  and no embedded LLM API key. Firmware is selected by reported board profile.
- `SHA256SUMS.txt`: SHA-256 checksums of the seven binary artifacts.

For USB recovery use `flash.bat` (Windows) or `flash.command` (macOS), with
`flash.py` alongside the images. Stable esptool 4.12+ or 5.3+ is required.
Choose **waveshare-rev3** for P4 v3.2 and do not force a v1.x image onto it.
See [v3.2 recovery instructions](https://github.com/payalneg/esp32p4-android-auto/blob/v1.3.56/docs/esp32p4-rev3.md). Use the application
image for ordinary OTA updates; the merged image is the full USB recovery set.
The app's own USB path needs no PC at all — see `docs/usb-flashing.md`.

APK signing certificate SHA-256:
`9ce204fe0b7f092f9732744031f231a622f098389c0ee35c2e460d3129204845`.
Android requires the same certificate for an in-place update. No signing keys
are distributed.
