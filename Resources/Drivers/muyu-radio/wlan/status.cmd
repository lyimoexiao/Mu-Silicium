@echo off
setlocal
"%~dp0wlan.exe" status
exit /b %errorlevel%
