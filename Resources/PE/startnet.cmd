@echo off
setlocal EnableExtensions
title muyu THP18 ARM64 diagnostics
start "" /b net.exe start vds >X:\muyu-vds.log 2>&1
start "" "%SystemRoot%\System32\muyu-devices.exe" --launch
wpeinit
wpeutil UpdateBootInfo
call "%SystemRoot%\System32\muyu-pe-init.cmd" adk
echo.
echo Run muyu-pe-init check for radio pins, ADSP, power, keys, RTC, thermal and lid diagnostics.
if exist X:\Muyu\Graphics\Adreno735\Adreno735.inf echo Run muyu-gpu-test for separate graphics test instructions.
echo Run muyu-pe-init adk to repeat diagnostics after reconnecting the USB drive.
echo Use muyu-pe-init off to log the shutdown request and turn off the tablet.
endlocal
