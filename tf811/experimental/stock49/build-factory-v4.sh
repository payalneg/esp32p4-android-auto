export PATH=$HOME/tf811-work/f800-buildroot/output-tf811/host/bin:$PATH
cd /mnt/d/work/podofo
set -eu
o=$PWD/carplay/sd49
src=/mnt/d/work/esp32p4-android-auto/tf811/experimental/stock49
d=$(mktemp -d "$HOME/tf811-work/stock49.XXXXXX")
echo "$d"
cp -a ~/tf811-work/stock-rootfs "$d/root"
mkdir -p "$d/root/etc/blink"
install -m755 "$src/init-factory" "$d/root/init49"
touch "$d/root/data/param.bin"
chmod 755 "$d"/root/etc/firmware/*.sh
sh -n "$src/init-factory"
cp stock-extracted/dtb.dtb "$d/orig.dtb"
fdtput -t x "$d/orig.dtb" /memory@40000000 reg 0 40000000 0 4000000
args=$(fdtget "$o/test.dtb" /chosen bootargs)
fdtput -t s "$d/orig.dtb" /chosen bootargs "$args partitions=boot@mtdblock1:rootfs@mtdblock2:rootfs_data@mtdblock3:env@mtdblock4:bootlogo@mtdblock5:private@mtdblock6:UDISK@mtdblock7 coherent_pool=32K"
for name in guard49 observe49 part49; do
 arm-linux-gcc -Os -Wall -Werror -s "$src/$name.c" -lutil -o "$d/root/bin/$name"
 missing=$(comm -23 <(readelf -Ws "$d/root/bin/$name"|awk '$7=="UND" && $5=="GLOBAL"{print $8}'|sort -u) <(readelf -Ws "$d/root/lib/libc.so" |awk '{print $8}'|sort -u))
 if [ -n "$missing" ];then echo "$missing";exit 2;fi
done
strings "$o/cptest3" |grep 'PROBE requesting focus'
install -m755 "$o/cptest3" "$d/root/bin/cptest3"
sed -i 's|/bin/observe49 </dev/null \&|/bin/observe49 </dev/null >/tmp/testlog 2>\&1 \&|' "$d/root/init49"
grep 'observe49' "$d/root/init49"
sh -n "$d/root/init49"
cd "$d"
mksquashfs root root.sqfs -noappend -comp xz -b 131072 -all-root -no-progress -processors 2 -p 'dev/console c 600 0 0 5 1' >sq.log
unsquashfs -cat root.sqfs init49 |cmp - root/init49
unsquashfs -ls root.sqfs|grep -E '/dev/console$|/bin/busybox$|/usr/bin/gocsdk$'
cp root.sqfs "$o/factory-v4.sqfs";sha256sum root.sqfs
cmp orig.dtb "$o/factory.dtb";sha256sum orig.dtb
