#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
RPI_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
APP_DIR="$RPI_DIR/app"
INIT_SCRIPT="$RPI_DIR/buildroot/board/raspberrypi3a-plus/rootfs-overlay/etc/init.d/S90vesc-display"
WIRELESS_INIT="$RPI_DIR/buildroot/board/raspberrypi3a-plus/rootfs-overlay/etc/init.d/S85rpi-wireless"

PI_HOST="${PI_HOST:-root@192.168.7.2}"
PI_KEY="${PI_KEY:-$HOME/.ssh/pi3a_debug_ed25519}"
PI_KNOWN_HOSTS="${PI_KNOWN_HOSTS:-$HOME/.ssh/pi3a_debug_known_hosts}"

# Resolve built binary
if [ -n "${VESC_DISPLAY_BIN:-}" ]; then
    BIN="$VESC_DISPLAY_BIN"
elif [ -f "$HOME/pi-vesc-display-build/bin/vesc-display" ]; then
    BIN="$HOME/pi-vesc-display-build/bin/vesc-display"
else
    BIN="$APP_DIR/build/bin/vesc-display"
fi

if [ ! -f "$BIN" ]; then
    echo "Binary not found at $BIN — building first..."
    bash "$SCRIPT_DIR/build.sh"
fi

# Resolve FT5406 touchscreen & backlight overlays
DTBO=""
for cand in \
    "$HOME/buildroot/output/build/linux-custom/arch/arm/boot/dts/overlays/rpi-ft5406.dtbo" \
    "/mnt/d/work/rpi-3a-plus/handoff/artifacts/rpi-ft5406.dtbo"; do
    if [ -f "$cand" ]; then
        DTBO="$cand"
        break
    fi
done

BL_DTBO=""
if [ -f "$HOME/buildroot/output/build/linux-custom/arch/arm/boot/dts/overlays/rpi-backlight.dtbo" ]; then
    BL_DTBO="$HOME/buildroot/output/build/linux-custom/arch/arm/boot/dts/overlays/rpi-backlight.dtbo"
fi

pi() {
    ssh -i "$PI_KEY" \
        -o IdentitiesOnly=yes \
        -o StrictHostKeyChecking=yes \
        -o UserKnownHostsFile="$PI_KNOWN_HOSTS" \
        "$PI_HOST" "$@"
}

echo "Deploying vesc-display to $PI_HOST..."

# Stop previous demo / service / legacy ble-adv helper / leftover bluetoothctl if running
pi 'killall pi-panel rpi-ble-adv.sh 2>/dev/null || true; killall -9 bluetoothctl 2>/dev/null || true; [ -x /etc/init.d/S90vesc-display ] && /etc/init.d/S90vesc-display stop || killall vesc-display 2>/dev/null || true'

# Install binary to /usr/bin/vesc-display and ensure /sdcard -> / symlink
pi 'mkdir -p /vescfs; ln -sfn / /sdcard; cat > /usr/bin/vesc-display.new && chmod 0755 /usr/bin/vesc-display.new && mv /usr/bin/vesc-display.new /usr/bin/vesc-display' < "$BIN"

# Sync stripped mbedTLS & FFmpeg shared libraries if present in Buildroot target/staging
BR_TARGET_LIB="$HOME/buildroot/output/target/usr/lib"
STRIP_BIN="$HOME/buildroot/output/host/bin/aarch64-linux-strip"
if [ -d "$BR_TARGET_LIB" ]; then
    LIBS=$(cd "$BR_TARGET_LIB" && ls libmbed*.so* libeverest.so* libp256m.so* libavcodec.so* libavutil.so* libswresample.so* libz.so* 2>/dev/null || true)
    if [ -n "$LIBS" ]; then
        echo "Syncing stripped mbedTLS/FFmpeg runtime libraries to Pi /usr/lib..."
        TMP_LIB=$(mktemp -d)
        trap 'rm -rf "$TMP_LIB"' EXIT
        (cd "$BR_TARGET_LIB" && cp -a $LIBS "$TMP_LIB/")
        if [ -x "$STRIP_BIN" ]; then
            find "$TMP_LIB" -type f -name '*.so*' -exec "$STRIP_BIN" --strip-unneeded {} +
        fi
        (cd "$TMP_LIB" && tar cf - .) | pi 'tar xf - -C /usr/lib'
        rm -rf "$TMP_LIB"
        trap - EXIT
    fi
fi

# Install touchscreen & backlight overlays to /lib/firmware/overlays/
if [ -n "$DTBO" ]; then
    pi 'mkdir -p /lib/firmware/overlays && cat > /lib/firmware/overlays/rpi-ft5406.dtbo' < "$DTBO"
fi
if [ -n "$BL_DTBO" ]; then
    pi 'mkdir -p /lib/firmware/overlays && cat > /lib/firmware/overlays/rpi-backlight.dtbo' < "$BL_DTBO"
fi

# Install auto-start init scripts
pi 'cat > /etc/init.d/S85rpi-wireless && chmod 0755 /etc/init.d/S85rpi-wireless' < "$WIRELESS_INIT"
pi 'cat > /etc/init.d/S90vesc-display && chmod 0755 /etc/init.d/S90vesc-display' < "$INIT_SCRIPT"

# Disable tty1 getty on live Pi so login prompt never draws over /dev/fb0 LVGL UI
pi 'if grep -q "^tty1::" /etc/inittab 2>/dev/null; then sed -i "/^tty1::/d" /etc/inittab && kill -HUP 1 && pkill -f "getty.*tty1" 2>/dev/null || true; fi'

# Start service
pi '/etc/init.d/S90vesc-display start'
sleep 2
pi '/etc/init.d/S90vesc-display status; tail -n 20 /var/log/vesc-display.log 2>/dev/null || true'
