@echo off
setlocal EnableExtensions
title muyu THP19 ARM64 diagnostics
start "" /b net.exe start vds >X:\muyu-vds.log 2>&1
start "" "%SystemRoot%\System32\muyu-devices.exe" --launch
wpeinit
wpeutil UpdateBootInfo
if exist X:\Windows\System32\muyu-i2c-clocks call "%SystemRoot%\System32\muyu-pe-init.cmd" i2c
if exist X:\Windows\System32\muyu-devices.exe call "%SystemRoot%\System32\muyu-pe-init.cmd" devices
if exist X:\Muyu\Wlan\wlan.exe start "" /b "%SystemRoot%\System32\cmd.exe" /d /c X:\Windows\System32\muyu-pe-init.cmd wifi
call "%SystemRoot%\System32\muyu-pe-init.cmd" adk
echo.
echo Run muyu-pe-init check for radio pins, ADSP, power, keys, RTC, thermal and lid diagnostics.
if exist X:\Muyu\Graphics\Adreno735\Adreno735.inf echo Run muyu-gpu-test for separate graphics test instructions.
if exist X:\Muyu\Panel\panel-test.exe echo Run muyu-panel both to test Adreno and dual DSI. Use muyu-panel restore to return to BasicDisplay.
echo Run muyu-pe-init adk to repeat diagnostics after reconnecting the USB drive.
echo Use muyu-pe-init off to log the shutdown request and turn off the tablet.
endlocal
