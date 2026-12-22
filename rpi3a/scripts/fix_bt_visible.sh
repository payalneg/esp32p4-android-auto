#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
MAIN_CONF="$SCRIPT_DIR/../buildroot/board/raspberrypi3a-plus/rootfs-overlay/etc/bluetooth/main.conf"

pi() {
    ssh -o ConnectTimeout=5 \
        -i "$HOME/.ssh/pi3a_debug_ed25519" \
        -o IdentitiesOnly=yes \
        -o StrictHostKeyChecking=yes \
        -o UserKnownHostsFile="$HOME/.ssh/pi3a_debug_known_hosts" \
        root@192.168.7.2 "$@"
}

echo "Deploying /etc/bluetooth/main.conf (Class=0x200408, DiscoverableTimeout=0, dual mode)..."
pi 'mkdir -p /etc/bluetooth && cat > /etc/bluetooth/main.conf' < "$MAIN_CONF"

echo "Restarting bluetoothd and enabling Classic + BLE visibility..."
pi 'killall bluetoothd 2>/dev/null || true
sleep 1
nohup /usr/libexec/bluetooth/bluetoothd -n </dev/null >/var/log/bluetoothd.log 2>&1 &
sleep 2
bluetoothctl mgmt.public-addr B8:27:EB:F0:1D:74 || true
sleep 1
bluetoothctl power on || true
bluetoothctl discoverable-timeout 0 || true
bluetoothctl discoverable on || true
bluetoothctl pairable on || true
bluetoothctl show || true
echo "=== WIFI AP CHECK ==="
ps w | grep -E "hostapd|dnsmasq"
hostapd_cli status 2>&1 || true'
