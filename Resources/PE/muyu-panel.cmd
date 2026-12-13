@echo off
setlocal EnableExtensions EnableDelayedExpansion
if /i not "%PROCESSOR_ARCHITECTURE%"=="ARM64" exit /b 2
if /i not "%SystemRoot%"=="X:\Windows" exit /b 2
set "BIN=X:\Windows\System32"
set "PATH=%BIN%"
set "PANEL=X:\Muyu\Panel\panel-test.exe"
if not exist "%PANEL%" exit /b 2
if /i "%~1"=="check" goto check
if /i "%~1"=="restore" goto restore
if /i "%~1"=="run" goto run
if /i not "%~1"=="both" (
  echo muyu-panel check    Check dual DSI handoff without changing drivers.
  echo muyu-panel both     Test Adreno and the internal panel in a fresh RAM PE.
  echo muyu-panel run      Test the panel only, keeping any running Adreno driver.
  echo muyu-panel restore  Return to BasicDisplay.
  exit /b 2
)
:check
"%PANEL%" check
set "RESULT=!errorlevel!"
if /i "%~1"=="check" exit /b !RESULT!
if not "!RESULT!"=="0" (
  echo Dual DSI handoff unavailable. Check muyu-boot.log and muyu-panel.log. No driver loaded.
  exit /b !RESULT!
)
call "%BIN%\muyu-gpu-test.cmd" run
set "GPU_RESULT=!errorlevel!"
if not "!GPU_RESULT!"=="0" (
  echo Adreno test returned !GPU_RESULT!. Continuing with panel-only test.
) else (
  echo Adreno test passed. Continuing with panel test.
)
:run
set "MODE=run"
goto execute
:restore
set "MODE=restore"
:execute
set "DEST=X:"
for /f %%D in ('%BIN%\muyu-devices.exe --diagnostic-drive') do set "DEST=%%D"
set "LOG=%DEST%\muyu-panel.log"
>>"%LOG%" echo ===== THP19 panel %MODE% %DATE% %TIME% =====
echo Confirm only if the whole desktop is visible on both halves.
"%PANEL%" %MODE%
set "RESULT=!errorlevel!"
if exist "%SystemRoot%\Temp\muyu-panel.log" type "%SystemRoot%\Temp\muyu-panel.log" >>"%LOG%"
if "!RESULT!"=="0" if /i "%~1"=="both" if "!GPU_RESULT!"=="0" (
  echo Repeating the Adreno draw through MuyuPanel.
  "X:\Muyu\Graphics\muyu-gpu.exe" --dpu-session >>"%LOG%" 2>&1
  set "RESULT=!errorlevel!"
  >>"%LOG%" echo Draw through MuyuPanel returned !RESULT!
  if not "!RESULT!"=="0" (
    echo Display test failed. Requesting BasicDisplay recovery.
    "%PANEL%" restore >>"%LOG%" 2>&1
    >>"%LOG%" echo Recovery returned !errorlevel!
  )
)
if "!RESULT!"=="0" if /i "%~1"=="both" if not "!GPU_RESULT!"=="0" (
  echo Adreno test was not successful; panel-only output is retained.
)
if not "!RESULT!"=="8" "%BIN%\muyu-devices.exe" --report >>"%LOG%" 2>&1
if exist "%SystemRoot%\inf\setupapi.dev.log" copy /b /y "%SystemRoot%\inf\setupapi.dev.log" "%DEST%\muyu-panel-setupapi.log" >nul
echo Panel test returned !RESULT! See %LOG%
exit /b !RESULT!
