export PATH=$HOME/tf811-work/f800-buildroot/output-tf811/host/bin:$PATH
cd /mnt/d/work/podofo
set -eu
o=$PWD/carplay/sd49
src=/mnt/d/work/esp32p4-android-auto/tf811/experimental/stock49
d=$(mktemp -d "$HOME/tf811-work/stock49.XXXXXX")
echo "$d"
mkdir -p "$d/root/bin" "$d/root/usr/bin"
mkdir -p "$d/root/etc/blink"
install -m755 "$src/init49" "$d/root/init49"
cc=arm-linux-gcc
p=$src/../../../components/pal/linux/carplay
z=$src/../carplay
$cc -Os -Wall -Werror -s -I$p -I$z "$src/check49.c" "$p/cp_receiver.c" -lutil -o "$d/root/bin/check49"
$cc -Os -Wall -Werror -s -I$p -DTF811_ISOLATED_BENCH -DTF49_LOCAL_AP "$z/tf811_zlink.c" -pthread -ldl -o "$d/root/usr/bin/bridge49"
$cc -Os -Wall -Werror -s "$src/ap49.c" -o "$d/root/bin/ap49"
cd "$d/root"
mv bin/check49 bin/checkwifi;mv usr/bin/bridge49 usr/bin/bridgewifi
for i in usr/bin/bridgewifi bin/checkwifi bin/ap49;do readelf -Ws "$i"|grep time64 && exit 1 || true; comm -23 <(readelf -Ws "$i"|awk '$7=="UND" && $5=="GLOBAL"{print $8}'|sort -u) <(readelf -Ws ~/tf811-work/stock-rootfs/lib/libc.so |awk '{print $8}'|sort -u);cp "$i" "$o/";ls -l "$i";done