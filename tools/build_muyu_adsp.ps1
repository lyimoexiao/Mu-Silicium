param(
    [string]$LlvmBin,
    [string]$Wdk = "$PSScriptRoot\..\.wdk\c",
    [string]$Sdk = "${env:ProgramFiles(x86)}\Windows Kits\10",
    [string]$Linker
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\muyu_kmdf.ps1"
$toolchain = Get-MuyuKmdfToolchain -Linker $Linker
$compileFlags = $toolchain.Compile
$linkFlags = $toolchain.Link
$repo = Split-Path -Parent $PSScriptRoot
$source = "$repo\Resources\Drivers\muyu-adsp"
if (!$LlvmBin) {
    $LlvmBin = Get-Item "$repo\.tools\llvm-*\clang*\bin" | Select-Object -Last 1 -ExpandProperty FullName
}
$kit = '10.0.26100.0'
$headers = "$Wdk\Include\$kit\km"
$libs = "$Wdk\Lib\$kit\km\ARM64"
$framework = "$Wdk\Lib\wdf\kmdf\ARM64\1.33"
$output = (New-Item -ItemType Directory -Force -Path "$repo\pe-work\adsp-next\build").FullName
$manual = (New-Item -ItemType Directory -Force -Path "$output\manual\muyuadsp").FullName
foreach ($unit in 'observer','muyuadsp') {
    & "$LlvmBin\clang-cl.exe" --target=aarch64-pc-windows-msvc /nologo /c /kernel /O2 /Gy /GS /Zl /std:c11 `
        /D_ARM64_ /DARM64 /D_KERNEL_MODE /D_WIN32_WINNT=0x0A00 /DUNICODE /D_UNICODE `
        "/imsvc$headers" "/imsvc$headers\crt" "/imsvc$Wdk\Include\wdf\kmdf\1.33" `
        "/imsvc$Sdk\Include\$kit\shared" @compileFlags -Wno-invalid-token-paste /W4 /WX `
        "/Fo$output\$unit.obj" "$source\$unit.c"
    if ($LASTEXITCODE) { throw "ARM64 compile failed for $unit" }
}
& $toolchain.Linker @linkFlags "/out:$manual\muyuadsp.sys" "$output\muyuadsp.obj" "$output\observer.obj" `
    "$framework\wdfdriverentry.lib" "$framework\wdfldr.lib" "$libs\ntoskrnl.lib" `
    "$libs\hal.lib" "$libs\bufferoverflowfastfailk.lib"
if ($LASTEXITCODE) { throw 'ARM64 driver link failed' }
$inf = Get-Content -Raw -LiteralPath "$source\muyuadsp.inx"
[IO.File]::WriteAllText("$manual\muyuadsp.inf", ($inf -replace '\r?\n', "`r`n"), [Text.Encoding]::ASCII)
& "$Wdk\bin\$kit\x86\Inf2Cat.exe" "/driver:$manual" /os:10_GE_ARM64
if ($LASTEXITCODE) { throw 'ARM64 catalog generation failed' }
& "$LlvmBin\clang-cl.exe" --target=aarch64-pc-windows-msvc /nologo /c /O2 /Gy /Zl /std:c11 /W4 /WX `
    /D_ARM64_ /D_WIN32_WINNT=0x0A00 /guard:cf "/imsvc$Sdk\Include\$kit\um" `
    "/imsvc$Sdk\Include\$kit\shared" "/imsvc$Sdk\Include\$kit\ucrt" `
    "/Fo$output\query.obj" "$source\query.c"
if ($LASTEXITCODE) { throw 'ARM64 query compile failed' }
& $toolchain.Linker /nologo /wx /machine:arm64 /subsystem:console /entry:QueryAdsp /nodefaultlib `
    /incremental:no /opt:ref /dynamicbase /nxcompat /guard:cf "/out:$output\manual\adsp-query.exe" `
    "$output\query.obj" "$Sdk\Lib\$kit\um\arm64\BufferOverflowU.lib" "$Sdk\Lib\$kit\um\arm64\kernel32.lib"
if ($LASTEXITCODE) { throw 'ARM64 query link failed' }
Write-Output "Unsigned package and query tool in $output\manual"
