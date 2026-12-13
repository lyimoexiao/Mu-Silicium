param(
    [string]$LlvmBin,
    [string]$Wdk = "$PSScriptRoot\..\.wdk\c",
    [string]$Reference = "$PSScriptRoot\..\pe-work\uke-ref",
    [string]$OutDir = "$PSScriptRoot\..\pe-work\i2c\build",
    [string]$Sdk = "${env:ProgramFiles(x86)}\Windows Kits\10",
    [string]$SignThumbprint,
    [string]$Linker
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\muyu_kmdf.ps1"
$toolchain = Get-MuyuKmdfToolchain -Linker $Linker
$compileFlags = $toolchain.Compile
$linkFlags = $toolchain.Link
$repo = Split-Path -Parent $PSScriptRoot
$source = "$repo\Resources\Drivers\muyu-i2c"
if (!$LlvmBin) {
    $LlvmBin = Get-Item "$repo\.tools\llvm-*\clang*\bin" | Select-Object -Last 1 -ExpandProperty FullName
}
$kit = '10.0.26100.0'
$headers = "$Wdk\Include\$kit\km"
$libs = "$Wdk\Lib\$kit\km\ARM64"
$framework = "$Wdk\Lib\wdf\kmdf\ARM64\1.33"
$sign = "$Sdk\bin\$kit\x64\signtool.exe"
$manifest = Join-Path $Reference 'SOURCE-SNAPSHOT.json'
if ((Get-FileHash -LiteralPath $manifest).Hash -ne 'B44E9BE106862D54AD9F76ED0F732ADCDCF4A1AE3C77CE548C6E04E31CF0AD7C') {
    throw 'Expected uke-woa-repository 7051f4a6'
}
$snapshot = (Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json).files
$output = (New-Item -ItemType Directory -Path $OutDir -Force).FullName
$helpers = (New-Item -ItemType Directory -Path "$output\helpers" -Force).FullName
foreach ($relative in 'LICENSE','drivers/uke-qup-i2c/src/uke_qup_i2c_hw.c','drivers/uke-qup-i2c/src/uke_qup_i2c_hw.h',
    'drivers/uke-kbd/src/uke_kbd_proto.c','drivers/uke-kbd/src/uke_kbd_proto.h') {
    $entry = @($snapshot | Where-Object path -EQ $relative)
    $path = Join-Path $Reference $relative
    if ($entry.Count -ne 1 -or (Get-FileHash -LiteralPath $path).Hash -ne $entry[0].sha256) {
        throw "Unexpected reference file $relative"
    }
    Copy-Item -LiteralPath $path -Destination $helpers
}
foreach ($unit in "$source\bus.c","$source\muyui2c.c","$source\muyukbd.c",
    "$helpers\uke_qup_i2c_hw.c","$helpers\uke_kbd_proto.c") {
    $object = Join-Path $output ([IO.Path]::GetFileNameWithoutExtension($unit) + '.obj')
    & "$LlvmBin\clang-cl.exe" --target=aarch64-pc-windows-msvc /nologo /c /kernel /O2 /Gy /GS /Zl /std:c11 `
        /D_ARM64_ /DARM64 /D_KERNEL_MODE /DUKE_KERNEL_BUILD=1 /D_WIN32_WINNT=0x0A00 /DUNICODE /D_UNICODE `
        "/I$helpers" "/imsvc$headers" "/imsvc$headers\crt" "/imsvc$headers\spb\1.1" `
        "/imsvc$Wdk\Include\wdf\kmdf\1.33" "/imsvc$Sdk\Include\$kit\shared" "/imsvc$Wdk\Include\$kit\shared" `
        @compileFlags -Wno-invalid-token-paste "/Fo$object" $unit
    if ($LASTEXITCODE) { throw "Compilation failed for $unit" }
}
$template = Get-Content -Raw -LiteralPath "$source\diagnostic.inx"
$packages = @(
    @{ name='muyui2c'; hardware='MYUI0003'; description='QUP0 SE3 I2C'; field='ArmOnce'; dependency='SpbCx'; version='1.0.0.2' },
    @{ name='muyukbd'; hardware='MYUK0001'; description='Nanosic 803'; field='HeaderValid'; dependency='muyui2c'; version='1.0.0.1' }
)
foreach ($spec in $packages) {
    $name = $spec.name
    $package = (New-Item -ItemType Directory -Path "$output\manual\$name" -Force).FullName
    $inf = $template
    foreach ($field in $spec.Keys) {
        $inf = $inf.Replace("@$field@", $spec[$field])
    }
    [IO.File]::WriteAllText("$package\$name.inf", ($inf -replace '\r?\n', "`r`n"), [Text.Encoding]::ASCII)
    Copy-Item -LiteralPath "$helpers\LICENSE" -Destination "$package\uke-LICENSE.txt"
    $objects = if ($name -eq 'muyui2c') {
        @("$output\bus.obj", "$output\uke_qup_i2c_hw.obj", "$libs\spb\1.1\spbcxstubs.lib")
    } else {
        @("$output\uke_kbd_proto.obj", "$libs\libcntpr.lib")
    }
    & $toolchain.Linker @linkFlags "/out:$package\$name.sys" "$output\$name.obj" @objects `
        "$framework\wdfdriverentry.lib" "$framework\wdfldr.lib" "$libs\ntoskrnl.lib" `
        "$libs\hal.lib" "$libs\bufferoverflowfastfailk.lib"
    if ($LASTEXITCODE) { throw "$name link failed" }
    if ($SignThumbprint) {
        & $sign sign /fd SHA256 /sha1 $SignThumbprint "$package\$name.sys"
        if ($LASTEXITCODE) { throw "$name binary signing failed" }
    }
    & "$Wdk\bin\$kit\x86\Inf2Cat.exe" "/driver:$package" /os:10_GE_ARM64
    if ($LASTEXITCODE) { throw "$name catalog generation failed" }
    if ($SignThumbprint) {
        & $sign sign /fd SHA256 /sha1 $SignThumbprint "$package\$name.cat"
        if ($LASTEXITCODE) { throw "$name catalog signing failed" }
    }
}
