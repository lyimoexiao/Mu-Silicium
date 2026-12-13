param(
    [string]$LlvmBin,
    [string]$Wdk = "$PSScriptRoot\..\.wdk\c",
    [string]$Sdk = "${env:ProgramFiles(x86)}\Windows Kits\10",
    [string]$OutDir,
    [string]$Linker,
    [switch]$WithKeys,
    [switch]$CheckHost
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\muyu_kmdf.ps1"
$repo = Split-Path -Parent $PSScriptRoot
$source = "$repo\Resources\Drivers\muyu-power"
$keys = "$repo\Resources\Drivers\muyu-keys\keys.c"
if ($WithKeys -and !(Test-Path -LiteralPath $keys)) { throw "Missing $keys for -WithKeys" }
if (!$OutDir) {
    $variant = if ($WithKeys) { 'build-keys' } else { 'build' }
    $OutDir = "$repo\pe-work\power-next\$variant"
}
$output = (New-Item -ItemType Directory -Force -Path $OutDir).FullName
if (!$LlvmBin) {
    $LlvmBin = Get-Item "$repo\.tools\llvm-*\clang*\bin" | Select-Object -Last 1 -ExpandProperty FullName
}
$toolchain = Get-MuyuKmdfToolchain -Linker $Linker
$compileFlags = $toolchain.Compile
$linkFlags = $toolchain.Link
$kit = '10.0.26100.0'
$km = "$Wdk\Include\$kit\km"
$libs = "$Wdk\Lib\$kit\km\ARM64"
$wdf = "$Wdk\Lib\wdf\kmdf\ARM64\1.33"
$compiler = "$LlvmBin\clang-cl.exe"
$defaultFlags = @('/nologo', '/std:c11', '/W4', '/WX', '/O2', "/I$source")
$armFlags = @('--target=aarch64-pc-windows-msvc', '/c', '/Gy', '/Zl', '/D_ARM64_', '/DARM64',
    '/D_WIN32_WINNT=0x0A00', '/DUNICODE', '/D_UNICODE', "/imsvc$Sdk\Include\$kit\shared")
$kernelFlags = @('/kernel', '/GS', '/D_KERNEL_MODE', "/imsvc$km", "/imsvc$km\crt",
    "/imsvc$Wdk\Include\wdf\kmdf\1.33", '-Wno-invalid-token-paste')

foreach ($name in 'muyupower','muyulight') {
    $package = (New-Item -ItemType Directory -Force -Path "$output\drivers\$name").FullName
    $inf = [IO.File]::ReadAllText("$source\$name.inf")
    $units = @("$source\$name.c")
    $extraFlags = @()
    $dependencies = @()
    if ($name -eq 'muyupower') {
        $units += "$source\power.c", "$source\observer.c", "$source\rails.c"
        if ($WithKeys) {
            $units += $keys
            $extraFlags += '/DMUYU_WITH_KEYS=1'
            $dependencies += "$libs\vhfkm.lib", "$libs\libcntpr.lib"
            $inf = $inf.Replace('[Permissions]', "[Permissions]`n" + 'HKR,,"LowerFilters",0x00010008,"vhf"')
            if (!$inf.Contains('"LowerFilters",0x00010008,"vhf"')) { throw 'Missing VHF lower filter' }
        }
    } else {
        $units += "$source\backlight.c"
        $dependencies += "$libs\ntstrsafe.lib"
    }
    [IO.File]::WriteAllText("$package\$name.inf", ($inf -replace '\r?\n', "`r`n"), [Text.Encoding]::ASCII)
    $objects = foreach ($unit in $units) {
        $object = "$output\$([IO.Path]::GetFileNameWithoutExtension($unit)).obj"
        & $compiler @defaultFlags @armFlags @kernelFlags @compileFlags @extraFlags "/Fo$object" $unit | Out-Host
        if ($LASTEXITCODE) { throw "Compilation failed for $unit" }
        $object
    }
    & $toolchain.Linker @linkFlags "/out:$package\$name.sys" "/map:$output\$name.map" @objects @dependencies `
        "$wdf\wdfdriverentry.lib" "$wdf\wdfldr.lib" "$libs\ntoskrnl.lib" "$libs\hal.lib" "$libs\bufferoverflowfastfailk.lib"
    if ($LASTEXITCODE) { throw "$name link failed" }
    & "$Wdk\bin\$kit\x86\Inf2Cat.exe" "/driver:$package" /os:10_GE_ARM64
    if ($LASTEXITCODE) { throw "$name catalog generation failed" }
}
& "$LlvmBin\llvm-lib.exe" "/out:$output\muyu-telemetry.lib" "$output\power.obj" "$output\observer.obj" "$output\rails.obj"
if ($LASTEXITCODE) { throw 'Telemetry library creation failed' }

$userFlags = @("/imsvc$Sdk\Include\$kit\um", "/imsvc$Sdk\Include\$kit\ucrt")
$common = "$repo\pe-work\uke-ref\drivers\common\include"
$adsp = "$common\uke\adsp_ioctl.h"
if ((Test-Path -LiteralPath $adsp) -and
    (Get-FileHash -LiteralPath $adsp).Hash -eq 'DA2FD08B40E7B7DA37A921E1BA2F0DCD03DB462935F9AC65AC36878765E0DECD') {
    $userFlags += '/DMUYU_ADSP_STATUS=1', "/I$common"
}
$userLibs = "$Sdk\Lib\$kit\um\arm64"
& $compiler @defaultFlags @armFlags @userFlags "/Fo$output\report.obj" "$source\report.c"
if ($LASTEXITCODE) { throw 'Diagnostic tool compilation failed' }
& $toolchain.Linker /nologo /wx /machine:arm64 /subsystem:console /entry:ReportEntry /nodefaultlib `
    /incremental:no /opt:ref /dynamicbase /nxcompat "/out:$output\muyu-power.exe" "$output\report.obj" `
    "$userLibs\kernel32.lib" "$userLibs\cfgmgr32.lib" "$userLibs\BufferOverflowU.lib"
if ($LASTEXITCODE) { throw 'Diagnostic tool link failed' }

if ($CheckHost) {
    $hostExe = "$output\test-power.exe"
    $testFlags = @()
    if ($WithKeys) { $testFlags += '/DMUYU_WITH_KEYS=1' }
    $hostDir = (New-Item -ItemType Directory -Force -Path "$output\host").FullName
    Push-Location -LiteralPath $hostDir
    try {
        & $compiler @defaultFlags @testFlags /MT "/Fe$hostExe" "$source\tests.c" "$source\power.c" `
            "$source\observer.c" "$source\rails.c" "$source\backlight.c" /link /incremental:no
        if ($LASTEXITCODE) { throw 'Host tests did not compile' }
        & $hostExe
        if ($LASTEXITCODE) { throw 'Host checks failed' }
    } finally {
        Pop-Location
    }
}
