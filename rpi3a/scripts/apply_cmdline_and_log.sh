#!/usr/bin/env bash
set -euo pipefail

CMDLINE="/mnt/d/work/esp32p4-rpi3a/rpi3a/buildroot/board/raspberrypi3a-plus/cmdline.txt"
pi() {
    ssh -o ConnectTimeout=5 \
        -i "$HOME/.ssh/pi3a_debug_ed25519" \
        -o IdentitiesOnly=yes \
        -o StrictHostKeyChecking=yes \
        -o UserKnownHostsFile="$HOME/.ssh/pi3a_debug_known_hosts" \
        root@192.168.7.2 "$@"
}

echo "Updating /dev/mmcblk0p1/cmdline.txt with fixed g_ether MACs..."
pi 'mount -t vfat /dev/mmcblk0p1 /mnt && cat > /mnt/cmdline.txt && sync && cat /mnt/cmdline.txt && umount /mnt' < "$CMDLINE"

echo "=== VESC-DISPLAY LOG (last 30 lines) ==="
pi 'tail -n 30 /var/log/vesc-display.log'
