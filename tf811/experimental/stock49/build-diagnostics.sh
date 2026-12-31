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
sed 's/"TF49 wifi rc=0"/"zlink_auth fail","Got the serial_id failed","zlink_auth_ini_read: error","zlink_auth_ini_read: open","ERROR activate_status","zlink_platform_auth_index fail","ICP auth fail","platform_init fail","TF49 wifi rc=0"/;s/watch(9000,rf)/watch(650,rf)/' "$src/check49.c" > "$d/diag.c"
$cc -Os -Wall -Werror -s -I$p -I$z "$d/diag.c" "$p/cp_receiver.c" -lutil -o "$o/diag49"