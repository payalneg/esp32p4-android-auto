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
cp stock-extracted/dtb.dtb "$d/test.dtb"
cd "$d"
fdtput -t x test.dtb /memory@40000000 reg 0 40000000 0 4000000
fdtput -t s test.dtb /chosen bootargs 'console=ttyS0,115200 earlyprintk=sunxi-uart,0x02500000 clk_ignore_unused loglevel=7 mem=64M root=/dev/mmcblk0p4 rootfstype=squashfs ro rootwait init=/init49 panic=0'
for n in spi@04025000 spi@04026000 spi@04027000 spi@04028000 spif@04f00000 spinor_para;do fdtput -t s test.dtb "/soc@03000000/$n" status disabled;done
fdtget test.dtb /soc@03000000/zy3959 status
fdtget test.dtb /soc@03000000/sdmmc@4020000 status
arm-linux-as -mcpu=cortex-a7 "$src/select.S" -o select.o
arm-linux-ld -Ttext=0x41480000 select.o -o select.elf
arm-linux-objcopy -O binary select.elf select.bin
mksquashfs root root.sqfs -noappend -comp xz -b 131072 -all-root -no-progress -processors 2 -p 'dev/console c 600 0 0 5 1' >sq.log
unsquashfs -cat root.sqfs init49 |cmp - "$src/init49"
unsquashfs -ls root.sqfs|grep -E '/dev/console$|/bin/busybox$|/usr/bin/gocsdk$'
cp root.sqfs test.dtb select.bin "$o/"
ls -l root.sqfs test.dtb select.bin