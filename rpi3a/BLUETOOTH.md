# Bluetooth on the Pi 3B+ display

Classic and BLE share the public controller address. S85rpi-wireless
clears any static override before powering hci0 on and enables Connectable.
New pairing and projection still require the display buttons. If the
companion app saved the temporary F8 address, select SuperVESCDisplay at
the original B8 address again.

| Screen state | Classic scan mask | New pairing |
|---|---|---|
| Idle or Wi-Fi Client (Debug) | 02 | off |
| Connect or active projection | 02 | off |
| Pair window | 03 | on |

The display writes the desired mask to the Bluetooth module parameter
display_scan and checks HCI Read Scan Enable every two seconds. The split-address module policy stays dormant when the static address is cleared. No power cycle is needed
when switching modes. Class of Device alone cannot disable Page Scan.

## Verification

Compile scripts/check_bt_radio.c with aarch64-linux-gcc and run the binary
as root on the Pi with an observation duration in seconds. In idle, expect
Read Scan Enable=02 (known phones can page the display). After a scan cycle,
look for LE adv own_addr_type=00 and LE advertising=01. The controller
may use a temporary random address during active discovery.
Confirm JK-BMS packets continue and test a companion reconnect.

For an existing Buildroot tree, scripts/build_sdcard_img.sh rebuilds the
module during repack. To build just the module without changing the target
tree, run `bash rpi3a/scripts/build_bt_module.sh /tmp/bluetooth.ko.xz`.
Use only a matching kernel configuration and Module.symvers. Keep the
stock module and display binary together for rollback.
