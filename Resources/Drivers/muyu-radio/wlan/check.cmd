@echo off
setlocal
"%~dp0wlan.exe" check
exit /b %errorlevel%
