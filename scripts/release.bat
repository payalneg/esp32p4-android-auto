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
set IDF_COMPONENT_CHECK_NEW_VERSION=0

for %%D in ("%~dp0..") do set "ROOT=%%~fD"
cd /d "%ROOT%" || exit /b 1

:: A release always builds every P4 board and bundles all their firmwares:
:: an older head unit that does not report its board model makes the app fall
:: back to waveshare, so a release with only one board image fails OTA with
:: "Unable to load asset: assets/firmware/esp32p4_android_auto-waveshare.bin".
set BOARDS=waveshare waveshare-rev3 jc4880 jc4880-rev3

:: ---------------------------------------------------------------------------
:: Run from the right branch, at the right path.
::
:: A release commits to the tree it was started in, and this repository is used
:: through several git worktrees (main checkout, feature worktrees) and, on this
:: machine, through a junction (C:\Users\<user>\work -> D:\work). Both mistakes
:: are silent: the artifacts are cut from that branch/path and nothing in the
:: output says so -- and building through the junction is what leaves CMake and
:: Flutter caches pointing at a foreign path (stale no-op builds, "too many
:: @-files" from gcc, an APK that ships without the firmware assets).
::
:: So: find the worktree that has RELEASE_BRANCH checked out (default:
:: release-branch.txt, else the branch of this checkout) and re-execute this
:: script there, at the path git has recorded for it.
::
::   set RELEASE_BRANCH=feat/other    release another branch
::   set RELEASE_NO_REDIRECT=1        stay here even if the branch/path differs
:: ---------------------------------------------------------------------------
set "TARGET_BRANCH=%RELEASE_BRANCH%"
if not defined TARGET_BRANCH if exist "%ROOT%\release-branch.txt" (
    for /f "usebackq tokens=*" %%i in ("%ROOT%\release-branch.txt") do if not defined TARGET_BRANCH set "TARGET_BRANCH=%%i"
)
set "CUR_BRANCH="
for /f "tokens=*" %%b in ('git -C "%ROOT%" rev-parse --abbrev-ref HEAD 2^>nul') do set "CUR_BRANCH=%%b"
if not defined TARGET_BRANCH set "TARGET_BRANCH=%CUR_BRANCH%"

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

:: A different branch is never released by proxy: that would cut artifacts from
:: a branch nobody asked for. Redirect is only about the path (junction/typo).
if /i not "%CUR_BRANCH%"=="%TARGET_BRANCH%" (
    echo release: this checkout is "%CUR_BRANCH%" but releases come from "%TARGET_BRANCH%" 1>&2
    if defined TARGET_DIR echo release: switch this worktree to it, or run the release there: 1>&2
    if defined TARGET_DIR echo     cd /d "!TARGET_DIR!" 1>&2
    if not defined TARGET_DIR echo release: no worktree has that branch checked out -- check it out first 1>&2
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

:: Build Raspberry Pi 3A+ binary (AArch64) via WSL FIRST (fast ~10s, single WSL
:: call while WSL is warm, so a WSL error never wastes 10 min of ESP32 builds).
set "RPI3A_BIN="
if not exist "rpi3a\scripts\build.sh" goto skip_rpi3a_build
echo ==^> build rpi3a (AArch64 via WSL)
wsl -d Ubuntu -- bash -c "set -e; R=$(wslpath -u '%ROOT%'); \"$R/rpi3a/scripts/build.sh\"; mkdir -p \"$R/build_rpi3a\"; cp -f ~/pi-vesc-display-build/bin/vesc-display \"$R/build_rpi3a/vesc-display\""
if !errorlevel! neq 0 exit /b !errorlevel!
if exist "build_rpi3a\vesc-display" (
    set "RPI3A_BIN=build_rpi3a\vesc-display"
    python -c "import gzip, shutil; shutil.copyfileobj(open('build_rpi3a/vesc-display','rb'), gzip.open('build_rpi3a/vesc-display.gz','wb',compresslevel=9))"
)
:skip_rpi3a_build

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
