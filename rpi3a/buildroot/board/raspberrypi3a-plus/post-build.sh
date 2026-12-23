#!/bin/sh
set -eu

BOARD_DIR="$(dirname "$0")"
DTC="${HOST_DIR}/bin/dtc"

# Keep ttyS0 serial console, do not spawn a tty1 login prompt on top of /dev/fb0 LVGL UI.
if [ -e "${TARGET_DIR}/etc/inittab" ]; then
    sed -i '/^tty1::/d' "${TARGET_DIR}/etc/inittab"
fi

# Preserve strict SSH permissions when synced from Windows/NTFS.
if [ -d "${TARGET_DIR}/root/.ssh" ]; then
    chmod 0700 "${TARGET_DIR}/root/.ssh"
fi
if [ -f "${TARGET_DIR}/root/.ssh/authorized_keys" ]; then
    chmod 0600 "${TARGET_DIR}/root/.ssh/authorized_keys"
fi

# Ensure init & helper scripts are executable.
for s in /etc/init.d/S85rpi-wireless /etc/init.d/S90vesc-display /usr/bin/rpi-ble-adv.sh; do
    if [ -f "${TARGET_DIR}${s}" ]; then
        chmod 0755 "${TARGET_DIR}${s}"
    fi
done

# Ensure persistent app storage directory exists and /sdcard points to rootfs
mkdir -p "${TARGET_DIR}/vescfs"
ln -sfn / "${TARGET_DIR}/sdcard"

# Install touchscreen & backlight overlays for configfs auto-load at boot.
mkdir -p "${TARGET_DIR}/lib/firmware/overlays"
KERNEL_DTBO="${BUILD_DIR}/linux-custom/arch/arm/boot/dts/overlays/rpi-ft5406.dtbo"
if [ -f "${KERNEL_DTBO}" ]; then
    install -m 0644 "${KERNEL_DTBO}" "${TARGET_DIR}/lib/firmware/overlays/rpi-ft5406.dtbo"
elif [ -x "${DTC}" ] && [ -f "${BOARD_DIR}/rpi-ft5406-overlay.dts" ]; then
    "${DTC}" -q -@ -I dts -O dtb \
        -o "${TARGET_DIR}/lib/firmware/overlays/rpi-ft5406.dtbo" \
        "${BOARD_DIR}/rpi-ft5406-overlay.dts"
fi
BL_DTBO="${BUILD_DIR}/linux-custom/arch/arm/boot/dts/overlays/rpi-backlight.dtbo"
if [ -f "${BL_DTBO}" ]; then
    install -m 0644 "${BL_DTBO}" "${TARGET_DIR}/lib/firmware/overlays/rpi-backlight.dtbo"
fi

# Install vesc-display binary if available (prebuilt or via VESC_DISPLAY_BIN).
BIN_SRC="${VESC_DISPLAY_BIN:-}"
if [ -z "${BIN_SRC}" ]; then
    for cand in \
        "${BOARD_DIR}/vesc-display" \
        "${HOME}/pi-vesc-display-build/bin/vesc-display"; do
        if [ -f "${cand}" ]; then
            BIN_SRC="${cand}"
            break
        fi
    done
fi

if [ -n "${BIN_SRC}" ] && [ -f "${BIN_SRC}" ]; then
    install -D -m 0755 "${BIN_SRC}" "${TARGET_DIR}/usr/bin/vesc-display"
    echo "post-build: installed ${BIN_SRC} -> /usr/bin/vesc-display"
else
    echo "post-build: WARNING: vesc-display binary not found (set VESC_DISPLAY_BIN or run rpi3a/scripts/build.sh)" >&2
fi
