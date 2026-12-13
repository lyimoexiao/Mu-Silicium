@echo off
setlocal EnableExtensions EnableDelayedExpansion
if /i not "%PROCESSOR_ARCHITECTURE%"=="ARM64" goto wrongpe
if /i not "%SystemDrive%"=="X:" goto wrongpe
set "BIN=%SystemRoot%\System32"
set "PATH=%BIN%"
set "CCS=HKLM\SYSTEM\CurrentControlSet"
set "ENUM=%CCS%\Enum\ACPI"
set "SVC=%CCS%\Services"
reg query "%CCS%\Control\MiniNT" >nul 2>&1 || goto wrongpe
set "MODE=%~1"
if not defined MODE set "MODE=status"
set "ALLOWED="
for %%M in (status tsens gpio hall all watch) do if /i "!MODE!"=="%%M" set "ALLOWED=1"
if not defined ALLOWED (
  echo Usage: muyu-sensors [status^|tsens^|gpio^|hall^|all^|watch]
  exit /b 2
)
set "DEST=X:"
for /f %%D in ('%BIN%\muyu-devices.exe --diagnostic-drive') do set "DEST=%%D"
set "LOG=%DEST%\muyu-sensors.log"
set "TEMPFILE=X:\muyu-pnp-%RANDOM%.txt"
set "GPIO=%SVC%\uke_gpio\Parameters\Diag"
set "TSENS=%SVC%\uke_tsens\Parameters\Diag"
set "HALL=%SVC%\uke_hall\Parameters"
set "RESULT=0"
echo Sensor diagnostics %MODE% - %LOG%
>>"%LOG%" echo ===== muyu THP16 %MODE% %DATE% %TIME% =====
if /i "%DEST%"=="X:" echo No marked PE USB volume. Logs on X: disappear at shutdown.
call :snapshot before
if /i "%MODE%"=="status" goto finish
if /i "%MODE%"=="watch" goto watch
reg query "%ENUM%\QCOM050D\0" >nul 2>&1 || goto wrongboard
reg query "%ENUM%\MYUT0002\0" >nul 2>&1 || goto wrongboard
if /i "%MODE%"=="tsens" goto thermal
call :cover
if errorlevel 1 (
  >>"%LOG%" echo GPIO or Hall test incomplete.
  set "RESULT=1"
)
if /i "%MODE%"=="all" goto thermal
if "%RESULT%"=="1" goto failed
goto finish

:cover
call :bind QCOM050D uke_gpio
if errorlevel 1 exit /b 1
call :value "%GPIO%" PrepStatus 0x0 || exit /b 1
call :value "%GPIO%" MappedBase 0xf163000 || exit /b 1
if /i "%MODE%"=="gpio" exit /b 0
call :bind MYUH0001 uke_hall
if errorlevel 1 exit /b 1
call :value "%HALL%" HallActiveLowMask 0x3 || exit /b 1
for /l %%N in (1,1,6) do (
  call :hallsample && goto hallready
  call :delay
)
exit /b 1

:hallsample
call :value "%HALL%" HallGpioIoCount 0x2 || exit /b 1
call :value "%HALL%" HallGpioReadStatus 0x0 || exit /b 1
call :value "%HALL%" HallReportCount nonzero || exit /b 1
exit /b 0

:hallready
echo Hall reported a sample. Use watch to test lid and tablet state transitions.
exit /b 0

:thermal
call :bind MYUT0002 uke_tsens
if errorlevel 1 goto failed
call :value "%TSENS%" ResMask 0x3f || goto failed
for /l %%N in (1,1,6) do (
  call :value "%TSENS%" EnabledMask nonzero && call :value "%TSENS%" ValidSensorCount nonzero && goto thermalready
  call :delay
)
goto failed

:thermalready
echo TSENS reported data. Check EnabledMask and both ValidMask values for missing channels.
if "%RESULT%"=="1" goto failed
goto finish

:watch
call :hallsample || goto failed
echo Monitoring for 20 seconds. Close, reopen and fold back the cover, holding each position for 3 seconds.
for /l %%N in (1,1,20) do (
  call :delay
  >>"%LOG%" echo ===== sample %%N !TIME! =====
  reg query "%HALL%" >>"%LOG%" 2>&1
  reg query "%TSENS%" >>"%LOG%" 2>&1
  call :hallsample || set "RESULT=1"
)
if "%RESULT%"=="1" goto failed
echo Check the close, open, tablet enter and exit counters in %LOG%.
goto finish

:wrongboard
echo Missing muyu ACPI nodes. No packages loaded.
>>"%LOG%" echo Missing QCOM050D or MYUT0002. No packages loaded.
:failed
set "RESULT=1"
echo Stage failed or no usable sample. See %LOG%.
>>"%LOG%" echo Stage failed or no usable sample.
:finish
call :snapshot after
if exist "%SystemRoot%\inf\setupapi.dev.log" copy /y "%SystemRoot%\inf\setupapi.dev.log" "%DEST%\muyu-sensors-setupapi.log" >nul
if exist "%TEMPFILE%" del /q "%TEMPFILE%"
>>"%LOG%" echo ===== %MODE% result=%RESULT% %DATE% %TIME% =====
exit /b %RESULT%

:wrongpe
echo Only supported in the muyu ARM64 WinPE RAM disk.
exit /b 2

:snapshot
>>"%LOG%" echo [%DATE% %TIME%] %~1
for %%I in (QCOM050D MYUH0001 MYUT0002) do pnputil /enum-devices /instanceid "ACPI\%%I\0" /services /drivers /resources >>"%LOG%" 2>&1
for %%S in (Wdf01000 acpiex GPIOClx0101 vhf uke_gpio uke_hall uke_tsens) do reg query "%SVC%\%%S" /v ImagePath >>"%LOG%" 2>&1
for %%K in ("%GPIO%" "%HALL%" "%TSENS%") do reg query "%%~K" >>"%LOG%" 2>&1
exit /b 0

:bind
set "INF=X:\Drivers\%~2\%~2.inf"
>>"%LOG%" echo [%DATE% %TIME%] Waiting for ACPI\%~1\0 before %~2
for /l %%N in (1,1,8) do (
  call :query %~1
  if defined PRESENT goto present
  call :delay
)
>>"%LOG%" echo ACPI\%~1\0 did not enumerate. Skipping %~2.
exit /b 1

:present
type "%TEMPFILE%" >>"%LOG%"
if defined BOUND (
  if /i not "!BOUND!"=="%~2" (
    >>"%LOG%" echo Refusing to replace !BOUND! with %~2.
    exit /b 1
  )
  goto waitstarted
)
if not defined DRIVERLESS (
  >>"%LOG%" echo Missing Code 28. Refusing to replace an existing or unknown binding.
  exit /b 1
)
if not exist "%INF%" (
  >>"%LOG%" echo Missing %INF%
  exit /b 1
)
set "VERSION=1.0.12.2"
if /i "%~2"=="uke_gpio" set "VERSION=1.0.12.3"
find "DriverVer   = 12/13/2026,%VERSION%" "%INF%" >nul || (
  >>"%LOG%" echo Wrong driver version in %INF%
  exit /b 1
)
>>"%LOG%" echo [%DATE% %TIME%] drvload %INF%
drvload "%INF%" >>"%LOG%" 2>&1
set "LOADRC=!errorlevel!"
>>"%LOG%" echo [%DATE% %TIME%] drvload returned %LOADRC%
if not "%LOADRC%"=="0" exit /b 1

:waitstarted
for /l %%N in (1,1,8) do (
  call :query %~1
  if /i "!BOUND!"=="%~2" if defined STARTED goto started
  call :delay
)
type "%TEMPFILE%" >>"%LOG%"
>>"%LOG%" echo %~2 did not start on ACPI\%~1\0.
exit /b 1

:started
type "%TEMPFILE%" >>"%LOG%"
>>"%LOG%" echo [%DATE% %TIME%] %~2 started on ACPI\%~1\0
reg query "%SVC%\%~2\Parameters" /s >>"%LOG%" 2>&1
exit /b 0

:query
set "PRESENT="
set "BOUND="
set "STARTED="
set "DRIVERLESS="
pnputil /enum-devices /connected /instanceid "ACPI\%~1\0" /services >"%TEMPFILE%" 2>&1
if errorlevel 1 exit /b 1
for /f "usebackq tokens=1,2,3" %%A in ("%TEMPFILE%") do (
  if /i "%%C"=="ACPI\%~1\0" set "PRESENT=1"
  if /i "%%A %%B"=="Status: Started" set "STARTED=1"
  if /i "%%A %%B %%C"=="Problem Code: 28" set "DRIVERLESS=1"
  if /i "%%A"=="Service:" set "BOUND=%%B"
)
if not defined PRESENT set "STARTED="
exit /b 0

:value
for /f "tokens=1,2,3" %%A in ('reg query "%~1" /v "%~2" 2^>nul') do (
  if /i "%%A"=="%~2" if /i "%%B"=="REG_DWORD" (
    if /i "%%C"=="%~3" exit /b 0
    if "%~3"=="nonzero" if not "%%C"=="0x0" exit /b 0
  )
)
exit /b 1

:delay
ping -n 2 127.0.0.1 >nul 2>&1
exit /b 0
