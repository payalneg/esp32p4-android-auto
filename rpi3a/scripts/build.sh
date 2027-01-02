#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
APP_DIR="$REPO_ROOT/rpi3a/app"

# Use Buildroot AArch64 toolchain if present
if [ -d "$HOME/buildroot/output/host/bin" ]; then
    export PATH="$HOME/buildroot/output/host/bin:$PATH"
fi

# When repo lives on Windows /mnt/*, mirror required source subtrees into WSL ext4
# so make/gcc run at native Linux speed (~10s clean, <1s incremental instead of 3-6 min).
if [ -z "${BUILD_DIR:-}" ] && [[ "$APP_DIR" == /mnt/* ]] && command -v rsync >/dev/null 2>&1; then
    STAGE="$HOME/pi-vesc-display-src"
    BUILD_DIR="$HOME/pi-vesc-display-build-fast"
    mkdir -p "$STAGE/Super_VESC_Display" "$STAGE/components" "$STAGE/main" "$STAGE/scripts" "$STAGE/rpi3a"

    rsync -a --delete \
        --exclude 'lvgl-simulator/build*' \
        --exclude 'ports/' \
        --exclude 'temp/' \
        --exclude 'design_handoff_vesc_dashboard/' \
        "$REPO_ROOT/Super_VESC_Display/" "$STAGE/Super_VESC_Display/"
    rsync -a --delete "$REPO_ROOT/components/vesc_can/" "$STAGE/components/vesc_can/"
    rsync -a --delete "$REPO_ROOT/components/vesc_config/" "$STAGE/components/vesc_config/"
    rsync -a --delete "$REPO_ROOT/components/vesc_ui/" "$STAGE/components/vesc_ui/"
    rsync -a --delete "$REPO_ROOT/components/dev_settings/" "$STAGE/components/dev_settings/"
    rsync -a --delete "$REPO_ROOT/components/pal/" "$STAGE/components/pal/"
    rsync -a --delete "$REPO_ROOT/components/trip_log/" "$STAGE/components/trip_log/"
    rsync -a "$REPO_ROOT/version.txt" "$STAGE/" 2>/dev/null || true
    rsync -a "$REPO_ROOT/main/files_screen.c" "$REPO_ROOT/main/files_screen.h" \
        "$REPO_ROOT/main/notif_toast.c" "$REPO_ROOT/main/notif_toast.h" "$REPO_ROOT/main/notif_bridge.h" \
        "$REPO_ROOT/main/idle_screen.c" "$REPO_ROOT/main/idle_screen.h" "$REPO_ROOT/main/aa_reconnect.h" \
        "$REPO_ROOT/main/music_info_view.c" "$REPO_ROOT/main/music_info_view.h" "$REPO_ROOT/main/img_jpeg.h" \
        "$REPO_ROOT/main/nav_"*.c "$REPO_ROOT/main/nav_"*.h \
        "$REPO_ROOT/main/aa_frame.c" "$REPO_ROOT/main/aa_frame.h" \
        "$REPO_ROOT/main/aa_proto.c" "$REPO_ROOT/main/aa_proto.h" \
        "$REPO_ROOT/main/aa_tls.c" "$REPO_ROOT/main/aa_tls.h" "$REPO_ROOT/main/aa_certs.h" \
        "$REPO_ROOT/main/aa_x509_patch.c" \
        "$REPO_ROOT/main/aa_handshake.c" "$REPO_ROOT/main/aa_handshake.h" \
        "$REPO_ROOT/main/aa_service.c" "$REPO_ROOT/main/aa_service.h" \
        "$REPO_ROOT/main/config.h" "$REPO_ROOT/main/display_video.h" \
        "$REPO_ROOT/main/h264_pipe.h" "$REPO_ROOT/main/touch_input.h" "$REPO_ROOT/main/mic_capture.h" \
        "$REPO_ROOT/main/ble_"*.h "$REPO_ROOT/main/vesc_"*.h "$REPO_ROOT/main/bms_battery.h" \
        "$REPO_ROOT/main/pas.h" "$REPO_ROOT/main/speed_sensor.h" "$REPO_ROOT/main/app_fs.h" \
        "$REPO_ROOT/main/ui_mode.h" \
        "$STAGE/main/" 2>/dev/null || true
    rsync -a --delete "$REPO_ROOT/main/fonts/" "$STAGE/main/fonts/"
    rsync -a "$REPO_ROOT/scripts/gen_dashboard_themes.py" "$STAGE/scripts/"
    rsync -a --delete --exclude 'build/' "$REPO_ROOT/rpi3a/app/" "$STAGE/rpi3a/app/"

    APP_DIR="$STAGE/rpi3a/app"
else
    BUILD_DIR="${BUILD_DIR:-$APP_DIR/build}"
fi

echo "Building vesc-display for RPi 3A+ (BUILD_DIR=$BUILD_DIR)..."
make -C "$APP_DIR" BUILD_DIR="$BUILD_DIR" -j"$(nproc)" "$@"

# Keep a stable symlink/copy for deploy.sh & sync_to_buildroot.sh
mkdir -p "$HOME/pi-vesc-display-build/bin"
if [ "$BUILD_DIR" != "$HOME/pi-vesc-display-build" ]; then
    cp -f "$BUILD_DIR/bin/vesc-display" "$HOME/pi-vesc-display-build/bin/vesc-display"
fi
echo "Binary ready: $HOME/pi-vesc-display-build/bin/vesc-display"
