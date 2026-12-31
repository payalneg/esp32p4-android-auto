export PATH=$HOME/tf811-work/f800-buildroot/output-tf811/host/bin:$PATH
cd /mnt/d/work/podofo
set -eu
o=$PWD/carplay/sd49
src=/mnt/d/work/esp32p4-android-auto/tf811/experimental/stock49
d=$(mktemp -d "$HOME/tf811-work/stock49.XXXXXX")
echo "$d"
cp -a ~/tf811-work/stock-rootfs "$d/root"
mkdir -p "$d/root/etc/blink"
install -m755 "$src/init49" "$d/root/init49"
cc=arm-linux-gcc
p=$src/../../../components/pal/linux/carplay
z=$src/../carplay
$cc -Os -Wall -Werror -s -I$p -I$z "$src/check49.c" "$p/cp_receiver.c" -lutil -o "$d/root/bin/check49"
$cc -Os -Wall -Werror -s -I$p -DTF811_ISOLATED_BENCH "$z/tf811_zlink.c" -pthread -ldl -o "$d/root/usr/bin/bridge49"
mkdir -p "$d/root/mnt/UDISK"
cd "$d"
mksquashfs root root.sqfs -noappend -comp xz -b 131072 -all-root -no-progress -processors 2 -p 'dev/console c 600 0 0 5 1' >sq.log
unsquashfs -cat root.sqfs init49 |cmp - "$src/init49"
unsquashfs -ls root.sqfs|grep -E '/dev/console$|/bin/busybox$|/usr/bin/gocsdk$'
cp root.sqfs "$o/root-bt.sqfs";sha256sum root.sqfs