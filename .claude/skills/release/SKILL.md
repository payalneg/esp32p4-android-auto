---
name: release
description: >
  Cut a release of the ESP32-P4 head-unit firmware + Flutter companion app —
  bump versions, build every board, bundle firmwares into the APK, and stage
  versioned artifacts. Use when asked to make a release, bump the version, build
  the APK, produce per-board release binaries, or understand how firmware/app/
  BT-agent versions stay in lockstep.
---

# Cutting a release

`scripts/release.sh` (and `scripts/release.bat` on Windows) is the one-shot
release helper: it bumps versions, builds the P4 firmware for **every** board,
bundles them into the Flutter app, builds the APK, and stages versioned
artifacts.

Both scripts now **run from the release branch, at its canonical path**, and
refuse to do anything else:

- the branch comes from `release-branch.txt` (by default `feat/lite-split`),
  overridable with `RELEASE_BRANCH=...`;
- the script finds the worktree that has that branch checked out
  (`git worktree list --porcelain`) and re-executes itself there, so running it
  from the junction path (`C:\Users\<user>\work\...`) or from another worktree
  cannot cut artifacts from the wrong tree;
- a *different* branch is never released by proxy — it aborts with the path of
  the right worktree. `RELEASE_GUARD_ONLY=1` prints the resolved branch/path and
  stops (diagnostics), `RELEASE_NO_REDIRECT=1` keeps the current path.

Artifact names carry the branch slug: `esp32p4_android_auto-<board>-<fw>_main.bin`,
`…_feat_lite_split.bin`, `…_feat_lite_split-merged.bin`,
`vesc-display-bridge-<app>_feat_lite_split.apk`.

Before a release, `python scripts/check_build_paths.py` reports build trees and
caches that were configured through a different absolute path (the
`C:\Users\<user>\work` junction); `--fix` removes them and repairs git's
worktree records.

```bash
. "$IDF_PATH/export.sh"
scripts/release.sh                 # patch-bump P4 fw + app
scripts/release.sh 1.3.0 0.2.0     # explicit  <fw_version> <app_version>
```

What it does, in order:

1. **Bump versions** — `version.txt` (P4 firmware) and
   `flutter-application/pubspec.yaml` (app `version: X.Y.Z+build`).
2. **Build each board** — `scripts/build_board.sh <board> reconfigure build`
   (the `reconfigure` is essential so CMake picks up `PROJECT_VER` from the new
   `version.txt`). Boards: `waveshare`, `waveshare-rev3`, `jc4880`,
   `jc4880-rev3` (the `*-rev3` profiles are for P4 rev3.x / v3.2 silicon and
   are not interchangeable with the v1.x images).
3. **Stage firmwares into the app** — `scripts/stage_firmware_asset.sh` copies
   `build_<board>/esp32p4_android_auto.bin` →
   `flutter-application/assets/firmware/esp32p4_android_auto-<board>.bin` plus
   `version.txt`. The app picks the matching image at OTA time from the board
   model the head unit reports over BLE / `GET /info`
   (`lib/firmware/firmware_updater.dart`).
4. **Build the APK** — `flutter build apk --release` (the APK bundles all
   per-board firmwares for over-Wi-Fi OTA).
5. **Stage release artifacts** — `release/esp32p4_android_auto-<board>-<ver>.bin`
   per board + the APK.

## It does NOT commit

After it finishes, review and commit yourself: `version.txt`,
`flutter-application/pubspec.yaml`, `release/*`, the bundled
`flutter-application/assets/firmware/*`, and your code changes.

## Three independent version trains

- **P4 firmware** — `version.txt` (→ `PROJECT_VER`, needs `reconfigure`).
- **Companion app** — `flutter-application/pubspec.yaml`.
- **BT-agent firmware** — versioned **separately**, NOT touched by `release.sh`.
  Bump it only when `tools/bt_agent/` changes, via `tools/pack_fw_blobs.sh`
  (3-way lockstep between agent source, the embedded blob in
  `components/bt_agent_fw`, and the host firmware that flashes it). The C6
  Wi-Fi blob is shared across all boards.

## Before a release — sanity

- Build sizes fit, especially the **jc4880 16 MB** board (~5 MB OTA slot, ~1 MB
  headroom): `scripts/build_board.sh jc4880 size`. Keep debug-only options
  (e.g. `CONFIG_DEBUG_UART_BRIDGE`) **off** in release builds.
- The C6 firmware blob is current (`components/c6_ota_partition/`) — bump only
  when the C6 slave fw changed (see `CLAUDE.md`).

## See also

- **build-flash** — per-board builds, flashing, OTA, flash budget.
- **head-unit** — project overview and codebase map.
