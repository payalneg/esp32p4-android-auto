@echo off
:: One-click personal build: bundle ONE firmware (the board this checkout is
:: configured for) into the companion APK and send it to Telegram.
::
:: Usage:
::   scripts\build_and_send_apk.bat              board from sdkconfig
::   scripts\build_and_send_apk.bat jc4880       explicit board
::   set NO_PAUSE=1                              do not wait for a key on error
::
:: Unlike scripts\release.bat this does not bump versions, does not build
:: firmware (it stages build_<board>\esp32p4_android_auto.bin as-is) and does
:: not touch release\. The firmware itself comes from
::   scripts\build_board.bat <board> reconfigure build
setlocal

for %%D in ("%~dp0..") do set "ROOT=%%~fD"
cd /d "%ROOT%" || exit /b 1

set "BOARD=%~1"
if not defined BOARD call :detect_board
if not defined BOARD (
    echo build_and_send_apk: cannot tell the board - pass it: build_and_send_apk.bat jc4880 1>&2
    call :maybe_pause
    exit /b 1
)

set "FW=%ROOT%\build_%BOARD%\esp32p4_android_auto.bin"
if not exist "%FW%" (
    echo build_and_send_apk: %FW% not found. 1>&2
    echo build_and_send_apk: build it first: 1>&2
    echo     scripts\build_board.bat %BOARD% reconfigure build 1>&2
    call :maybe_pause
    exit /b 1
)
echo build_and_send_apk: board %BOARD%, firmware %FW%

call "%ROOT%\scripts\stage_firmware_asset.bat" %BOARD%
if errorlevel 1 (
    echo build_and_send_apk: staging the firmware failed 1>&2
    call :maybe_pause
    exit /b 1
)

call scripts\build_app.bat --no-key
if errorlevel 1 (
    echo build_and_send_apk: APK build failed 1>&2
    call :maybe_pause
    exit /b 1
)

set "APK=flutter-application\build\app\outputs\flutter-apk\app-release.apk"
set "PY=python"
if exist "C:\esp\python_env\idf5.5.6_py3.13_env\Scripts\python.exe" (
    set "PY=C:\esp\python_env\idf5.5.6_py3.13_env\Scripts\python.exe"
)

"%PY%" scripts\send_telegram.py "%APK%" --caption "VESC Display Bridge, board %BOARD%"
if errorlevel 1 (
    echo build_and_send_apk: Telegram upload failed 1>&2
    call :maybe_pause
    exit /b 1
)

echo build_and_send_apk: done!
exit /b 0

:maybe_pause
if not defined NO_PAUSE pause
exit /b 0

:detect_board
set "SDKCFG=%ROOT%\sdkconfig"
if not exist "%SDKCFG%" exit /b 0
set "IS_REV3="
findstr /c:"CONFIG_ESP32P4_REV_MIN_300=y" "%SDKCFG%" >nul 2>nul && set "IS_REV3=1"
findstr /c:"CONFIG_BOARD_JC4880P443C=y" "%SDKCFG%" >nul 2>nul && (
    if defined IS_REV3 (set "BOARD=jc4880-rev3") else (set "BOARD=jc4880")
    exit /b 0
)
findstr /c:"CONFIG_BOARD_S3_TOUCH_LCD_4=y" "%SDKCFG%" >nul 2>nul && (
    set "BOARD=s3touch4"
    exit /b 0
)
if defined IS_REV3 (set "BOARD=waveshare-rev3") else (set "BOARD=waveshare")
exit /b 0
