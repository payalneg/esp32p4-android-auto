#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
OVERLAY="$SCRIPT_DIR/../buildroot/board/raspberrypi3a-plus/rootfs-overlay"
MAIN_CONF="$OVERLAY/etc/bluetooth/main.conf"
HOSTAPD_CONF="$OVERLAY/etc/hostapd-aa.conf"
DROPBEAR_CONF="$OVERLAY/etc/default/dropbear"

pi() {
    ssh -o ConnectTimeout=5 \
        -i "$HOME/.ssh/pi3a_debug_ed25519" \
        -o IdentitiesOnly=yes \
        -o StrictHostKeyChecking=yes \
        -o UserKnownHostsFile="$HOME/.ssh/pi3a_debug_known_hosts" \
        root@192.168.7.2 "$@"
}

echo "Deploying main.conf, hostapd-aa.conf, and dropbear config..."
pi 'mkdir -p /etc/bluetooth && cat > /etc/bluetooth/main.conf' < "$MAIN_CONF"
pi 'cat > /etc/hostapd-aa.conf' < "$HOSTAPD_CONF"
pi 'cat > /etc/default/dropbear' < "$DROPBEAR_CONF"

echo "Restarting hostapd and bluetoothd..."
pi 'killall hostapd 2>/dev/null || true
sleep 1
hostapd -B -f /var/log/hostapd.log /etc/hostapd-aa.conf || true
sleep 1
echo "=== HOSTAPD LOG ==="
cat /var/log/hostapd.log 2>&1 || true
ps w | grep -E "hostapd|dnsmasq"

killall bluetoothd 2>/dev/null || true
sleep 1
nohup /usr/libexec/bluetooth/bluetoothd -n </dev/null >/var/log/bluetoothd.log 2>&1 &
sleep 2
bluetoothctl mgmt.public-addr B8:27:EB:F0:1D:74 || true
sleep 1
bluetoothctl power on || true
bluetoothctl discoverable-timeout 0 || true
bluetoothctl discoverable on || true
bluetoothctl pairable on || true
# Start persistent BLE peripheral advertisement so BLE scanners see SuperVESC-AA
pkill -f "bluetoothctl.*advertise" 2>/dev/null || true
nohup sh -c "(printf 'menu advertise\nname SuperVESC-AA\ndiscoverable on\nback\nadvertise peripheral\n'; while true; do sleep 3600; done) | bluetoothctl" </dev/null >/var/log/ble-adv.log 2>&1 &
sleep 2
echo "=== BLE ADV LOG ==="
cat /var/log/ble-adv.log 2>&1 || true
echo "=== BLUETOOTH SHOW ==="
bluetoothctl show || true'
