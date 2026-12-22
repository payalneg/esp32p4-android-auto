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

echo "Installing BCM4345C0.hcd on Pi..."
pi 'mkdir -p /lib/firmware/brcm && cat > /lib/firmware/brcm/BCM4345C0.hcd' < "$HCD"

echo "Reloading hci_uart and powering on Bluetooth/BLE..."
pi 'rmmod hci_uart 2>/dev/null || true
sleep 1
modprobe hci_uart
sleep 2
dmesg | grep -i -e BCM4345 -e hci0 | tail -n 15
bluetoothctl power on || true
bluetoothctl system-alias SuperVESC-AA || true
bluetoothctl pairable on || true
bluetoothctl discoverable on || true
bluetoothctl show || true'
