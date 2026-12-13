@echo off
rem Build environment for this repository. Called (not run in a sub-shell) by
rem build_app.bat, release.bat, build_and_send_apk.bat and friends, so every
rem variable it sets stays in the caller's environment.
rem
rem Why this file is not trivial: on this machine a process may only write
rem inside the repository it was started from - the Gradle wrapper cannot
rem create its .lck in %USERPROFILE%\.gradle, aapt2 cannot write the project's
rem intermediates, and the Kotlin daemon cannot create its socket in %TEMP%.
rem All three surface as unrelated-looking build errors. The cure is to keep
rem every scratch directory the toolchain uses *inside* the repo:
rem
rem   JDK              -> an installed JDK outside the tree is fine; an in-repo
rem                       one is the last resort (see below)
rem   GRADLE_USER_HOME -> <repo>\build\gradle-home  (caches + daemons live here)
rem   TMP/TEMP         -> <repo>\build\tmp          (Kotlin/aapt2 scratch)
rem   ANDROID_USER_HOME-> <repo>\build\android-home (debug.keystore lock)
rem
rem A project that lives OUTSIDE this repo (e.g. D:\work\cycleway) must not use
rem this file: it needs the default GRADLE_USER_HOME, otherwise aapt2 cannot
rem write its own build directory. See "Build environment" in CLAUDE.md.

for %%D in ("%~dp0..") do set "ROOT=%%~fD"

rem --- Flutter ---------------------------------------------------------------
where /q flutter
if errorlevel 1 (
    if exist "%ROOT%\build\flutter\bin\flutter.bat" (
        set "PATH=%ROOT%\build\flutter\bin;%PATH%"
    ) else (
        echo %~1: Flutter not found in PATH or build\flutter\bin 1>&2
        exit /b 1
    )
)

rem --- Android SDK -----------------------------------------------------------
if not defined ANDROID_HOME if not defined ANDROID_SDK_ROOT (
    if exist "%ROOT%\build\android-sdk\platform-tools\adb.exe" (
        set "ANDROID_HOME=%ROOT%\build\android-sdk"
    )
)

rem --- JDK -------------------------------------------------------------------
rem Prefer a JDK installed outside the tree: it can write everywhere and has
rem none of the restrictions above. The in-repo JDK stays as a fallback.
if not defined JAVA_HOME (
    for %%J in ("C:\dev\jdk-17.0.21.1+2") do (
        if not defined JAVA_HOME if exist "%%~fJ\bin\java.exe" set "JAVA_HOME=%%~fJ"
    )
)
if not defined JAVA_HOME for /d %%D in ("%ProgramFiles%\Eclipse Adoptium\jdk-17*") do (
    if not defined JAVA_HOME if exist "%%D\bin\java.exe" set "JAVA_HOME=%%~fD"
)
if not defined JAVA_HOME (
    where /q java
    if errorlevel 1 (
        for /d %%D in ("%ROOT%\build\jdk17\*") do (
            if not defined JAVA_HOME if exist "%%D\bin\java.exe" (
                set "JAVA_HOME=%%~fD"
                echo %~1: WARNING - using the in-repo JDK "%JAVA_HOME%" 1>&2
                echo %~1: WARNING - install a JDK outside the repo if builds misbehave 1>&2
            )
        )
    )
)

rem --- scratch directories (all inside the repo, see the header) -------------
rem These are set unconditionally: Windows always pre-defines TMP/TEMP, so an
rem "if not defined" guard would never fire, and the default %TEMP% is exactly
rem the directory the Kotlin daemon cannot write to. Set NO_SANDBOX_ENV=1 to
rem keep whatever the caller has (e.g. to reproduce the failure).
if not defined NO_SANDBOX_ENV (
    set "GRADLE_USER_HOME=%ROOT%\build\gradle-home"
    set "TMP=%ROOT%\build\tmp"
    set "TEMP=%ROOT%\build\tmp"
    set "ANDROID_USER_HOME=%ROOT%\build\android-home"
)

if not exist "%GRADLE_USER_HOME%" mkdir "%GRADLE_USER_HOME%" 2>nul
if not exist "%TMP%" mkdir "%TMP%" 2>nul
if not exist "%ANDROID_USER_HOME%" mkdir "%ANDROID_USER_HOME%" 2>nul

rem First run in a fresh checkout: seed the Gradle home from the user's cache
rem instead of re-downloading ~2.5 GB of plugins. One-time, a few seconds.
if not exist "%GRADLE_USER_HOME%\wrapper\dists" (
    if exist "%USERPROFILE%\.gradle\wrapper\dists" (
        echo %~1: first run - seeding the Gradle wrapper from %USERPROFILE%\.gradle
        robocopy "%USERPROFILE%\.gradle\wrapper" "%GRADLE_USER_HOME%\wrapper" /E /NFL /NDL /NJH /NJS /R:1 /W:1 >nul
    )
)
if not exist "%GRADLE_USER_HOME%\caches\modules-2" (
    if exist "%USERPROFILE%\.gradle\caches\modules-2" (
        echo %~1: first run - seeding the Gradle module cache from %USERPROFILE%\.gradle
        robocopy "%USERPROFILE%\.gradle\caches\modules-2" "%GRADLE_USER_HOME%\caches\modules-2" /E /NFL /NDL /NJH /NJS /R:1 /W:1 >nul
    )
)

rem AGP locks the debug keystore while signing; keep the same signing identity
rem as builds made with the default ANDROID_USER_HOME so updates install over
rem an existing app instead of failing with a signature mismatch.
if not exist "%ANDROID_USER_HOME%\debug.keystore" (
    if exist "%USERPROFILE%\.android\debug.keystore" (
        copy /Y "%USERPROFILE%\.android\debug.keystore" "%ANDROID_USER_HOME%\debug.keystore" >nul
    )
)
exit /b 0
