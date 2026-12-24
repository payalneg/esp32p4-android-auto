#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
RPI_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
BR_DIR="${BUILDROOT_DIR:-$HOME/buildroot}"

if [ ! -d "$BR_DIR/board" ] || [ ! -d "$BR_DIR/configs" ]; then
    echo "Error: Buildroot checkout not found at $BR_DIR (set BUILDROOT_DIR=...)" >&2
    exit 1
fi

echo "Syncing rpi3a/buildroot -> $BR_DIR ..."

mkdir -p "$BR_DIR/board/raspberrypi3a-plus"
cp -r "$RPI_DIR/buildroot/board/raspberrypi3a-plus/." "$BR_DIR/board/raspberrypi3a-plus/"
cp "$RPI_DIR/buildroot/configs/raspberrypi3a_plus_64_defconfig" "$BR_DIR/configs/"
cp "$RPI_DIR/buildroot/configs/raspberrypi3a_plus_64_full_defconfig" "$BR_DIR/configs/"

# Fix line endings and executable bits on scripts copied from Windows/NTFS
for f in \
    "$BR_DIR/board/raspberrypi3a-plus/post-build.sh" \
    "$BR_DIR/board/raspberrypi3a-plus/post-image.sh" \
    "$BR_DIR/board/raspberrypi3a-plus/rootfs-overlay/etc/init.d/S00splash" \
    "$BR_DIR/board/raspberrypi3a-plus/rootfs-overlay/etc/init.d/S85rpi-wireless" \
    "$BR_DIR/board/raspberrypi3a-plus/rootfs-overlay/etc/init.d/S90vesc-display"; do
    sed -i 's/\r$//' "$f"
    chmod 0755 "$f"
done

# Preserve existing authorized_keys if present in Buildroot overlay
if [ -d "$BR_DIR/board/raspberrypi3a-plus/rootfs-overlay/root/.ssh" ]; then
    chmod 0700 "$BR_DIR/board/raspberrypi3a-plus/rootfs-overlay/root/.ssh"
    if [ -f "$BR_DIR/board/raspberrypi3a-plus/rootfs-overlay/root/.ssh/authorized_keys" ]; then
        chmod 0600 "$BR_DIR/board/raspberrypi3a-plus/rootfs-overlay/root/.ssh/authorized_keys"
    fi
fi

# Copy freshly built vesc-display binary if present so post-build.sh picks it up
if [ -f "$HOME/pi-vesc-display-build/bin/vesc-display" ]; then
    cp "$HOME/pi-vesc-display-build/bin/vesc-display" "$BR_DIR/board/raspberrypi3a-plus/vesc-display"
    chmod 0755 "$BR_DIR/board/raspberrypi3a-plus/vesc-display"
fi

echo "Done. To configure and build a fresh image in $BR_DIR (test on a spare SD card!):"
echo "  cd $BR_DIR"
echo "  make raspberrypi3a_plus_64_defconfig"
echo "  make -j\$(nproc)"
