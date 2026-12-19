# Firmware 1.4.3 / VESC Display Bridge 0.3.77

ESP-IDF 5.5.6; Flutter 3.29.3 / Dart 3.7.2; Android build 143, compile SDK 36.
The APK carries all four P4 OTA images: `waveshare`, `waveshare-rev3`,
`jc4880` and `jc4880-rev3`. S3 remains paused and is not included in this
release or the app bundle.

The release also ships the separate **VESC Display Navigator** app
(`vesc-display-navigator-26121101.apk`, package `com.vescdisplay.navigator`,
version `2026.12.11-1-FDroid`) for offline maps, routing and streaming
navigation to the head unit over BLE.

This release collects everything published since v1.3.57 — firmware 1.3.58
through 1.4.3 and companion app 0.3.71 through 0.3.77.

> **Upgrade note (C6 coprocessor):** the first boot after flashing this
> firmware reflashes the ESP32-C6 once to raise its BLE connection limit from
> three to six links ("Don't power off"). The unit then reboots; every later
> boot skips the update. See "BLE link budget" below.
>
> **App rename:** the companion app is now **VESC Display Bridge**. Maps and
> routing live in the separate **VESC Display Navigator** app; this app keeps
> the BLE link, notifications, media, clock, bike battery, OTA/file/LISP tools
> and the Google Play edition.

## Changes in 1.4.3 and 1.4.2

### CAN bus scanner and CAN debug screen

- **Settings → Connection → VESC link** now holds the transport, target VESC
  ID, own CAN ID, bus speed, controller scanning and the CAN analyzer.
- **Scan bus** sweeps 125 / 250 / 500 / 1000 kbps and controller IDs 1–254 with
  VESC `CAN_PING`, then asks every answering node for `COMM_FW_VERSION`.
  Results show node ID, hardware name (`VESC 6 MkVI`, `VESC BMS`, ...),
  firmware version and bitrate. Tap a row to set both `Target VESC ID` and
  `Bus speed`. Pollers are suspended during the sweep and resume with fresh
  polling afterwards.
- **CAN debug** shows the live TWAI state, bus/TX/RX error counters, completed
  recoveries, failed transmissions, arbitration losses, RX misses/overruns and
  a scrolling log of the last 64 TX/RX frames (timestamp, direction, extended
  ID, DLC, raw bytes).
- 1.4.3 fixes scan timing on the 100 Hz FreeRTOS tick: every bounded wait is at
  least two ticks (ping 25 ms, firmware query 150 ms) so a valid PONG is not
  missed, and `can_scan_stop_wait()` waits a real tick instead of a rounded-down
  zero-tick delay.
- Choosing a target restarts the RT/LISP pollers and restores IO polling, so
  the dashboard no longer goes silent until the next reboot.

### Range and telemetry accuracy

- `battery_calc_get_remaining_ah()` no longer falls back to the internal Smart
  integrator in BMS mode when the pack snapshot is stale — that integrator is
  not fed in BMS mode, so the range came from a leftover value while SOC said
  "N/A". It now returns NAN.
- `compute_range_km()` rejects non-finite values and forgets its "initialized"
  latch, so "nan" can no longer reach the classic/generic dashboards and the
  next real reading recalculates immediately.
- With the ESC silent and the pack offline, range and remaining Ah now go N/A
  together with SOC; `cockpit_range`/`g_range` render N/A for non-finite values.
- In Direct mode the range estimate uses the controller's own same-session
  `battery_wh`, `watt_hours`, `watt_hours_charged` and `tachometer_abs`
  counters instead of a gauge that is not being read.

### Crash reports and coredumps

- The head unit saves `.txt` crash reports and raw `.elf` coredumps to
  `/vescfs/crashes/` in LittleFS; partitions include a 64 KB coredump ELF
  region (all P4 layouts). Settings reports whether the P4 coredump partition
  is present.
- The companion app gains a **Crash reports** card in Settings (`Reports: N ·
  coredump: yes/no`), a crash-report screen with sharing, and proactively
  offers to send saved crash dumps when a phone connects.
- The app stops clock/console timers on BLE disconnect for idle sleep, and the
  head unit's Settings system actions are folded into a single row.

## Changes in 1.4.1 — BLE link budget

Intermittent "the battery will not connect" **or** "the navigator app has no
link", never both at once: a hard link ceiling, not a flaky sensor.

- The P4 host is built for six links
  (`CONFIG_BT_NIMBLE_MAX_CONNECTIONS=6`). The **controller, however, is on the
  ESP32-C6**, whose controller-only default was **three** links — the fourth
  link was refused by the radio while the host believed it had room.
- The embedded C6 image is rebuilt from the same esp_hosted **2.12.13** with
  `CONFIG_BT_LE_MAX_CONNECTIONS=6`. Because its version string does not change,
  `main/c6_ota.c` also compares a **configuration tag** in NVS: the first boot
  after this update reflashes the C6 once, reboots, and every later boot skips
  it.
- The central arbiter keeps one connection object free for the phone and
  retries a connect that failed with `ENOMEM`/`EBUSY` every 2 s; advertising
  retries itself every 2 s, so a full pool cannot leave the unit silently
  unfindable. New debug-bridge command **`blelinks`** prints the budget.
- ESP32-S3 board (not in this release): `CONFIG_BT_CTRL_BLE_MAX_ACT=10`, same
  class of limit — the controller counts connections, the advertiser and the
  connect-initiator.

Verify after flashing: the log shows
`c6_ota: slave runs the same esp_hosted but a different configuration (want cfg tag bt6) — reflashing`,
then on the next boot `... skipping OTA`; `blelinks` reports
`pool 6 object(s)`.

## Changes in 1.3.58–1.3.60 — JK-BMS

- **Characteristic selection by UUID:** the older JK BLE module exposes a
  write-only `0xFFE2` before `0xFFE1`; the client took the first writable one,
  sent every request into the decoy and showed "Connected" with no data. It now
  picks `0xFFE1` by UUID (preferring it but never insisting if notify lives on
  another characteristic of `0xFFE0`), logs handle/UUID/properties and skips
  the decoy.
- **Honest link state:** "Connected" now requires a valid status frame; a CCCD
  write only sets "subscribed". A silence watchdog re-discovers descriptors,
  then services, then reconnects, and `0xFFE2` write rejections are visible.
- **Protocol coverage:** requests use Write Command when allowed; 320-byte
  replies (300-byte frame plus `C8` acknowledgement) are consumed correctly;
  `JK04` float frames decode; SOC/Ah/voltage/current start as NAN (`--`).
- **Diagnostics:** rejections log `BMS rejected command 0xXX (ack status
  0xYY)`, undecodable frames log the reason (rate-limited) and the first raw
  notification; device info includes the software version, and
  `tools/jkbms` gains `jk_gatt_dump.py --listen` and matching selection tests.
- **20S packs in 32-cell layout:** the cell-delta sanity bound is now 2000 mV
  (a real 20S pack read 289 mV, which was rejected by the old 250 mV bound),
  and the fallback compares each layout's enabled-cell bitmask with the number
  of live cells instead of probing cell 28. A 79.37 V / 85 % / 50 Ah 20S pack
  now decodes as 32S correctly.
- The battery monitor has a **Cells** tab with per-cell voltage tiles and
  lowest/highest highlighting.

## Companion app: VESC Display Bridge

- Renamed **VESC Display Bridge** everywhere the user sees it — launcher
  label, window title, foreground/notification labels, iOS Info.plist, release
  artifact names (`vesc-display-bridge-<ver>_<branch>.apk`) and Telegram
  captions. The sideload application ID stays `com.vescdisplay.lite`;
  `com.vescdisplay.bridge` is the Google Play edition.
- The map/routing stack lives in the separate **VESC Display Navigator** app;
  this companion keeps BLE, notifications, media, wall clock, bike battery,
  OTA over Wi-Fi/BLE/USB, file manager, LISP editor and ESP32-C3 helper.
- **Google Play build** (`scripts/build_play.bat`): upload-key signing, Play
  application ID/manifest, optional AdMob banner + UMP consent (`PLAY_ADS`),
  notification-access disclosure dialog, and stripped
  `QUERY_ALL_PACKAGES`/`REQUEST_IGNORE_BATTERY_OPTIMIZATIONS`. The sideload
  APK contains no ads SDK. Debug Play builds show a placeholder ad card, need
  no upload key, and `--real-ads` enables the test-ad/UMP flow.
  `docs/PLAY_STORE.md` documents the flavors, key setup and checklist.
- **Release/build tooling:** `scripts/release.bat`/`release.sh` run from the
  configured release branch and canonical path, refuse to release another
  branch by proxy, and put the branch slug into artifact names;
  `scripts/check_build_paths.py` detects/fixes build caches created through the
  `C:\Users\<user>\work` junction; `app_env.bat` keeps Gradle, Kotlin/aapt2 and
  Android home inside the repository and prefers an external JDK;
  `release.bat` builds the board this checkout is configured for with
  `RELEASE_BOARDS=all` for the store flow; APKs bundle only the staged
  firmware(s) (one board ~26.6 MB instead of ~37 MB); `build_and_send_apk.bat`
  and `send_telegram.py` automate personal builds; a headless BLE recovery mode
  and app recovery UI handle boot-loop/bad-display recovery.

## Navigator and dashboard changes in firmware 1.4.0

- **Phone battery** in the navigator HUD via new `NAV_OP_PHONE_BATT (0x12)`
  (percent + charging flag), and the phone charge plate now stacks above the
  bike pack charge on the dashboard.
- **Organic Maps Light** vector style, stationary compass rotation, an
  always-visible rider arrow, and rotated halo street labels in both `AUTO` and
  `NORTH` modes (`NAV_OP_CAMERA 0x11` handling).
- **UI guide** (EN/RU) rewritten with screenshots for VESC link, CAN scan and
  Bluetooth adapter, CAN debug, Navigator, BMS Cells, Files, and updated
  Settings/system/firmware-slot descriptions.

## Validation

All four P4 images were rebuilt in this release; the version string embedded
in each image is 1.4.3. The APK was built from app sources 0.3.77 (build 143)
and carries all four images plus their 0x20000-byte USB recovery heads and the
ESP32-C3 BLE helper. The merged USB images were generated from each board's
`flasher_args.json`. The VESC Display Navigator APK was built from the
`vesc-display-navigator` branch of `payalneg/cycleway` (commit `7949bd8a`).
`release/SHA256SUMS.txt` is regenerated from the ten published binary
artifacts. Release builds keep the debug bridges off.

The app keeps the same signing certificate (see below), so sideload updates
install over existing builds; no signing keys are distributed.

## Files and hardware

| Filename profile | Hardware |
| --- | --- |
| `waveshare` | Waveshare P4 4.3, silicon v1.x |
| `waveshare-rev3` | Waveshare P4 4.3, silicon v3.x / v3.2 |
| `jc4880` | Guition JC4880P443C, P4 v1.x |
| `jc4880-rev3` | Guition JC4880P443C, P4 v3.x / v3.2 |

- `*_main.bin` (e.g. `esp32p4_android_auto-waveshare-1.4.3_main.bin`):
  application image for OTA.
- `*-merged.bin` (e.g. `esp32p4_android_auto-waveshare-1.4.3_main-merged.bin`):
  complete USB image, written at **0x0**.
- `vesc-display-bridge-0.3.77_main.apk`: companion app, no embedded LLM API
  key; firmware is selected by the board profile reported by the head unit.
- `vesc-display-navigator-26121101.apk`: separate VESC Display Navigator app
  (Organic Maps fork, `com.vescdisplay.navigator`) for offline maps and
  streaming navigation to the head unit.
- `SHA256SUMS.txt`: SHA-256 checksums of the ten binary artifacts.

For USB recovery use `flash.bat` (Windows) or `flash.command` (macOS), with
`flash.py` alongside the images. Stable esptool 4.12+ or 5.3+ is required.
Choose the `-rev3` image for your board on P4 v3.x / v3.2
(`waveshare-rev3` or `jc4880-rev3`) and do not force a v1.x image onto it.
See [v3.2 recovery instructions](https://github.com/payalneg/esp32p4-android-auto/blob/v1.4.3/docs/esp32p4-rev3.md).
Use the application image for ordinary OTA updates; the merged image is the
full USB recovery set. The app's own USB path needs no PC at all — see
`docs/usb-flashing.md`.

APK signing certificate SHA-256:
`9ce204fe0b7f092f9732744031f231a622f098389c0ee35c2e460d3129204845`.
Android requires the same certificate for an in-place update. No signing keys
are distributed.
