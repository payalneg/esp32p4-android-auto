#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
BR_DIR="${BUILDROOT_DIR:-$HOME/buildroot}"

"$SCRIPT_DIR/sync_to_buildroot.sh"
if [ -f "$BR_DIR/output/images/Image" ] && [ -d "$BR_DIR/output/target/usr" ]; then
    echo "Kernel already built — refreshing linux stamps and fast-repacking sdcard.img..."
    if [ -d "$BR_DIR/output/build/linux-custom" ]; then
        if grep -qx 'BR2_PACKAGE_BLUEZ5_UTILS=y' "$BR_DIR/.config"; then
            bash "$SCRIPT_DIR/build_bt_module.sh"
        fi
        for st in .config .stamp_dotconfig .stamp_kconfig_fixup_done .stamp_configured .stamp_built .stamp_target_installed .stamp_images_installed; do
            touch "$BR_DIR/output/build/linux-custom/$st"
        done
    fi
    make -C "$BR_DIR" target-finalize rootfs-ext2 target-post-image
else
    make -C "$BR_DIR" -j"$(nproc)"
fi

mkdir -p "$REPO_ROOT/build_rpi3a"
VER="$(tr -d '\r\n' < "$REPO_ROOT/version.txt" 2>/dev/null || echo 1.4.12)"
OUT="$REPO_ROOT/build_rpi3a/vesc-display-rpi3a-sdcard-${VER}.img.xz"
echo "Compressing $BR_DIR/output/images/sdcard.img -> $OUT ..."
xz -T0 -6 -c "$BR_DIR/output/images/sdcard.img" > "$OUT"
ls -lh "$BR_DIR/output/images/sdcard.img" "$OUT"
