@echo off
setlocal
if /i not "%~1"=="RAM-ONLY" (
  echo Run stack.cmd RAM-ONLY from a fresh THP17-compatible RAM PE. Reboot to discard.
  exit /b 2
)
"%~dp0wlan.exe" stack-ram-only
exit /b %errorlevel%
