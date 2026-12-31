#!/usr/bin/env bash
# A cached Buildroot kernel skips the patch stage during SD image repacking.
# Build against its existing Module.symvers without editing that kernel tree.
set -euo pipefail
br="${BUILDROOT_DIR:-$HOME/buildroot}"
linux="$br/output/build/linux-custom"
patch_file="$(dirname "$0")/../buildroot/board/raspberrypi3a-plus/patches/linux/0001-display-radio.patch"
release="$(cat "$linux/include/config/kernel.release")"
target="$br/output/target/lib/modules/$release/kernel/net/bluetooth/bluetooth.ko.xz"
out="${1:-$target}"
test -s "$linux/Module.symvers"
grep -qx 'CONFIG_BT=m' "$linux/.config"
export PATH="$br/output/host/bin:$PATH"
work="$(mktemp -d)"
trap 'rm -rf -- "$work"' EXIT
mkdir -p "$work/net"
cp -a "$linux/net/bluetooth" "$work/net/"
if ! patch --reverse --dry-run --silent --force -d "$work" -p1 < "$patch_file" >/dev/null; then
    patch --forward --batch -d "$work" -p1 < "$patch_file"
fi
make -C "$linux" ARCH=arm64 CROSS_COMPILE=aarch64-linux- M="$work/net/bluetooth" -j"$(nproc)" modules
aarch64-linux-strip --strip-debug "$work/net/bluetooth/bluetooth.ko" -o "$work/bluetooth.ko"
xz -C crc32 -c "$work/bluetooth.ko" > "$out.new"
mv "$out.new" "$out"
