@echo off
setlocal EnableExtensions

rem Locate the FAT32 PE volume by looking for the boot.wim that UEFI booted.
set "LOG=X:\muyu-pe.log"
for %%D in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do (
  if exist "%%D:\sources\boot.wim" set "LOG=%%D:\muyu-pe.log"
)

echo ===== muyu PE init %DATE% %TIME% =====>>"%LOG%"

echo [1] load driver packages>>"%LOG%"
for %%N in (qcspi8280 qcuart8280 nt36xxx muyu-usb-host) do (
  if exist "X:\Drivers\%%N" (
    for %%I in ("X:\Drivers\%%N\*.inf") do (
      echo --- %%~nxI --->>"%LOG%"
      drvload "%%~fI" >>"%LOG%" 2>&1
    )
  )
)

echo [2] PnP devices>>"%LOG%"
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\QCOM0497" /s /v RoleSwitchMode >>"%LOG%" 2>&1
net start winmgmt >>"%LOG%" 2>&1
"%SystemRoot%\System32\wbem\WMIC.exe" path Win32_PnPEntity get DeviceID,Name,Status,ConfigManagerErrorCode /format:list >>"%LOG%" 2>&1

echo [3] kernel drivers>>"%LOG%"
"%SystemRoot%\System32\wbem\WMIC.exe" sysdriver get Name,DisplayName,State,StartMode /format:list >>"%LOG%" 2>&1

echo [4] disks>>"%LOG%"
echo list disk | diskpart >>"%LOG%" 2>&1

echo [5] opening Device Manager and Disk Management>>"%LOG%"
start "" "%SystemRoot%\System32\mmc.exe" "%SystemRoot%\System32\devmgmt.msc"
start "" "%SystemRoot%\System32\mmc.exe" "%SystemRoot%\System32\diskmgmt.msc"

echo done>>"%LOG%"
endlocal
