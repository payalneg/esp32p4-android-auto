#!/bin/bash
set -euo pipefail
base=$HOME/tf811-work/f800-buildroot
k=$base/output-tf811/build/linux-7.2.7
repo=/mnt/d/work/esp32p4-android-auto/tf811
cd "$base"
patchname=0003-Bluetooth-btrtl-add-RTL8733BS-support-from-xulu1998-.patch
cp board/f800/patches/linux/$patchname board/tf811/patches/linux/
cp board/f800/patches/linux/$patchname "$repo/buildroot/board/tf811/patches/linux/"
if ! grep -q 'h5_data_rtl8733bs' "$k/drivers/bluetooth/hci_h5.c"; then
 patch --dry-run -d "$k" -p1 < board/tf811/patches/linux/$patchname
 patch -d "$k" -p1 < board/tf811/patches/linux/$patchname
fi
cp "$repo/buildroot/board/tf811/tf811.dts" board/tf811/tf811.dts
cp board/tf811/tf811.dts "$k/arch/arm/boot/dts/allwinner/sun8i-v837s-tf811.dts"
# Configure Bluetooth core, H5 serial and the RTL helper as modules.
for cfg in board/tf811/linux.config "$k/.config"; do
 "$k/scripts/config" --file "$cfg" -e BT -e BT_BREDR -e BT_LE -e BT_RFCOMM -m BT_HCIUART -e BT_HCIUART_3WIRE -e BT_HCIUART_RTL -m BT_RTL
done
cp board/tf811/linux.config "$repo/buildroot/board/tf811/linux.config"
# Use donor firmware already extracted from the user's hardware; local only.
mkdir -p board/tf811/rootfs-overlay/lib/firmware/rtl_bt
cp ~/tf811-work/stock-rootfs/etc/firmware/rtlbt/rtl8733bs_fw board/tf811/rootfs-overlay/lib/firmware/rtl_bt/rtl8723fs_fw.bin
cp ~/tf811-work/stock-rootfs/etc/firmware/rtlbt/rtl8733bs_config board/tf811/rootfs-overlay/lib/firmware/rtl_bt/rtl8723fs_config.bin
# Enable minimal BlueZ+DBus, client tools, no optional audio plugins.
for cfg in output-tf811/.config configs/tf811_defconfig; do
 sed -i '/^# BR2_PACKAGE_BLUEZ5_UTILS is not set$/d; /^BR2_PACKAGE_BLUEZ5_UTILS=/d; /^BR2_PACKAGE_BLUEZ5_UTILS_CLIENT=/d; /^BR2_PACKAGE_BLUEZ5_UTILS_TOOLS=/d' "$cfg"
 printf '\nBR2_PACKAGE_BLUEZ5_UTILS=y\nBR2_PACKAGE_BLUEZ5_UTILS_CLIENT=y\nBR2_PACKAGE_BLUEZ5_UTILS_TOOLS=y\n' >> "$cfg"
done
# Artifact rootfs remains 32MiB unless actual package size requires a later enlargement.
cp configs/tf811_defconfig "$repo/buildroot/configs/tf811_defconfig"
make O=output-tf811 olddefconfig
make O=output-tf811 linux-reconfigure
make O=output-tf811 rtl8733bs-rebuild
make O=output-tf811
m=$HOME/tf811-work/sitronix16
make -C "$k" ARCH=arm CROSS_COMPILE="$base/output-tf811/host/bin/arm-linux-" M="$m" modules
