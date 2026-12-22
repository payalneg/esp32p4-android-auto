#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ADV_SH="$SCRIPT_DIR/../buildroot/board/raspberrypi3a-plus/rootfs-overlay/usr/bin/rpi-ble-adv.sh"

pi() {
    ssh -o ConnectTimeout=5 \
        -i "$HOME/.ssh/pi3a_debug_ed25519" \
        -o IdentitiesOnly=yes \
        -o StrictHostKeyChecking=yes \
        -o UserKnownHostsFile="$HOME/.ssh/pi3a_debug_known_hosts" \
        root@192.168.7.2 "$@"
}

pi 'cat > /usr/bin/rpi-ble-adv.sh && chmod 0755 /usr/bin/rpi-ble-adv.sh' < "$ADV_SH"
pi 'killall rpi-ble-adv.sh 2>/dev/null || true
nohup /usr/bin/rpi-ble-adv.sh </dev/null >/var/log/ble-adv.log 2>&1 &
sleep 3
cat /var/log/ble-adv.log
bluetoothctl show | grep -E "Alias|Powered|Discoverable|ActiveInstances"'
