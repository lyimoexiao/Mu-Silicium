@echo off
setlocal EnableExtensions EnableDelayedExpansion
if /i not "%PROCESSOR_ARCHITECTURE%"=="ARM64" exit /b 2
if /i not "%SystemRoot%"=="X:\Windows" exit /b 2
set "BIN=X:\Windows\System32"
set "PATH=%BIN%"
set "KIT=X:\Muyu\Graphics"
set "CCS=HKLM\SYSTEM\CurrentControlSet"
reg query "%CCS%\Control\MiniNT" >nul 2>&1 || exit /b 2
reg query "%CCS%\Enum\ACPI\MYUG0735\0" >nul 2>&1 || exit /b 2
if not exist "%BIN%\pnputil.exe" exit /b 2
if not exist "%KIT%\Adreno735\Adreno735.inf" exit /b 2
if not exist "%KIT%\muyu-gpu.exe" exit /b 2
if /i not "%~1"=="run" (
  echo Run muyu-gpu-test run for a manual Adreno 735 render-only test.
  echo Test last. Allow up to 90 seconds for recovery if the screen goes dark.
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
set "SESSION=THP19 Adreno 735 render-only %DATE% %TIME%"
echo ===== %SESSION% =====>>"%LOG%" || exit /b 2
echo Before driver load>>"%LOG%"
"%KIT%\muyu-gpu.exe" --panel >>"%LOG%" 2>&1
if not "!errorlevel!"=="0" (
  echo Native mode on Microsoft Basic Display unavailable. No driver loaded. See %LOG%
  exit /b 4
)
for %%F in (%FILES%) do (
  copy /b "%KIT%\Runtime\%%F.dll" "%BIN%\%%F.dll" >>"%LOG%" 2>&1
  if not "!errorlevel!"=="0" (
    echo Failed to stage %%F.dll. Restart PE before another GPU test.
    exit /b 3
  )
)
echo Testing Adreno 735 render-only. Results will be saved to %LOG%
echo Look for a red, green and blue triangle on black for three seconds.
"%KIT%\muyu-gpu.exe" --session >>"%LOG%" 2>&1
set "RESULT=!errorlevel!"
if exist "X:\muyu-gpu.bmp" if /i not "%DEST%"=="X:" copy /b /y "X:\muyu-gpu.bmp" "%DEST%\muyu-gpu.bmp" >>"%LOG%" 2>&1
if "!RESULT!"=="0" echo Adreno 735 D3D11 clear and draw passed. Microsoft Basic Display retained native mode.
if "!RESULT!"=="5" echo Display lost during the test. Native mode detected again after recovery.
if "!RESULT!"=="6" echo The graphics devices did not both start. See the PnP status in %LOG%
if "!RESULT!"=="7" echo Display recovery unconfirmed. Restart PE.
if "!RESULT!"=="8" echo Driver install timed out. Restart PE.
if "!RESULT!"=="9" echo Driver setup failed. See %LOG%
if "!RESULT!"=="10" echo D3D11 check failed. Review the full frame and pixel errors in %LOG%
if "!RESULT!"=="11" echo D3D11 readback passed but the GDI preview failed. See %LOG%
for %%F in (adreno735 adreno735_prev adreno735_crash) do if exist "%SystemRoot%\Temp\%%F.log" (
  >>"%DEST%\muyu-%%F.log" echo ===== %SESSION% =====
  type "%SystemRoot%\Temp\%%F.log" >>"%DEST%\muyu-%%F.log"
)
if exist "%SystemRoot%\inf\setupapi.dev.log" (
  >>"%DEST%\muyu-gpu-setupapi.log" echo ===== %SESSION% =====
  type "%SystemRoot%\inf\setupapi.dev.log" >>"%DEST%\muyu-gpu-setupapi.log"
)
reg query "%CCS%\Services\Adreno735\Parameters" >>"%LOG%" 2>&1
if not "!RESULT!"=="8" "%BIN%\muyu-devices.exe" --report >>"%LOG%" 2>&1
echo GPU test returned !RESULT! See %LOG%
echo GPU test returned !RESULT!>>"%LOG%"
exit /b !RESULT!
