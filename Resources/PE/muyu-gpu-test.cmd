@echo off
setlocal EnableExtensions EnableDelayedExpansion
if /i not "%PROCESSOR_ARCHITECTURE%"=="ARM64" exit /b 2
if /i not "%SystemRoot%"=="X:\Windows" exit /b 2
set "BIN=X:\Windows\System32"
set "PATH=%BIN%"
set "KIT=X:\Muyu\Graphics"
set "CCS=HKLM\SYSTEM\CurrentControlSet"
reg query "%CCS%\Control\MiniNT" >nul 2>&1 || exit /b 2
reg query "%CCS%\Enum\ACPI\MYUG0735" >nul 2>&1 || exit /b 2
if not exist "%KIT%\Adreno735\Adreno735.inf" exit /b 2
if not exist "%KIT%\muyu-gpu.exe" exit /b 2
if /i not "%~1"=="run" (
  echo Run muyu-gpu-test run to attempt an Adreno 735 display handoff in this PE session.
  echo Screen output may stop. Restart PE to return to basic display.
  exit /b 0
)
set "DEST=X:"
for /f %%D in ('%BIN%\muyu-devices.exe --diagnostic-drive') do set "DEST=%%D"
set "LOG=%DEST%\muyu-gpu.log"
set "FILES=dxcore dxgi d3d11 d3d11on12 d3d12 d3d12core d3dscache directxdatabasehelper"
for %%F in (%FILES%) do (
  if not exist "%KIT%\Runtime\%%F.dll" (
    echo Missing graphics runtime %%F.dll. No driver loaded.
    exit /b 2
  )
  if exist "%BIN%\%%F.dll" (
    echo %%F.dll is already present. Restart PE before another GPU test.
    exit /b 2
  )
)
echo ===== Adreno 735 %DATE% %TIME% =====>>"%LOG%"
for %%F in (%FILES%) do (
  copy /b "%KIT%\Runtime\%%F.dll" "%BIN%\%%F.dll" >>"%LOG%" 2>&1
  if errorlevel 1 (
    echo Failed to stage %%F.dll. Restart PE before another GPU test.
    exit /b 3
  )
)
echo Loading Adreno735. Results will be saved to %LOG%
echo Starting drvload>>"%LOG%"
drvload "%KIT%\Adreno735\Adreno735.inf" >>"%LOG%" 2>&1
set "RESULT=!errorlevel!"
echo drvload returned !RESULT!>>"%LOG%"
if "!RESULT!"=="0" (
  "%KIT%\muyu-gpu.exe" >>"%LOG%" 2>&1
  set "RESULT=!errorlevel!"
)
reg query "%CCS%\Services\Adreno735\Parameters" >>"%LOG%" 2>&1
"%BIN%\muyu-devices.exe" --report >>"%LOG%" 2>&1
for %%F in (adreno735 adreno735_prev adreno735_crash) do if exist "%SystemRoot%\Temp\%%F.log" copy /y "%SystemRoot%\Temp\%%F.log" "%DEST%\muyu-%%F.log" >nul
echo GPU test returned !RESULT!
if "!RESULT!"=="4" echo D3D11 passed but the native panel mode could not be confirmed.
exit /b !RESULT!
