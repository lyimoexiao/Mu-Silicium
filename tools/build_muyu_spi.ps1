param(
    [Parameter(Mandatory)][string]$LlvmBin,
    [Parameter(Mandatory)][string]$Wdk,
    [Parameter(Mandatory)][string]$Reference,
    [string]$Sdk = "${env:ProgramFiles(x86)}\Windows Kits\10",
    [string]$SignThumbprint,
    [string]$OutDir,
    [string]$Linker
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\muyu_kmdf.ps1"
$toolchain = Get-MuyuKmdfToolchain -Linker $Linker
$compileFlags = $toolchain.Compile
$linkFlags = $toolchain.Link
$repo = Split-Path -Parent $PSScriptRoot
if (!$OutDir) { $OutDir = Join-Path $repo 'pe-work\muyu-spi' }
$output = (New-Item -ItemType Directory -Force -Path $OutDir).FullName
$package = (New-Item -ItemType Directory -Force -Path "$output\muyuspi").FullName
$kit = '10.0.26100.0'
$source = Join-Path $repo 'Resources\PE\muyu-spi'
$helpers = Join-Path (Resolve-Path -LiteralPath $Reference).Path 'drivers\uke-qup-spi\src'
$compiler = (Resolve-Path -LiteralPath $LlvmBin).Path
$wdkRoot = (Resolve-Path -LiteralPath $Wdk).Path
$headers = "$wdkRoot\Include\$kit\km"
$libs = "$wdkRoot\Lib\$kit\km\ARM64"
$framework = "$wdkRoot\Lib\wdf\kmdf\ARM64\1.33"
$sign = "$Sdk\bin\$kit\x64\signtool.exe"

foreach ($inputFile in 'uke_qup_spi_hw.c','uke_qup_spi_hw.h') {
    $expected = if ($inputFile.EndsWith('.c')) {
        'C052551BD4A969C5A83E94CF9D2903957BFCE3C9EC694EF59A54A4AB33B2F053'
    } else {
        '27C0D903DBF4662D5F65D08203F970B0994A4132CD9F5AD3817AAC2C573EB67C'
    }
    if ((Get-FileHash -LiteralPath "$helpers\$inputFile").Hash -ne $expected) {
        throw "Unexpected SPI helper $inputFile. Use uke-woa-repository commit 7051f4a6."
    }
}

$objects = foreach ($unit in "$source\muyuspi.c","$helpers\uke_qup_spi_hw.c") {
    $object = Join-Path $output ([IO.Path]::GetFileNameWithoutExtension($unit) + '.obj')
    & "$compiler\clang-cl.exe" --target=aarch64-pc-windows-msvc /nologo /c /kernel /O2 /Gy /GS /Zl /std:c11 `
        /D_ARM64_ /DARM64 /D_KERNEL_MODE /DUKE_KERNEL_BUILD=1 /D_WIN32_WINNT=0x0A00 /DNTDDI_VERSION=0x0A00000C `
        /DKMDF_VERSION_MAJOR=1 /DKMDF_VERSION_MINOR=33 /DKMDF_MINIMUM_VERSION_REQUIRED=33 `
        "/I$helpers" "/imsvc$headers" "/imsvc$headers\crt" "/imsvc$headers\spb\1.1" `
        "/imsvc$wdkRoot\Include\wdf\kmdf\1.33" "/imsvc$Sdk\Include\$kit\shared" `
        @compileFlags -Wno-invalid-token-paste "/Fo$object" $unit | Out-Host
    if ($LASTEXITCODE) { throw "Failed to compile $unit" }
    $object
}
& $toolchain.Linker @linkFlags "/out:$package\muyuspi.sys" @objects `
    "$framework\wdfdriverentry.lib" "$framework\wdfldr.lib" "$libs\spb\1.1\spbcxstubs.lib" `
    "$libs\ntoskrnl.lib" "$libs\hal.lib" "$libs\bufferoverflowfastfailk.lib"
if ($LASTEXITCODE) { throw 'SPI link failed' }
Copy-Item -LiteralPath "$source\muyuspi.inf" -Destination $package
Copy-Item -LiteralPath "$Reference\LICENSE" -Destination "$package\uke-LICENSE.txt"
if ($SignThumbprint) {
    & $sign sign /fd SHA256 /sha1 $SignThumbprint "$package\muyuspi.sys"
    if ($LASTEXITCODE) { throw 'SPI binary signing failed' }
}
& "$wdkRoot\bin\$kit\x86\Inf2Cat.exe" "/driver:$package" /os:10_GE_ARM64
if ($LASTEXITCODE) { throw 'SPI catalog generation failed' }
if ($SignThumbprint) {
    & $sign sign /fd SHA256 /sha1 $SignThumbprint "$package\muyuspi.cat"
    if ($LASTEXITCODE) { throw 'SPI catalog signing failed' }
}
