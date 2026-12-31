# TF811 (Podofo / Allwinner V837S)

Isolated Linux dashboard port for TF811-MAIN-V1.0, Cortex-A7, 64 MiB DDR2, 16 MiB SPI NOR.

- buildroot/board/tf811 and buildroot/configs/tf811_defconfig: minimal Linux boot configuration and board patches.
- dashboard-overlay/: current TF811 adaptations relative to the repository root; the existing ESP32 and Raspberry Pi sources are untouched. The historical patch predates the final framebuffer-pan fix.
- tools/: UART transfer, firmware research and Wi-Fi helpers.
- carplay/: experimental client / Raspberry Pi sidecar sources, no proprietary binaries or credentials.
- HISTORY.local.md: detailed engineering log (not tracked by Git).

## Build and test

The existing WSL build workspace is ~/tf811-work/f800-buildroot (upstream commit e0c13df8611d499acaa659cb5ad933c5e5c281a6). Sync the board and configuration from this directory into that checkout before rebuilding. The separate dashboard test workspace is ~/tf811-work/dashboard-port; apply dashboard-overlay/ files there rather than modifying the ESP32/RPi sources in the main repository. Dependencies and full build output remain under ~/tf811-work. Original NOR dumps, images, and test logs remain in D:\work\podofo; never overwrite them.

## Wi-Fi from Windows UART

Close any other serial terminal connected to COM1. Run tools\connect-wifi.bat (or python tools\connect-wifi.py --port COM1 --ssid YOUR_SSID). Enter the password when requested. The script uses the stock Linux Realtek RTL8733BS driver, wpa_supplicant and udhcpc. The Wi-Fi config is stored only in target RAM. No Wi-Fi credentials are kept in Git. For now, custom Linux boot has not been validated; these Wi-Fi commands target the vendor Linux. On 29 Dec the device replied at 192.168.1.26 (3/3 pings); TCP ports 22, 80 and 5555 were closed.

### Windows automatic Wi-Fi credentials

Run connect-wifi.bat as Administrator if Windows blocks current-connection or plaintext-key access. Without arguments, native WLAN API selects the active Windows Wi-Fi profile. Use --profile "PROFILE_NAME" to select a saved one, --ssid "NETWORK_NAME" to select a network by exact name, or --manual to disable Windows credential access. Passwords are fetched only if association is necessary, never logged, and stored only in target RAM. Devices already associated with the requested SSID keep their current connection. If Windows does not permit reading the password, the script prompts without echo.

### Transfer files over Wi-Fi (stock Linux)
Compile tools/wifi_recv.c using the ARMv7 Musl Buildroot output host/bin/arm-linux-gcc -Os -Wall -Wextra -Werror -s -o wifi_recv.elf wifi_recv.c. Put the ELF in tools/. Run python tools/send-wifi-file.py FILE (optional --host, --port, --remote). The script bootstraps the small receiver via UART once, then transfers data over TCP with one-time token and verifies MD5. Files go into RAM only (up to 20 MiB), no flash writes. Verified on actual TF811: compressed boot image 5.27 MB in 0.71 s.

### First own-kernel boot
On 2026-12-29 the verified 52 MiB SD card booted Linux 7.2.7-tf811 with ext4 root on mmcblk0p2 and working UART/root shell. Initial kernel has no LCD, touch, USB gadget, or RTL8733BS yet.

### Wi-Fi / SSH for own Linux
The second build enables SDIO1 on PE0–PE5, WL_REG_ON on PE9 and 32 kHz fanout1 on PA11, based on the stock DTS. Uses the F800 RTL8733BS package and Linux 7.2 compatibility patch; no USB Ethernet. connect-wifi.py configures WLAN over UART and installs only the dedicated local Ed25519 public key for Dropbear when available. Root password auth and SSH forwarding disabled. Optional --persist stores the derived WPA2 PSK on our SD rootfs for subsequent boots; no Windows credentials kept in Git. For now the script still supports vendor Linux without SSH.

### Remote access verified
Own Linux 7.2.7 now registers RTL8733BS at SDIO 50 MHz. Run tools/connect-wifi.bat --persist once (Administrator if needed). Then tools/ssh-tf811.bat (or append a shell command) connects via Wi-Fi; user-specific SSH keys remain in Windows .ssh, not Git. Address currently 192.168.1.26. The script verifies the host public key over UART and selects curve25519-sha256 for Windows OpenSSH compatibility.
