#!/bin/sh
# Read-only. Never reconfigure radios, stop AA or start OEM processes.
set -eu
dir=${1:-/opt/tf811-zlink}
fail=0
for path in /dev/ttyS2 /lib/ld-musl-armhf.so.1 /sys/class/net/wlan0 "$dir/bin/z-link" "$dir/bin/gocsdk" "$dir/bin/mdnsd" "$dir/lib/libzlink.so" "$dir/lib/libzlink-main.so" "$dir/lib/libzbt-main.so"; do
    if [ ! -e "$path" ]; then echo "Missing $path"; fail=1; fi
done
if [ -e /sys/class/bluetooth/hci0 ] || pidof bluetoothd >/dev/null; then
    echo "BlueZ/HCI active: do not start OEM Bluetooth"; fail=1
fi
if netstat -tn | grep ':5288 ' | grep -q ESTABLISHED; then
    echo "Android Auto connected: do not change radio mode"; fail=1
fi
for path in /sys/class/net/p2p0 /sys/devices/virtual/misc/sunxi-bt/rf-ctrl/bt_en /dev/socket; do
    [ -e "$path" ] || echo "OEM compatibility check needed: $path"
done
exit "$fail"
