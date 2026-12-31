#!/bin/bash
set -u
cd ~/tf811-work/f800-buildroot || exit 1
log=/mnt/d/work/podofo/linux-port/build-lcd-touch.log
(make O=output-tf811 linux-reconfigure && make O=output-tf811 rtl8733bs-rebuild && make O=output-tf811) > "$log" 2>&1
rc=$?
echo BUILD_LCD_TOUCH_RC=$rc >> "$log"
exit "$rc"