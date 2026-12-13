param(
    [string]$LlvmBin,
    [string]$Wdk = "$PSScriptRoot\..\.wdk\c",
    [string]$Sdk = "${env:ProgramFiles(x86)}\Windows Kits\10",
    [string]$Linker,
    [string]$SignThumbprint,
    [string]$OutDir = "$PSScriptRoot\..\pe-work\spb-next\build"
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\muyu_kmdf.ps1"
$toolchain = Get-MuyuKmdfToolchain -Linker $Linker
$compileFlags = $toolchain.Compile
$linkFlags = $toolchain.Link
$repo = Split-Path -Parent $PSScriptRoot
$source = "$repo\Resources\Drivers\muyu-spb"
$reference = "$repo\pe-work\uke-latest"
$manifest = "$reference\SOURCE-SNAPSHOT.json"
if ((Get-FileHash -LiteralPath $manifest).Hash -ne 'D84AFB7630EB213A927744D34B32DBE6EE729FC7395ADE2E02946D581EB26161') {
    throw 'Unexpected uke-latest snapshot'
}
$files = (Get-Content -Raw -LiteralPath $manifest | ConvertFrom-Json).files
foreach ($relative in 'LICENSE','drivers/uke-qup-i2c/src/uke_qup_i2c_hw.c','drivers/uke-qup-i2c/src/uke_qup_i2c_hw.h') {
    $entry = @($files | Where-Object path -EQ $relative)
    if ($entry.Count -ne 1 -or (Get-FileHash -LiteralPath "$reference\$relative").Hash -ne $entry[0].sha256) {
        throw "Unexpected helper $relative"
    }
}
if (!$LlvmBin) {
    $LlvmBin = Get-Item "$repo\.tools\llvm-*\clang*\bin" | Select-Object -Last 1 -ExpandProperty FullName
}
$kit = '10.0.26100.0'
$headers = "$Wdk\Include\$kit\km"
$libs = "$Wdk\Lib\$kit\km\ARM64"
$framework = "$Wdk\Lib\wdf\kmdf\ARM64\1.33"
$helpers = "$reference\drivers\uke-qup-i2c\src"
$output = (New-Item -ItemType Directory -Path $OutDir -Force).FullName
$package = (New-Item -ItemType Directory -Path "$output\manual\muyuspb" -Force).FullName
$objects = @()
foreach ($unit in "$source\spb_bus.c","$source\muyuspb.c","$helpers\uke_qup_i2c_hw.c") {
    $object = Join-Path $output ([IO.Path]::GetFileNameWithoutExtension($unit) + '.obj')
    & "$LlvmBin\clang-cl.exe" --target=aarch64-pc-windows-msvc /nologo /c /kernel /O2 /Gy /GS /Zl /std:c11 /W4 /WX `
        /D_ARM64_ /DARM64 /D_KERNEL_MODE /DUKE_KERNEL_BUILD=1 /D_WIN32_WINNT=0x0A00 /DUNICODE /D_UNICODE `
        "/I$helpers" "/imsvc$headers" "/imsvc$headers\crt" "/imsvc$headers\spb\1.1" `
        "/imsvc$Wdk\Include\wdf\kmdf\1.33" "/imsvc$Sdk\Include\$kit\shared" "/imsvc$Wdk\Include\$kit\shared" `
        @compileFlags -Wno-invalid-token-paste "/Fo$object" $unit
    if ($LASTEXITCODE) { throw "Compilation failed for $unit" }
    $objects += $object
}
& $toolchain.Linker @linkFlags "/out:$package\muyuspb.sys" @objects "$libs\spb\1.1\spbcxstubs.lib" `
    "$framework\wdfdriverentry.lib" "$framework\wdfldr.lib" "$libs\ntoskrnl.lib" "$libs\hal.lib" `
    "$libs\bufferoverflowfastfailk.lib"
if ($LASTEXITCODE) { throw 'ARM64 link failed' }
$inf = Get-Content -Raw -LiteralPath "$source\muyuspb.inf"
[IO.File]::WriteAllText("$package\muyuspb.inf", ($inf -replace '\r?\n', "`r`n"), [Text.Encoding]::ASCII)
Copy-Item -LiteralPath "$reference\LICENSE" -Destination "$package\uke-LICENSE.txt"
$sign = "$Sdk\bin\$kit\x64\signtool.exe"
if ($SignThumbprint) {
    & $sign sign /fd SHA256 /sha1 $SignThumbprint "$package\muyuspb.sys"
    if ($LASTEXITCODE) { throw 'muyuspb binary signing failed' }
}
& "$Wdk\bin\$kit\x86\Inf2Cat.exe" "/driver:$package" /os:10_GE_ARM64
if ($LASTEXITCODE) { throw 'Catalog generation failed' }
if ($SignThumbprint) {
    & $sign sign /fd SHA256 /sha1 $SignThumbprint "$package\muyuspb.cat"
    if ($LASTEXITCODE) { throw 'muyuspb catalog signing failed' }
}
Get-FileHash -LiteralPath "$package\muyuspb.sys"
