@echo off
setlocal EnableExtensions EnableDelayedExpansion

if "%~1"=="" (
  if exist "%SystemRoot%\System32\muyu-devices.exe" (
    start "" "%SystemRoot%\System32\muyu-devices.exe" --launch
    if not errorlevel 1 goto inventory
  )
  start "" "%SystemRoot%\System32\mmc.exe" "%SystemRoot%\System32\devmgmt.msc"
  start "" "%SystemRoot%\System32\mmc.exe" "%SystemRoot%\System32\diskmgmt.msc"
)

:inventory
set "SPIPKG=qcspi8280"
if exist "%SystemRoot%\System32\muyu-spi-fifo" set "SPIPKG=muyuspi"
if /i "%~1"=="adk" goto adk
if /i "%~1"=="i2c" goto i2c
if /i "%~1"=="wifi" goto wifi
if /i "%~1"=="observe" goto observe
if /i "%~1"=="check" goto check
if /i "%~1"=="devices" goto devices
if /i "%~1"=="off" goto poweroff
if "%~1"=="" call :devices
if "%~1"=="" if exist "%SystemRoot%\System32\muyu-touch-test" call :touchtest
if "%~1"=="" if exist "%SystemRoot%\System32\muyu-sensors" call :sensors
if /i "%~1"=="sensors" (
  call :sensors
  exit /b !errorlevel!
)
rem Locate the FAT32 PE volume by looking for the boot.wim that UEFI booted.
call :destination
set "LOG=%DEST%\muyu-pe.log"

if /i "%~1"=="spi" (
  call :load !SPIPKG!
  exit /b !errorlevel!
)
if /i "%~1"=="touch" (
  call :load !SPIPKG!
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
set "REPORT=--report"
if /i "%LOG%"=="X:\muyu-pe.log" set "REPORT=--save-report"
>>"%LOG%" 2>&1 "%SystemRoot%\System32\muyu-devices.exe" %REPORT%
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\QCOM0497" /s /v RoleSwitchMode >>"%LOG%" 2>&1
net start winmgmt >>"%LOG%" 2>&1
"%SystemRoot%\System32\wbem\WMIC.exe" path Win32_PnPEntity get DeviceID,Name,Status,ConfigManagerErrorCode /format:list >>"%LOG%" 2>&1

echo [2] kernel drivers>>"%LOG%"
"%SystemRoot%\System32\wbem\WMIC.exe" sysdriver get Name,DisplayName,State,StartMode /format:list >>"%LOG%" 2>&1

echo [3] disks>>"%LOG%"
echo list disk | diskpart >>"%LOG%" 2>&1

>>"X:\muyu-final.log" 2>&1 "%SystemRoot%\System32\muyu-devices.exe" --save-report
echo done>>"%LOG%"
exit /b 0

:adk
call :destination
if exist X:\Muyu\Panel\panel-test.exe (
  >>"%DEST%\muyu-panel.log" echo [%DATE% %TIME%] panel check
  X:\Muyu\Panel\panel-test.exe check >>"%DEST%\muyu-panel.log" 2>&1
  set "PANEL_CHECK=!errorlevel!"
  if "!PANEL_CHECK!"=="0" (
    >>"%DEST%\muyu-panel.log" echo [%DATE% %TIME%] panel run skipped; use muyu-panel run manually
    set "PANEL_RUN=skipped"
  ) else (
    set "PANEL_RUN=!PANEL_CHECK!"
  )
  >>"%DEST%\muyu-panel.log" echo [%DATE% %TIME%] panel check=!PANEL_CHECK! run=!PANEL_RUN!
)
goto inventory_adk

:i2c
if /i not "%PROCESSOR_ARCHITECTURE%"=="ARM64" exit /b 2
if /i not "%SystemRoot%"=="X:\Windows" exit /b 2
if not exist X:\Windows\System32\muyu-i2c-clocks exit /b 2
reg query "HKLM\SYSTEM\CurrentControlSet\Control\MiniNT" >nul 2>&1 || exit /b 2
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\MYUG0735\0" >nul 2>&1 || exit /b 2
call :destination
set "LOG=%DEST%\muyu-i2c.log"
>>"%LOG%" echo ===== muyu THP19 I2C %DATE% %TIME% =====
set "I2C_RESULT=0"
for %%S in (muyuspb muyui2c) do (
  set "PNP_RC=2"
  (
    "%SystemRoot%\System32\muyu-devices.exe" --%%S
    set "PNP_RC=!errorlevel!"
  ) >>"%LOG%" 2>&1
  if !PNP_RC! equ 1 call :load %%S
  if not "!PNP_RC!"=="0" if not "!PNP_RC!"=="1" set "I2C_RESULT=1"
  set "PNP_RC=2"
  (
    "%SystemRoot%\System32\muyu-devices.exe" --%%S
    set "PNP_RC=!errorlevel!"
  ) >>"%LOG%" 2>&1
  if not !PNP_RC! equ 0 set "I2C_RESULT=1"
  reg query "HKLM\SYSTEM\CurrentControlSet\Services\%%S\Parameters" >>"%LOG%" 2>&1
)
>>"%LOG%" echo Controller PnP result=!I2C_RESULT! No peripheral transfers requested.
"%SystemRoot%\System32\muyu-devices.exe" --report >>"%LOG%" 2>&1
exit /b !I2C_RESULT!

:wifi
if /i not "%PROCESSOR_ARCHITECTURE%"=="ARM64" exit /b 2
if /i not "%SystemRoot%"=="X:\Windows" exit /b 2
set "WLAN=X:\Muyu\Wlan\wlan.exe"
if not exist "%WLAN%" exit /b 2
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\MYUG0735\0" >nul 2>&1 || exit /b 2
call :destination
set "LOG=%DEST%\muyu-wlan.log"
>>"%LOG%" echo ===== muyu THP19 Microsoft WLAN %DATE% %TIME% =====
if exist X:\THP18WLAN (
  "%WLAN%" status >>"%LOG%" 2>&1
) else (
  "%WLAN%" stack-ram-only >>"%LOG%" 2>&1
)
set "RESULT=!errorlevel!"
>>"%LOG%" echo Microsoft WLAN result=!RESULT!
"%SystemRoot%\System32\muyu-devices.exe" --report >>"%LOG%" 2>&1
exit /b !RESULT!

:destination
set "DEST=X:"
for /f %%D in ('%SystemRoot%\System32\muyu-devices.exe --diagnostic-drive') do set "DEST=%%D"
exit /b 0

:poweroff
if /i not "%PROCESSOR_ARCHITECTURE%"=="ARM64" exit /b 2
if /i not "%SystemRoot%"=="X:\Windows" exit /b 2
reg query "HKLM\SYSTEM\CurrentControlSet\Control\MiniNT" >nul 2>&1 || exit /b 2
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\MYUP0001" >nul 2>&1 || exit /b 2
call :destination
set "LOG=%DEST%\muyu-shutdown.log"
if /i "%DEST%"=="X:" echo USB log unavailable. Take a photo if shutdown fails.
>>"%LOG%" echo [%DATE% %TIME%] THP19 before shutdown
"%SystemRoot%\System32\muyu-devices.exe" --report >>"%LOG%" 2>&1
>>"%LOG%" echo [%DATE% %TIME%] Calling wpeutil shutdown
echo Requesting shutdown. Keep the USB drive connected until power off.
"%SystemRoot%\System32\wpeutil.exe" shutdown
set "RESULT=!errorlevel!"
echo wpeutil shutdown returned %RESULT%
>>"%LOG%" echo [%DATE% %TIME%] wpeutil shutdown returned %RESULT%
exit /b %RESULT%

:check
if /i not "%PROCESSOR_ARCHITECTURE%"=="ARM64" exit /b 2
if /i not "%SystemRoot%"=="X:\Windows" exit /b 2
reg query "HKLM\SYSTEM\CurrentControlSet\Control\MiniNT" >nul 2>&1 || exit /b 2
for %%H in (MYUP0001 MYUA0001 MYUG0735 MYUT0002 QCOM050D) do (
  reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\%%H" >nul 2>&1 || exit /b 2
)
call :destination
if /i "%DEST%"=="X:" echo No unique diagnostic USB drive. Logs on X: are temporary.
echo Collecting passive ADSP and PMIC snapshots.
call "%~f0" observe
set "OBSERVE=!errorlevel!"
echo Checking GPIO, Wi-Fi and Bluetooth pins, Hall and TSENS.
call "%SystemRoot%\System32\muyu-sensors.cmd" all
set "SENSORS=!errorlevel!"
call "%~f0" adk
set "INVENTORY=!errorlevel!"
>>"%DEST%\muyu-check.log" echo [%DATE% %TIME%] observe=%OBSERVE% sensors=%SENSORS% inventory=%INVENTORY%
echo Commands returned observe=%OBSERVE% sensors=%SENSORS% inventory=%INVENTORY%
echo Inspect individual readings and status codes on %DEST%
if not "%OBSERVE%/%SENSORS%/%INVENTORY%"=="0/0/0" exit /b 1
exit /b 0

:observe
if /i not "%PROCESSOR_ARCHITECTURE%"=="ARM64" exit /b 2
if /i not "%SystemDrive%"=="X:" exit /b 2
reg query "HKLM\SYSTEM\CurrentControlSet\Control\MiniNT" >nul 2>&1 || exit /b 2
for %%H in (MYUP0001 MYUA0001 MYUG0735) do reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\%%H" >nul 2>&1 || exit /b 2
call :destination
set "LOG=%DEST%\muyu-observe.log"
set "ADSP_QUERY=skipped"
set "SSC_QUERY=skipped"
set "POWER=skipped"
echo Logging to %LOG%
echo ===== muyu THP19 %DATE% %TIME% =====>>"%LOG%"
call :observer MYUA0001 muyuadsp
set "ADSP_LOAD=!errorlevel!"
if "%ADSP_LOAD%"=="0" (
  "X:\Muyu\adsp-query.exe" >>"%LOG%" 2>&1
  set "ADSP_QUERY=!errorlevel!"
  "X:\Muyu\ssc\muyu-ssc.exe" --observe >>"%LOG%" 2>&1
  set "SSC_QUERY=!errorlevel!"
)
call :observer MYUP0001 muyupower
set "POWER_LOAD=!errorlevel!"
if "%POWER_LOAD%"=="0" (
  "X:\Muyu\muyu-power.exe" >>"%LOG%" 2>&1
  set "POWER=!errorlevel!"
  >>"%LOG%" echo Power query mask=!POWER! ^(1=BCL 2=Type-C 4=backlight^)
)
set "SUMMARY=ADSP-load=%ADSP_LOAD% ADSP=%ADSP_QUERY% SSC=%SSC_QUERY% Power-load=%POWER_LOAD% Power-mask=%POWER%"
>>"%LOG%" echo %SUMMARY%
echo %SUMMARY%
call :snapshot
if not "%ADSP_QUERY%/%SSC_QUERY%"=="0/0" exit /b 1
if not "%POWER%"=="0" if not "%POWER%"=="4" exit /b 1
exit /b 0

:observer
set "PRESENT="
set "BOUND="
set "STARTED="
set "DRIVERLESS="
for /f "tokens=1,2,3" %%A in ('pnputil /enum-devices /connected /instanceid "ACPI\%~1\0" /services') do (
  if /i "%%C"=="ACPI\%~1\0" set "PRESENT=1"
  if /i "%%A %%B"=="Status: Started" set "STARTED=1"
  if /i "%%A %%B %%C"=="Problem Code: 28" set "DRIVERLESS=1"
  if /i "%%A"=="Service:" set "BOUND=%%B"
)
if defined PRESENT (
  if defined STARTED if /i "!BOUND!"=="%~2" (
    >>"%LOG%" echo %~2 already started on ACPI\%~1\0
    exit /b 0
  )
  if not defined BOUND if defined DRIVERLESS (
    call :load %~2
    exit /b !errorlevel!
  )
)
>>"%LOG%" echo Cannot bind %~2 on ACPI\%~1\0. Present=!PRESENT! service=!BOUND! started=!STARTED!
exit /b 2

:snapshot
for %%S in (muyuspi muyupower muyulight muyuadsp muyuspb muyui2c muyukbd muyuuart5 muyuuart10 muyuawid Adreno735) do (
  reg query "HKLM\SYSTEM\CurrentControlSet\Services\%%S\Parameters" /s >>"%LOG%" 2>nul
)
"%SystemRoot%\System32\muyu-devices.exe" --report >>"%LOG%" 2>&1
exit /b 0

:inventory_adk
set "INVENTORY=0"
set "LOG=%DEST%\muyu-inventory.log"
echo Saving hardware inventory to %LOG%
echo ===== muyu ADK ARM64 %DATE% %TIME% =====>>"%LOG%"
reg query HKLM\SYSTEM\CurrentControlSet\Control /v PEFirmwareType >>"%LOG%" 2>&1
reg query HKLM\SYSTEM\CurrentControlSet\Enum\DISPLAY /s /v EDID >>"%LOG%" 2>&1
>nul "%SystemRoot%\System32\muyu-devices.exe" --save-report
call :touchtest
if errorlevel 1 set "INVENTORY=1"
set "LOG=%DEST%\muyu-inventory.log"
call :snapshot
pnputil /enum-devices /connected /services >>"%LOG%" 2>&1
if errorlevel 1 set "INVENTORY=1"
pnputil /enum-devices /problem /deviceids >>"%LOG%" 2>&1
if errorlevel 1 set "INVENTORY=1"
>>"%LOG%" echo [WLAN ACPI begin]
"%SystemRoot%\System32\pnputil.exe" /enum-devices /connected /bus ACPI /deviceids /services >>"%LOG%" 2>&1
>>"%LOG%" echo [WLAN ACPI end rc=!errorlevel!]
>>"%LOG%" echo [WLAN PCI begin]
"%SystemRoot%\System32\pnputil.exe" /enum-devices /connected /bus PCI /deviceids /relations /services /stack /drivers /resources >>"%LOG%" 2>&1
>>"%LOG%" echo [WLAN PCI end rc=!errorlevel!]
(echo list disk& echo list volume& echo exit) | diskpart >>"%LOG%" 2>&1
if exist "%SystemRoot%\System32\wpeinit.log" copy /y "%SystemRoot%\System32\wpeinit.log" "%DEST%\muyu-wpeinit.log" >nul
if exist "%SystemRoot%\inf\setupapi.dev.log" copy /y "%SystemRoot%\inf\setupapi.dev.log" "%DEST%\muyu-setupapi.log" >nul
if /i not "%DEST%"=="X:" for %%L in (mmc vds) do if exist "X:\muyu-%%L.log" copy /y "X:\muyu-%%L.log" "%DEST%\muyu-%%L.log" >nul
>>"X:\muyu-final.log" 2>&1 "%SystemRoot%\System32\muyu-devices.exe" --save-report
if errorlevel 1 set "INVENTORY=1"
if /i "%DEST%"=="X:" echo USB not mounted with a drive letter. Local logs on X: will be lost at shutdown.
exit /b %INVENTORY%

:touchtest
set "LOG=X:\muyu-load.log"
set "TOUCHRESULT=1"
echo ===== muyu %SPIPKG% %DATE% %TIME% =====>"%LOG%"
call :bind spi %SPIPKG%
if errorlevel 1 (
  >X:\muyu-touch.txt echo skip
  echo SPI4 did not start, skipping touch>>"%LOG%"
) else (
  call :bind touch nt36xxx
  set "TOUCHRESULT=!errorlevel!"
)
>nul "%SystemRoot%\System32\muyu-devices.exe" --save-report
exit /b %TOUCHRESULT%

:sensors
set "LOG=X:\muyu-load.log"
call :load uke_tsens
set "THERMAL=!errorlevel!"
>nul "%SystemRoot%\System32\muyu-devices.exe" --save-report
call :load uke_gpio
if errorlevel 1 exit /b !errorlevel!
>nul "%SystemRoot%\System32\muyu-devices.exe" --save-report
call :load uke_hall
set "HALL=!errorlevel!"
>nul "%SystemRoot%\System32\muyu-devices.exe" --save-report
if not "!HALL!"=="0" exit /b !HALL!
exit /b !THERMAL!

:devices
if /i not "%PROCESSOR_ARCHITECTURE%"=="ARM64" exit /b 2
if /i not "%SystemRoot%"=="X:\Windows" exit /b 2
reg query "HKLM\SYSTEM\CurrentControlSet\Control\MiniNT" >nul 2>&1 || exit /b 2
call :destination
set "LOG=%DEST%\muyu-devices.log"
set "AUTOLOAD_RESULT=0"
>>"%LOG%" echo ===== muyu THP19 signed device auto-load %DATE% %TIME% =====
call :ensure MYUK0001 muyukbd muyui2c
if errorlevel 1 set "AUTOLOAD_RESULT=1"
call :ensure QCOM0616 muyuuart5
if errorlevel 1 set "AUTOLOAD_RESULT=1"
call :ensure MYUU0010 muyuuart10
if errorlevel 1 set "AUTOLOAD_RESULT=1"
call :ensure MYUL0001 muyulight
if errorlevel 1 set "AUTOLOAD_RESULT=1"
call :ensure MYUM0001 muyuawid
if errorlevel 1 set "AUTOLOAD_RESULT=1"
>>"%LOG%" echo Device auto-load result=!AUTOLOAD_RESULT!
"%SystemRoot%\System32\muyu-devices.exe" --report >>"%LOG%" 2>&1
exit /b !AUTOLOAD_RESULT!

:device_state
set "PRESENT="
set "STARTED="
set "BOUND="
set "PROBLEM="
for /f "tokens=1,2,3" %%A in ('"%SystemRoot%\System32\pnputil.exe" /enum-devices /instanceid "ACPI\%~1\0" /services 2^>nul') do (
  if /i "%%A %%B"=="Instance ID:" set "PRESENT=1"
  if /i "%%A %%B"=="Status: Started" set "STARTED=1"
  if /i "%%A %%B"=="Problem Code:" set "PROBLEM=%%C"
  if /i "%%A"=="Service:" set "BOUND=%%B"
)
exit /b 0

:ensure
set "ACPI_ID=%~1"
set "PACKAGE=%~2"
set "DEPENDENCY=%~3"
>>"%LOG%" echo [%DATE% %TIME%] check ACPI\%ACPI_ID% package=%PACKAGE%
if not exist "X:\Drivers\%PACKAGE%\%PACKAGE%.inf" (
  >>"%LOG%" echo   missing package X:\Drivers\%PACKAGE%\%PACKAGE%.inf
  exit /b 1
)
call :device_state %ACPI_ID%
if not defined PRESENT (
  >>"%LOG%" echo   not present
  exit /b 0
)
if defined STARTED (
  >>"%LOG%" echo   already started service=!BOUND!
  exit /b 0
)
if not "!PROBLEM!"=="28" (
  >>"%LOG%" echo   not auto-loadable problem=!PROBLEM! service=!BOUND!
  exit /b 1
)
if not "%DEPENDENCY%"=="" (
  "%SystemRoot%\System32\sc.exe" query "%DEPENDENCY%" 2>nul | "%SystemRoot%\System32\findstr.exe" /c:": 4 " >nul || (
    >>"%LOG%" echo   dependency %DEPENDENCY% not running
    exit /b 1
  )
)
>>"%LOG%" echo   problem 28, loading package
call :load %PACKAGE%
if errorlevel 1 (
  >>"%LOG%" echo   drvload failed
  exit /b 1
)
"%SystemRoot%\System32\pnputil.exe" /scan-devices >>"%LOG%" 2>&1
set "READY=0"
for /l %%I in (1,1,10) do (
  if "!READY!"=="0" (
    call :device_state %ACPI_ID%
    if defined STARTED if /i "!BOUND!"=="%PACKAGE%" set "READY=1"
    if "!READY!"=="0" "%SystemRoot%\System32\ping.exe" -n 2 127.0.0.1 >nul 2>&1
  )
)
if "!READY!"=="1" (
  >>"%LOG%" echo   started service=%PACKAGE%
  exit /b 0
)
>>"%LOG%" echo   load returned but device not started problem=!PROBLEM! service=!BOUND!
exit /b 1

:bind
>X:\muyu-%~1.txt echo PnP
"%SystemRoot%\System32\muyu-devices.exe" --wait-%~1
if not errorlevel 1 (
  >X:\muyu-%~1.txt echo ready
  echo %~2 started via PnP>>"%LOG%"
  exit /b 0
)
if errorlevel 2 (
  >X:\muyu-%~1.txt echo bound
  echo %~2 already bound but failed to start>>"%LOG%"
  exit /b 1
)
>X:\muyu-%~1.txt echo load
call :load %~2
>X:\muyu-%~1.txt echo !errorlevel!
"%SystemRoot%\System32\muyu-devices.exe" --wait-%~1
exit /b !errorlevel!

:load
if not exist "X:\Drivers\%~1\*.inf" (
  echo [%DATE% %TIME%] Package %~1 missing>>"%LOG%"
  exit /b 2
)
for %%I in ("X:\Drivers\%~1\*.inf") do (
  echo [%DATE% %TIME%] drvload %%~nxI started>>"%LOG%"
  "%SystemRoot%\System32\drvload.exe" "%%~fI" >>"%LOG%" 2>&1
  set "LOAD_RESULT=!errorlevel!"
  echo [%DATE% %TIME%] drvload %%~nxI returned !LOAD_RESULT!>>"%LOG%"
  if not "!LOAD_RESULT!"=="0" exit /b !LOAD_RESULT!
)
exit /b 0
