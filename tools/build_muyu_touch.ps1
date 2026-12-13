param(
    [Parameter(Mandatory)][string]$LlvmBin,
    [Parameter(Mandatory)][string]$Wdk,
    [string]$Sdk = "${env:ProgramFiles(x86)}\Windows Kits\10",
    [string]$Firmware,
    [string]$Source,
    [string]$OutDir,
    [string]$Linker,
    [string]$SignThumbprint,
    [string]$IntermediateDir
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\muyu_kmdf.ps1"
$toolchain = Get-MuyuKmdfToolchain -Linker $Linker
$compileFlags = $toolchain.Compile
$linkFlags = $toolchain.Link
$repo = Split-Path -Parent $PSScriptRoot
if (!$Source) { $Source = Join-Path $repo 'drivers\muyu-touch' }
$source = (Resolve-Path -LiteralPath $Source).Path
if (!(Test-Path -LiteralPath "$source\Include\nt36xxx\muyu_thp.h")) {
    throw 'Use the muyu branch with NT36532E matrix support'
}
$kitVersion = '10.0.26100.0'
$kmdfVersion = '1.33'
$firmwareName = 'novatek_nt36532_o81_fw_tm.bin'
if (!$Firmware) { $Firmware = Join-Path $source "firmware\$firmwareName" }
if (!$OutDir) { $OutDir = Join-Path $repo 'Resources\PE\Drivers\nt36xxx' }

$Firmware = (Resolve-Path -LiteralPath $Firmware).Path
$LlvmBin = (Resolve-Path -LiteralPath $LlvmBin).Path
$Wdk = (Resolve-Path -LiteralPath $Wdk).Path
$package = (New-Item -ItemType Directory -Path $OutDir -Force).FullName
if (!$IntermediateDir) { $IntermediateDir = Join-Path $source 'intermediate\ARM64\Release' }
$objDir = (New-Item -ItemType Directory -Path $IntermediateDir -Force).FullName
$traceDir = (New-Item -ItemType Directory -Path "$objDir\wpp" -Force).FullName
$sdkBin = Join-Path $Sdk "bin\$kitVersion"
$headers = Join-Path $Wdk "Include\$kitVersion"
$kernelLib = Join-Path $Wdk "Lib\$kitVersion\km\arm64"
$kmdfLib = Join-Path $Wdk "Lib\wdf\kmdf\ARM64\$kmdfVersion"

$objects = foreach ($file in Get-ChildItem -LiteralPath "$source\src" -Filter '*.c' -Recurse) {
    if (Select-String -LiteralPath $file.FullName -Pattern '\.tmh[>"]' -Quiet) {
        & "$sdkBin\x64\tracewpp.exe" -km "-I$sdkBin\WppConfig\Rev1" `
            "-Scan:$source\Include\trace.h" -DDRIVER -D_WIN32_WINNT=0xA00 "-oDir:$traceDir" $file.FullName | Out-Host
        if ($LASTEXITCODE) { throw "TraceWPP failed for $($file.Name)" }
    }

    $object = Join-Path $objDir "$($file.BaseName).obj"
    & "$LlvmBin\clang-cl.exe" --target=aarch64-pc-windows-msvc /nologo /c /kernel `
        /O2 /GS /W0 /std:c11 /DDRIVER /D_KERNEL_MODE /D_NTDDK_ /D_WIN32_WINNT=0xA00 `
        /D_WINNT_ /D_SAMPLE_DESCRIPTOR_ /D_ARM64_ /DMUYU_THP -Wno-invalid-token-paste `
        "/I$source\src" "/I$source\Include" "/I$traceDir" "/I$headers\km" "/I$headers\km\crt" `
        "/I$Sdk\Include\$kitVersion\shared" "/I$Wdk\Include\wdf\kmdf\$kmdfVersion" `
        @compileFlags "/Fo$object" $file.FullName | Out-Host
    if ($LASTEXITCODE) { throw "Compilation failed for $($file.Name)" }
    $object
}

& $toolchain.Linker @linkFlags "/map:$objDir\nt36xxx.map" "/out:$package\nt36xxx.sys" @objects "$kmdfLib\wdfdriverentry.lib" "$kmdfLib\wdfldr.lib" `
    "$kernelLib\ntoskrnl.lib" "$kernelLib\hal.lib" "$kernelLib\hidclass.lib" "$kernelLib\bufferoverflowfastfailk.lib"
if ($LASTEXITCODE) { throw 'Driver link failed' }

Copy-Item -LiteralPath "$source\src\nt36xxx.inf" -Destination $package
if (Test-Path -LiteralPath "$source\LICENSE") {
    Copy-Item -LiteralPath "$source\LICENSE" -Destination "$package\nt36xxx-LICENSE.txt"
}
Copy-Item -LiteralPath $Firmware -Destination "$package\$firmwareName"
& "$Wdk\bin\$kitVersion\x64\stampinf.exe" -f "$package\nt36xxx.inf" -a arm64 -k $kmdfVersion
if ($LASTEXITCODE) { throw 'StampInf failed' }

if ($SignThumbprint) {
    & "$sdkBin\x64\signtool.exe" sign /fd SHA256 /sha1 $SignThumbprint "$package\nt36xxx.sys"
    if ($LASTEXITCODE) { throw 'Touch binary signing failed' }
}
& "$Wdk\bin\$kitVersion\x86\Inf2Cat.exe" "/driver:$package" /os:10_GE_ARM64
if ($LASTEXITCODE) { throw 'Inf2Cat failed' }
if ($SignThumbprint) {
    & "$sdkBin\x64\signtool.exe" sign /fd SHA256 /sha1 $SignThumbprint "$package\nt36xxx.cat"
    if ($LASTEXITCODE) { throw 'Touch catalog signing failed' }
}
