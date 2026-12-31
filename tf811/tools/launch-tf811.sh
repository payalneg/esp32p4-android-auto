#!/bin/sh
set -e
here=$(dirname "$0")
cp "$here/vesc-display-tf811" /tmp/vesc-display-tf811
chmod 755 /tmp/vesc-display-tf811
mkdir -p /vescfs
if [ -d "$here/vescfs" ]; then
 mount --bind "$here/vescfs" /vescfs 2>/dev/null || true
fi
[ ! -w /sys/kernel/bright_ctrl/bright ] || echo 85 >/sys/kernel/bright_ctrl/bright
exec /tmp/vesc-display-tf811
