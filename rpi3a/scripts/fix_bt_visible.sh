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

echo "Deploying main.conf, hostapd-aa.conf, aa-wifi.conf, hostname, S85rpi-wireless, and dropbear..."
pi 'mkdir -p /etc/bluetooth /etc/vesc-display && cat > /etc/bluetooth/main.conf' < "$MAIN_CONF"
pi 'cat > /etc/hostapd-aa.conf' < "$HOSTAPD_CONF"
pi 'cat > /etc/vesc-display/aa-wifi.conf' < "$OVERLAY/etc/vesc-display/aa-wifi.conf"
pi 'cat > /etc/hostname && hostname -F /etc/hostname' < "$OVERLAY/etc/hostname"
pi 'cat > /etc/init.d/S85rpi-wireless && chmod 0755 /etc/init.d/S85rpi-wireless' < "$OVERLAY/etc/init.d/S85rpi-wireless"
pi 'cat > /etc/default/dropbear' < "$DROPBEAR_CONF"

echo "Restarting hostapd, avahi, and bluetoothd..."
pi 'killall hostapd 2>/dev/null || true
sleep 1
hostapd -B -f /var/log/hostapd.log /etc/hostapd-aa.conf || true
sleep 2
echo "=== HOSTAPD LOG ==="
cat /var/log/hostapd.log 2>&1 || true
/etc/init.d/S50avahi-daemon restart 2>/dev/null || true

killall rpi-ble-adv.sh bluetoothd 2>/dev/null || true
sleep 1
nohup /usr/libexec/bluetooth/bluetoothd -n </dev/null >/var/log/bluetoothd.log 2>&1 &
sleep 2
bluetoothctl power on || true
bluetoothctl system-alias SuperVESCDisplay || true
bluetoothctl discoverable-timeout 0 || true
bluetoothctl discoverable on || true
bluetoothctl pairable on || true
nohup /usr/bin/rpi-ble-adv.sh </dev/null >/var/log/ble-adv.log 2>&1 &
sleep 2
echo "=== BLUETOOTH SHOW ==="
bluetoothctl show | grep -E "Name|Alias|Class|Powered|Discoverable|Pairable|ActiveInstances" || true'
