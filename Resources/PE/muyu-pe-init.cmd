@echo off
setlocal EnableExtensions EnableDelayedExpansion

rem Locate the FAT32 PE volume by looking for the boot.wim that UEFI booted.
set "LOG=X:\muyu-pe.log"
for %%D in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do (
  if exist "%%D:\sources\boot.wim" set "LOG=%%D:\muyu-pe.log"
)

if /i "%~1"=="spi" (
  call :load qcspi8280
  exit /b !errorlevel!
)
if /i "%~1"=="touch" (
  call :load qcspi8280
  if errorlevel 1 exit /b !errorlevel!
  call :load nt36xxx
  exit /b !errorlevel!
)
if /i "%~1"=="usb-host" (
  call :load muyu-usb-host
  exit /b !errorlevel!
)
if not "%~1"=="" exit /b 2

echo ===== muyu PE init %DATE% %TIME% =====>>"%LOG%"
echo [1] PnP devices>>"%LOG%"
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\QCOM0497" /s /v RoleSwitchMode >>"%LOG%" 2>&1
net start winmgmt >>"%LOG%" 2>&1
"%SystemRoot%\System32\wbem\WMIC.exe" path Win32_PnPEntity get DeviceID,Name,Status,ConfigManagerErrorCode /format:list >>"%LOG%" 2>&1

echo [2] kernel drivers>>"%LOG%"
"%SystemRoot%\System32\wbem\WMIC.exe" sysdriver get Name,DisplayName,State,StartMode /format:list >>"%LOG%" 2>&1

echo [3] disks>>"%LOG%"
echo list disk | diskpart >>"%LOG%" 2>&1

echo [4] opening Device Manager and Disk Management>>"%LOG%"
start "" "%SystemRoot%\System32\mmc.exe" "%SystemRoot%\System32\devmgmt.msc"
start "" "%SystemRoot%\System32\mmc.exe" "%SystemRoot%\System32\diskmgmt.msc"

echo done>>"%LOG%"
exit /b 0

:load
if not exist "X:\Drivers\%~1\*.inf" (
  echo [%DATE% %TIME%] Package %~1 missing>>"%LOG%"
  exit /b 2
)
for %%I in ("X:\Drivers\%~1\*.inf") do (
  echo [%DATE% %TIME%] drvload %%~nxI started>>"%LOG%"
  drvload "%%~fI" >>"%LOG%" 2>&1
  set "RESULT=!errorlevel!"
  echo [%DATE% %TIME%] drvload %%~nxI returned !RESULT!>>"%LOG%"
  if not "!RESULT!"=="0" exit /b !RESULT!
)
exit /b 0
