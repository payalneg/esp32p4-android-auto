# JC3248W535EN (ESP32-S3, 480×320)

Use USB with an existing compatible bootloader and partition table.
Check the board marking first. Other ESP32-S3 displays share the chip ID.
The Night25 application goes at 0x20000. This is not a recovery image.

In Firmware update → USB → Custom file, select JC3248-VESC-Night25-app.bin.
The app recognizes the exact image by SHA-256 and keeps a local copy in app
support storage for later use under Bundled in app → JC3248W535EN · Night25.
Check the target and offset in the confirmation dialog before writing.
Clearing app data removes the imported copy. If storage is unavailable,
select the file again next time.

For a build with Night25 included, stage the standard firmware as usual,
then place the matching file in flutter-application/assets/firmware/
before building the APK. Run flutter test test/night25_test.dart from
flutter-application. The real-image test runs only with the asset present.

The upstream P4 profiles and automatic OTA selection remain unchanged.
No community binaries are committed. Night26 and Night27 are excluded.
