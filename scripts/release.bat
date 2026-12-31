@echo off
:: Windows counterpart of scripts/release.sh вЂ” bump versions, build every board,
:: bundle the firmwares into the APK, and stage versioned artifacts in release\.
::
:: Usage:
::   scripts\release.bat                 bump both patch versions
::   scripts\release.bat 1.4.0           explicit firmware version
::   scripts\release.bat 1.4.0 0.4.0     explicit firmware + app version
::   scripts\release.bat --linux-only    SD + OTA, no version bump, APK or Telegram
::   scripts\release.bat --check-tf811   verify signed dashboard, no release
setlocal enabledelayedexpansion
set PYTHONUTF8=1
set PYTHONIOENCODING=utf-8
set IDF_COMPONENT_CHECK_NEW_VERSION=0

for %%D in ("%~dp0..") do set "ROOT=%%~fD"
cd /d "%ROOT%" || exit /b 1

:: A release always builds every P4 board and bundles all their firmwares:
:: an older head unit that does not report its board model makes the app fall
:: back to waveshare, so a release with only one board image fails OTA with
:: "Unable to load asset: assets/firmware/esp32p4_android_auto-waveshare.bin".
set BOARDS=waveshare waveshare-rev3 jc4880 jc4880-rev3

:: ---------------------------------------------------------------------------
:: Build the current checkout; only normalize the path for Windows tools.
:: RELEASE_NO_REDIRECT=1 keeps the invocation path.
set "CUR_BRANCH="
for /f "tokens=*" %%b in ('git -C "%ROOT%" rev-parse --abbrev-ref HEAD 2^>nul') do set "CUR_BRANCH=%%b"
set "TARGET_BRANCH=%CUR_BRANCH%"
if not defined TARGET_BRANCH set "TARGET_BRANCH=HEAD"

set "TARGET_DIR="
set "WTDIR="
for /f "delims=" %%L in ('git -C "%ROOT%" worktree list --porcelain 2^>nul') do (
    set "LINE=%%L"
    if "!LINE:~0,9!"=="worktree " set "WTDIR=!LINE:~9!"
    if /i "!LINE!"=="branch refs/heads/%TARGET_BRANCH%" if not defined TARGET_DIR set "TARGET_DIR=!WTDIR!"
)
if defined TARGET_DIR set "TARGET_DIR=!TARGET_DIR:/=\!"
if defined TARGET_DIR if not exist "!TARGET_DIR!\scripts\release.bat" (
    echo release: !TARGET_DIR! is on "%TARGET_BRANCH%" but has no scripts\release.bat 1>&2
    echo release: that branch predates the Windows release flow -- merge/cherry-pick it first 1>&2
    exit /b 1
)

if defined RELEASE_REDIRECTED set "RELEASE_NO_REDIRECT=1"
if not defined RELEASE_NO_REDIRECT if defined TARGET_DIR (
    for %%I in ("%ROOT%") do set "HERE=%%~fI"
    if /i not "!HERE!"=="!TARGET_DIR!" (
        echo release: same branch, but started at !HERE!
        echo release: the canonical worktree is !TARGET_DIR! -- running there
        set "RELEASE_REDIRECTED=1"
        pushd "!TARGET_DIR!" || exit /b 1
        call scripts\release.bat %*
        set "RC=!errorlevel!"
        popd
        exit /b !RC!
    )
)
if defined RELEASE_GUARD_ONLY (
    for %%I in ("%ROOT%") do set "HERE=%%~fI"
    echo release: branch "%TARGET_BRANCH%" at !HERE! -- guard only, nothing built
    exit /b 0
)

:: Capture Python before ESP-IDF replaces the environment. TF811 has its
:: own signed build sequence; never relabel it with the ESP firmware version.
set "TF_PY="
for /f "delims=" %%P in ('python -c "import sys; print(sys.executable)"') do set "TF_PY=%%P"
if not defined TF_PY exit /b 1
set "TF811_PACKAGE=%ROOT%\build_linux\current.tf811"
if /i "%~1"=="--check-tf811" (
    "%TF_PY%" scripts\stage_tf811.py check
    exit /b !errorlevel!
)
"%TF_PY%" scripts\linux_release.py check
if errorlevel 1 exit /b 1
if /i "%~1"=="--linux-only" (
    "%TF_PY%" scripts\linux_release.py build "_%TARGET_BRANCH:/=_%"
    exit /b !errorlevel!
)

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

:: Pre-flight WSL check before bumping versions or building ESP32 boards.
if exist "rpi3a\scripts\build.sh" (
    echo ==^> Checking WSL Ubuntu for rpi3a build
    python -c "import subprocess, sys; r = subprocess.run(['wsl', '-d', 'Ubuntu', '--', 'true'], timeout=20); sys.exit(r.returncode)" 2>nul
    if errorlevel 1 (
        echo release: WSL Ubuntu is not responding ^(ERROR_NETNAME_DELETED / timeout^) 1>&2
        echo release: fix WSL first ^(wsl --shutdown or Restart-Service WslService/LxssManager^), then re-run 1>&2
        exit /b 1
    )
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

:: Artifacts carry the branch in their name: release\ keeps files from more than
:: one branch over time and "which branch was this built from" has to be
:: readable from the file name alone.  main -> _main, feat/lite-split ->
:: _feat_lite_split.
set "BRANCH_SLUG=_%TARGET_BRANCH:/=_%"
if /i "%BRANCH_SLUG%"=="_HEAD" set "BRANCH_SLUG=_detached"

:: Build both Linux dashboards, signed update and SD cards before ESP builds.
"%TF_PY%" scripts\linux_release.py build "%BRANCH_SLUG%"
if errorlevel 1 exit /b 1
set "RPI3A_BIN=build_rpi3a\vesc-display"

for %%B in (%BOARDS%) do (
    echo ==^> build %%B: reconfigure + build
    call scripts\build_board.bat %%B reconfigure
    if !errorlevel! neq 0 exit /b !errorlevel!
    call scripts\build_board.bat %%B build
    if !errorlevel! neq 0 exit /b !errorlevel!
)

echo ==^> staging firmwares into the Flutter app
call scripts\stage_firmware_asset.bat %BOARDS%
if !errorlevel! neq 0 exit /b !errorlevel!

if defined RPI3A_BIN if exist "build_rpi3a\vesc-display.gz" if exist "flutter-application\assets\firmware" (
    copy /Y "build_rpi3a\vesc-display.gz" "flutter-application\assets\firmware\vesc-display-rpi3a.bin.gz" >nul
    echo stage_firmware_asset: bundled rpi3a
)

"%TF_PY%" scripts\stage_tf811.py stage
if errorlevel 1 exit /b 1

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
:: The APK is a zip, so the check has to run over the DECOMPRESSED entries вЂ”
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
"%TF_PY%" scripts\linux_release.py verify "%APK%"
if errorlevel 1 exit /b 1
del /q release\vesc-display-*.tf811 2>nul
"%TF_PY%" scripts\stage_tf811.py release "%APK%" "%BRANCH_SLUG%"
if errorlevel 1 exit /b 1
del /q release\esp32p4_android_auto-*.bin 2>nul
del /q release\vesc-display-rpi3a-*.bin release\vesc-display-rpi3a-*.bin.gz 2>nul
del /q release\aa_bridge-*.apk release\vesc-display-bridge-*.apk 2>nul

for %%B in (%BOARDS%) do (
    copy /Y "build_%%B\esp32p4_android_auto.bin" "release\esp32p4_android_auto-%%B-%FW_VER%%BRANCH_SLUG%.bin" >nul

    for /f "delims=" %%I in ('python -c "import json,sys; fa=json.load(open(sys.argv[1]))['flash_files']; bdir=sys.argv[2]; print(' '.join('{} {}/{}'.format(a,bdir,f) for a,f in sorted(fa.items(),key=lambda kv:int(kv[0],16))))" "build_%%B\flasher_args.json" "build_%%B"') do set PAIRS=%%I

    set CHIP=esp32p4
    if /i "%%B"=="s3touch4" set CHIP=esp32s3
    python -m esptool --chip !CHIP! merge_bin -o "release\esp32p4_android_auto-%%B-%FW_VER%%BRANCH_SLUG%-merged.bin" !PAIRS! >nul
    if !errorlevel! neq 0 exit /b !errorlevel!
)
copy /Y "%APK%" "release\vesc-display-bridge-%APP_VER%%BRANCH_SLUG%.apk" >nul
if defined RPI3A_BIN (
    copy /Y "%RPI3A_BIN%" "release\vesc-display-rpi3a-%FW_VER%%BRANCH_SLUG%.bin" >nul
    copy /Y "%RPI3A_BIN%.gz" "release\vesc-display-rpi3a-%FW_VER%%BRANCH_SLUG%.bin.gz" >nul
)

echo ==^> done.
for %%B in (%BOARDS%) do (
    echo     firmware : release\esp32p4_android_auto-%%B-%FW_VER%%BRANCH_SLUG%.bin
    echo     flasher  : release\esp32p4_android_auto-%%B-%FW_VER%%BRANCH_SLUG%-merged.bin
)
if defined RPI3A_BIN (
    echo     rpi3a    : release\vesc-display-rpi3a-%FW_VER%%BRANCH_SLUG%.bin
    echo     rpi3a gz : release\vesc-display-rpi3a-%FW_VER%%BRANCH_SLUG%.bin.gz
)
echo     apk      : release\vesc-display-bridge-%APP_VER%%BRANCH_SLUG%.apk
echo.
if not defined RELEASE_NO_TELEGRAM (
    python scripts\send_telegram.py "release\vesc-display-bridge-%APP_VER%%BRANCH_SLUG%.apk" --caption "VESC Display Bridge %APP_VER% (fw %FW_VER%, %TARGET_BRANCH%)"
    if !errorlevel! neq 0 echo release: telegram upload skipped/failed ^(non-fatal^)
)
echo Review, then commit:
echo     git add -A version.txt flutter-application/pubspec.yaml release/
echo     git commit -m "release: fw %FW_VER% + app %APP_VER%"
exit /b 0
