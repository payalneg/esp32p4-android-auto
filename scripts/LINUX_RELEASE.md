# Linux release (Windows + WSL Ubuntu)

Run scripts\release.bat --linux-only for the two SD images and two OTA
packages, without bumping the common version, compiling Android/ESP or
sending anything. Plain release.bat also runs this pipeline and checks
both updates inside the APK before distribution. The TF811 sequence is
independent and advances even on a Linux-only run. Run one release at a time.

TF811 reports `<version>-tf811-<sequence>` over BLE. HTTP /info reports
the release in `version` and the sequence in `build`. Keep the companion
`.version` file beside the signed OTA when staging an APK. It identifies
the exact package by SHA-256. Legacy packages display only `TF811-<sequence>`.
The signed sequence still determines whether the device accepts the update.

Outputs: build_linux/release/<version>_<branch>-tf<sequence>/SHA256SUMS,
two .img.xz files, Pi .bin.gz and signed .tf811. Write only decompressed
disk images to SD. Do not send images to OTA. SD images are private local
builds: they may contain the owner's public SSH authorization and device
configuration. Never publish them as generic images. TF811 installer is
bound to the original board layout, factory data and 7791968256 byte card.
Booting does not flash NOR: use the explicit System menu confirmation.

Prerequisites: existing Pi Buildroot in ~/buildroot, TF811 SDK in
~/tf811-work/{f800-buildroot/output-tf811,arm-libs/install}, Python with
pywin32 and cryptography, existing DPAPI signer, WSL rsync, patch, fakeroot,
unsquashfs, e2fsprogs, sfdisk, xz. TF811_KIT points to the local approved
base files (paths and hashes in linux_release.py); preserve last-sequence.txt
with the kit. Do not replace the signing identity or use a raw NOR dump.
The TF811 base is pinned: SPL/MBR, boot templates, root filesystem and kernel are pinned; dashboard code is rebuilt for both boards. The signed delta
against app1.elf is the same in the SD filesystem and Bridge. New kernels,
changed baselines or packages >512 KiB require a separate rebase.

### TF811 brightness and boot images

The authoritative limit is podofo,max-backlight-raw in tf811.dts.
Build Linux 7.2.7-tf811 with the 0010 f800 patch on top of 0006–0009;
put the resulting arch/arm/boot/zImage and the approved 64 KiB nor-base.dt
in the private kit. Pin their SHA256 in linux_release.py. tf811_boot.py
updates the three DTBs, repacks the SD uImage and the NOR Android boot
container and generates a checked installer from the sd-install template.
Run python3 tf811/tools/test-backlight.py in WSL for slider/early init parity.

Dashboard OTA alone never changes a kernel limit. First boot this SD,
verify max_brightness and touch, then use Install to NOR. The installer
checks the matching card and factory data, keeps bootloader and persist
partitions out of erase operations, updates the DTB and kernel, and copies
the early backlight script and signed app to persistent storage. Do not
power off during installation; retain the card as recovery media.
