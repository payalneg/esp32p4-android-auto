@echo off
setlocal
wsl -e bash -lc "bash /mnt/c/Users/payal/work/esp32p4-android-auto/tests/run_tests.sh"
exit /b %ERRORLEVEL%
