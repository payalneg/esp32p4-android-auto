@echo off
:: Windows counterpart of scripts/stage_firmware_asset.sh - copy the freshly
:: built image(s) plus version.txt into the Flutter app's asset bundle, stage
:: the USB recovery head (first 0x20000 bytes) for each board, and fetch the
:: latest C3 BLE-helper firmware from its GitHub release.
::
:: Usage:
::   scripts\stage_firmware_asset.bat                 every board (release)
::   scripts\stage_firmware_asset.bat jc4880          one board only
::   scripts\stage_firmware_asset.bat jc4880 waveshare-rev3
::
:: The bundle is pruned first: only the boards named on the command line end up
:: in assets\firmware, so a personal build carries one firmware instead of four.
setlocal enabledelayedexpansion

set ROOT=%~dp0..
set VER=%ROOT%\version.txt
set DEST=%ROOT%\flutter-application\assets\firmware
set ALL_BOARDS=waveshare waveshare-rev3 jc4880 jc4880-rev3

:: Boards to stage: the arguments, or every board for a release.
set BOARDS=%*
if "%BOARDS%"=="" set BOARDS=%ALL_BOARDS%

for %%B in (%BOARDS%) do (
    echo %ALL_BOARDS% | find "%%B" >nul
    if errorlevel 1 (
        echo stage_firmware_asset: unknown board "%%B" ^(known: %ALL_BOARDS%^) 1>&2
        exit /b 1
    )
)

if not exist "%DEST%" mkdir "%DEST%"

:: Drop whatever was staged before, so the APK carries only %BOARDS%.
del /q "%DEST%\esp32p4_android_auto-*.bin" 2>nul

for %%B in (%BOARDS%) do (
    set BIN=%ROOT%\build_%%B\esp32p4_android_auto.bin
    if not exist "!BIN!" (
        echo stage_firmware_asset: !BIN! not found - run scripts\build_board.bat %%B build first 1>&2
        exit /b 1
    )
    copy /Y "!BIN!" "%DEST%\esp32p4_android_auto-%%B.bin" >nul
    echo stage_firmware_asset: bundled %%B
)

:: First line of version.txt only. Redirect FIRST and use `set /p` so the file
:: gets the bare version with no trailing newline, matching the .sh:
::  - `echo %VERSION%> file` would eat the last digit as a file-descriptor
::    number ("1.3.6>" parses as fd 6 redirect),
::  - and plain `echo` would append CRLF the app then has to trim.
set /p VERSION=<"%VER%"
>"%DEST%\version.txt" (echo|set /p="%VERSION%")
echo stage_firmware_asset: version %VERSION%

:: --- recovery-image head for USB flashing -----------------------------------
:: Same first 0x20000 bytes as the .sh: 0xFF pad, bootloader at 0x2000,
:: partition table at 0x8000. The app appends the application .bin at flash
:: time (FirmwareUpdater.usbImageFor), so the APK does not carry a second full
:: merged image per board.
where python >nul 2>nul
if %errorlevel% neq 0 (
    echo stage_firmware_asset: Python not found - needed for the USB recovery head 1>&2
    exit /b 1
)
python "%ROOT%\scripts\stage_firmware_heads.py" "%ROOT%" "%DEST%" %BOARDS%
if errorlevel 1 exit /b 1

:: Fetch helper firmware (esp32c3-ble-helper)
set HELPER_REPO=payalneg/esp32c3-ble-helper
set API_URL=https://api.github.com/repos/%HELPER_REPO%/releases/latest

echo Fetching latest helper firmware...
powershell -NoProfile -Command "$ErrorActionPreference = 'Stop'; try { $rel = Invoke-RestMethod -Uri '%API_URL%' -Headers @{'Accept'='application/vnd.github+json'}; $asset = $rel.assets | Where-Object { $_.name -match '^esp32c3_ble_helper-([0-9][0-9.]*)\.bin$' } | Select-Object -First 1; if ($asset) { $ver = $asset.name -replace '^esp32c3_ble_helper-([0-9][0-9.]*)\.bin$','$1'; Invoke-WebRequest -Uri $asset.browser_download_url -OutFile '%DEST%\esp32c3_ble_helper.bin'; [IO.File]::WriteAllText('%DEST%\esp32c3_ble_helper_version.txt', $ver); Write-Host \"stage_firmware_asset: helper $ver downloaded\" } else { Write-Error 'No asset found' } } catch { exit 1 }"

if %errorlevel% neq 0 (
    echo stage_firmware_asset: helper fetch failed.
    if not exist "%DEST%\esp32c3_ble_helper.bin" (
        echo stage_firmware_asset: no helper staged - app will offer download 1>&2
        type nul > "%DEST%\esp32c3_ble_helper.bin"
        type nul > "%DEST%\esp32c3_ble_helper_version.txt"
    ) else (
        echo stage_firmware_asset: keeping existing helper firmware 1>&2
    )
)
exit /b 0
