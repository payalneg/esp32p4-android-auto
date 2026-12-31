#!/bin/bash
set -euo pipefail
repo=$PWD
out=$repo/build_linux
v=$(tr -d '\r\n' < version.txt)
case "$1" in
build)
    # build.sh stages current shared sources before applying the TF811 PAL.
    bash rpi3a/scripts/build.sh -W rpi_ble_gatt.c -W rpi_http.c
    cp "$HOME/pi-vesc-display-build/bin/vesc-display" "$out/pi.elf"
    strings "$out/pi.elf" | grep -Fx "$v-rpi" >/dev/null
    set -- "$2"
t=$HOME/tf811-work
export PATH="$t/f800-buildroot/output-tf811/host/bin:$PATH"
dst=$(mktemp -d "$HOME/tf811-release-src.XXXXXXXX")
trap 'rm -rf -- "$dst"' EXIT
rsync -a --exclude=build/ "$HOME/pi-vesc-display-src/" "$dst/"
cp -r tf811/dashboard-overlay/. "$dst/"
cd "$dst"
for file in rpi3a/app/{main.c,rpi_ota.c,rpi_ble_gatt.c};do sed -i 's/\r$//' "$file";done
patch -p1 --batch -F0 < "$repo/tf811/ota/tf811-port.patch"
cp "$repo"/tf811/ota/tf811*.{inc,h} rpi3a/app/
cd rpi3a/app
make -j8 BUILD_DIR="$dst/build" CROSS_COMPILE=arm-linux- LINUX_CEDRUS_ENABLED=1 EXTRA_CFLAGS="-DTF_BUILD=$1"

    cp "$dst/build/bin/vesc-display" "$out/tf.elf"
    strings "$out/tf.elf" | grep -Fx "$v-tf811" >/dev/null
    ;;
images)
    if [ -z "${FAKEROOTKEY:-}" ]; then exec fakeroot bash "$0" "$@"; fi
    kit=$(wslpath "$2")
    tmp=$(mktemp -d)
    trap 'rm -rf -- "$tmp"' EXIT
    root="$tmp/root"
    unsquashfs -no-progress -d "$root" "$kit/root-ota.sqsh"
    # SD has its own writable root. Do not mount NOR persistence on boot.
    rm "$root/etc/init.d/S00persist" "$root/etc/init.d/S00tfstart"
    sed -i 's|^/dev/root .*|/dev/root / ext4 rw,noauto 0 0|' "$root/etc/fstab"
    # The SD runtime libraries already ship in partition 3.
    rm -rf -- "$root/opt/tf811-cedrus" "$root/opt/tf811-aa-runtime"
    mkdir -p "$root/usr/libexec" "$root/vescfs/.tf811"
    install -m600 "$out/current.tf811" "$root/vescfs/.tf811/active"
    install -m755 tf811/tools/S01backlight "$root/etc/init.d/S01backlight"
    export PATH="$HOME/tf811-work/f800-buildroot/output-tf811/host/bin:$PATH"
    mkdir -p "$root/usr/libexec/tf811-nor"
    arm-linux-gcc -Os -s -o "$root/usr/libexec/tf811-nor/writer" tf811/tools/nor31/sd-writer.c
    unsquashfs -cat "$kit/ota31.sqfs" nor/installer.dt > "$tmp/installer.orig"
    python3 scripts/tf811_boot.py "$kit" "$tmp"
    sh -n "$root/usr/libexec/tf811-install"
    for script in S00tf811prepare S99vesc-display; do
        install -m755 "tf811/ota/sd/$script" "$root/etc/init.d/$script"
        sh -n "$root/etc/init.d/$script"
    done
    printf '%s\n' '#!/bin/sh' '[ "$1" != start ] || /usr/libexec/tf811-install --protect' > "$root/etc/init.d/S00norprotect"
    chmod 755 "$root/etc/init.d/S00norprotect"
    cmp "$root/usr/bin/vesc-display" "$kit/app1.elf"
    unsquashfs -cat "$kit/ota31.sqfs" vesc-display | cmp - "$kit/app1.elf"
    unsquashfs -cat "$kit/ota31.sqfs" nor/installer.dt | sha256sum |grep '^b4b82d88'
    chown -R 0:0 "$root"
    mkfs.ext4 -F -q -b 4096 -m 0 -L rootfs -O ^orphan_file -d "$root" "$tmp/p2" 32M
    e2fsck -fn "$tmp/p2"
    debugfs -R 'cat /vescfs/.tf811/active' "$tmp/p2" 2>/dev/null | cmp - "$out/current.tf811"
    img="$tmp/tf.img"
    truncate -s 192M "$img"
    dd if="$kit/mbr-spl.bin" of="$img" conv=notrunc status=none
    dd if="$tmp/boot" of="$img" bs=1M seek=1 conv=notrunc status=none
    dd if="$tmp/p2" of="$img" bs=1M seek=20 conv=notrunc status=none
    dd if="$kit/ota31.sqfs" of="$img" bs=1M seek=64 conv=notrunc status=none
    dd if="$tmp/payload" of="$img" bs=1M seek=128 conv=notrunc status=none
    mkfs.ext4 -F -q -L data "$tmp/p4" 16M
    dd if="$tmp/p4" of="$img" bs=1M seek=72 conv=notrunc status=none
    sfdisk --verify "$img"
    xz -T4 -2 -c "$img" > "$out/tf.img.xz"
    xz -dc "$out/tf.img.xz" | cmp - "$img"
    ;;
pi)
    bash rpi3a/scripts/build_sdcard_img.sh
    dir="${BUILDROOT_DIR:-$HOME/buildroot}/output/images"
    tmp=$(mktemp -d)
    trap 'rm -rf -- "$tmp"' EXIT
    img="$repo/build_rpi3a/vesc-display-rpi3a-sdcard-$v.img.xz"
    xz -dc "$img" | cmp - "$dir/sdcard.img"
    sfdisk --verify "$dir/sdcard.img"
    start=$(sfdisk --json "$dir/sdcard.img" | python3 -c 'import json,sys; print(json.load(sys.stdin)["partitiontable"]["partitions"][1]["start"])')
    dd if="$dir/sdcard.img" of="$tmp/root" bs=1M skip="$((start*512))" iflag=skip_bytes status=none
    debugfs -R 'cat /usr/bin/vesc-display' "$tmp/root" 2>/dev/null | cmp - "$out/pi.elf"
    cp "$img" "$out/pi.img.xz"
    ;;
*) exit 2;;
esac
