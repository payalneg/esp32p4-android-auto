@echo off
python "%~dp0connect-wifi.py" %*
set "RC=%ERRORLEVEL%"
echo.
pause
exit /b %RC%
