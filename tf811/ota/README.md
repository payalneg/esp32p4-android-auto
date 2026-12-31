# TF811 application updates (Linux ARMv7)

Do not use the Raspberry Pi gzip or ESP images. This updates the dashboard only;
bootloader, kernel, DT and the immutable SquashFS baseline are not OTA targets.
On a trusted network GET /info returns board, platform, build and storage.
POST /ota accepts the signed binary body. HTTP 200 means staged, NOT confirmed.

Build from the TF811 Cedrus staging tree (not the Pi checkout). Apply
git apply --ignore-space-change --check and then git apply --ignore-space-change
with tf811-port.patch in that disposable tree only. Include this directory
(tf811_pub.h, tf811_ota.inc); define TF_BUILD=N in all three changed units,
link mbedtls/mbedcrypto and zlib, strip the target. Preserve the exact build 1
baseline SHA256 50112be849bdb13256f7abf6f424ccef32b66163bf4fbed765b428ac179507dd.
On the signing Windows account, from tf811:

    python ota/pack.py --base app1.elf --target app6.elf --seq 6 --out current.tf811

Use a strictly increasing sequence matching TF_BUILD. Never redistribute the
private key. The public verification key is embedded in the base. Limit 512 KiB
signed file; 4 MiB ELF. A larger update requires rebasing via new SD media.
release.bat generates a fresh signed package in build_linux and stages it. The checked-in current.tf811 is only a fallback fixture for the standalone validator. See scripts/LINUX_RELEASE.md. Use scripts/release.bat --check-tf811 before release. Python needs cryptography. No private signing key is needed for staging.

BLE build 4+: read OTA info (characteristic 6); ctrl 7 BEGIN = 01, LE32
length, SHA256; wait for 10 hex. Send 04 + LE32 offset + <=15 bytes on ctrl
with response. Wait for 11 hex with total size, send 02, require 12 hex.
For bench use: python ota/ble_update.py AAHU-6D51 update5.tf811
Use Wi-Fi on earlier builds. After either transport verify the new build
after restart, OTA confirmed in the log and active under /vescfs/.tf811.
A trial that fails to signal health within 30 seconds falls back. Do not
power-cycle, install to NOR or start another transfer while updating.

SD to NOR: Settings > System > Install to NOR. Wait for verification.
The installer checks the live ELF against the signed overlay target and
copies that overlay alongside the identical immutable base. Verify the
same running SHA256 and storage NOR after power-off and removing the SD.
Do not redistribute the private per-device installer image or backups.
