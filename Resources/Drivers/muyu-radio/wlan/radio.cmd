@echo off
setlocal
if /i not "%~1"=="TEST-UNVERIFIED-BOARD" (
  echo Board data compatibility is unverified. A hang or bugcheck is possible.
  echo Only after stack success, use radio.cmd TEST-UNVERIFIED-BOARD for a separate test.
  exit /b 2
)
"%~dp0wlan.exe" radio-test-unverified-board
exit /b %errorlevel%
