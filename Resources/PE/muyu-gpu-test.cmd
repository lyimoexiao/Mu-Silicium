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
  echo Run muyu-gpu-test run for a manual Adreno 735 render-only test.
  echo Microsoft Basic Display should keep the panel. Restart PE if the screen goes dark.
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
echo ===== THP16 Adreno 735 render-only %DATE% %TIME% =====>>"%LOG%"
echo Before driver load>>"%LOG%"
"%KIT%\muyu-gpu.exe" --panel >>"%LOG%" 2>&1
if not "!errorlevel!"=="0" (
  echo Native mode on Microsoft Basic Display unavailable. No driver loaded. See %LOG%
  exit /b 4
)
for %%F in (%FILES%) do (
  copy /b "%KIT%\Runtime\%%F.dll" "%BIN%\%%F.dll" >>"%LOG%" 2>&1
  if errorlevel 1 (
    echo Failed to stage %%F.dll. Restart PE before another GPU test.
    exit /b 3
  )
)
echo Testing Adreno 735 render-only. Results will be saved to %LOG%
echo Starting drvload>>"%LOG%"
drvload "%KIT%\Adreno735\Adreno735.inf" >>"%LOG%" 2>&1
set "RESULT=!errorlevel!"
echo drvload returned !RESULT!>>"%LOG%"
echo After driver load>>"%LOG%"
"%KIT%\muyu-gpu.exe" --panel >>"%LOG%" 2>&1
if not "!errorlevel!"=="0" (
  echo Basic display check failed after drvload. Skipping D3D11. Restart PE.
  set "RESULT=5"
)
if "!RESULT!"=="0" (
  "%KIT%\muyu-gpu.exe" >>"%LOG%" 2>&1
  set "RESULT=!errorlevel!"
  if "!RESULT!"=="0" echo Adreno 735 D3D11 passed. Microsoft Basic Display retained native mode.
  if "!RESULT!"=="4" echo D3D11 passed but native display mode was lost. Restart PE.
)
reg query "%CCS%\Services\Adreno735\Parameters" >>"%LOG%" 2>&1
"%BIN%\muyu-devices.exe" --report >>"%LOG%" 2>&1
for %%F in (adreno735 adreno735_prev adreno735_crash) do if exist "%SystemRoot%\Temp\%%F.log" copy /y "%SystemRoot%\Temp\%%F.log" "%DEST%\muyu-%%F.log" >nul
echo GPU test returned !RESULT! See %LOG%
echo GPU test returned !RESULT!>>"%LOG%"
exit /b !RESULT!
