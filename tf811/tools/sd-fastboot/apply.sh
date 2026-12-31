#!/bin/sh
# Stage next to the generated scripts. SD Linux only. Does not write DTB or NOR.
set -eu
cd "$(dirname "$0")"
grep -q '^/dev/mmcblk0p2 / ext4 rw,' /proc/mounts || exit 2
[ "$(uname -r)" = 7.2.7-tf811 ] || exit 3
[ "$(cat /sys/class/block/mmcblk0p3/start)" = 131072 ] || exit 4
[ "$(cat /sys/class/block/mmcblk0p3/size)" = 16384 ] || exit 4
d=/etc/init.d
a=S00tf811prepare
z=S99vesc-display
bak=$d/.tf811-s99-before-fast
check() { [ "$(sha256sum "$1" | cut -d' ' -f1)" = "$2" ]; }
orig=f8bd0d8a63cb639207aea67af7e6cd403e6931e57e080c055ca6fde506497937
pre=dbcaa10f89f59a1e58085497cb5091e31d4eb494e1c2da153d48d76e33867969
fast=6537a82ad5e30ff32f7a1d51fb06ecd06087391426dc40a5c0e87abb86b4f165
put() {
    cp "$1" "$d/.faststage"
    chmod 755 "$d/.faststage"
    check "$d/.faststage" "$3"
    mv "$d/.faststage" "$2"
    sync
}
case "${1:-}" in
install)
    command -v usleep >/dev/null
    check "$d/$z" "$orig"
    [ ! -e "$d/$a" ]
    check "$a" "$pre"
    check "$z" "$fast"
    sh -n "$a"
    sh -n "$z"
    [ -e "$bak" ] || put "$d/$z" "$bak" "$orig"
    check "$bak" "$orig"
    put "$z" "$d/$z" "$fast"
    put "$a" "$d/$a" "$pre"
    ;;
rollback)
    check "$bak" "$orig"
    check "$d/$z" "$fast"
    if [ -e "$d/$a" ]; then
        check "$d/$a" "$pre"
        mv "$d/$a" "$d/.tf811-prepare-disabled"
    fi
    put "$bak" "$d/$z" "$orig"
    ;;
*) exit 5 ;;
esac
sha256sum "$d/$z"
