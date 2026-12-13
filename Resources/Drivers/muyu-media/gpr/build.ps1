param(
    [string]$LlvmBin,
    [string]$Wdk,
    [string]$Sdk = "${env:ProgramFiles(x86)}\Windows Kits\10",
    [string]$Python
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..\..\..").Path
$media = Split-Path -Parent $PSScriptRoot
$existing = "$root\pe-work\media-next"
$output = (New-Item -ItemType Directory -Force -Path "$existing\gpr").FullName
$reference = "$root\pe-work\uke-latest\drivers"
$common = "$reference\common\include"
$adsp = "$reference\uke-adsp\src"
$audio = "$reference\uke-audio\src"
$kit = '10.0.26100.0'
if (!$LlvmBin) {
    $LlvmBin = (Get-Item "$root\.tools\llvm-*\clang*\bin\clang-cl.exe" | Select-Object -Last 1).DirectoryName
}
if (!$Wdk) { $Wdk = "$root\.wdk\c" }
if (!$Python) { $Python = "$root\.venv\Scripts\python.exe" }
. "$root\tools\muyu_kmdf.ps1"
$compile = (Get-MuyuKmdfToolchain -Linker "$LlvmBin\lld-link.exe").Compile
$previousTemp = $env:TEMP
$previousTmp = $env:TMP
$previousPath = $env:PATH
Push-Location $output
try {
    $env:TEMP = $output
    $env:TMP = $output
    & $Python -B "$PSScriptRoot\verify.py" inputs
    if ($LASTEXITCODE) { throw 'Audio inputs changed' }
    $kernel = @('--target=aarch64-pc-windows-msvc','/kernel','/GS','/O2','/Gy','/Zl','/Brepro',
        '/std:c11','/nologo','/W4','/WX','/D_ARM64_','/DARM64','/D_KERNEL_MODE','/D_WIN32_WINNT=0x0A00',
        '/DUNICODE','/D_UNICODE',"/I$common","/imsvc$Wdk\Include\$kit\km","/imsvc$Wdk\Include\$kit\km\crt",
        "/imsvc$Wdk\Include\wdf\kmdf\1.33","/imsvc$Sdk\Include\$kit\shared",'-Wno-invalid-token-paste') + $compile
    foreach ($unit in 'session','kmdf') {
        & "$LlvmBin\clang-cl.exe" @kernel /c "/Fo$unit.obj" "$PSScriptRoot\$unit.c"
        if ($LASTEXITCODE) { throw "ARM64 compilation failed for $unit" }
        $analysis = & "$LlvmBin\clang-cl.exe" @kernel --analyze /clang:-Xanalyzer /clang:-analyzer-output=text `
            "$PSScriptRoot\$unit.c" 2>&1
        if ($LASTEXITCODE -or $analysis) { throw "ARM64 analysis $unit $analysis" }
    }
    & "$LlvmBin\llvm-lib.exe" /machine:arm64 /out:muyu-gpr.lib session.obj kmdf.obj
    if ($LASTEXITCODE) { throw 'ARM64 library creation failed' }
    & "$LlvmBin\clang-cl.exe" @kernel /c /Folink-check.obj "$media\link_test.c"
    if ($LASTEXITCODE) { throw 'ARM64 link fixture failed' }
    $symbols = 'Plan','Attach','Start','Submit','Receive','Stop','Abort','Detach','WdfIoctl' |
        ForEach-Object { "/include:MuyuGpr$_" }
    $libs = "$Wdk\Lib\$kit\km\ARM64"
    $framework = "$Wdk\Lib\wdf\kmdf\ARM64\1.33"
    & "$LlvmBin\lld-link.exe" /dll /noentry /nodefaultlib /machine:arm64 /opt:ref /noimplib /guard:cf `
        /subsystem:native /Brepro /out:link-check.dll @symbols link-check.obj muyu-gpr.lib `
        "$existing\muyu-media.lib" "$framework\wdfdriverentry.lib" "$framework\wdfldr.lib" `
        "$libs\ntoskrnl.lib" "$libs\hal.lib" "$libs\bufferoverflowfastfailk.lib"
    if ($LASTEXITCODE) { throw 'ARM64 GPR integration linkage failed' }
    Write-Output 'PASS ARM64 KMDF 1.33, nine linked entry points, static analysis'
    $mockFlags = $kernel | Where-Object { $_ -notin '--target=aarch64-pc-windows-msvc','/D_ARM64_','/DARM64','/guard:cf','/GS' }
    & "$LlvmBin\clang-cl.exe" @mockFlags --target=x86_64-pc-windows-msvc /D_AMD64_ /GS- /c `
        /Fotest-kmdf.obj "$PSScriptRoot\test_kmdf.c"
    if ($LASTEXITCODE) { throw 'KMDF mock compilation failed' }
    $hostFlags = @('-std=c11','-O2','-Wall','-Wextra','-Werror','-include','intrin.h',"-I$common","-I$adsp",
        "-I$audio","-I$existing","$PSScriptRoot\test_session.c","$PSScriptRoot\session.c","$media\audio.c",
        "$media\identity.c","$adsp\uke_adsp_proto.c",'test-kmdf.obj')
    & "$LlvmBin\clang.exe" @hostFlags -o gpr-test.exe
    if ($LASTEXITCODE) { throw 'Host test compilation failed' }
    & "$output\gpr-test.exe" | Tee-Object -FilePath "$output\test.log"
    if ($LASTEXITCODE) { throw 'Audio transport tests failed' }
    $runtime = Get-Item "$LlvmBin\..\lib\clang\*\lib\windows\clang_rt.asan_dynamic-x86_64.dll" | Select-Object -Last 1
    $env:PATH = "$($runtime.DirectoryName);$previousPath"
    & "$LlvmBin\clang.exe" @hostFlags '-fsanitize=address,undefined' -fsanitize-trap=undefined `
        -fno-omit-frame-pointer -o gpr-checked.exe
    if ($LASTEXITCODE) { throw 'Sanitizer build failed' }
    & "$output\gpr-checked.exe" | Set-Content -Encoding utf8 "$output\sanitizers.log"
    if ($LASTEXITCODE) { throw 'Audio sanitizer tests failed' }
    $env:PATH = $previousPath
    Write-Output 'PASS x64 ASan and UBSan session tests'
    $emulatorFlags = $mockFlags | Where-Object { $_ -notin '/D_KERNEL_MODE','/kernel' }
    foreach ($unit in "$PSScriptRoot\test_session.c","$adsp\uke_adsp_proto.c") {
        $name = [IO.Path]::GetFileNameWithoutExtension($unit)
        & "$LlvmBin\clang-cl.exe" @emulatorFlags --target=aarch64-pc-windows-msvc /D_ARM64_ /DARM64 /GS- `
            /DMUYU_EMULATE /FIintrin.h "/I$adsp" /c "/Fo$name-arm64.obj" $unit
        if ($LASTEXITCODE) { throw "ARM64 emulator compilation failed for $name" }
    }
    & "$LlvmBin\clang-cl.exe" @mockFlags --target=aarch64-pc-windows-msvc /D_ARM64_ /DARM64 /GS- /c `
        /Fotest-kmdf-arm64.obj "$PSScriptRoot\test_kmdf.c"
    if ($LASTEXITCODE) { throw 'ARM64 WDF mock compilation failed' }
    & "$LlvmBin\lld-link.exe" /dll /noentry /nodefaultlib /machine:arm64 /opt:ref /noimplib /Brepro `
        /export:RunGprTests /export:FailureLine,data /out:emulated.dll test_session-arm64.obj test-kmdf-arm64.obj `
        uke_adsp_proto-arm64.obj muyu-gpr.lib "$existing\muyu-media.lib" "$libs\libcntpr.lib" "$libs\bufferoverflowfastfailk.lib"
    if ($LASTEXITCODE) { throw 'ARM64 emulator linkage failed' }
    & $Python -B "$PSScriptRoot\verify.py" outputs
    if ($LASTEXITCODE) { throw 'Output verification failed' }
    Get-FileHash -LiteralPath "$output\muyu-gpr.lib" | Format-List Hash, Path
} finally {
    Pop-Location
    $env:TEMP = $previousTemp
    $env:TMP = $previousTmp
    $env:PATH = $previousPath
}
