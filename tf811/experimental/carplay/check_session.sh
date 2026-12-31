#!/bin/sh
# Read-only session profile diagnostics; never starts the vendor dashboard.
set -eu
dir=${1:?Usage: check_session.sh STAGED_DIR [--offline]}
case "${2:-}" in ''|--offline) ;; *) exit 2;; esac
bad=0
need() {
    if [ ! -e "$1" ]; then echo "Missing $1"; bad=1; fi
}
for f in usr/bin/sdvcam bin/gocsdk bin/z-link bin/mdnsd usr/sbin/wpa_cli \
    usr/sbin/wpa_supplicant usr/sbin/udhcpd lib/libzlink.so lib/libhbxp2p.so \
    lib/libssl.so lib/libcrypto.so etc/firmware/rtlbt/rtl8733bs_fw \
    etc/firmware/rtlbt/rtl8733bs_config etc/firmware/p2p_udhcpd.conf; do
    need "$dir/$f"
done
if ! (cd "$dir" && sha256sum -c SHA256SUMS >/dev/null); then
    echo "Staging hash check failed"; bad=1
fi
if ! grep -Eq '^interface[[:space:]]+p2p0([[:space:]]|$)' "$dir/etc/firmware/p2p_udhcpd.conf"; then
    echo 'Expected p2p0 DHCP configuration'; bad=1
fi
if [ "${2:-}" = --offline ]; then
    if [ "$bad" = 0 ]; then echo 'Session files verified; runtime not tested'; fi
    exit "$bad"
fi
sh "$(dirname "$0")/preflight.sh" "$dir" || bad=1
for d in /dev/disp /dev/cedar_dev /dev/ion /dev/fb0 /dev/socket \
    /sys/devices/virtual/misc/sunxi-bt/rf-ctrl/bt_en /sys/class/sunxi_info/sys_info \
    /sys/class/net/p2p0; do need "$d"; done
# The OEM daemon checks this kernel attribute in its own mount namespace.
# Check availability only. Do not copy, print or synthesize the payload.
zy=/sys/devices/virtual/misc/sunxi-zy3959/zy3959-ctrl/zy_data
if [ ! -r "$zy" ]; then
    echo "Missing readable OEM client buffer: $zy (host kernel)"
    bad=1
elif [ -d "$dir/dev" ] && [ ! -r "$dir$zy" ]; then
    echo "Kernel attribute present on host but not in staged service root: $zy"
    bad=1
fi
if pidof vesc-display >/dev/null || pidof sdvcam >/dev/null; then
    echo "Projection UI already running; do not start a second owner"; bad=1
fi
echo "Diagnostics only. No session launched."
exit "$bad"

