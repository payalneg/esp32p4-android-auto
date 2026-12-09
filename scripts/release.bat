@echo off
:: Windows counterpart of scripts/release.sh — bump versions, build every board,
:: bundle the firmwares into the APK, and stage versioned artifacts in release\.
::
:: Usage:
::   scripts\release.bat                 bump both patch versions
::   scripts\release.bat 1.4.0           explicit firmware version
::   scripts\release.bat 1.4.0 0.4.0     explicit firmware + app version
setlocal enabledelayedexpansion
set PYTHONUTF8=1
set PYTHONIOENCODING=utf-8

for %%D in ("%~dp0..") do set "ROOT=%%~fD"
cd /d "%ROOT%" || exit /b 1

:: Keep in sync with build_board.bat / release.sh.
set BOARDS=waveshare waveshare-rev3 jc4880 jc4880-rev3

call "%ROOT%\scripts\app_env.bat" release
if errorlevel 1 exit /b 1

call idf.py --version >nul 2>nul
rem Finding idf.py alone is insufficient: Wi-Fi Remote's Kconfig selects its
rem IDF-specific files through ESP_IDF_VERSION, and GDB needs ESP_ROM_ELF_DIR.
rem A partially prepared PATH otherwise configures without the Wi-Fi symbols.
if not errorlevel 1 if defined ESP_IDF_VERSION if defined ESP_ROM_ELF_DIR goto idf_ready

rem Prefer the project's ESP-IDF version in the local Espressif installation.
if not defined IDF_PATH (
    if not defined IDF_TOOLS_PATH if exist "%SystemDrive%\esp\v5.5.6\esp-idf\export.bat" (
        set "IDF_TOOLS_PATH=%SystemDrive%\esp"
    )
    if defined IDF_TOOLS_PATH if exist "!IDF_TOOLS_PATH!\v5.5.6\esp-idf\export.bat" (
        set "IDF_PATH=!IDF_TOOLS_PATH!\v5.5.6\esp-idf"
        for /d %%D in ("!IDF_TOOLS_PATH!\python_env\idf5.5.6_py*") do (
            if not defined IDF_PYTHON_ENV_PATH if exist "%%D\Scripts\python.exe" (
                set "IDF_PYTHON_ENV_PATH=%%~fD"
            )
        )
    )
)
if defined IDF_PATH if exist "%IDF_PATH%\export.bat" call "%IDF_PATH%\export.bat"
call idf.py --version >nul 2>nul
if errorlevel 1 (
    echo release: ESP-IDF environment is not ready - run ESP-IDF 5.5.6 export.bat first 1>&2
    exit /b 1
)

:idf_ready
if not defined IDF_CCACHE_ENABLE (
    where /q ccache
    if not errorlevel 1 set IDF_CCACHE_ENABLE=1
)
set NEW_FW=%1
set NEW_APP=%2

echo ==^> Bumping versions
python -c "import sys, re; fw_new = sys.argv[1] if len(sys.argv)>1 else ''; app_new = sys.argv[2] if len(sys.argv)>2 else ''; f = open('version.txt').read().strip(); fw = fw_new if fw_new else f.rsplit('.',1)[0]+'.'+str(int(f.rsplit('.',1)[1])+1); open('version.txt','w').write(fw+'\n'); p = open('flutter-application/pubspec.yaml').read(); app_ver = re.search(r'^version:\s*([0-9\.]+)\+([0-9]+)', p, re.M); a_base = app_ver.group(1); a_bld = int(app_ver.group(2)); app = app_new if app_new else a_base.rsplit('.',1)[0]+'.'+str(int(a_base.rsplit('.',1)[1])+1); open('flutter-application/pubspec.yaml','w').write(re.sub(r'^version:.*', f'version: {app}+{a_bld+1}', p, flags=re.M)); print(f'FW: {f} -> {fw}'); print(f'APP: {a_base}+{a_bld} -> {app}+{a_bld+1}'); open('.release_tmp.txt','w').write(f'{fw}\n{app}')" %NEW_FW% %NEW_APP%
if %errorlevel% neq 0 exit /b 1

if exist .release_tmp.txt (
    for /f "tokens=*" %%i in (.release_tmp.txt) do (
        if not defined FW_VER (set FW_VER=%%i) else (set APP_VER=%%i)
    )
    del .release_tmp.txt
)
if not defined FW_VER (
    echo release: version bump produced nothing 1>&2
    exit /b 1
)

for %%B in (%BOARDS%) do (
    echo ==^> build %%B: reconfigure + build
    call scripts\build_board.bat %%B reconfigure
    if !errorlevel! neq 0 exit /b !errorlevel!
    call scripts\build_board.bat %%B build
    if !errorlevel! neq 0 exit /b !errorlevel!
)

echo ==^> staging firmwares into the Flutter app
call scripts\stage_firmware_asset.bat
if !errorlevel! neq 0 exit /b !errorlevel!

:: Deliberately a plain build: NO --with-key. Release APKs land in release\,
:: which IS tracked by git, so a key baked in here would be committed and live in
:: the history for ever. Personal builds with an embedded key come from
:: scripts\build_app.bat --with-key and stay in build\ (git-ignored).
echo ==^> flutter build apk
call scripts\build_app.bat --no-key
if !errorlevel! neq 0 exit /b !errorlevel!

set APK=flutter-application\build\app\outputs\flutter-apk\app-release.apk
if not exist "%APK%" (
    echo release: built APK not found 1>&2
    exit /b 1
)

:: Belt and braces, mirroring release.sh: if .env holds a key, make sure neither
:: it nor its masked form is inside the APK about to be staged into a TRACKED
:: directory. This catches a stale build\ left over from a --with-key build.
:: The APK is a zip, so the check has to run over the DECOMPRESSED entries —
:: grepping the .apk itself finds nothing even when the key IS in there.
if exist .env (
    set LEAK_KEY=
    for /f "tokens=1,* delims==" %%a in ('findstr "^LLM_API_KEY=" .env') do set LEAK_KEY=%%b
    if defined LEAK_KEY (
        set LEAK_KEY=!LEAK_KEY:"=!
        set LEAK_KEY=!LEAK_KEY: =!
        set KEY=!LEAK_KEY!
        set MASK=aa-bridge/vesc-display/2026
        set APK_PATH=%APK%
        python -c "import base64, os, sys, zipfile; key = os.environ['KEY'].encode(); mask = os.environ['MASK'].encode(); obf = base64.b64encode(bytes(b ^ mask[i %% len(mask)] for i, b in enumerate(key))); z = zipfile.ZipFile(os.environ['APK_PATH']); bad = [n for n in z.namelist() if (n.endswith('.so') or n.endswith('.dex')) and (key in z.read(n) or obf in z.read(n))]; print('release: found the LLM API key in ' + bad[0], file=sys.stderr) if bad else 0; sys.exit(1 if bad else 0)"
        if !errorlevel! neq 0 (
            echo release: ABORT - the built APK carries your LLM API key. 1>&2
            echo release: it came from a --with-key build; run 1>&2
            echo release:   cd flutter-application ^&^& flutter clean 1>&2
            echo release: and re-run this script. release\*.apk is committed. 1>&2
            exit /b 1
        )
        echo ==^> APK checked: no embedded API key
    )
)

echo ==^> staging release artifacts
if not exist release mkdir release
del /q release\esp32p4_android_auto-*.bin 2>nul
del /q release\aa_bridge-*.apk release\vesc-display-*.apk 2>nul

for %%B in (%BOARDS%) do (
    copy /Y "build_%%B\esp32p4_android_auto.bin" "release\esp32p4_android_auto-%%B-%FW_VER%.bin" >nul

    for /f "delims=" %%I in ('python -c "import json,sys; fa=json.load(open(sys.argv[1]))['flash_files']; bdir=sys.argv[2]; print(' '.join('{} {}/{}'.format(a,bdir,f) for a,f in sorted(fa.items(),key=lambda kv:int(kv[0],16))))" "build_%%B\flasher_args.json" "build_%%B"') do set PAIRS=%%I

    set CHIP=esp32p4
    if /i "%%B"=="s3touch4" set CHIP=esp32s3
    python -m esptool --chip !CHIP! merge_bin -o "release\esp32p4_android_auto-%%B-%FW_VER%-merged.bin" !PAIRS! >nul
    if !errorlevel! neq 0 exit /b !errorlevel!
)
copy /Y "%APK%" "release\vesc-display-lite-%APP_VER%.apk" >nul

echo ==^> done.
for %%B in (%BOARDS%) do (
    echo     firmware : release\esp32p4_android_auto-%%B-%FW_VER%.bin
    echo     flasher  : release\esp32p4_android_auto-%%B-%FW_VER%-merged.bin
)
echo     apk      : release\vesc-display-lite-%APP_VER%.apk
echo.
echo Review, then commit:
echo     git add -A version.txt flutter-application/pubspec.yaml release/
echo     git commit -m "release: fw %FW_VER% + app %APP_VER%"
