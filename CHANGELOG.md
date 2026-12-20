# Changelog

Two version trains ship together and are bumped in lockstep by
`scripts/release.sh`: the **ESP32-P4 firmware** (`1.x.y`, `version.txt`) and the
**Flutter companion app** (`0.x.y`, `pubspec.yaml`). The external BT-agent
firmware is versioned separately and is only bumped when `tools/bt_agent/`
changes.

Entries below name the firmware version; the app version of the same release is
the one recorded in the release commit.

## Unreleased

### Navigator map styles

- The navigator gains a **STYLE** button that cycles three map looks, borrowed
  from PopkaStudio's **PopkaMaps**: **Classic** (Organic Maps Light), **Neon**
  (navy ground, glowing blue streets, lime route, cyan HUD accents) and
  **Roadster** (black/red map, white-hot route in a red glow, sharp red-outlined
  plates). The choice is saved in NVS (`nav/style`) and exposed to the console
  as `navstyle [classic|neon|roadster]`.
- Vector tiles are rasterized in the active palette; changing style drops the
  cached vector slots so the microSD package refills them. PNG tiles sent by
  the phone keep their ground (there is no source to re-decode), while route,
  labels, rider marker, missing-tile background and the LVGL HUD switch at once.
- Neon and Roadster use coloured route casings as a glow, dark-halo labels and
  palette-matched HUD plates, digits and turn arrows.
- The map draws a checkered finish flag at the route's destination; when the
  destination is off-screen the flag is clamped just inside the panel edge so
  the end of the route stays visible.

### Display voltage multiplier

- Settings → Bike gains **Voltage multiplier** directly under the voltage
  offset, adjusted in 0.01 steps (range 0.10–10.00, default 1.00). The
  dashboard shows `real * multiplier - offset` (clamped at 0); 1.00 and 0
  leave the voltage untouched, and the setting persists in NVS (`volt_mul`).
- Tapping the voltage readout still reveals the real pack voltage for 10 s
  whenever either the multiplier or the offset is masking it. Only the
  displayed value is affected.

## 1.4.3 — 2026-12-18 (VESC Display Bridge 0.3.77)

### CAN bus scan and CAN debug screen

- **Settings → Connection → VESC link** now owns the transport, target VESC ID,
  CAN bus speed, own CAN ID, device scanning and the CAN analyzer.
- **Scan bus** sweeps 125 / 250 / 500 / 1000 kbps and controller IDs 1–254 with
  VESC `CAN_PING`, then asks every answering node for `COMM_FW_VERSION`. Results
  show node ID, hardware name (`VESC 6 MkVI`, `VESC BMS`, ...), firmware and
  bitrate; tapping a row sets both the target ID and bus speed. Pollers are
  suspended during the scan and resume with fresh polling afterwards.
- **CAN debug** shows live TWAI state, bus/TX/RX error counters, recoveries,
  failed transmissions, arbitration losses, RX misses/overruns and the last 64
  TX/RX frames with timestamps, ID, DLC and raw bytes.
- 1.4.3 fixes scan timing on the 100 Hz FreeRTOS tick: every bounded wait is at
  least two ticks (ping 25 ms, firmware query 150 ms) so a valid PONG is not
  missed; `can_scan_stop_wait()` waits one real tick instead of a rounded-down
  0-tick delay.
- `on_target_id_changed()` restarts the RT/LISP pollers and restores IO polling
  after picking a new target, so the dashboard no longer goes silent until the
  next reboot.

### Companion app: VESC Display Bridge

- The phone app is renamed **VESC Display Bridge** (launcher label, window
  title, notification/FGS labels, iOS plist, release artifact names). The
  sideload application ID stays `com.vescdisplay.lite`; mapping moved to the
  separate **VESC Display Navigator** app.
- New Google Play build (`scripts/build_play.bat`, package
  `com.vescdisplay.bridge`): upload-key signing, notification-access
  disclosure dialog, stripped background/package permissions, optional AdMob
  banner with UMP consent behind `PLAY_ADS`; the sideload APK carries no ads
  SDK. Debug Play builds use a placeholder ad card and require no upload key.
- **Crash reports** card in Settings shows `Reports: N · coredump: yes/no`; the
  app proactively prompts to share saved crash dumps on connect. The head unit
  saves `.txt` reports and raw `.elf` coredumps to `/vescfs/crashes/`, and
  Settings reports whether the P4 coredump partition is present.
- Clock/console timers stop on BLE disconnect for idle sleep; Settings system
  actions are folded into one row.

### Range and telemetry: no range from a gauge that is not being read

- In Direct mode the estimate uses the controller's own same-session
  `battery_wh`, `watt_hours`, `watt_hours_charged` and `tachometer_abs`
  counters instead of a local gauge.

- `battery_calc_get_remaining_ah()` fell back to the internal Smart integrator
  when the BMS snapshot was stale — but that integrator is not fed in BMS mode,
  so the range was computed from a leftover value while the SOC field honestly
  said "N/A". It now returns NAN (pack offline/stale, or a frame without a
  coulomb count), which is what the SOC and remaining-Ah fields already do.
- `compute_range_km()` had no finite-value guard: a NAN remaining charge went
  into the cache and the classic/generic dashboards printed "nan" through
  `"%.1f"`. It now returns NAN and forgets its "initialized" latch, so the next
  real reading recalculates immediately instead of after another 100 m.
- With the ESC silent and the pack offline the updater only cleared the SOC;
  range and remaining Ah kept their last values. All three go N/A now.
- `cockpit_range` (classic) and `g_range` (generic) render N/A for a non-finite
  value, as `arc`/`amber` already did; the classic one also caches N/A
  correctly (NaN never equals itself, so it would have repainted every tick).

## 1.4.1 — 2026-12-11 (VESC Display Lite 0.3.75)

### The BLE link budget was three, not six — and the phone paid for it

Intermittent "the battery will not connect" **or** "the navigator app has no
link", never both at once: a hard link ceiling, not a flaky sensor.

- The P4 host is built for six links
  (`CONFIG_BT_NIMBLE_MAX_CONNECTIONS=6`: phone app + VESC Tool + cadence +
  wheel speed + VESC-Express adapter + JK-BMS). The **controller, however, is
  on the ESP32-C6**, and the controller-only default there is
  **`CONFIG_BT_LE_MAX_CONNECTIONS=3`** — the fourth link was refused by the
  radio while the host believed it had room. Whichever device lost the race
  went away, and it was random.
- The embedded C6 image is rebuilt from the same esp_hosted **2.12.13** with
  `CONFIG_BT_LE_MAX_CONNECTIONS=6`. Its version string does not change, so
  `main/c6_ota.c` now also compares a **configuration tag** in NVS: the first
  boot after this update reflashes the C6 ("Don't power off"), reboots, and
  every later boot skips it.
- `ble_central_arb.c` keeps one connection object free for the phone (a sensor
  is retried, the phone is not) and retries a connect that failed with
  `ENOMEM`/`EBUSY` every 2 s instead of waiting for a GAP event that never
  comes. `ble_host.c` retries advertising every 2 s, so a full pool can no
  longer leave the unit silently unfindable.
- New debug-bridge command **`blelinks`** prints the budget: free objects,
  reserved count, arbiter state and every link's role/MTU/interval/peer.
- ESP32-S3 board (not in this release): `CONFIG_BT_CTRL_BLE_MAX_ACT=10`, same
  class of limit — the controller counts connections *and* the advertiser and
  the connect-initiator.

Verify after flashing: the log shows
`c6_ota: slave runs the same esp_hosted but a different configuration (want cfg tag bt6) — reflashing`,
then on the next boot `... skipping OTA`; `blelinks` reports
`pool 6 object(s)`.

> 1.3.61 (cut from `main` on 2026-12-10) carried the same fix but was
> built before the Lite split; the released build is this one.

## 1.3.60 — 2026-12-07 (Android app 0.3.73)

### JK-BMS: a 289 mV imbalance was throwing away every frame

A JK-BD6A20S15P (hw `20H`, sw `20.25`, 20S / 50 Ah) showed "Connected" and no
values. The link and the requests were fine — the pack streams 300-byte
cell-info frames immediately — but every frame was dropped by the layout
detector:

- The pack is a **20S pack in the 32-cell layout**, and its real cell delta is
  **289 mV**. `layout_matches()` rejected any delta above **250 mV**, so the
  32S summary block was refused even though the enabled-cell bitmask (20 bits),
  the average (3969 mV vs 3969.14 measured) and the delta all agreed.
- Both layouts then "failed", and the fallback `d[60..61] > 1000` — the old
  "cell 28 is a real voltage" probe — is **zero for any 20S pack in a 32S
  frame**, so it chose 24S and decoded the 32S frame with 24S offsets:
  voltage 0.372 V, capacity 0 Ah. `parse_cell_info()` dropped that with
  `voltage out of range`, and the UI stayed on "Connected".
- The host tool had the same two bugs (`detect_variant()` returned
  `JK02_24S`, 0.37 V, 0 % SOC on the same capture).

Fixes:

- The delta bound is now **2000 mV** — a pack can legitimately be far out of
  balance, and the mask/mean/delta cross-checks already pin the layout down.
- The fallback compares each layout's **enabled-cell bitmask with the number of
  live cells** instead of probing cell 28, which cannot work for packs below
  32 cells.
- `tools/jkbms/jkbms.py` gets the same two changes, plus a captured-style
  regression test (20S/32S, 289 mV) and one for the bitmask fallback.

The same frame now decodes as 32S: 79.37 V, 85 %, 42.70/50.00 Ah, 101 cycles,
SOH 100 %, MOS 29.5 / T1 29.5 / T2 29.6 °C, cells 3.790..4.079 V.

## 1.3.59 — 2026-12-07 (Android app 0.3.72+137)

### JK-BMS: still "no data" on some packs — second pass, and the log now says why

1.3.58 picked the characteristics by UUID, which is right for the two module
layouts documented in `tools/jkbms/README.md`, but a report came back from a
JK-BD6A20S15P that still showed no data. Tracing the reference implementation
(`syssi/esphome-jk-bms`, including its captures of the newer modules) showed
several differences worth adopting, and — more importantly — that a frame which
arrives but cannot be decoded was completely invisible in our log.

- **"Prefer 0xFFE1, never insist".** The notify channel may live on another
  characteristic of the same service; insisting on 0xFFE1 for both directions
  could leave no channel at all. Requests still prefer the 0xFFE1 write
  instance, so the 0xFFE2 decoy stays ignored.
- **Write Command instead of Write Request.** Requests now go out as a Write
  Command when the characteristic allows it, like the phone app and esphome.
  A module that never answers a Write Request can otherwise stall the ATT
  server while the link still looks healthy.
- **320-byte replies.** The BMS acknowledges every command with a 20-byte
  `AA 55 90 EB C8 <status> <cmd>` frame and sometimes appends it to the reply,
  so one notification is 300 + 20 bytes. The frame is consumed and the tail
  dropped (this worked before, but is now explicit and logged).
- **Visible rejections.** A non-OK acknowledgement now logs
  `BMS rejected command 0x96 (ack status 0x02)` instead of vanishing.
- **Visible drops.** `cell-info frame dropped: <reason> (v1 / v2)`
  (rate-limited) and the first raw notification
  (`first notification: N bytes, starts 55 AA EB 90 ...`) — the failure mode
  that looked like a dead link is now one line in the log.
- **Generation in the log.** `BMS model: JK-BD6A20S15P (sw 15.32)`; JK02
  software 11.x and newer uses the 32-cell layout regardless of the hardware
  string.
- **Notifications from any handle** are decoded (with a warning), so a module
  that notifies from a different handle is not silently ignored.
- **Escalating watchdog:** CCCD re-discovery → full service re-discovery →
  reconnect, so a wrong write handle heals without a reboot.
- `tools/jkbms/jk_gatt_dump.py`: new `--listen SECONDS` dumps raw
  notifications per characteristic (with frame validity) after one 0x96, and
  `--no-write` dumps only the GATT tree. `pick_characteristics()` follows the
  same preference rules, with a test for the "notify on another UUID" variant.

## 1.3.58 — 2026-12-06 (Android app 0.3.71+135)

### JK-BMS: "Connected" with no data on the old BLE module

Some JK-BMS units (the older `C8:47:8C:…` module, e.g. JK-BD6A20S15P) expose a
write-only **0xFFE2** inside service 0xFFE0, listed *before* 0xFFE1. The client
picked "the first writable characteristic of the service", so every 20-byte
request went into 0xFFE2 while the CCCD of 0xFFE1 was subscribed correctly:
the screen said **Connected** and no frame ever arrived. On the author's pack
(JK-BD6A24S6PD V20) 0xFFE2 is absent, which is why it only reproduced on some
units.

- `main/ble_bms_client.c` selects characteristics by the **0xFFE1 UUID** and
  logs `handle / uuid / props` for each one it sees, so the decoy is skipped
  (`skip: not 0xFFE1`) and visible in the log.
- **"Connected" now means data flows.** A CCCD write only sets the new
  `subscribed` flag; `connected` (and the screen) require a valid status frame.
  The UI shows *Linked, no data* / *Stalled* instead of a lying *Connected*.
- **Watchdog.** A subscribed link that stays silent for 4.5 s logs a WARN and
  re-runs descriptor discovery; 5 s later it drops the link and reconnects.
  A rejected `notify+1` CCCD write goes straight to the descriptor walk, and
  the `+1` guess remains the fast path because this BMS ignores ATT Find
  Information (documented in `tools/jkbms/README.md`).
- CCCD now honours **INDICATE** (`0x0002` instead of `0x0001`).
- **JK04 frames are decoded** (24 IEEE-754 float cells, no SOC/Ah block) — an
  old pack used to drop every frame and show nothing at all.
- SOC / Ah / voltage / current start as **NAN**, so the screen shows `--`
  before the first frame instead of a plausible-looking `0 % / 0.00 V`.
- `tools/jkbms/`:
  - `jkbms.py` picks characteristics with the new `pick_characteristics()`
    (UUID first, property probing only as a fallback) — the PC probe had the
    same "first writable" bug and stayed silent on affected packs.
  - new `jk_gatt_dump.py` dumps the GATT tree and proves which characteristic
    answers: it writes 0x96 to the old "first writable" target and to 0xFFE1,
    then counts valid frames for each.
  - unit tests for the selection rules (`python -m unittest`).

## 1.3.57 — 2026-12-02 (Android app 0.3.70+134)

### Guition JC4880P443C: separate build for ESP32-P4 rev3.x / v3.2

The v3.x silicon profile existed only for the Waveshare 4.3", so a JC4880 with
a rev3.x / v3.2 chip had no image it could boot.

- New `sdkconfig.defaults.jc4880-rev3` overlay: the same silicon switches as
  `waveshare-rev3` (rev min 3.0, no `SELECTS_REV_LESS_V3`, ROM watchdog
  implementation off for AR2026-004, DIO / 80 MHz flash, 200 MHz PSRAM with the
  startup test) on top of the JC board half — 16 MB flash,
  `partitions_16mb.csv`, CAN 51/52.
- The firmware advertises `jc4880-rev3` over BLE OTA-info and `GET /info`, so
  the companion app selects that image instead of the v1.x one; the picker and
  the USB flasher refuse a cross-revision write.
- `build_board.sh`/`.bat`, `release.sh`/`.bat` and
  `stage_firmware_asset.sh`/`.bat` build and bundle the extra profile;
  `release/flash.py` lists it and its revision-mismatch message names both P4
  boards.
- Windows staging now also writes the `*-head.bin` recovery images (the `.bat`
  counterpart of the `.sh` step), which `pubspec.yaml` already expects — the
  shared helper is `scripts/stage_firmware_heads.py`. A clean `release.bat` used
  to fail at `flutter build apk` for the missing assets.
- The APK now carries all four P4 images, so a JC4880 on rev3.x / v3.2 can be
  updated from the app like the Waveshare; `release/` publishes the matching
  `jc4880-rev3` OTA and merged images.

### Tests

- `test/nav/way_classes_test.dart` reads `scripts/mapgen/profiles.py` with
  normalised line endings: `core.autocrlf` on Windows checks it out as CRLF and
  the `\n`-anchored patterns silently stopped matching.

### Build tooling

- `flutter-application/android/gradle.properties` disables Kotlin incremental
  compilation. The pub cache lives on `C:` while the checkout lives on `D:`, and
  release builds died in `compileReleaseKotlin` with "Could not close
  incremental caches … this and base files have different roots".

## 1.3.56 — 2026-11-25 (Android app 0.3.69+133)

### USB flashing now actually writes (five defects, found on hardware)

The USB path had never been exercised against a real board. It answered
`reason 0x5` then `reason 0x6` on FLASH_BEGIN and never wrote a byte; each of
these was needed:

- **The ROM takes 1 KB blocks, not 16 KB.** `0x4000` is the *stub* loader's
  maximum (`ESPLoader.FLASH_WRITE_SIZE` in esptool is `0x400`); sending it to
  the ROM is rejected with INVALID_COMMAND — `Command 0x2 failed (status 0x1,
  reason 0x5)`.
- **`SPI_SET_PARAMS` was missing.** Without it the ROM believes the flash has
  size 0, and the erase FLASH_BEGIN asks for fails within 2 ms with
  COMMAND_FAILED (`reason 0x6`). Sent with the same six words esptool uses.
- **The flash chip was never reset.** 0x66/0x99 through the SPI peripheral's
  USR_COMMAND path (register pokes ported from `run_spiflash_command()`), plus a
  0x9F flash-id read that also lands in logcat (`[usbflash] flash id=0x…`).
- **921600 Bd does not survive USB-OTG + CH343.** The ROM switched, the
  verification read timed out every time and the link died. 460800 is used, and
  a failed change is no longer fatal.
- **A failed attempt leaked its baud rate.** The ROM keeps CHANGE_BAUD until
  reset, so the next attempt at 115200 got no SYNC at all. `connect()` now
  tries 115200 / 460800 / 921600, which also recovers a unit left mid-write.
- **The board did not reboot after the write.** `FLASH_END` only *asks* the ROM
  to restart and over USB-Serial/JTAG that request is often ignored — the unit
  sat in the loader ("flashes but never restarts"). An EN pulse (RTS) with IO0
  high now follows it.
- Every phase goes to logcat (`adb logcat -s flutter | grep usbflash`), chip
  revision included, because the screen only ever shows one line.

### Debug the head unit over Wi-Fi, with no cable attached

- A second transport for the debug commands, next to the UART/USB console:
  **TCP on port 3333** (`CONFIG_DEBUG_WIFI_BRIDGE`, off by default). It streams
  the log live and runs the same `screenshot` / `tap` / `swipe` / `uimode` /
  `tasks` / `lvtimers` / `navstat` set, which now lives in one file
  (`main/debug_cmds.c`) shared by both bridges instead of being tied to the
  serial REPL.
- This is the case that had no answer before: while the phone owns the USB port
  (firmware flashing over USB, the app's third update path) there is no serial
  console to watch, and a unit behind the dash never has one at all. The port is
  reachable from the head unit's own SoftAP, `192.168.4.1:3333`, and the
  firmware logs that line on boot.
- Logs come from the PSRAM ring that already backs the Logs screen
  (`components/log_capture`, 1 MB). `log_capture_read()` is new: a cursor-based
  streaming read that reports how many bytes a slow client lost, so a client can
  tail the ring without re-scanning it. On connect the client is first sent the
  last `CONFIG_DEBUG_WIFI_BRIDGE_BACKLOG_KB` (32) of history — the boot log is
  already in there, because the ring is installed at the very start of
  `app_main`.
- Screenshots over TCP are the raw payload after a `SCR-BEGIN … len=N` line
  (no base64, which remains the UART wire format); logging is muted for the
  frame so nothing splices into the bytes, and the CRC32 is advisory like on
  UART. Anything a client types is a command; each finishes with `# done` or
  `# err <code>`.
- Host tool: `scripts/wifi_debug.py` — `logs [--grep RE] [--save FILE]`,
  `screenshot FILE`, `tap`/`swipe`/`touchdown|move|up`, `cmd "tasks"`.
- It grants touch injection and mode switching, and the log contains the AP
  PSK, so it stays a bench-build option: release builds leave it off.

### Flash the head unit from the phone over USB

- The firmware screen has a third method next to WiFi and Bluetooth: **USB
  cable**. The phone acts as a USB host and speaks the ESP ROM loader protocol
  to the head unit — the native USB-Serial/JTAG port or the CH343 UART bridge —
  so a unit whose firmware no longer boots can be revived without a PC.
- The image bundled in the APK is written as a **full recovery image**
  (bootloader at 0x2000 + partition table at 0x8000 + app at 0x20000), with an
  **Application only** switch that writes just the app partition (and clears
  the OTA boot selector) while keeping NVS/settings. To keep the APK small only
  the first 0x20000 bytes (the "head") are bundled; the app part is appended at
  flash time.
- Any third-party `.bin` can be picked instead. Merged images are written at
  0x0; application-only images at an editable offset (0x20000 by default for
  this project's P4 boards). The image header's chip id and P4 silicon revision
  range (v1.x vs v3.x — see `docs/esp32p4-rev3.md`) are checked before the first
  erase, and the ROM's MD5 of the written region is verified afterwards.
- `usb_serial` is vendored at `flutter-application/packages/usb_serial` and
  patched for the CH343/CH343P bridge (upstream 0.6.0 only knows CH340/CH341).
- `scripts/stage_firmware_asset.sh` now also stages
  `assets/firmware/esp32p4_android_auto-<board>-head.bin` from each board's
  `flasher_args.json`; `tool/check_usb_image.dart` prints what the flasher will
  do with the staged assets or an arbitrary image.

## 1.3.55 — 2026-11-25 (Android app 0.3.68+132)

### VESC Tool through the display: reads and writes work again

Firmware-only fix; the phone app is unchanged apart from the version bump.

- **The dashboard yielded the link to VESC Tool.** Both live on the same
  request/reply rail, and the display's 10 Hz `COMM_GET_VALUES_SETUP_SELECTIVE`
  poll (plus the 5 Hz dashboard-stats poll and the ADC/PPM viewer) could keep it
  busy enough that VESC Tool's requests queued behind it and timed out — the
  link connected, the first dataset arrived, and then reads and writes stopped
  working while the dashboard still looked fine. Every phone request now marks
  the bridge active, and for two seconds after the last one the dashboard's own
  polls are capped at 1 Hz (`vesc_link_poll_ms`). Its fast fields now come from
  the phone's answers — the same packets pass through the shared fan-out — and
  `COMM_GET_VALUES_SELECTIVE` / `COMM_GET_VALUES` are parsed for that
  (`vesc_rt_data`), not just the setup-values variants.
- **The bridge no longer runs on the NimBLE host task.** On CAN a phone request
  takes the shared rail and waits for its answer (up to 60 ms, longer when a
  poll holds the rail). Doing that inside the GATT write callback stalled the
  whole BLE stack once per request, which is the other way the link ends up
  "connected but deaf". Requests now go through a small `nus_bridge` task; the
  host task only copies the payload. The queue is drained on disconnect and on
  an NUS ownership switch, so a stale `SET_*` can never be applied later.
- **Reply matching is exact.** The "is this the phone's answer" tag used to
  compare only the command byte, so the display's own `SELECTIVE` polls — the
  setup-values poll, and on a BLE link the second head's temperature-only poll,
  which carries the same command byte as VESC Tool's realtime request — could
  claim the tag: the phone received a partial dataset and its own answer was
  dropped. The tag now carries the echoed mask as well
  (`vesc_link_reply_prefix()`), on both transports.
- Windows release tooling: `build_board.bat` passes the dependency-lock path to
  CMake with forward slashes; a backslashed `C:\Users\...` aborted the
  configure with `Invalid character escape '\U'`.

## 1.3.54 — 2026-11-24 (Android app 0.3.67+131)

### Map settings window

- Every map and navigator preference now lives on a dedicated **Map settings**
  screen: voice, haptics, track-up, simulator, ride profile, map style, region,
  region offers, area radius, tile budget/cache/route limits and the head-unit
  stream. The map screen has two settings buttons instead: the gear opens this
  map screen, the classic settings button opens the old hub (display, helper,
  LISP, map data, language, log, about). The map-data screen keeps downloads,
  saved maps, imports and the tile cache.
- Fixed the missing English/Russian strings for the region-offer banner and
  saved-map list.
- The live navigator mirrors profile, track-up and stream changes made on the
  settings screen.

### Bike battery in the companion app

- The head unit exposes the pack state the dashboard uses (SOC, pack voltage,
  remaining Ah) on a new NotifBridge battery characteristic (`…000d`).
- The app reads it on connect and every 30 s, caches the last reading on the
  phone, and shows it in the navigator's app bar. Tapping opens percent,
  voltage, remaining capacity and the age of the reading. With the bike off,
  the app still shows the last known charge instead of nothing.
- The BLE helper screen keeps the last battery percentage its cadence sensor
  reported, with an age, instead of falling back to “—”.

### Offline navigator

- Region suggestions: a fix outside every downloaded map offers the Geofabrik
  region containing it, can download graph + tiles, and can snooze the offer.
  A missing destination region is offered the same way and the route is retried
  after the build.
- Saved maps: the previous active graph is archived per region, so returning to
  a region is a switch, not another download; the import path is preserved.
- Offline vector map rendering and the app/head-unit style switch.

## 1.3.53 — 2026-11-22 (Android app 0.3.64+128)

### Performance (second batch)

- AA video: the display stage invalidates only the HUD strip of the panel
  framebuffer before blending the overlay, instead of walking all 768 KB
  (12k cache lines) on every frame. One full invalidate per AA session still
  drops lines left behind by LVGL.
- AA HUD: the 1-px halo is composited per destination pixel and drawn in one
  pass instead of four glyph stamps, cutting the overlay from five passes to
  two and the PSRAM read-modify-writes per halo pixel from four to one. The
  composited alpha is mathematically identical to the old overlapping stamps.
- Settings: NVS commits moved off the LVGL thread to a low-priority writer
  task. Each toggle used to stall the UI for ~100 ms; bursts coalesce into a
  single commit, while callbacks still fire synchronously.
- LISP web editor: `GET /lisp/api/code` copies the source under the lock and
  sends it after releasing the lock, so a large response no longer blocks the
  transfer worker (the old path is kept as an out-of-memory fallback).
- BMS cell tab: hide/show the whole cell tile rather than only its label, and
  print each cell voltage with a `V` suffix.
- `lisp/main.adc-pas.lisp` v8: virtual ADC1 throttle for PAS and ERPM-based PI
  cruise, both scaled against a fixed 100 A reference. ADC2 brake hysteresis
  avoids false braking from idle readings. See `lisp/README.md` for the VESC
  ADC configuration.

## 1.3.52 — 2026-11-20 (Android app 0.3.63+127)

- Keep one background navigation producer per BLE channel, preserve UI
  ownership and stream settings across connection setup, and dispose retired
  producers. Repeated connected-state notifications no longer leave a second
  real-GPS feed competing with the foreground navigator.
- Publish zero speed when simulated arrival cancels the fix source before its
  terminal sample. Real GPS keeps its measured speed.
- Avoid repeating LVGL guide-row alignment every 25 ms; identical alignment
  writes invalidated the row and consumed map-render time.
- Preserve fractional dead-reckoning steps, ignore repeated raw GPS anchors,
  and use a precise Mercator centre. Apply incoming VIEWs on the map worker.
- Add boot-health/watchdog recovery and the Android recovery screen, retaining
  compatibility with installed bootloaders. Recovery policy has native tests;
  forced panic/hang recovery still needs hardware fault-injection testing.
- Add an isolated Android physical-drive entry point, route fixture, regression
  tests and a measured phone-to-head report. S3 stays outside release bundles.

### Performance / footprint (`perf/optimization-batch`)

- Build the P4 firmware with `-O2` (`CONFIG_COMPILER_OPTIMIZATION_PERF`) instead
  of IDF's `-Og` default. The S3 overlay already did this; the boards that run
  the software H.264 decoder and the map compositor did not.
- Draw AA video into the panel's own DPI framebuffers: the submit path skipped
  `esp_lcd_panel_draw_bitmap()`'s DMA2D copy (768 KB/frame) and a redundant
  cache write-back, and frees 1.5 MB of private PSRAM.
- Fix a use-after-free in the AA display stage: staging buffers were freed
  while the display task could still be reading them on a resolution change.
- Reuse the 192 KB libpng scratch instead of allocating it per map tile.
- Skip erased sectors when scanning the trip log (opening Statistics used to
  read the whole 12 MB partition twice).
- Stop re-invalidating the music tile every 400 ms and re-positioning map
  labels that did not move.
- Keep small AA control/ack messages off the heap.
- Web file uploads stream to `<name>.part` and only replace the destination on
  success.
- Trim unused LVGL Montserrat sizes and demos; delete the unused
  `aabridge_font_38`.
- Fix two `-Werror` diagnostics that `-O2` surfaces (C6 version string,
  splash path join).

Result on Waveshare: app image 4 711 056 → 4 720 080 bytes (+9 KB — `-O2`
costs about what the removed dead code saved), so JC4880's 5 MB OTA slot keeps
its ~511 KB headroom and `idf.py size` still matters. The win is runtime, not
flash. See `docs/optimization-batch-test-plan.md`.

- Send navigation positions independently of tile downloads, chunk transfers
  and bulk acknowledgements. Serialize radio writes with a newest-position
  slot ahead of bulk work and acknowledged checkpoints every ~2 KiB.
- Start the navigation ACK timeout after the payload is sent, and cancel its
  listener when the transfer completes or fails.
- Count map composition time inside the frame interval instead of sleeping a
  full interval after each render. Skip identical stationary map frames while
  keeping tile/route redraws and the phone activity timeout independent.
- Release map buffers on LVGL refresh completion, update HUD styles and label
  visibility only on changes, and force a fresh map when re-entering navigation.
- Correct the UART screenshot CRC to match the host's zlib calculation.
- Temporarily pause S3 support: omit it from the app firmware picker, APK assets,
  default builds and releases. Keep its sources and explicit developer build.
- Use short English navigator activity messages with explicit loading status.

## v1.3.48 / app 0.3.57 — 2026-11-20

### Navigator: smoother motion, route types and activity

- The rider arrow now eases its bearing over the shortest arc, including the
  transition through north. Position correction is based on elapsed time and
  follows a moving prediction between phone updates. Prediction stops after
  1.5 seconds without VIEW messages and does not include a disconnected interval.
- Routes carry a type for every geometry segment: blue for ordinary roads,
  green for cycleways, orange for pedestrian ways and purple for other paths
  and tracks. Types survive reverse traversal and the phone/service handoff.
  STATE bit 2 negotiates the extended route format; older firmware receives
  the original uncoloured line.
- A short activity badge shows Bluetooth map/route reception, SD reads,
  missing tiles and phone/app/GPS waits.
- FIND, the AUTO/NORTH camera button and the zoom buttons now share one
  vertical layout. The former separate mode badge overlapped FIND/ROT.
  AUTO and NORTH were checked on the JC4880 after flashing.
- Validation: 80 navigation/BLE tests and 20 real-graph virtual trips passed.
  The JC4880 received routes, vector tiles and positions over real Bluetooth.
  A rotated frame took 55–70 ms to compose under diagnostic load; the longer
  live run later stopped after three BLE timeouts, so overnight hardware
  stability is not claimed. Other board profiles have build validation only.
- Known limitations remain: simulated arrival can retain a nonzero last speed,
  and repeated VIEW messages can hide a pause in the GPS source from the head
  unit's timeout. These two diagnostic failures are not fixed in this release.


### Windows release tooling

- `release.bat` now loads the ESP-IDF environment when `idf.py` is present but
  `ESP_IDF_VERSION` / `ESP_ROM_ELF_DIR` are missing. Without that environment,
  Wi-Fi Remote silently skipped its IDF-specific Kconfig files and the firmware
  build failed on missing `CONFIG_WIFI_RMT_*` symbols.
- Use the installed compiler cache when available unless explicitly disabled.

### VESC Tool through the display: no more jumping values

- **The NUS bridge answered the phone with everything the VESC said**, including
  the replies to the dashboard's own polls. VESC Tool parses every payload by
  its command byte and publishes it as a complete dataset, so a reply to the
  display's 10 Hz `COMM_GET_VALUES_SETUP_SELECTIVE` poll cleared every setup
  value the display had not asked for, and on a BLE link the second head's
  temperature poll (`COMM_GET_VALUES_SELECTIVE` with both temperature bits and
  nothing else, once a second) landed in VESC Tool's MC-values handler with an
  almost empty mask. Speed and drawn Ah dropped to 0 about once a second and
  jumped back — the reported symptom. The bridge now forwards only the answer
  to a request the phone actually made (plus unsolicited `COMM_PRINT` /
  `COMM_LISP_PRINT` output): `vesc_link_send_from_phone()` tags the request at
  the transport, `vesc_link_reply_for_phone()` tells
  `ble_nus_forward_response()` whether the packet in hand is that answer.
- **On CAN the bridge had a second conversation running at the same time as the
  dashboard's polls.** A reply longer than 6 bytes is reassembled in a buffer
  keyed by the sender's CAN id alone, so the phone's request and the display's
  poll overwrote each other's fragments and both died on the
  `PROCESS_RX_BUFFER` CRC — a lost sample for VESC Tool on every collision. The
  bridge's requests now take the same single-request rail as the polls.
- A payload VESC Tool already addressed itself (`COMM_FORWARD_CAN`, which it
  starts sending after you pick a node in its CAN scan) is no longer wrapped in
  a second `COMM_FORWARD_CAN` on the BLE link.

## v1.3.47 / app 0.3.56

### Navigator: vector tiles from microSD

- The head unit can now draw the map itself from an NVT1 vector package on the
  microSD card (`scripts/mapgen/navtiles.py`, `main/nav_vector.c`) instead of
  receiving PNG tiles over BLE. A tile carries roads, water, green, buildings,
  rail and names; the P4 rasterizes it into the existing RGB565 tile cache.
- Heading-up rotation and the route/marker overlay are unchanged. Names are a
  separate LVGL layer, so they stay horizontal while the map turns.
- `NAV_ST_STATE` bit 1 tells the companion app the ground is local; the app
  then stops sending tiles and keeps sending VIEW, ROUTE and GUIDE. Older apps
  see the same boolean they always did.
- New console commands: `navvec <z> <x> <y>` (rasterize one tile from the card
  and time it) and extra vector counters in `navstat`.
- See `docs/nav-vector-tiles.md` for the format, card layout and integration
  order. First test is without 2× antialiasing, as measured on the bench.

### Twin Arc redrawn

- The two rings are now mirror images: both fill outwards from the bottom gap
  (left clockwise, right counter-clockwise), so a low reading sits on the outer
  edge instead of crowding the centre column.
- Hero readouts use the cockpit's Antonio face — 200 px for speed, 64 px for
  power — instead of the same-size DSEG7 pair, so speed dominates and the power
  number is clearly secondary.
- The power ring's `MAX` label now shows the ring's full scale (the same value
  as Settings → Bike → `Power max`) rather than the session peak, which made a
  third-full ring sit next to "MAX 1.5 kW".
- The centre column was re-spaced (battery digits no longer collide with the
  level bar), the bottom strip gained its missing `V` unit and a **ride time**
  cell, and the cruise badge no longer touches `SETTINGS`.
- Cruise status moved out of the top bar: the cruise icon and the target speed
  now sit just above the speed ring, where the eye already is.

## v1.3.42 / app 0.3.51 — 2026-11-13

Bug-fix release. Two behaviour fixes on top of 1.3.41; no new screens.

### The Twin Arc white screen (fixed)

- The dashboard could freeze on a white screen — most reliably on **Twin Arc**,
  right after the boot splash. The media poller (`music_info_view`) hides its
  "container" whenever no track is playing, a trick written for the GUI-Guider
  themes whose music tile sits inside a `music_info` container. Twin Arc parents
  its tile **directly on the screen**, so the poller was hiding the whole
  dashboard screen; LVGL then drops every invalidation on a hidden object, so
  nothing repainted and the render watchdog's forced repaint was silently
  discarded too. The toggle is now skipped when the tile's parent is the screen.
  Verified on a Waveshare 4.3": Twin Arc holds ~10 fps where it froze at 0 fps.

### Android Auto auto-connect is off by default

- `aa_autoconnect` (Settings → "Reconnect to last phone on power-on") now
  defaults to **off** on a fresh/erased NVS. Existing saved settings are kept —
  turn it off on the device, or it stays on, if you enabled it earlier. The
  manual **Connect** button and the phone-initiated flow are unchanged.

## v1.3.41 / app 0.3.50 — 2026-11-13

Documentation and tooling release; firmware behaviour is unchanged from 1.3.40.

### A screen-by-screen user guide

- [`docs/ui-guide.md`](docs/ui-guide.md) (and
  [`docs/ui-guide.ru.md`](docs/ui-guide.ru.md)) render every screen the dashboard
  can show — all four dashboard themes, the JK-BMS pack screen, all four
  Settings tabs, the odometer dialog, the trip log and its chart, VESC Config,
  PAS, the speed sensor, Quick actions, the LISP editor, Realtime, the QR codes
  and the log viewer — straight from the simulator, with what each control
  does. The pictures are screenshots of the firmware's own screens
  (`make menus`), not mock-ups.
- `Super_VESC_Display/custom/lisp_editor.c`: build the LISP editor on Windows
  hosts too (`_mkdir` instead of the POSIX two-argument `mkdir`), so the
  simulator's `make menus` works on a MinGW toolchain.
- `Super_VESC_Display/lvgl-simulator/sim_drive.c`: add `menu bms` so the
  JK-BMS pack screen can be rendered and audited like the other menus.
- Every dashboard and Settings screenshot in the guide was regenerated from the
  current simulator, including Cockpit (Amber), Twin Arc and a connected
  JK-BMS pack; the Twin Arc section links the refreshed
  [`twin-arc-demo.gif`](docs/images/ui/twin-arc-demo.gif).
- Both READMEs now point at 1.3.41 / 0.3.50, mention the four themes and the
  JK-BMS source, and the hardware-validation warning refers to this release.

## v1.3.40 / app 0.3.49 — 2026-11-13

Since 1.3.36 this release line adds two dashboards and a second battery source.

### Two more dashboards

- **Cockpit (Amber)** — the Cockpit layout in the warm cyberpunk-amber palette,
  with DSEG7 segment numerals and amber bars on black.
- **Twin Arc** — two 270° rings for speed and power, battery/remaining Ah/range
  between them, a phone now-playing card beneath the rings, a green `CC nn`
  cruise badge in the status bar, and the five-cell telemetry strip. The speed
  face uses the 120 px DSEG7 subset with the KM/H label clear of the digits.
- Both are picked live in **Settings → Display** and are compiled for the
  800×480 boards only.

### JK-BMS over BLE

- **Settings → Bike → Battery Calculation → `JK-BMS (BLE)`** makes a paired
  Jikong pack the dashboard's SOC, remaining-Ah and range source. The pack
  screen (also opened by tapping the battery percentage) shows live SOC,
  pack Ah counters, voltage, current, power, temperatures, cell range, cycles,
  MOSFET state and model, and pairs a pack with `Search` / `Forget`.
- While the selected pack is offline or stale, the dashboard reads **N/A**
  instead of falling back to the controller. The Ah field always means
  **remaining capacity** — the pack's own counter in BMS mode, the Smart
  tracker's remaining Ah, or the controller percentage applied to the
  configured capacity.

## v1.3.36 / app 0.3.45 — 2026-11-03

### The odometer stops forgetting the end of the ride

- Keep the lifetime odometer on the display instead of reading the controller's
  counter every tick. The VESC only flushes its own odometer to flash every so
  often, so a key-off straight after a ride regularly lost the last few hundred
  metres. The mirror is `base + trip` at runtime, checkpointed into the raw trip
  log every 10 s — the same cadence as the trip samples — so a power cut costs
  at most one sample. A trip reset folds the finished trip into the base, and a
  VESC reboot is already handled by `trip_persist`.
- The checkpoint stores the **absolute** odometer, not the base: after a trip
  reset right before a power cut the log can end up with a checkpoint from the
  old trip next to a sample from the new one, and a base+sample pair from two
  different trips would either add the finished trip twice or drop it. An
  absolute value is correct in either order.
- Settings → Bike → **Odometer** shows the current total and opens a modal with
  a number keyboard to re-base it (a new controller, a frame swap, or a
  controller that was flashed). It edits whichever odometer the dashboard is
  showing — the VESC mirror or the BLE wheel sensor's.
- The first boot after the update adopts the controller's own counter (after two
  consistent readings, so a garbled frame cannot install a nonsense number), so
  the displayed total does not jump.
- The trip log now appends a small odometer-checkpoint record alongside each
  trip sample; the reader ignores them, so trip statistics are unchanged.

## v1.3.35 / app 0.3.44 — 2026-11-02

- Fix the P4 v3.x display startup panic in the MIPI DSI HAL. Leave the PHY
  reference clock unspecified so IDF selects XTAL for v3.x and PLL_F20M for
  legacy silicon, instead of forcing the deprecated legacy-only default.
- Bundle the corrected firmware in the companion APK.
- Initialize the P4 backlight PWM once, avoiding the duplicate GPIO 26
  reservation warning during display startup.
- Decoded the v1.3.34 v3.2 crash against its matching ELF: the abort originated
  in `_mipi_dsi_ll_set_phy_pllref_clock_source` before panel initialization.

## v1.3.34 / app 0.3.43 — 2026-11-02

- Add a separate `waveshare-rev3` build and release image for ESP32-P4
  rev3.x / v3.2. Keep the `waveshare` profile for v1.x boards.
- Use DIO/80 MHz flash, enable the PSRAM startup test, and disable the ROM
  watchdog implementation in the rev3 profile for initial bring-up.
- Read VBAT status using the register field macros shared by P4 v1.x/v3.x,
  instead of the struct field name removed from the v3.x headers.
- Use 80 MHz flash for the legacy P4 profiles too, avoiding IDF 5.5.6's
  unresolved HPM-DC helpers at 120 MHz without requiring a DC-aware bootloader.
- Advertise the revision-specific firmware profile over BLE and HTTP. Bundle
  both Waveshare images in the companion app and reject a firmware selection
  that disagrees with the detected profile.
- Require modern esptool in the recovery helper, check the connected P4
  revision before writing, and default to 115200 baud.
- Set Android compile SDK 36 explicitly for the existing flutter_tts dependency.
- Use NUL-terminating string copying in the CAN LISP stats parser and media
  title/artist cache and file paths so S3 passes the compiler's truncation checks.
- Mark release firmware and APK files as binary in Git to preserve their bytes.
- Hardware validation is still required; these changes do not establish that
  a particular board or display is electrically healthy.

## v1.3.33 / app 0.3.41 — 2026-09-18

### NOT TESTED ON HARDWARE

The panel used for testing broke mid-investigation, so this release ships
unridden — see the warning at the top of the README. What follows was built and
reasoned about, not driven.

### The square board: a receive path that cannot fail silently

- **CAN on the ESP32-S3 board does not work, and the cause is still unknown.**
  The dashboard boots, the driver comes up (`TWAI up: TX=6 RX=0 ID=2
  500 kbps`), and then not one frame is ever acknowledged: `tx_err` pins at 128
  and the bus drops off 21 times in the first 25 seconds with nothing received.
  Wiring, the on-board 120 Ω termination, bus speed and the board's own CAN id
  were all checked and none of them accounts for it.
- What did get fixed is a way that failure could have hidden. `comm_can`'s two
  tasks are the whole receive path, their stacks come from internal RAM — the
  scarce resource on that board, where the navigator worker already falls back
  to PSRAM — and the TWAI driver starts happily whether or not they exist. A
  failed `xTaskCreate` would have left a bus that is electrically alive and
  completely silent, with nothing in the log. The result is checked now, the
  stack falls back to PSRAM, and a start that cannot receive returns an error
  instead of pretending.
- **Android Auto is gone from the settings menu on boards that do not have it.**
  "Phone screen (3-finger)" and "AA Auto-Connect" were offered on the S3
  dashboard, where the gesture can only ever raise the navigator and there is no
  BT agent to page a phone. The simulator keeps both rows, because it draws the
  P4 panel.
- **The build itself had to be unblocked.** Every board stopped configuring with
  "Missing required kconfig option after retry": the registry pulls libpng, lz4
  and libjpeg-turbo under rules like `if: LV_USE_LIBPNG`, those options belong
  to LVGL 9, and we are on 8.3.11. Three stubs in `main/Kconfig.projbuild`
  answer it — with prompts, because the component manager reads options from the
  generated `sdkconfig.json` and an option without a prompt never arrives there.

## v1.3.32 / app 0.3.40 — 2026-09-16

### The route stops crossing the road for nothing

- **It used to tell you to cross over and then come straight back.** A
  carriageway, its cycleway and the pavement beside it are parallel lines in
  OSM, and on a city street they are tied together every 30-50 m — usually by a
  driveway crossing the pavement, not by a crossing anyone would use. The
  search priced an edge at length over the profile's speed and nothing else, so
  hopping between those lines cost a couple of metres and it took the hop
  whenever the pavement happened to cut a corner. Measured over 68 km of
  Kraków routes: 1.58 changes of line per kilometre, a third of them
  excursions shorter than 80 m — off the pavement and back within a block.
- Changing line group now costs a flat 10 seconds, and stepping onto a
  crossing another 10. There and back is 20 seconds, so a hop has to save
  around a hundred metres to be worth taking, and a cycleway with a short gap
  in it no longer throws the route onto the carriageway. Same 68 km: 0.58
  changes per kilometre and 0.01 short excursions, for 5-7 % more time. A
  crossing is transparent to the rule — pavement to crossing to pavement is
  staying on the pavement, not changing line.
- **The arrival time was about to start lying.** It was the search's own cost,
  which until now happened to equal the riding time; with penalties in it an
  eight-kilometre ride would have gained four minutes out of nowhere. Riding
  time is summed separately from the legs now, and the penalties steer the
  route without ever reaching the rider's ETA.
- The Python reference under `scripts/mapgen` carries the same two penalties,
  because the golden test pins the Dart router against its numbers; a
  regression test now counts changes of line per kilometre, so losing a penalty
  fails the suite instead of quietly returning the saw.

### Send a picture of the problem, not a description of it

- "The speed was blank" and "the speed read 0" are the same sentence and
  different faults. One tap on the log screen now gathers four attachments into
  a share sheet: a screenshot of the app taken from its render tree, a JPEG of
  the head unit's panel, the head unit's own log, and the app's journal. The
  gatherer takes a written note to head the journal with, but nothing asks for
  one yet — the button sends straight away, and the rider types what happened in
  the message they attach it to.
- Each attachment is best-effort and none of them can sink the report: a head
  unit that is not connected, a panel too busy to snapshot, a filesystem that is
  not mounted — each costs one attachment. The log comes down even when the
  picture does not, because a panel too busy to photograph is itself worth
  reporting and then the log is all there is.
- The capture already existed on the firmware side but was locked inside the
  UART debug bridge, which cannot be enabled on the ESP32-S3 board at all: it
  adds 60 KB to an image whose internal RAM is already down to single-digit
  kilobytes, and the board stops advertising over BLE entirely. `lv_snapshot` is
  no longer tied to `CONFIG_DEBUG_UART_BRIDGE`, and the capture lives in
  `main/screen_capture.c`, which holds the LVGL lock only for the render and
  frees both PSRAM buffers before returning.
- The app asks over the file channel it already uses, as `FOP_SNAPSHOT` (0x09),
  answered like delete or mkdir; the files then come down as ordinary
  downloads. The request carries no path — the firmware chooses where they land,
  so an app of any age cannot aim a JPEG at another file. It runs on the file
  worker, not the BLE host task, because the encode is slow and the host task
  must not wait on a lock.
- Neither half is exercised on hardware yet: the board and the phone were both
  unplugged when this was built.

## v1.3.30 / app 0.3.38 — 2026-09-16

### The navigator reaches the square board

- The ESP32-S3 dashboard board gets the navigator, which until now compiled only
  for the P4 head units. It never needed the Android Auto stack: the phone
  pushes map tiles, position, route and manoeuvre over BLE and the head unit
  composes the picture itself, so nothing here wants the PPA blitter or the BT
  agent. It follows its own `NAV_ENABLE` now, and the view size is asked of the
  display instead of being wired to 800×480 — wired wide, it asked the phone for
  a screenful and a half more tiles than the square panel shows.
- **The navigator's worker task was never created there.** Its 8 KB stack comes
  out of internal RAM, and by the time the BLE bridge registers its services the
  largest free block on that board is 7.7 KB. `xTaskCreate` failed, nothing
  checked the result, and "ble_nav ready" was logged anyway — so the phone's
  greeting went into a queue nobody read and the panel sat on "Waiting for the
  navigator app" with no error anywhere. The result is checked now and the stack
  falls back to PSRAM, which is sound on a board that already runs its code from
  there.
- **The two navigator characteristics were gated on Android Auto**, so the square
  board never exposed them — and the app looks them up right after connecting,
  which made it fail to attach at all.
- **The phone only streams tiles while it is told the navigator is the live
  screen.** On the head units the rider's three-finger gesture says so; with no
  Android Auto to swap with, a phone with the map open greeted a dashboard for
  ever. The first greeting of a link raises the navigator now; the gesture still
  toggles back.
- **Temperatures came back to the 480 dashboard.** They were placed at the wide
  row's coordinates — off the right edge of a 480 panel — on every temperature
  update, so the cells emptied moments after the screen was built. The
  single-head geometry is read off the widgets now; the wide panel's arithmetic
  reproduces its old numbers exactly.
- Settings fits the square panel: type stepped down by role, the grey notes moved
  under their captions instead of across them, and the clock row is laid out from
  the right edge — measured at 480 it had seven overlapping pairs. The
  firmware-version block lists only the processors a board carries, instead of
  permanent "(unknown)" rows for a BT agent and a C6 the S3 does not have.
- **The tile cache leaves 768 KB of PSRAM alone.** Ninety-six slots is 12 MB of
  tiles against the 5.7 MB free on that board, and it grew until the allocator
  refused it — the loser being the notification bridge, whose reassembly buffer
  is a single 192 KB block. Three hours on the bench logged 275 failures of it in
  the first four minutes.
- The BLE link to the VESC answers faster: polls ran at half the CAN rate and
  every round trip cost two 15 ms connection intervals. 130 % and 10 ms keep some
  slack for the phone and the sensors while feeling close to CAN.

Known and not fixed: Wi-Fi does not come up on the S3 board — `app_main` sticks
in `wifi_manager_start` with 3.6 KB of internal RAM left, so the web UI and
Wi-Fi OTA are unavailable there. USB and BLE OTA work. The jc4880 image is down
to 14 % of its slot (708 KB) and wants watching.

## v1.3.29 / app 0.3.37 — 2026-09-14

### Settings that stack no more

- **Every tab drew its rows on top of each other.** The blocks are in source
  order and each names the page it belongs to, so a page is visited several
  times — Display four, Connection three — and switching pages reset the
  vertical cursor each time. Every revisit started again at the top and drew over
  what was there: "VESC link", "Phone screen" and "AA Auto-Connect" all on one
  line. Each page keeps its own cursor now, and the result was walked
  statically rather than trusted again.
- **Settings → System can boot the other OTA slot.** An update always writes the
  slot that is not running, so the previous firmware is still in flash, complete
  and bootable — there was simply no way to reach it from the device, which is
  the wrong answer when the new firmware is what made the screen unusable. The
  row shows what is in that slot, and the button takes two taps because the
  second one reboots.
- The concept dashboards are gone, and captions stop at the controls they label.

## v1.3.28 / app 0.3.36 — 2026-09-14

### A link that asks who it is talking to

- **The BLE link to the VESC connected and then carried nothing.** Every request
  with a target id was wrapped in `COMM_FORWARD_CAN`, so a display wired straight
  to the controller — a BLE module on its UART — asked that controller to forward
  the packet onto CAN addressed to itself. Nothing on the bus answers that: every
  poll timed out, the dashboard stayed empty, and the log said nothing at all.
- The setting is three-way now (Automatic / Directly / Through the adapter's CAN)
  and defaults to Automatic: the link asks the device on the other end which CAN
  node it is, sends straight to it, and wraps only what is addressed elsewhere —
  so a second head behind a direct link is still reached the long way round. The
  VESC link screen reports what it found and how many requests came back, which
  is the difference between a dead link and a working one nothing was showing.
- Second-head freshness over BLE was exactly one poll period wide, so the flag
  flipped on and off and took the dashboard down with it each time. Three periods
  now.
- **Settings is four tabs** instead of one 2000-pixel scroll, and everything about
  reaching the controller — target id, second head, the display's own CAN id, bus
  speed — moved onto the VESC link screen, where the rest of that decision lives.

## v1.3.24 / app 0.3.24 — 2026-09-12

### A search that finds the house

- FIND answered "nothing" for an address that is in the index. The street is
  written "Stefana Grota-Roweckiego 51b" and a rider types "grota roweckiego
  51b" — without the first name, without the hyphen — and the old lookup needed
  one unbroken run of characters. The word-wise match ships here: checked against
  the real index, the old code returns no hits for that query and the new one
  finds the house.

## v1.3.23 / app 0.3.23 — 2026-09-12

### Three things the first ride with the new map screen showed

- **The recentre button was an empty box.** It asked for LVGL's GPS symbol,
  and the panel's font carries Latin, Cyrillic and punctuation — no symbols at
  all. It says GPS in plain letters now, like the zoom glyphs and FIND beside
  it.
- **The map moved in hops.** Between the phone's twice-a-second position
  messages the head unit carries the view forward itself, and that step was
  only taken when nothing else had arrived — which, while tiles are streaming
  in, is never. The map sat still and then jumped. The step keeps its own
  clock now, ten times a second, whatever else is going on.
- **Search wanted the street spelled exactly.** A hit had to be one unbroken
  run of characters, so "grota roweckiego" found nothing: the street is
  Stefana Grota-Roweckiego, and both the missing first word and the hyphen
  broke the run. Words are matched one by one now, in any order, each having
  to start a word in the name — and a house number is just another word, so
  "grota 12" finds the address without writing the street out in full first.

## v1.3.22 / app 0.3.22 — 2026-09-12

### The position keeps coming with the phone in a pocket

- Guidance stopped the moment the app was put away, and the head unit's map
  stopped with it. Not a permission the rider had missed: Android gives a
  backgrounded app a location fix a few times an hour, and nothing in the app
  lifted it out of that. The manifest said so in a comment — "guidance is
  foreground-only" — which is a fair description of a navigator that only
  works while you are looking at it.
- The foreground service that already holds the BLE link now declares the
  location type, and an app with such a service running counts as in use for
  as long as it does. While-in-use permission is enough with that in place, so
  there is no "allow all the time" trip to Settings.
- Location is asked for at startup rather than when the navigator first wants
  a fix, because Android 14 refuses to start a service of that type without
  it. A phone where it is refused gets no background service — the app still
  works while open — instead of a crash.

## v1.3.21 / app 0.3.21 — 2026-09-12

### The head unit's map can be dragged

- Tapping the map offered the spot as a destination, which is in the way of
  the thing a map is for, and a pocket or a bump could trigger it. The tap is
  gone — somewhere to go is typed on the panel's keyboard — and the touch
  belongs to the map: drag it and the view moves. A button under the zoom pair
  puts it back on the rider, and is only there while it is away.
- The view was centred on the rider by construction, so the rider's marker was
  simply drawn in the middle. Dragged away from them it is placed like the
  route line is, and allowed off the screen — which is the honest answer when
  the rider is no longer in view.
- The phone follows what the head unit is looking at. It sends tiles for the
  ground around the rider, so a dragged view would otherwise stop at the edge
  of whatever had already arrived; a new message says where the map has been
  moved to and the phone keeps that covered instead. Where the rider actually
  is still travels as before, because that is what draws their marker.
- One message per drag, when the finger lifts: tiles begin arriving a moment
  after the gesture rather than during it.

### Guidance that starts with the phone away

- Yesterday's battery fix decided once, on the way into the background,
  whether the receiver was still needed, and never looked again. Picking a
  destination on the head unit with the phone already in a pocket therefore
  began a route that never got a position. The question is asked again now
  whenever the answer can change, and a connected head unit keeps the receiver
  on whatever it happens to be showing at that moment.

## v1.3.20 / app 0.3.20 — 2026-09-12

### The app stops working when there is nothing to work on

- **A core, spinning.** The loop that feeds the head unit waits "until the
  next position is due" between passes, and that is "now" until a first
  position has actually gone out — exactly the state of a phone with no head
  unit connected. So it ran as fast as the event loop would carry it for as
  long as the navigator screen existed, and a phone with the app merely open
  was spending a core on it. It now recognises having nothing to do and waits
  a couple of seconds before looking again.
- **A receiver that never switched off.** The navigator asked for positions at
  the best accuracy the phone can manage and nothing ever cancelled that:
  leaving the app running in the background kept the GNSS chip on until the
  screen left the stack, which for a rider who opened the navigator once is
  the rest of the day. It is released when the app goes away and taken again
  on return — unless the fix is genuinely needed while hidden, which is two
  cases and only two: guiding a route with the phone in a pocket, and feeding
  a head unit that is showing the map.

### Searching for a village finds the village

- Typing "tyniec" offered every house on Tyniecka and never Tyniec itself.
  The index held addresses and named POIs; a settlement is neither — OSM tags
  it `place=village` — so it was drawn on the map and absent from search, and
  every hit came from the street named after it. Places are indexed now.
- Ranking had to follow: a name is a prefix of every street named after it,
  so the village sat behind a hundred addresses, and the panel then sorts by
  distance, where somewhere a few kilometres out loses to a doorstep two
  blocks away. What was typed in full comes first and stays first.
- **An index built before this has no places in it.** Download the region
  again to rebuild it.

### Saving the map says which tile it is on

- The card counted tiles and bytes, and a count that stops moving says nothing
  about why. It now names the tile the request is out for, so a slow tile
  looks different from a job that has quietly died.

## v1.3.19 / app 0.3.19 — 2026-09-12

### Two things the first ride with the navigator showed

- **Blank squares on the map while panning.** The tiles were there — decoded
  and waiting in the store — but their squares stayed empty. Composing a view
  needs the back buffer, and that buffer is held from the moment a frame is
  committed until the screen has shown it, 50 to 100 ms. Tiles arrive faster
  than that, so most of them asked for a redraw that was quietly dropped, and
  nothing asked again: the sweep that would have caught it only runs after
  120 ms of silence, which a stream of tiles never gives. A dropped redraw is
  now remembered and taken as soon as the buffer frees.
- **The stop button sat on top of the distance left.** The buttons were pinned
  a fixed distance off the bottom of the phone screen and the info bar grew up
  to meet them — with a download button in it, or a longer sentence, the two
  overlapped. They are one bottom-anchored column now, so neither has to guess
  how tall the other is.

## v1.3.18 / app 0.3.18 — 2026-09-12

### The controller can be reached over Bluetooth instead of CAN

- The head unit now talks to the VESC over Bluetooth as well as over the CAN
  bus: it connects as a GATT central to a **VESC Express** adapter over the
  Nordic UART Service — the same link VESC Tool uses — so a display can be
  fitted with no CAN wiring at all. Pick the transport in **Settings -> VESC
  link**; it applies immediately, no reboot. The adapter is paired by scanning
  from that same screen, and its address lives in its own NVS namespace, so it
  survives the settings Reset button the way the sensors do.
- Nothing above the transport changed. The dashboard, the quick-action drawer,
  pedal assist, the LISP editor, the config menu and VESC Tool bridged from the
  phone all go through one new seam (`vesc_link`), and replies from either
  transport land in the same dispatcher they always did.
- A VESC Express sits on the CAN bus next to the controller, so requests are
  wrapped in `COMM_FORWARD_CAN` addressed to Target VESC ID — that is what
  VESC Tool's "scan CAN bus" does. The switch on the link screen turns it off
  for a setup where the adapter itself is the target.
- Pedal assist keeps its 20 Hz setpoint stream, with one rule the CAN path
  never needed: a setpoint older than 100 ms is dropped rather than sent. A
  stalled link would otherwise flush a burst of currents the rider asked for a
  second ago; dropping them lets the script's own 0.4 s window coast the motor,
  which is what a lost CAN frame did anyway. The count is on the link screen —
  if it climbs while riding, the link is not keeping up.
- The LISP script gains a reply-id sentinel: 255 means the request did not
  arrive over CAN, and the script answers on the interface it came in on. The
  CAN path is byte-identical. **An older script on the controller still works
  over CAN, but over Bluetooth it will not answer the drawer or the
  cruise/profile readout** — reflash `lisp/main.lisp` when switching.
- Two things Bluetooth cannot do: the head unit no longer shows up in VESC
  Tool's CAN scan (it is not on the bus), and a VESC Express holds one link at
  a time, so VESC Tool on the phone must disconnect first. Second-head
  temperatures, broadcast on CAN, are polled once a second instead.
- Not yet verified on hardware.

### Navigator picture from the phone

- The head unit can now show the companion app's navigator: the phone renders
  the map — it has the route, the graph and the tiles — and streams what to
  show as small JPEG frames over the existing Bluetooth link. Two new
  characteristics on the NotifBridge service (`...000B` control, `...000C`
  data) carry one frame at a time; the P4 decodes with its hardware JPEG
  engine, scales to 800x480 with the PPA and shows the picture through a
  single `lv_img`. The head unit draws no map of its own.
- New on-device setting, **Settings -> Phone screen**: what the 3-finger hold
  brings up from the dashboard, Android Auto (default) or Navigator. Only one
  of them can own the panel, so it is one choice rather than two switches. An
  Android Auto session is untouched in Navigator mode — its video is dropped
  the same way it already is while the dashboard is up.
- The phone is told when the navigator screen is and is not the live screen,
  and sends nothing while it is not — a parked bike or a rider looking at the
  dashboard costs no air time. Unchanged pictures are not re-sent either.
### The head unit draws the map itself

- Sending a whole picture for every few pixels of movement was always going
  to be a slideshow: a frame is 20 KB, the link carries 13-15 KB a second, and
  it stops entirely when the phone's screen goes dark. The head unit now keeps
  the map tiles the phone has already downloaded — each one crosses the link
  once — and the phone says only where the rider is, twelve bytes at a time.
  The map is redrawn on the head unit from memory, so it moves as often as the
  position arrives and keeps moving with the phone in a pocket.
- New messages on the same characteristics: TILE_BEGIN/TILE_END carry one
  tile (PNG or JPEG, the format travels with it), VIEW carries the rider's
  position, zoom and heading. The picture path is untouched and still works.
- Tiles are decoded on arrival and held as RGB565 in PSRAM, up to 96 of them
  (12 MB of the 25 MB free), least-recently-used first out. PNG is decoded by
  libpng, which the LVGL image decoder already brings in; JPEG goes through
  the hardware decoder.
- Measured on real tiles across three zooms: PNG as OpenStreetMap serves it
  averages 24 KB, JPEG q80 averages 18 KB. PNG is kept anyway — the phone
  forwards what it already holds without transcoding, and coloured labels stay
  crisp. A screenful is 15-20 tiles, so about 30 seconds on first arrival;
  keeping up at riding speed costs around 1 KB/s.
- Verified on a Guition JC4880 with a phone: a screenful of 30 tiles (the
  panel plus a ring) lands in about a minute at 13 KB/s, a PNG decodes in
  30-35 ms, and composing the whole 800x480 view from what is held takes
  17-19 ms — so the map redraws on every position update with room to spare.
- Four things the bench turned up, all fixed: the head unit's screen state
  could be announced before the app had subscribed, leaving it convinced the
  display was showing something else; tiles were chosen in square rings while
  the panel is a wide rectangle, so off-screen corners went over before the
  ground either side of the rider; an acknowledgement sent right after sixty
  chunk writes could be dropped by a congested host, and the phone then sent
  the whole tile again; and the bridge re-bound to whichever connection wrote
  last, which with two links from one phone flipped the owner several times a
  second. The binding is now sticky until its owner goes quiet for five
  seconds, and the app cancels a queued connection before asking for another
  so the second link stops happening in the first place.

### Picking where to go on the head unit

- Tap the navigator map on the head unit and it offers that spot as a
  destination; confirm and the phone routes there and starts guiding. The
  head unit composed the view, so it already knows which patch of ground
  every pixel is — the tap becomes a coordinate without asking the phone
  anything. It travels back as a nine-byte notification on the same
  characteristic the tiles use.
- Groundwork for entering an address there too: this is the reverse channel
  that was missing, and the search will use it.

### A map that never goes bare, and moves

- The rider's speed and battery charge now sit over the navigator map, in the
  same typeface Android Auto gets (Antonio), read from the same place, with
  the cruise indicator lighting up beside the speed when cruise is engaged.
- Two blurred fallback layers under the detail tiles, three and six zoom
  levels out. One tile of the widest is twenty kilometres across, so a couple
  of them blanket a whole region: move faster than 25 KB tiles can arrive —
  or jump somewhere nothing was cached — and the map goes chunky rather than
  empty. The phone sends them before anything sharp, and the ring around the
  panel last of all.
- The map now moves between position updates instead of stepping twice a
  second: the phone includes its speed, and the head unit carries the view
  forward at the last heading and redraws about seven times a second.
- Composing a frame costs 26 ms, down from 155 ms when the layers were first
  added. Three things got it there: blitting per tile rather than per screen
  pixel, writing one row of a scaled band and copying it down the rest, and
  drawing the blurred layers only in the gaps the detail tiles leave — with
  the map caught up, the coarse passes cost nothing at all.
- Tiles no longer wait on position updates while the map is filling: a
  screenful lands in about 8 seconds rather than 15, and the whole ring in 21
  rather than 41. A tile that is neither cached nor reachable is skipped
  within the pass instead of costing one.
- Both ends now ask the radio for the fastest link they can (a 251-byte
  link-layer packet and the 2M PHY). Both are accepted, and neither changed
  anything: 25 KB takes 49 writes and 780 ms, which is one ATT write per
  connection interval. The phone's stack sends one and waits, so the round
  trip is the limit and air time never was.

### The line, the turn, and a dot that stays put

- The route now travels to the head unit as a polyline (up to 2000 points,
  a tenth of a micro-degree each) and is drawn there under the rider — a blue
  line inside a white casing, the way a map draws a road, so it reads over
  both the sharp tiles and the blurred fallback.
- The manoeuvre is drawn as well: a plate in the top-left corner with the
  arrow for the turn ahead (eleven kinds, from a slight bend to a U-turn and
  the finish flag), how far it is in metres or kilometres, and underneath it
  what is left of the whole route as "3.2 km | 11 min". Off route, the plate
  turns red and says so. The arrows are drawn as a single polyline with the
  head retraced, because LVGL draws one line at a time and a separate
  arrowhead came out detached.
- The rider's dot no longer jumps. Dead reckoning between updates always
  drifts from where the phone says the rider is, and snapping back on every
  arrival was visible twice a second; the view now eases a quarter of the way
  towards the reported position on each redraw and only jumps when the two
  disagree by more than a couple of hundred metres. Frames are also spaced by
  the timer alone — a position arriving mid-frame used to trigger an extra
  redraw and the motion came in pairs.
- Drawing the line cost 40 ms of the frame at first: a Mercator projection is
  a logarithm and a tangent in double precision, this chip has no
  double-precision hardware, and every point was being projected twice.
  Points outside a screen-and-a-margin box are now discarded on latitude and
  longitude alone, the rest are projected once, and a segment that runs off
  the panel is clipped before it is walked pixel by pixel. `navstat` times the
  line on its own, which is how the numbers below are known rather than
  guessed: **composing the map is 18-26 ms and the line adds 5-15 ms** of
  scattered writes on top, a little more with a long route on screen. It is
  cache misses, not arithmetic — the same line drawn as bars, as squares or
  swept along rows costs much the same.
- When the head unit has to drop a tile to make room it now tells the phone,
  which sends that tile again next time it is needed. Without it an eviction
  left ground that stayed blurred for the rest of the ride. The store holds 64
  tiles (8 MB), down from 96 — a screenful plus its ring is 30, and the spare
  PSRAM is worth more than the extra history.

### No double precision left on the frame path

- This chip has hardware for single precision and emulates double in
  software, and the navigator kept learning that the hard way — 40 ms a frame
  for the route projection, 28 ms for the heading arrow. So the doubles are
  gone from everything that runs per frame or per point.
- Positions are now tenths of a micro-degree in `int32_t` — the unit the wire
  already uses, about eleven millimetres — all the way through the view, the
  dead reckoning, the destination taps and the search results. Integers also
  fix the accumulation: the easing towards each reported position is now an
  exact quarter of an exact difference, eight times a second, with no drift
  of its own.
- Tiles are addressed in `int64` arithmetic, exactly. The one logarithm left
  on the frame path is the view centre's own latitude, in single precision;
  everything else — the route's points, the tap that becomes a destination —
  is placed relative to that centre with two multiplies, which is both exact
  and free.
- `scripts/nav_proj_check.c` holds the formulas next to the double versions
  they replaced and prints the disagreement: **under a pixel for the view
  centre up to zoom 17 (1.8 px at 18, where a float can no longer hold 67
  million pixels), and exactly zero for everything placed relative to it.**
  It earned its keep immediately — the first run found a constant ten times
  too large, which would have put the latitude past a right angle and the
  whole map at NaN.
- Composing a frame is **26-27 ms** now, from 33-40 before.

### A bug hunt around the edges

Five things the probing turned up, all fixed:

- **A quiet moment could park the navigator for good.** The head unit sent its
  screen state only to the link holding the bridge binding. Switch the panel
  to the dashboard and back, and in that silence a second phone's
  notification took the binding — so the phone the rider was navigating with
  never heard that the screen was live again, and since it only writes when
  it believes the screen is live, it never wrote again either. State and
  "my tile store is empty" now go to every subscribed link, because they are
  facts about the panel rather than answers to anyone in particular; and the
  phone greets the head unit every five seconds while it is told the screen
  is not its own.
- **"Looking..." could hang for ever** when no answer came back. Seven seconds
  and the panel says "No answer from the phone".
- **A stale verdict stayed under a shrinking query**: deleting back to one or
  two letters left "Nothing found" on screen. It returns to the prompt.
- **Coordinates could not be typed at all.** LVGL's letters layer has a
  decimal point but no digits, and its symbol layer has digits but no point.
  A "123" button switches to the number pad, which has both — and a house
  number in a street search was equally impossible before. "50.06 19.93" on
  the panel now comes back as a place to go to.
- **The keyboard remembered the number pad.** Look up one pair of
  coordinates, and every search after it typed digits into a box expecting a
  street name — three characters never accumulated, so nothing was ever sent
  and the panel simply sat there. Found by a soak, which stopped getting
  answers after its first coordinate round. It opens on letters now.
- **A coordinate between -1 and 0 lost its minus** in the log and in
  `navstat`: the integer part of -0.5 is zero, and printing that as a number
  drops the sign. The sign is printed on its own now.

### Two phones, one panel

- A spare phone with the app installed is enough to break the navigator, and
  on the bench it did. It held both of the head unit's peripheral slots (its
  older app opened two links at once), kept the notification bridge bound by
  sending a steady trickle of notifications, and the phone the rider was
  actually navigating with could not write a single byte: its greeting came
  back refused, and the app — told nothing else — reported "Display firmware
  is too old" and switched the navigator off.
- Three fixes, one per link in that chain. A navigator write now takes the
  bridge binding on the spot rather than waiting for the owner to go quiet:
  whoever is drawing the panel outranks whoever is sending notifications. A
  refused greeting no longer means "no support" — the app keeps the channel
  and greets again every five seconds until the head unit answers. And the
  app cannot open two links any more, which is what filled both slots.
- The head unit also stopped trusting its own link count: it was kept by
  adding and subtracting on events, one missed disconnect left it
  permanently high, and since it decides whether to keep advertising, the
  head unit then quietly stopped being findable. It asks the stack now.

### Which way the rider is pointing — and why the map stays north-up

- The marker is an arrow along the course now, with a white casing, and falls
  back to the plain dot when the rider is standing still (a parked bike
  pointing somewhere definite is a lie).
- Heading-up was measured before being decided against. The panel has no
  hardware for an arbitrary-angle rotation — the PPA turns in 90-degree steps
  — so track-up means warping all 384000 pixels between two PSRAM buffers
  every frame. A new bench command, `navwarp [degrees] [block]`, does exactly
  that and times it: **38 ms at 30 degrees and 118 ms at 90**, against a frame
  that composes in 33-40 ms and an LVGL flush that already costs 57 ms on the
  same core. So the map stays north-up and the marker carries the heading.
- The arrow itself cost 28 ms a frame at first, which is the same lesson as
  the route line: its three edge tests per pixel were in double, and this chip
  has no double-precision hardware. Vertices in double (three a frame), fill
  in integers — and `navstat` now splits the frame into composing and the
  cache flush, which is how the 28 ms was found rather than guessed at.

### Typing an address on the head unit

- A **FIND** button on the navigator screen opens a keyboard on the panel.
  Type a street, a place or a pair of coordinates; the phone looks it up in
  the offline index that came with its map — so this works with no signal at
  all — and sends back up to six answers, nearest to the rider first, each
  with how far away it is. Tap one and the phone routes there, the same path a
  tap on the map already took.
- Two new messages: `0x16 SEARCH` carries the typed text up (the only
  head-to-phone message with text in it), and `0x0B FOUND_BEGIN` carries the
  answers down — count, byte length, then one entry per result. A count of
  zero is a valid answer and the panel says "Nothing found".
- Names are cut to what the panel can hold without splitting a UTF-8
  character in half — both halves of that matter, a dangling continuation
  byte and a lead byte whose tail was cut are equally broken, and either draws
  as a box.
- The keyboard gets Montserrat rather than our subsetted font: its backspace,
  enter and hide keys are FontAwesome glyphs, and without them the bottom row
  was four empty boxes (the same trap as the zoom buttons).

### A head unit that rebooted got no tiles at all

- Found while testing the search: reboot the head unit with its navigator
  screen up, and the phone reconnected, sent positions — and not one tile,
  for ever. Its visibility never changed, and the only signal that a store is
  gone was a visibility change.
- The head unit now says so itself: alongside STATE it sends `0x17 EMPTY`
  whenever its tile store is empty, and the phone forgets everything it
  thinks it has sent. Verified: `reboot` on the panel, hands off the phone,
  39 tiles and a full screen within half a minute.

### Telling the head unit a ride is over

- Alexey, watching the panel: "а куда делась синяя линия". The line had gone
  off screen and the plate above it read "0.0 km | 0 min" in arrival red —
  because the phone had no way to say that the ride was finished. It sends
  a route when there is one and nothing when there is not, so the head unit
  kept drawing the last one.
- A route of zero points now means "forget it": the line and the manoeuvre
  plate come off, and the panel is a plain map again. The phone sends it
  whenever the route it was drawing goes away — arrival, a cleared route, a
  cancelled ride.

### Zoom, on both screens

- Two buttons on the head unit's map, `+` and `-`, from z14 to z18, with the
  level shown between them. The rider is the one looking at that screen, so
  the panel changes level immediately and the phone is told afterwards — it is
  the only end that can fetch tiles. A new notice on the same characteristic
  (`0x15 ZOOM`) carries the level; the phone switches everything it sends,
  detail tiles, fallback layers and position, to it.
- Nothing goes bare in between. The composer now also tries the level either
  side of the one it is drawing — one out gets doubled, one in gets halved —
  so the two seconds before new tiles arrive show a coarser or softer map
  instead of an empty slate. Verified on hardware: z17 to z18 drew from the
  tiles already held, and z16 filled the whole panel from 3 real tiles plus
  halved z17 ground.
- The phone's own map gets the same pair of buttons, above the follow control.
  Pinch still works; two thumb-sized buttons are what works one-handed.
- The translucent plates behind the readouts sit a little taller: Antonio's
  digits reach the top of their line box, and a two-pixel pad made the grey
  look cut off.

### Two wires that were never connected

- The head unit's eviction notices and its destination taps both stopped at
  the phone's background isolate: the subscriptions were declared, cancelled
  on disconnect — and never actually made. The eviction one is what made a
  long ride go blank. The head unit holds 64 tiles, a ride outgrows that in a
  few kilometres, and the feed never sends the same tile twice; with the
  notices lost, the panel dropped ground it still needed and the phone
  believed it had already been sent. The symptom was a map that stopped
  filling while the position kept updating — `tiles 0/12` in `navstat` with 64
  tiles in the store. Both are wired now, and a 3 km simulated ride holds
  12/12 with 154 evictions behind it.
- A tile the phone cannot get is no longer written off for the session. Two
  failures used to retire it permanently, which is fine for a tile the head
  unit refuses and wrong for the far more common case — not cached, no signal
  yet. It now waits thirty seconds and is asked for again.

### The mirror in the app is gone

- The navigator screen no longer carries a thumbnail of a second, smaller map
  rendered for the head unit. The head unit draws its own map from the tiles,
  so the picture path had nothing left to do: the frame streamer, the JPEG
  encoder and that second map are all deleted from the phone. What is left in
  its place is a one-line badge, and only when something is actually wrong —
  a firmware too old to speak the tile protocol, or a display showing another
  screen.
- That also takes out one cause of repainting: the screen rebuilt its whole
  widget tree on every feed status change — once per tile sent — the
  thumbnail's own map included. Nothing subscribes to the feed's counters any
  more.
- And the blink itself, which turned out to be something else: while a region
  downloaded, the map asked its tile layer to reload every hundred tiles. A
  reload drops and re-creates *every* tile on screen, so for one frame the map
  was bare — caught on a screen recording as a single frame at luminance 16
  against 160 either side, several times per download. Nothing resets the
  layer now; instead a tile that fails retries itself three times over
  twenty seconds, re-reading the cache each time in case the bulk download has
  landed it. Same recording after the change: 250 tiles downloaded, no frame
  below 145.
- The head unit still accepts pictures (`FRAME_*` and `navtest` are
  untouched), so the path is retired on the phone rather than removed from
  the protocol.

### After a head-unit reboot the phone waited for ever

- A head unit reboots on every firmware flash and every power cycle of the
  bike. It came back advertising and the phone did not reconnect — its log
  showed no connection attempt at all, for minutes, until the app was
  force-stopped. The code trusted Android's own autoConnect queue to survive
  a remote disconnect; it does not always, and certainly not after we cancel
  it ourselves to avoid a second link.
- A watchdog now re-asks for the link once it has been missing for two
  twenty-second ticks. Two, not one, and not on the disconnect event itself:
  with autoConnect that event fires as a matter of course, and re-arming on
  each one tore down a healthy link every few seconds — tiles slowed to one
  per twenty seconds and flutter_blue_plus began logging its two-second
  disconnect gap. Measured on the bench: `reboot` on the head unit, hands off
  the phone, connected again eight seconds after it finished booting with the
  tile feed running; 60 tiles in the following half minute and no link
  cycling at all.
- The tile store is back to 96 tiles (12 MB). Sixty-four looked like enough
  and was not: at zoom 18 a screenful plus its ring covers four times the
  ground, and a 1.6 km ride evicted 890 tiles — every eviction is reported to
  the phone, and a tile still wanted comes straight back, so the link spent
  the ride re-sending ground it had already sent.

### Reboots under a phone: the Bluetooth host ran out of stack

- The head unit restarted every few minutes with the navigator up. The panic
  text — captured by leaving a logger on the console rather than guessing —
  named the `nimble_host` task and a stack-protection fault, which is the
  hardware stack guard rather than a corrupted heap.
- Cause: every GATT write on the NotifBridge service is parsed on that task,
  and each branch of the callback declared its own flatten buffer — a
  notification chunk, an OTA chunk, a file chunk, a tile chunk. The compiler
  laid them out side by side, so about 1.5 KB of the task's 4 KB stack went on
  buffers that are never live at the same time. Adding the tile channel was
  what pushed a notification arriving mid-stream over the edge.
  All four branches now share one static buffer (the task is single and each
  callee copies what it keeps), and the task itself gets 6 KB. `navstat`
  reports its worst-case margin so the next squeeze is visible before it is a
  reboot.

- Debug bridge: `uimode [vesc|aa|nav|toggle]` reaches every full-screen mode
  without the 3-finger hold, `navstat` reports the frame and tile streams (mode, tiles
  accepted and rejected, decode and compose times, and which tiles the view
  is still missing), and `navtest` puts
  a locally-made frame through the decode-and-scale path so the picture chain
  can be checked without a phone. The bridge's console now follows the board:
  on one whose console is the USB-Serial-JTAG port (the Guition JC4880 brings
  out no UART0 header) the REPL binds there instead of UART0.
- Verified end to end on a Guition JC4880 and a phone: frames arrive within
  a second of the navigator screen coming up, decode and scale to the full
  panel in 7-9 ms, and land at 10-26 KB each. Panning the map continuously
  moves about 0.6 frames a second; a map that is not moving sends nothing at
  all. Switching the head unit to the dashboard stops the phone (it captions
  the preview "Display is on another screen"), switching back resumes within
  a second, and a head-unit reboot reconnects on its own.

## v1.3.17 / app 0.3.17 — 2026-09-09

### Waveshare microphone actually works

- 1.3.16 shipped the Android Auto microphone dead on the Waveshare 4.3: the
  two MEMS mics sit on ES7210 inputs MIC1 and MIC3 (MIC2 is the echo-cancel
  reference fed from the speaker output, MIC4 is unconnected), while the code
  read MIC1/MIC2 as a plain I2S stereo pair — a mode in which MIC3 never
  reaches the ESP32-P4 at all. Found by tapping the mics with all four inputs
  captured at once; only ADC1 and ADC3 moved. The ADC is now driven the way
  Waveshare's own demo does it (three inputs selected, which puts the chip in
  TDM so all four channels arrive on one line), the two mics are averaged
  into the mono stream, and the input gain went from 24 to 30 dB. Guition
  JC4880 (ES8311 ADC) is unchanged and worked already.

### Touch

- Android Auto ignores contacts shorter than 250 ms: a press is reported to
  the phone only once the finger has stayed down that long (at the touch-down
  point, then caught up to where the finger is), and a shorter contact sends
  nothing. Stops vibration, knuckles and raindrops from tapping things;
  fast flicks under the threshold are lost — deliberate.
- Groundwork for a smaller Android Auto viewport inside the 800×480 frame
  (video margins): touch is reported relative to the phone's content area and
  the touch-screen descriptor advertises that area. Margins ship at 0×0, so
  nothing changes on screen.

## v1.3.16 / app 0.3.16 — 2026-09-07

### Microphone to Android Auto

- The head unit's own microphone now feeds the Android Auto voice input. The
  phone has been asking for it all along (AVInputOpenRequest on the mic
  channel, previously logged as "not handled") — the request is now answered
  and, while a voice session is open, the on-board mic is streamed as
  16 kHz / 16-bit / mono PCM in 40 ms chunks. Gives Google Assistant voice
  input through the unit; the spoken reply still plays on the phone because
  the Speech audio channel is not advertised. Phone calls are unaffected
  (they ride Bluetooth HFP, which the BT agent does not do).
- Waveshare 4.3: MIC1 of the two on-board MEMS mics via the ES7210 ADC.
  Guition JC4880: mic on the ES8311's own ADC, compile-only. Kconfig
  `AA_MIC_ENABLE` (default on) removes the whole path — the phone then gets
  an "open failed" answer instead of silence.

## v1.3.15 / app 0.3.15 — 2026-09-06

Curated Android Auto branch: only the fixes and the changes that showed a
clear effect, without the experimental in-tree decoder. Not the 1.3.12-1.3.14
line (that stays on the video-perf branch).

### Android Auto reconnect and the Connect button

- A dropped session no longer strands the head unit. The socket gained TCP
  keepalive and receive/send timeouts, so a phone that leaves the AP silently
  (out of range, pocket) is noticed within ~15 s instead of hanging the session
  forever. A clean goodbye (ByeBye) is told apart from a lost link, and the
  phone is given a 3 s grace to restart projection on its own before the head
  unit kicks it off the AP.
- The BT agent leaves the air for the whole session (agent 0.6.4 -> 0.6.6),
  the way the reference dongles power their radio off, so a stray Bluetooth
  event can no longer make the phone restart projection mid-ride.
- **Connect now works.** Two dead paths fixed in agent 0.6.7: the phone it
  pages is the one that last ran Android Auto (not whichever paired last), and
  a Connect tap with the link half-up but no session tears it down so the phone
  re-runs the wireless setup instead of doing nothing.
- Agent updates no longer wipe the agent's own pairing. The OTA used to erase
  the agent's NVS on every write, so after each update the phone had to be
  re-paired; it now skips the NVS region.

### Screen

- The Android Auto idle screen shows the link state — Disconnected /
  Connecting... / Connected — in colour, with the step in progress as the
  subtitle and the IP / port on a dim third line.
- The backlight goes dark during flash erases and bulk writes instead of
  letting them tear the panel blue, and comes back a moment after the last one.
- The LVGL worker no longer busy-spins on core 0; it was starving Bluetooth and
  the idle task badly enough to trip the watchdog.
- A touch is ignored for 1 s after a dashboard <-> Android Auto switch so a
  stray finger doesn't land on the wrong screen.
- Boot-time "battery charged — reset trip?" prompt: the dashboard asks before
  resetting the trip instead of doing it silently.

## v1.3.11 / app 0.3.11 — 2026-09-02

### Faster firmware updates over Bluetooth

Why a BLE update took 10+ minutes: a 4.4 MB image went out as ~18 000
writes of 244 bytes, the phone stack issues them one per ATT round trip, and
four things kept each round trip slow:

- **Connection interval.** Nothing asked for a fast link, so the transfer ran
  at Android's default ~45 ms interval. The LISP editor already requests
  high priority (7.5–15 ms) for its transfers; the OTA path did not. Now the
  app requests it for the duration of the update, and the firmware asks from
  its side too on BEGIN (`ble_gap_update_params`, 11.25–15 ms — Android
  refuses anything shorter), reverting on failure.
- **Sensor initiator scan.** With a PAS or wheel-speed sensor bound but asleep
  (the usual state of a parked bike), the head unit keeps a connect attempt
  pending — and NimBLE's default connect parameters scan for the peer at
  100 % duty, sharing the radio with the phone link the whole time. The
  arbiter now scans 30 ms in every 100 ms (a sensor advertising at ~1 Hz is
  still caught within seconds of waking), and the OTA parks the arbiter
  entirely while receiving.
- **Chunk size.** The firmware's flatten buffer capped DATA writes at 244 B
  although both sides negotiate MTU 512. The buffer now takes 509 B and READY
  advertises that cap in its `detail` field; the app uses the largest chunk
  the cap and the MTU allow — half the writes. Older firmware sends 0 and the
  app keeps 244.
- **Ack fallback.** On Android's BUSY (TX credits exhausted) the app retried
  after 15 and 30 ms and then switched that chunk to an *acknowledged* write
  — one chunk per connection event. Under load that path swallowed most of
  the image. Retries now wait roughly a connection interval and stay
  unacknowledged for six attempts before falling back.
- Also: progress IPC to the UI isolate is throttled (was one message per
  chunk).

Note: the update *to* 1.3.11 still runs on the old firmware's side of the
protocol (244-byte chunks, no peripheral-side interval request, scan still
running) — only the app-side improvements apply to it. Updates *from* 1.3.11
onward get the full effect. Not hardware-measured yet.

## v1.3.10 / app 0.3.10 — 2026-09-02

### Android Auto no longer drops on a big video frame

- Field log (1.3.9, five minutes into a session): `aa_tls: decrypt: out_buf
  full (1564)` → `recv_decrypted: ESP_ERR_NO_MEM` → `tcp: client closed` —
  the panel fell back to the dashboard and the phone had to reconnect. A
  fragmented AA message (a video I-frame) came in larger than the fixed
  96 KiB reassembly buffer. The same cap had already been raised once, from
  32 KiB, for the post-BT-handover key-frame burst.
- `recv_decrypted` now reassembles into per-channel buffers that grow on
  demand (doubling from 96 KiB, hard ceiling 2 MiB — an 800×480 I-frame is
  ~100–300 KiB) and hands the message to the dispatcher by pointer instead
  of copying it out, which also removes a ~100 KiB memcpy per video frame.
  Growth steps are logged once (`ch 3 reassembly buffer 98304 -> 196608
  bytes`) so real frame sizes show up in the log.

### Trip statistics switch removed again

- The opt-in switch introduced in 1.3.9 is gone; statistics are always on,
  as before 1.3.9 (the NVS key it left behind is ignored). What stays from
  1.3.9 is the actual fix: the trip log's sector runway is erased at boot,
  before the display comes up, instead of at every stop longer than ~30 s.
- On the log's own device the runway was already clean (`runway: 64 clean
  sectors ahead`) — so the stop-time erases were NOT what that unit was
  freezing on; the 10 s record writes remain the only flash activity during
  a ride.

## v1.3.9 / app 0.3.9 — 2026-09-02

### Trip statistics are now opt-in (Settings → Trip statistics, default OFF)

- New switch **Settings → Trip statistics**. Off (the default): the dashboard's
  STATISTICS entry point is hidden on every theme and the trip log does
  nothing at all — no boot scan, no 10 s record writes, no sector erases, no
  flash I/O. On: behaves as before; toggling takes effect without a reboot
  (off stops sampling and erases at once, on scans the ring and starts a new
  trip). The Settings "Reset" button returns it to off.
- Why: every flash write or erase on this board suspends the cache for both
  cores AND stalls the DSI DMA that feeds the panel from PSRAM (AUTO_SUSPEND is
  unavailable on this GD25Q256, see `sdkconfig.defaults`), so the trip log was
  the one subsystem that touched flash *during a ride* — a 64-byte record
  every 10 s, plus 4 KB sector erases (45–400 ms each = a frozen screen with a
  blue flash) whenever the runway of pre-erased sectors ahead of the log's
  head had to be rebuilt. It is the prime suspect for the "dashboard freezes
  for a moment, often" reports. With the switch off a ride performs zero flash
  writes; if the freezes persist with it off, the cause is elsewhere (CAN data
  dropouts, render path) — the switch doubles as the experiment.
- Consequence of "off": the dashboard TRIP / Ah / uptime totals no longer
  survive a head-unit reboot (the log was their only persistence) and start
  from zero at every power-on; the smart-battery tracker falls back to its
  10-minute NVS backup. The odometer is unaffected (it comes from the VESC, or
  from the BLE speed sensor's own NVS counter).
- Firmware side (`components/trip_log`): the old boot scan never *cleaned*
  anything — at start it only read one record per sector to find the head and
  erased 2 sectors ahead; old trips were left for the ring to overwrite, and
  the erases of that stale data ran from the writer's idle loop, i.e. at every
  stop longer than ~30 s (one 45–400 ms freeze every 3 s until 64 sectors were
  clean), or just-in-time mid-ride once the runway ran out. Now, when the
  feature is on, the runway is rebuilt synchronously in `trip_log_init()`
  BEFORE `display_init()` — the panel is still dark, so a dirty sector costs
  boot time (typically a few sectors ≈ 0.1–0.3 s; capped at 3 s, the rest is
  left to the idle trickle) instead of a mid-ride freeze. The idle trickle and
  the just-in-time erase remain as fallbacks only.
- Not hardware-verified: the freeze diagnosis itself. Compile-tested on
  Waveshare + the desktop simulator.

## v1.3.8 / app 0.3.8 — 2026-08-19

### BLE wheel-speed sensor (stock Coospo-class CSC sensors)

- The head unit can now take its speed from an off-the-shelf BLE wheel-speed
  sensor (Coospo, Magene, ... — anything speaking the standard Cycling Speed
  and Cadence profile, service `0x1816` / CSC Measurement `0x2A5B`). New
  files: `main/ble_speed_client.c` (central client + wrap/reset-safe CSC
  parser), `main/speed_sensor.c` (source setting, rev→km/h conversion, local
  trip/odometer integrators + their NVS persistence in namespace `spdsns`),
  `custom/speed_screen.c` (settings screen).
- **Settings → Speed sensor → Open**: pick the speed source (VESC vs BLE
  sensor — an explicit switch, no auto-fallback), pair/forget the sensor
  (same address-binding flow as the PAS cadence sensor), set the wheel
  diameter (the shared `wheel_mm` setting, now with a debounced NVS commit so
  +/- taps don't stall LVGL), and watch live speed / trip / odometer /
  sensor battery.
- With the BLE source selected, dashboard **speed, trip and odometer** come
  from wheel revolutions × circumference — they keep updating even when the
  VESC is silent (the "ESC NOT CONNECTED" banner still reflects the VESC).
  The AA video HUD speed and the trip-log speed samples follow the same
  source; the trip-log idle detector (which gates flash-erase trickling)
  now requires BOTH sources to look idle before erasing. The local odometer
  is stored in NVS (saved on ride stops + a 10 min fallback, on a dedicated
  writer task) and is never resettable; "Reset trip" zeroes the BLE trip
  alongside the VESC one.
- Both BLE sensors (cadence + speed) can be bound at once: a new
  `main/ble_central_arb.c` shares NimBLE's single connect-initiator between
  them (one bound sensor behaves exactly as before; with two, connect
  attempts rotate on 8 s windows). `CONFIG_BT_NIMBLE_MAX_CONNECTIONS` is now
  4 — delete the stale per-board `build_*/sdkconfig` before rebuilding.
- NOT yet hardware-verified: CSC parsing against a real Coospo, dual-sensor
  coexistence, and the BLE-source trip/odometer accuracy.

## v1.3.6 / app 0.3.6 — 2026-08-05

### One navigation strip across the on-device web UI

- The three built-in pages — `/ota` (firmware update), `/files` (file manager)
  and `/lisp` (LISP editor) — now share an identical tab strip, so they read as
  one interface instead of three unrelated pages. Markup and CSS live in
  `main/web_nav.h`; the current tab is marked by appending `on` to its class.
- No JavaScript: every tab is a plain link to a sibling page, which costs
  nothing and survives a reload.
- The LISP editor is a standalone gzipped `.html` and cannot include a C
  header, so it carries its own copy of the strip — the header says so, and the
  two have to be kept in step by hand.

### Line-by-line Russian walkthrough of the LISP script

- `lisp/main.ru.lisp`: the same code as `main.lisp` with an explanation above
  every line. Documentation only — **`main.lisp` is what gets flashed**, and
  this copy has to be updated by hand when the real script changes.

## v1.3.5 / app 0.3.5 — 2026-08-05

### The display no longer dies on the CAN bus (and neither does the helper)

- `comm_can.c` never handled **TWAI bus-off**. Past 255 transmit errors the
  controller stops, and it does not come back on its own: recovery has to be
  requested, and after 128 sequences of 11 recessive bits the driver waits in
  STOPPED for an explicit start. Without those two calls a node that hit bus-off
  was simply gone from the bus until its power was cycled — every send returned
  silently, with nothing in the log.
- Found while chasing dead pedal assist: the **C3 BLE helper** lost PAS, the
  throttle toggle and its state queries all at the same instant, and only a
  power cycle brought them back. Same bug, same file — the helper's fix ships as
  its `v1.0.8`.
- `can_health_check()` now runs every 500 ms from the receive task (which
  already wakes on a 10 ms timeout, so no new task): bus-off → recovery,
  STOPPED → restart, both logged.

### Why the bus gets there

A trace of the wire counted **35 615 bus errors** with our own
`tx_error_counter` pinned at 128, on a 1 Mbit/s bus with three nodes. Recovery
removes the permanent death, not the errors. If the recovery counter climbs in
normal use, the bus itself wants attention — 500 kbit/s is the VESC default and
has twice the timing margin.

### CAN polling hold-off

- New `CONFIG_VESC_CAN_POLL_START_DELAY_MS`, default **4000**: the display stays
  off the bus for the first four seconds, while the other nodes and the VESC's
  LISP script come up. Cheap insurance, not the fix — note that it delays only
  the *polling*; the TWAI controller itself joins the bus at `comm_can_start()`
  and participates in ACK and error signalling from that moment.

### Bundled helper firmware

- Now **1.0.8** (was 1.0.6 in the 0.3.4 APK, which predated the helper release).
  `stage_firmware_asset.sh` pulls it from the helper repo's latest GitHub
  release at build time, so cutting this release after publishing the helper's
  is what keeps the two in step.

## v1.3.4 / app 0.3.4 — 2026-08-03

No firmware or app code changed in this repository — this release exists to ship
the enclosure models and to cut a numbered build of the current tree.

### Enclosure models for the Guition board

- `3d-model/esp32-p4-wifi6-guiton-800x480/` — main body, insert, u-holder and a
  TPU cover, plus the STEP source. The Waveshare models move into
  `3d-model/esp32-p4-wifi6-waveshare/`, so the directory now names its board
  instead of implying there is only one.

### Related: the PAS chain fix landed in the helper, not here

- The pedal-assist regression traced to the **C3 BLE helper** (separate repo,
  firmware `v1.0.7`): its single boot-time `REQ_STATE` missed while the VESC was
  still loading `main.lisp`, and with periodic polling off by design the miss was
  permanent — hence "no data from vesc" in the app, and a throttle toggle that
  flipped `throttle-on` from a guess, which coasts the motor arbiter
  (`lisp/main.lisp:451`) with a healthy cadence sensor.
- Nothing on the P4 side was involved, so this app build carries the same P4
  firmware as 1.3.3. The helper image is fetched from the helper repo's GitHub
  releases at update time, not bundled here.

## v1.3.3 / app 0.3.3 — 2026-08-03

### New: three concept dashboard themes

- **Classic Max**, **Lamborghini** and **Supermoto**, plus a reference screen,
  generated by the new `tools/build_classic_max.py` and
  `tools/build_concept_dashboards.py`.
- The amber dashboard is gone, and with it the DSEG7 / DSEG14 segment fonts: no
  screen references them any more, so they are neither compiled from
  `generated/guider_fonts` nor re-subset into the build. The `.ttf` files stay
  in `import/font/` and the CMake comment says what to re-add to bring them
  back. Antonio gains a size-100 subset.
- The simulator's `dashboard_themes_auto.c` is generated from `gui_guider.h` by
  `scripts/gen_dashboard_themes.py`, so it is now gitignored as a build artifact.

### The AI assistant can no longer ship a dead panel control

- Asked to add on-screen profile switching, the assistant emitted
  `(pu8 1) (pu8 8) (pstr "Profile")` — `<id>` and `<type>` swapped, so the type
  byte read 8. An unknown type has no known tail length, so the P4 stops
  decoding and throws away the **rest of the frame**: the row silently never
  rendered, with nothing but an `ESP_LOGW` on the head unit's own console to
  show for it. The protocol lived only in `lisp/README.md`, which the model is
  never shown, and the linter knew nothing about it — so the invariant was
  enforced nowhere.
- The prompt now carries the panel as a fails-silently section (id-then-type,
  the four control types, the count byte in both senders, one id across all
  three functions, the 16-control cap, and that a panel change is three edits),
  the full byte layout, copy-paste templates for all four types, and the
  radio-group pattern — there is no 1-of-N control, so a profile selector is N
  toggles over one variable.
- The linter gates flashing on nine new checks: unknown control type, a count
  byte that disagrees with the rows listed, duplicate ids, ids that only
  `panel-send-state` or `panel-action` know about, over-long labels and unit
  suffixes (a label ≥ 40 bytes leaves the P4 decoder stopped mid-string and
  everything after it is misread), and a frame wider than its `bufcreate`.
- False positives were the design constraint — a gate that cries wolf gets
  switched off, taking the real checks with it. An unrecognised shape produces
  **no** diagnostic: broken parens skip the pass, every emit in a frame must
  share one parent (so rows emitted inside an `if` or a loop are left alone), a
  foreign call between emits abandons the frame (helper emitters), and
  non-literal arguments disable only the rule that needed the value.
- Also written down for the model: why the arbiter ticks at 100 Hz (at 20 Hz the
  ramp advanced in 12.5 %-of-max steps that FOC executes instantly — the rider
  felt jerks) and why `app-disable-output` is refreshed every tick rather than
  once (if the script dies the stock throttle returns ~1.5 s later and the bike
  stays rideable).

### Pedal assist: one sender at a time

- Two nodes may stream PAS setpoints, and the head unit's own PAS idles at 0 A,
  20 Hz, forever. Interleaved with a real assist current those zeros chopped the
  setpoint into 3 A → 0 → 3 A and the motor jerked. The script now locks onto
  whoever sent the last non-zero setpoint and ignores the others until that
  source goes silent or sends zero; a 0.4 s staleness check releases the lock
  too.
- The BLE helper can toggle the throttle master switch atomically (`msg 0x06`,
  it never needs to know the current state), and its buttons arrive as plain
  standard-id CAN frames on `0x123` mapped to throttle-toggle and
  profile-switch.

## v1.3.2 / app 0.3.2 — 2026-08-02

### New: LISP editor in the browser

- `http://android-auto.local/lisp` — a full LispBM editor on the head unit's
  own HTTP server, next to `/ota` and `/files`. Syntax highlighting, line
  numbers, matching and rainbow parens, find/replace, block indent, hotkeys.
- The linter encodes the failures that cost the most time here: paren balance,
  unterminated strings, `@const-start` / `@const-end` pairing, defuns left
  outside the const block, buffers created inside it, and a thread started
  before the function it runs is defined (the handler dies with
  `variable_not_bound` and the feature is simply gone).
- Read VESC / Upload / Upload + Run / Start / Stop over CAN with a progress
  bar. The transfer is asynchronous — an upload takes tens of seconds and the
  server serves everything from one task, so blocking it would freeze `/files`
  and `/ota` too.
- Live console of the script's `(print ...)` output. The firmware never parsed
  `COMM_LISP_PRINT` / `COMM_PRINT` before; the packets were arriving all along.
- A REPL line evaluates an expression without reflashing the script (capped at
  240 bytes — one CAN buffer transfer).
- The script library on the device (`/vescfs/lisp` and microSD) is browsable
  from the same page: open, save, rename, **move**, delete, mkdir, upload.
- `scripts/lisp_web_mock.py` serves the page against a fake device, so the
  editor can be worked on without a board.

### CAN identity

- The head unit answers `COMM_FW_VERSION` on the bus, so VESC Tool's CAN scan
  lists it as **Super VESC Display** instead of "Unknown". It replies to that
  one request only — it is not pretending to be a motor controller (the scan
  icon comes from `HW_TYPE_CUSTOM_MODULE`).

### Traction control in the LISP arbiter

- The native VESC traction-control algorithm, ported into the arbiter as a
  0..1 current scale. It cannot be left to the ADC app: that app's control
  block sits behind `app_is_output_disabled()`, which the arbiter keeps
  asserted, so the app's own TC never runs.
- On/off and the threshold are the real appconf fields `adc-tc` /
  `adc-tc-max-diff` — the panel toggle, the on-device VESC Tool menu and VESC
  Tool itself are one setting. `tc-peer` (the other motor's CAN id) must be set
  by hand; 255 disables the limiter, which is the safe default.
- Profiles are now also selectable directly from the on-screen panel
  (`panel-set-profile`), a radio group of three. The tune/melody controls are
  gone, and with them the ~2 kB quoted literal that cost cons heap at load.

### Reference and docs

- `conf-get`'s second argument is a "read the firmware defaults" **flag**, not a
  fallback value, and `conf-store` writes both mcconf and appconf from live RAM
  — in a script that scales limits at runtime that bakes temporary values over
  the rider's master config. Both are now documented in the assistant's LISP
  reference and in `lisp/README.md`.

## v1.3.1 / app 0.3.1 — 2026-07-31

30 commits, 130 files, +27 929 / −8 284 since v1.2.35.

### New: AI assistant for LISP

- An "Assistant" tab in the LISP editor. It reads the script off the VESC,
  edits it with anchored search/replace patches, runs the linter, flashes only
  on an explicit tap, and then **verifies on hardware** — doneCtx, heap trend,
  sentinel globals, print output. The protocol acks only prove the bytes
  reached flash; they succeed even when the script is dead, so they are not
  trusted.
- Every flash and every script start needs a tap; stopping a script never does.
  Provider is OpenRouter (or DeepSeek directly), the key is yours and lives in
  the system keystore.
- A VESC LispBM reference ships in the prompt — motor commands, config, CAN,
  buffers, events — taken from the upstream bldc docs, plus this project's own
  rules and worked examples.

### New: ESP32-C3 BLE helper configurator

- Status, parameters, pairing and firmware screens: cadence gauge, assist
  current and levels, binding of buttons and the cadence sensor (the helper
  itself does the scanning), per-button CAN commands, PAS tuning.
- Runs as a second GATT link from the background isolate, so the head-unit
  connection stays up while you configure the helper.
- The helper's firmware is pulled from its GitHub releases at build time and
  bundled into the APK, so it can be flashed with no network.

### VESC console and LISP linter

- Script `(print ...)` output is finally visible on the phone. The bytes always
  arrived — the head unit's bridge forwards every packet — but the link layer
  dropped anything that matched no pending request.
- The linter encodes the rules that fail SILENTLY on hardware: one `@const`
  block, mutable `def`s and `bufcreate` above it, and no forward references
  from top-level statements (not "spawns last" — `main.lisp` legitimately
  spawns from the middle of its const block).
- Syntax highlighting in the editor and in the assistant's code blocks.

### LISP and motor control

- LISP editor in the app over any NUS link: the head unit's bridge, a
  stand-alone VESC BLE adapter, or the helper.
- Upload format now matches VESC Tool's CodeLoader. WRITE offsets include the
  8-byte flash header the VESC validates at startup, so raw uploads flashed
  fine and then never loaded. Limit raised 16K → 120K, pollers pause during a
  transfer, faster BLE reads.
- The motor is owned by a single current-based arbiter in LISP (100 Hz):
  smooth ramps, brake slew, no step to zero. The stock ADC app stays configured
  but its output is suppressed by a rolling `app-disable-output` — if the
  script ever dies the motor stops on the command timeout and the stock
  throttle comes back in ~1.5 s.
- Tuning moved out of the quick panel: ramp times are read live from VESC Tool,
  cruise PI gains live in the script.

### Pedal assist (PAS)

- Entirely on the head unit: a BLE central link to the cadence sensor, the PAS
  loop, and a current setpoint handed to the arbiter on the VESC. The phone is
  not involved.
- Quiet on CAN unless actually assisting. PAS_SET frames used to stream at
  ~20 Hz forever, even with no sensor connected.

### Display and settings

- 180° screen rotation for upside-down mounting, done at render level:
  panel-level mirroring on the ST7701 produces stripes because the DPI scan
  order is fixed — the data has to be flipped, not the panel.
- Hold-to-repeat on the +/− step buttons in settings.
- "Display CAN ID" row — the head unit's own CAN node id. The backend existed;
  its UI had been left commented out.
- throttle-curve range corrected to −100..100%. An audit of 985 parameters
  across three firmware versions found this to be the only display-range
  divergence.

### BLE and stability

- Advertising continues while a peer is connected, so VESC Tool can find the
  head unit alongside the phone app. The third NimBLE slot stays reserved for
  the cadence sensor.
- The NUS→CAN bridge targets the VESC id from settings instead of a
  compile-time default. Anyone whose VESC sits on a different CAN id had a
  working dashboard but VESC Tool over BLE timing out against a node that does
  not exist.
- No more screen stalls while riding: the battery tracker's NVS commits moved
  off the LVGL thread and the trip log is trickled out over time.
- The app's whole BLE stack moved into the foreground-service isolate;
  reconnect hardened.

### Tooling

- `scripts/build_app.sh` builds the APK with **no embedded API key** by
  default; `--with-key` masks the key from `.env` into the build.
- `scripts/release.sh` aborts if a key ends up in the APK anyway. The check
  reads the decompressed zip entries — grepping the `.apk` itself always
  reports "clean" even when the key is sitting in `libapp.so`.
- `scripts/build_board.sh` uses each build directory's own Python venv, so both
  boards build in one run. Releases used to stop at the first board.

## Earlier releases

Shipped between v1.2.35 and v1.3.1; cut as release commits but not tagged.

| Version | Date | Summary |
|---|---|---|
| 1.2.44 / 0.2.44 | 2026-07-27 | BLE bridge targets the configured VESC id |
| 1.2.43 / 0.2.43 | 2026-07-27 | Display CAN ID in settings |
| 1.2.42 / 0.2.42 | 2026-07-21 | PAS merged to main; CAN-quiet PAS; VESC Tool alongside the app |
| 1.2.41 / 0.2.41 | 2026-07-04 | Deferred battery NVS, trickled trip log — no flash stalls while riding |
| 1.2.40 / 0.2.40 | 2026-07-06 | Hold-to-repeat on the +/− step buttons |
| 1.2.39 / 0.2.39 | 2026-07-05 | 180° flip fixed at render level (reboot to apply) |
| 1.2.38 / 0.2.38 | 2026-07-05 | 180° screen flip option; on-device pedal assist (2026-06-30) |
| 1.2.37 / 0.2.37 | 2026-06-29 | Companion BLE moved into the foreground-service isolate; reconnect hardening |
| 1.2.36 / 0.2.36 | 2026-06-23 | VESC config throttle-curve range −100..100% |

## v1.2.35 / app 0.2.35 — 2026-06-22

LISP quick-action panel with cruise control and profiles, LVGL partial-render
performance work, battery charge/swap detection by voltage.
