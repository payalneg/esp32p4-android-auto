@echo off
:: Build the VESC Display Lite release APK and send it to Telegram.
:: Run from a normal Windows terminal (or double-click in Explorer).
setlocal
for %%D in ("%~dp0..") do set "ROOT=%%~fD"
cd /d "%ROOT%" || exit /b 1

call scripts\build_app.bat --no-key
if errorlevel 1 (
    echo build_and_send_apk: APK build failed 1>&2
    pause
    exit /b 1
)

set "APK=flutter-application\build\app\outputs\flutter-apk\app-release.apk"
set "PY=python"
if exist "C:\esp\python_env\idf5.5.6_py3.13_env\Scripts\python.exe" (
    set "PY=C:\esp\python_env\idf5.5.6_py3.13_env\Scripts\python.exe"
)

"%PY%" scripts\send_telegram.py "%APK%" --caption "VESC Display Lite APK (crash reports + sleep fix)"
if errorlevel 1 (
    echo build_and_send_apk: Telegram upload failed 1>&2
    pause
    exit /b 1
)

echo build_and_send_apk: done!
exit /b 0
