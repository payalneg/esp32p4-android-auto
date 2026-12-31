set -eu
cd ~/tf811-work/f800-buildroot/output-tf811
export PATH=$PWD/host/bin:$PATH
out=/mnt/d/work/podofo/linux-port/sd-fastboot31/splash
src=/mnt/d/work/esp32p4-android-auto
mkdir -p "$out" 
cd ~/tf811-work/dashboard-port/rpi3a/app
tmp=$(mktemp -d "$HOME/tf811-work/splash.XXXXXX")
echo "$tmp" > "$out/staging.txt"
cp -a build-cedrus "$tmp/build"
make -n -W "rpi_fbdev.c" BUILD_DIR="$PWD/build-cedrus" CROSS_COMPILE=arm-linux- LINUX_CEDRUS_ENABLED=1 > "$tmp/buildcmd"
grep ' -c .*rpi_fbdev.c ' "$tmp/buildcmd" | tail -c 170
grep '^arm-linux-gcc -o ' "$tmp/buildcmd" | sed "s|$PWD/build-cedrus|$tmp/build|g" > "$tmp/link"
echo "arm-linux-strip --strip-unneeded $tmp/build/bin/vesc-display" >> "$tmp/link"
sh -e "$tmp/link"
cmp build-cedrus/bin/vesc-display "$tmp/build/bin/vesc-display"
echo baseline-matches
sed 's@^    memset(s_fb_mem, 0, s_fb_size);@    if (access("/run/tf811-splash.ready", F_OK) != 0) memset(s_fb_mem, 0, s_fb_size);@' rpi_fbdev.c > "$tmp/rpi_fbdev.c"
grep ' -c .*rpi_fbdev.c ' "$tmp/buildcmd" | sed "s|$PWD/build-cedrus|$tmp/build|g;s| -c rpi_fbdev.c | -c $tmp/rpi_fbdev.c |g" > "$tmp/compile"
test -s "$tmp/compile"
sh -e "$tmp/compile"
sh -e "$tmp/link"
cp "$tmp/build/bin/vesc-display" "$out/vesc-display"
sha256sum "$out/vesc-display"
grep 'tf811-splash.ready' "$tmp/rpi_fbdev.c"