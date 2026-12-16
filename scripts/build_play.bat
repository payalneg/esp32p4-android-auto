@echo off
:: Build the Google Play artifact for VESC Display Bridge.
::
:: Usage:
::   scripts\build_play.bat              signed AAB (.aab) for Play Console upload
::   scripts\build_play.bat --apk        signed release APK (for testing the same build)
::   scripts\build_play.bat --test-ads   use Google's AdMob test IDs (any build is fine)
::   scripts\build_play.bat --no-ads     Play build without the ads SDK (and without UMP)
::
:: What the Play build changes compared to scripts\build_app.bat:
::   applicationId  com.vescdisplay.bridge  (the sideload app stays com.vescdisplay.lite)
::   AAB/APK signed with the upload key in flutter-application\android\key.properties
::   manifest removes QUERY_ALL_PACKAGES and REQUEST_IGNORE_BATTERY_OPTIMIZATIONS
::   dart-define PLAY_STORE=true (no battery-optimisation prompt/tile)
::   dart-define PLAY_ADS=true  (AdMob banner + UMP consent on the Settings screen)
::
:: AdMob IDs come from the repo .env:
::   VESC_ADMOB_APP_ID=ca-app-pub-XXXXXXXXXXXX~XXXXXXXXXX
::   VESC_ADMOB_BANNER_ID=ca-app-pub-XXXXXXXXXXXX/XXXXXXXXXX
setlocal enabledelayedexpansion

for %%D in ("%~dp0..") do set "ROOT=%%~fD"
cd /d "%ROOT%" || exit /b 1

set "MODE=aab"
set "TEST_ADS=0"
set "NO_ADS=0"
:parse
if "%~1"=="" goto run
if "%~1"=="--apk" set "MODE=apk"
if "%~1"=="--test-ads" set "TEST_ADS=1"
if "%~1"=="--no-ads" set "NO_ADS=1"
shift
goto parse

:run
call "%ROOT%\scripts\app_env.bat" build_play
if errorlevel 1 exit /b 1

rem --- AdMob IDs (only when ads are in the build) ---------------------------
set "ADS_DEFINE="
if "%NO_ADS%"=="1" goto ads_done
set "ADS_DEFINE=--dart-define=PLAY_ADS=true"
set "VESC_PLAY_STORE_BUILD=true"
if "%TEST_ADS%"=="1" (
    set "VESC_PLAY_ADMOB_TEST=true"
    echo build_play: AdMob TEST IDs ^(Google sample^)
    goto ads_done
)
if not defined VESC_ADMOB_APP_ID if exist "%ROOT%\.env" (
    for /f "tokens=1,* delims==" %%a in ('findstr "^VESC_ADMOB_APP_ID=" "%ROOT%\.env"') do set "VESC_ADMOB_APP_ID=%%b"
)
if not defined VESC_ADMOB_BANNER_ID if exist "%ROOT%\.env" (
    for /f "tokens=1,* delims==" %%a in ('findstr "^VESC_ADMOB_BANNER_ID=" "%ROOT%\.env"') do set "VESC_ADMOB_BANNER_ID=%%b"
)
set "VESC_ADMOB_APP_ID=%VESC_ADMOB_APP_ID:"=%"
set "VESC_ADMOB_BANNER_ID=%VESC_ADMOB_BANNER_ID:"=%"
set "VESC_ADMOB_APP_ID=%VESC_ADMOB_APP_ID: =%"
set "VESC_ADMOB_BANNER_ID=%VESC_ADMOB_BANNER_ID: =%"
if not defined VESC_ADMOB_APP_ID (
    echo build_play: AdMob IDs missing. Add to .env: 1>&2
    echo     VESC_ADMOB_APP_ID=ca-app-pub-XXXXXXXXXXXXXXXX~XXXXXXXXXX 1>&2
    echo     VESC_ADMOB_BANNER_ID=ca-app-pub-XXXXXXXXXXXXXXXX/XXXXXXXXXX 1>&2
    echo build_play: or build with --test-ads ^(Google sample IDs^) / --no-ads 1>&2
    exit /b 1
)
if not defined VESC_ADMOB_BANNER_ID (
    echo build_play: VESC_ADMOB_BANNER_ID missing in .env 1>&2
    exit /b 1
)

:ads_done
set "VESC_PLAY_STORE_BUILD=true"

rem --- upload key -----------------------------------------------------------
if not exist "%ROOT%\flutter-application\android\key.properties" (
    echo build_play: android\key.properties not found - needed to sign the Play build 1>&2
    echo build_play: create an upload key once ^(keep the file safe, never commit it^): 1>&2
    echo     "%%JAVA_HOME%%\bin\keytool" -genkeypair -v -keystore "%ROOT%\build\upload-keystore.jks" -alias upload -keyalg RSA -keysize 2048 -validity 10000 1>&2
    echo build_play: then write flutter-application\android\key.properties: 1>&2
    echo     storeFile=C:/path/to/upload-keystore.jks 1>&2
    echo     storePassword=... 1>&2
    echo     keyAlias=upload 1>&2
    echo     keyPassword=... 1>&2
    exit /b 1
)

set "DEFINES=--dart-define=PLAY_STORE=true %ADS_DEFINE%"
echo build_play: mode=%MODE% ads=%ADS_DEFINE%

pushd "%ROOT%\flutter-application" || exit /b 1
call flutter pub get
if errorlevel 1 (
    popd
    exit /b 1
)
if /i "%MODE%"=="aab" (
    call flutter build appbundle --release --obfuscate --split-debug-info=build/symbols %DEFINES%
) else (
    call flutter build apk --release --obfuscate --split-debug-info=build/symbols %DEFINES%
)
set "BUILD_RESULT=%errorlevel%"
popd
if not "%BUILD_RESULT%"=="0" exit /b 1

if /i "%MODE%"=="aab" (
    set "OUT=%ROOT%\flutter-application\build\app\outputs\bundle\release\app-release.aab"
) else (
    set "OUT=%ROOT%\flutter-application\build\app\outputs\flutter-apk\app-release.apk"
)
if not exist "!OUT!" (
    echo build_play: expected output !OUT! not found 1>&2
    exit /b 1
)
echo build_play: !OUT!
exit /b 0
