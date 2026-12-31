#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
FW_DIR="$(cd "$SCRIPT_DIR/../buildroot/board/raspberrypi3a-plus/rootfs-overlay" && pwd)/lib/firmware/brcm"
HCD="$FW_DIR/BCM4345C0.hcd"

mkdir -p "$FW_DIR"
if [ ! -s "$HCD" ]; then
    echo "Downloading BCM4345C0.hcd from RPi-Distro/bluez-firmware..."
    curl -fsSL "https://raw.githubusercontent.com/RPi-Distro/bluez-firmware/bookworm/debian/firmware/broadcom/BCM4345C0.hcd" -o "$HCD"
fi
ls -lh "$HCD"

pi() {
    ssh -i "$HOME/.ssh/pi3a_debug_ed25519" \
        -o IdentitiesOnly=yes \
        -o StrictHostKeyChecking=yes \
        -o UserKnownHostsFile="$HOME/.ssh/pi3a_debug_known_hosts" \
        root@192.168.7.2 "$@"
}

echo "Installing BCM4345C0.hcd and updated S85rpi-wireless on Pi..."
pi 'mkdir -p /lib/firmware/brcm && cat > /lib/firmware/brcm/BCM4345C0.hcd' < "$HCD"
pi 'cat > /etc/init.d/S85rpi-wireless && chmod 0755 /etc/init.d/S85rpi-wireless' < "$SCRIPT_DIR/../buildroot/board/raspberrypi3a-plus/rootfs-overlay/etc/init.d/S85rpi-wireless"

echo "Checking hci0 firmware and powering on Bluetooth/BLE..."
pi 'dmesg | grep -i -e BCM4345 -e hci0 | tail -n 12
bluetoothctl power on || true
bluetoothctl system-alias SuperVESC-AA || true
bluetoothctl pairable off || true
bluetoothctl discoverable-timeout 0 || true
bluetoothctl discoverable on || true
bluetoothctl show || true'
