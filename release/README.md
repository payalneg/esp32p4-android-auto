# Firmware 1.4.1 / VESC Display Lite 0.3.75

ESP-IDF 5.5.6; Flutter 3.29.3 / Dart 3.7.2; Android build 141, compile SDK 36.
The APK carries all four P4 OTA images: `waveshare`, `waveshare-rev3`,
`jc4880` and `jc4880-rev3`. S3 remains paused and is not included in this
release or the app bundle.

## Changes in 1.4.1

### The BLE link budget was three, not six — and the phone paid for it

Intermittent "the battery will not connect" **or** "the navigator app has no
link", never both at once: a hard link ceiling, not a flaky sensor.

- The P4 host is built for six links
  (`CONFIG_BT_NIMBLE_MAX_CONNECTIONS=6`). The **controller, however, is on the
  ESP32-C6**, and the controller-only default there is
  **`CONFIG_BT_LE_MAX_CONNECTIONS=3`** — the fourth link was refused by the
  radio while the host believed it had room, and the loser was random.
- The embedded C6 image is rebuilt (same esp_hosted 2.12.13) with
  `CONFIG_BT_LE_MAX_CONNECTIONS=6` and a **configuration tag** in NVS, so the
  first boot after this update reflashes the C6 once ("Don't power off"),
  reboots, and every later boot skips it.
- `ble_central_arb.c` keeps one connection object free for the phone and
  retries a connect that failed with `ENOMEM`/`EBUSY`; `ble_host.c` retries
  advertising every 2 s. New debug command **`blelinks`** prints the budget.

### Release tooling

- `scripts/release.bat` refuses to run on the wrong branch or through a link:
  it finds the worktree that has `release-branch.txt` (`feat/lite-split`) and
  runs the release there, at the path git has recorded.
- Artifacts now carry the branch: `...-<fw>_feat_lite_split.bin`,
  `...-merged`, `vesc-display-lite-<app>_feat_lite_split.apk`.
- `scripts/check_build_paths.py` reports (and with `--fix` removes) build trees
  and caches configured through `C:\Users\<user>\work` instead of `D:\work`.

Verify after flashing: the log shows
`c6_ota: slave runs the same esp_hosted but a different configuration (want cfg tag bt6) — reflashing`,
then on the next boot `... skipping OTA`; `blelinks` reports
`pool 6 object(s)`.

## Changes in 1.4.0

### Vector map rendering & rotated halo street labels

- **Organic Maps Light palette:** refreshed vector tile colors and road
  widths (7 road classes + vivid cyan-blue cycleways, warm-beige buildings with
  crisp outlines, light-green parks, raised per-tile label limit to 10).
- **Rotated halo street labels:** street names are rendered directly onto
  the RGB565 map framebuffer with a 2 px white halo (no rectangular boxes) and
  bilinearly rotated along each street's tangent angle, always kept upright and
  readable in both `AUTO` and `NORTH` modes.
- **Always-visible directional arrow & stationary compass rotation:** the blue
  rider arrow is always shown (enlarged for legibility) and rotates smoothly in
  `AUTO` / `NORTH` modes from the phone's live compass even when stationary.
- **Protocol:** added the `NAV_OP_CAMERA (0x11)` handler in `ble_nav.c`.

### Companion app: the Lite split

- The phone app on this branch no longer carries the navigator: maps and
  routing live in the separate VESC Display Navigator app
  (`com.vescdisplay.navigator`). This app keeps the BLE link, settings,
  firmware/OTA, file manager and the LISP editor.
- The release APK is staged as
  `release/vesc-display-lite-<version>_<branch>.apk` (the branch suffix keeps
  artifacts from several worktrees apart).

## Changes in 1.3.60

### JK-BMS: a 289 mV imbalance was throwing away every frame

A JK-BD6A20S15P (hw `20H`, sw `20.25`, 20S / 50 Ah) showed "Connected" and no
values. The link and the requests were fine — the pack streams 300-byte
cell-info frames immediately — but every frame was dropped by the layout
detector:

- The pack is a **20S pack in the 32-cell layout** with a real cell delta of
  **289 mV**. `layout_matches()` rejected any delta above **250 mV**, so the
  32S summary block was refused even though the enabled-cell bitmask (20 bits),
  the average (3969 mV vs 3969.14 measured) and the delta all agreed.
- Both layouts then "failed", and the fallback `d[60..61] > 1000` — the old
  "cell 28 is a real voltage" probe — is **zero for any 20S pack in a 32S
  frame**, so it chose 24S and decoded the frame with 24S offsets: 0.372 V,
  0 Ah. The sanity check dropped it as `voltage out of range` and the UI
  stayed on "Connected".
- The host tool had the same two bugs (`detect_variant()` returned
  `JK02_24S`, 0.37 V, 0 % SOC on the same capture).

The delta bound is now **2000 mV** (the mask/mean/delta cross-checks already
identify the layout), and the fallback compares each layout's **enabled-cell
bitmask with the number of live cells** instead of probing cell 28.
`tools/jkbms/jkbms.py` gets the same two changes plus regression tests, and
`jk_gatt_dump.py --listen` now decodes the last cell-info frame.

The same frame decodes as 32S: 79.37 V, 85 %, 42.70/50.00 Ah, 101 cycles,
SOH 100 %, MOS 29.5 / T1 29.5 / T2 29.6 °C, cells 3.790..4.079 V.

## Changes in 1.3.59

### JK-BMS: the "connected but no data" hunt, second pass

1.3.58 selected the characteristics by UUID, which matches the two documented
module layouts, but a JK-BD6A20S15P still reported no data. Comparing against
the reference implementation (`syssi/esphome-jk-bms`, including its captures of
the newer modules) showed what else was missing — and that a frame which
arrives but cannot be decoded was completely invisible in our log.

- **"Prefer 0xFFE1, never insist":** the notify channel may live on another
  characteristic of service 0xFFE0; insisting on 0xFFE1 for both directions
  could leave no channel at all. Requests still prefer the 0xFFE1 write
  instance, so the 0xFFE2 decoy stays ignored.
- **Write Command instead of Write Request**, like the phone app and esphome;
  a module that never answers a Write Request can otherwise stall the ATT
  server while the link still looks healthy.
- **320-byte replies** (the 300-byte frame with the 20-byte
  `AA 55 90 EB C8 <status> <cmd>` acknowledgement appended) are consumed and
  the tail dropped explicitly.
- **Visible rejections:** `BMS rejected command 0x96 (ack status 0x02)`.
- **Visible drops:** `cell-info frame dropped: <reason>` (rate-limited) plus the
  first raw notification in hex — the failure mode that used to look like a
  dead link is now one line in the log.
- **Generation in the log:** `BMS model: JK-BD6A20S15P (sw 15.32)`; JK02
  software 11.x and newer uses the 32-cell layout regardless of the hardware
  string.
- **Notifications from any handle** are decoded, with a warning when it is not
  the subscribed one.
- **Escalating watchdog:** CCCD re-discovery -> full service re-discovery ->
  reconnect, so a wrong write handle heals without a reboot.
- `tools/jkbms/jk_gatt_dump.py`: `--listen SECONDS` dumps raw notifications per
  characteristic (with frame validity) after one 0x96, `--no-write` dumps only
  the GATT tree; `pick_characteristics()` follows the same preference rules.

### Android app: idle power

- Album art is not re-encoded and re-sent when the bitmap has not changed
  (`albumArtUnchanged` over the EventChannel); the position ticker runs only
  while playing.
- A stationary navigation view is repeated as a 5 s keepalive instead of twice
  a second; the BLE hello retry backs off 5 s -> 15 s -> 30 s.
- GNSS is kept in the background only during active guidance; a head-unit
  route request turns it on demand.

## Changes in 1.3.58

### JK-BMS: "Connected" with no data on the old BLE module

Some JK-BMS units (the older `C8:47:8C:…` module, e.g. JK-BD6A20S15P) expose a
write-only **0xFFE2** inside service 0xFFE0, listed *before* 0xFFE1. The client
picked "the first writable characteristic of the service", so every 20-byte
request went into 0xFFE2 while the CCCD of 0xFFE1 was subscribed correctly:
the screen said **Connected** and no frame ever arrived. On the pack used for
development (JK-BD6A24S6PD V20) 0xFFE2 is absent, which is why the bug only
showed up on some units.

- Characteristics are selected by the **0xFFE1 UUID**; the decoy is logged and
  skipped (`skip: not 0xFFE1`), and every characteristic found is printed with
  its handle, uuid and properties.
- **"Connected" now means data flows.** A CCCD write only sets a new
  `subscribed` flag; `connected` (and the screen) require a valid status frame.
  The battery screen shows *Linked, no data* / *Stalled* instead of a lying
  *Connected*.
- **Watchdog.** A subscribed link that stays silent for 4.5 s logs a warning and
  re-runs descriptor discovery; 5 s later it drops the link and reconnects.
  A rejected `notify+1` CCCD write goes straight to the descriptor walk; the
  `+1` guess remains the fast path because this BMS ignores ATT Find
  Information.
- The CCCD honours **INDICATE** (`0x0002` instead of `0x0001`).
- **JK04 frames are decoded** (24 IEEE-754 float cells, no SOC/Ah block), so an
  old pack shows cell voltages instead of nothing.
- SOC / Ah / voltage / current start as **NAN**, so the screen shows `--`
  before the first frame rather than `0 % / 0.00 V`.
- `tools/jkbms/`: `jkbms.py` filters characteristics by UUID too (the PC probe
  had the same bug), `jk_gatt_dump.py` dumps the GATT tree and proves which
  characteristic answers, and the selection rules have unit tests.

## Changes in 1.3.57

### Guition JC4880P443C on ESP32-P4 rev3.x / v3.2

- The v3.x silicon profile existed only for the Waveshare 4.3", so a JC4880
  with a rev3.x / v3.2 chip had no image it could boot. There is now a fourth
  build (`sdkconfig.defaults.jc4880-rev3`): the `waveshare-rev3` silicon
  switches (rev min 3.0, no ROM watchdog implementation per AR2026-004,
  DIO / 80 MHz flash, 200 MHz PSRAM with the startup test) on top of the JC
  board half — 16 MB flash, `partitions_16mb.csv`, CAN 51/52.
- The firmware advertises `jc4880-rev3` over BLE OTA-info and `GET /info`, so
  the app picks that image; the picker and the USB flasher refuse a
  cross-revision write, exactly as they already did for Waveshare.
- `release/flash.py` lists the profile, and `release/` publishes both the OTA
  and the merged recovery image for it.

### Windows release staging

- `stage_firmware_asset.bat` now writes the `*-head.bin` recovery images that
  `pubspec.yaml` lists (the `.sh` counterpart already did through an inline
  script that is now `scripts/stage_firmware_heads.py`). Without them a clean
  `release.bat` failed at `flutter build apk`.

## Changes in 1.3.56

1.3.56 collected three firmware drops — 1.3.54 (maps), 1.3.55 (VESC Tool)
and 1.3.56 (USB flashing) — since the last published one, 1.3.53.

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

All four P4 images were rebuilt in this release; the version string embedded in
each image is 1.3.57. The APK was built from the app sources of 0.3.70 (build
number 134) and carries the four images plus their 0x20000-byte heads. The
merged USB images were generated from each board's `flasher_args.json`.
`release/SHA256SUMS.txt` was regenerated from the nine published artifacts.
Release builds keep the debug bridges off.

The USB-flashing fixes were found and closed against a real board; the VESC Tool
bridge fix is built for all four boards and validated by its code paths, so
please report whether reads, the realtime page and a configuration write all
work through the display.

## Files and hardware

| Filename profile | Hardware |
| --- | --- |
| `waveshare` | Waveshare P4 4.3, silicon v1.x |
| `waveshare-rev3` | Waveshare P4 4.3, silicon v3.x / v3.2 |
| `jc4880` | Guition JC4880P443C, P4 v1.x |
| `jc4880-rev3` | Guition JC4880P443C, P4 v3.x / v3.2 |

- `*-1.3.57.bin`: application image for OTA.
- `*-1.3.57-merged.bin`: complete USB image, written at **0x0**.
- `aa_bridge-0.3.70.apk`: normal companion app, with no automatic test drive
  and no embedded LLM API key. Firmware is selected by reported board profile.
- `SHA256SUMS.txt`: SHA-256 checksums of the nine binary artifacts.

For USB recovery use `flash.bat` (Windows) or `flash.command` (macOS), with
`flash.py` alongside the images. Stable esptool 4.12+ or 5.3+ is required.
Choose the `-rev3` image for your board on P4 v3.x / v3.2 (`waveshare-rev3` or
`jc4880-rev3`) and do not force a v1.x image onto it.
See [v3.2 recovery instructions](https://github.com/payalneg/esp32p4-android-auto/blob/v1.3.57/docs/esp32p4-rev3.md). Use the application
image for ordinary OTA updates; the merged image is the full USB recovery set.
The app's own USB path needs no PC at all — see `docs/usb-flashing.md`.

APK signing certificate SHA-256:
`9ce204fe0b7f092f9732744031f231a622f098389c0ee35c2e460d3129204845`.
Android requires the same certificate for an in-place update. No signing keys
are distributed.
