@echo off
setlocal EnableExtensions

rem Locate the FAT32 PE volume by looking for the boot.wim that UEFI booted.
set "LOG=X:\muyu-pe.log"
for %%D in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do (
  if exist "%%D:\sources\boot.wim" set "LOG=%%D:\muyu-pe.log"
)

echo ===== muyu PE init %DATE% %TIME% =====>>"%LOG%"

echo [1] add and load driver packages>>"%LOG%"
if exist "X:\Drivers" (
  for /r "X:\Drivers" %%I in (*.inf) do (
    echo --- %%~nxI --->>"%LOG%"
    pnputil /add-driver "%%I" /install >>"%LOG%" 2>&1
  )
  for /r "X:\Drivers" %%I in (*.inf) do (
    drvload "%%I" >>"%LOG%" 2>&1
  )
) else (
  echo X:\Drivers not found>>"%LOG%"
)

echo [2] connected devices>>"%LOG%"
pnputil /enum-devices /connected >>"%LOG%" 2>&1

echo [3] installed driver packages>>"%LOG%"
pnputil /enum-drivers >>"%LOG%" 2>&1

echo [4] disks>>"%LOG%"
echo list disk | diskpart >>"%LOG%" 2>&1

echo [5] opening Device Manager and Disk Management>>"%LOG%"
start "" "%SystemRoot%\System32\mmc.exe" "%SystemRoot%\System32\devmgmt.msc"
start "" "%SystemRoot%\System32\mmc.exe" "%SystemRoot%\System32\diskmgmt.msc"

echo done>>"%LOG%"
endlocal
