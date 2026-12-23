#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BOARD_DIR="$SCRIPT_DIR/../buildroot/board/raspberrypi3a-plus"
MCP_DTBO="$HOME/buildroot/output/build/linux-custom/arch/arm/boot/dts/overlays/mcp2515-can0.dtbo"

PI_HOST="${PI_HOST:-root@192.168.7.2}"
PI_KEY="${PI_KEY:-$HOME/.ssh/pi3a_debug_ed25519}"
PI_KNOWN_HOSTS="${PI_KNOWN_HOSTS:-$HOME/.ssh/pi3a_debug_known_hosts}"

pi() {
    ssh -i "$PI_KEY" -o IdentitiesOnly=yes -o StrictHostKeyChecking=yes -o UserKnownHostsFile="$PI_KNOWN_HOSTS" "$PI_HOST" "$@"
}

echo "Updating /dev/mmcblk0p1 config.txt and overlays/mcp2515-can0.dtbo on $PI_HOST..."
pi 'mkdir -p /mnt/boot && mount /dev/mmcblk0p1 /mnt/boot && mkdir -p /mnt/boot/overlays'
pi 'cat > /mnt/boot/config.txt' < "$BOARD_DIR/config.txt"
pi 'cat > /mnt/boot/overlays/mcp2515-can0.dtbo' < "$MCP_DTBO"
pi 'sync && ls -la /mnt/boot/overlays/mcp2515-can0.dtbo && tail -n 5 /mnt/boot/config.txt && umount /mnt/boot'
echo "Boot partition updated cleanly."
