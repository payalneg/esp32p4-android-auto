#!/bin/sh
set -eu
B="$BINARIES_DIR"
"$HOST_DIR/bin/mkimage" -A arm -O linux -T kernel -C none -a 0x41000000 -e 0x41000000 -n "TF811 Linux" -d "$B/zImage" "$B/uImage"
rm -f "$B/boot.raw"
dd if="$B/sun8i-v837s-tf811.dtb" of="$B/boot.raw" bs=1M conv=notrunc 2>/dev/null
dd if="$B/uImage" of="$B/boot.raw" bs=1M seek=1 conv=notrunc 2>/dev/null
[ $(stat -c %s "$B/uImage") -le $((15*1024*1024)) ]
exec support/scripts/genimage.sh "$@"
