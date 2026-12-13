param(
    [string]$Sdk = "${env:ProgramFiles(x86)}\Windows Kits\10",
    [string]$Wdk = "$PSScriptRoot\..\.wdk\c",
    [string]$LlvmBin,
    [string]$Linker
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$source = "$repo\Resources\Drivers\muyu-vpu"
$python = "$repo\.venv\Scripts\python.exe"
$version = '10.0.26100.0'
$work = (New-Item -ItemType Directory -Force -Path "$repo\pe-work\vpu-next").FullName
$manual = (New-Item -ItemType Directory -Force -Path "$work\manual").FullName
$common = "$repo\pe-work\uke-latest\drivers\common"
$kit = "$Sdk\Include\$version"
$libs = "$Sdk\Lib\$version\um\arm64"
$old = @{}
foreach ($name in 'TMP','TEMP','ZIG_LOCAL_CACHE_DIR','ZIG_GLOBAL_CACHE_DIR') {
    $old[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
}
Push-Location -LiteralPath $work
try {
    $env:TEMP = $env:TMP = $work
    $env:ZIG_LOCAL_CACHE_DIR = "$work\local"
    $env:ZIG_GLOBAL_CACHE_DIR = "$work\global"
    . "$PSScriptRoot\muyu_kmdf.ps1"
    $toolchain = Get-MuyuKmdfToolchain -Linker $Linker
    if (!$LlvmBin) {
        $LlvmBin = Get-Item "$repo\.tools\llvm-*\clang*\bin" | Select-Object -Last 1 -ExpandProperty FullName
    }
    & $python -B "$source\verify.py" prepare
    if ($LASTEXITCODE) { throw 'VPU input or offline validation failed' }
    $flags = @('--target=aarch64-pc-windows-msvc','/nologo','/std:c11','/D_ARM64_','/D_WIN32_WINNT=0x0A00',
               '/W4','/WX',"/imsvc$kit\shared")
    $km = "$Wdk\Include\$version\km"
    & "$LlvmBin\clang-cl.exe" @flags /Zs /kernel /D_KERNEL_MODE /DARM64 /DNTDDI_VERSION=0x0A00000C `
        "/imsvc$km" "/imsvc$km\crt" "/I$common\include" -Wno-invalid-token-paste "$source\abi.c" `
        "$work\candidate\common\tier1_proto\uke_smmu_alloc.c"
    if ($LASTEXITCODE) { throw 'ARM64 allocator or QcomIris interface check failed' }
    & "$LlvmBin\clang-cl.exe" @flags /Zs /kernel /D_KERNEL_MODE /DARM64 /DNTDDI_VERSION=0x0A00000C `
        "/imsvc$km" "/imsvc$km\crt" "/imsvc$Wdk\Include\wdf\kmdf\1.33" "/I$work\candidate\common\include" `
        -Wno-invalid-token-paste -Wno-sizeof-array-div "$work\candidate\uke-soc-arb\src\uke_soc_arb.c"
    if ($LASTEXITCODE) { throw 'ARM64 candidate arbiter syntax check failed' }
    Write-Output 'PASS ARM64 allocator and KMDF provider syntax, no driver linked'
    & "$LlvmBin\clang-cl.exe" @flags /c /O2 /GS /Gy /Zl /guard:cf "/I$work" "/imsvc$kit\um" `
        "/imsvc$kit\ucrt" "/Fo$work\probe.obj" "$source\probe.c"
    if ($LASTEXITCODE) { throw 'ARM64 preflight compile failed' }
    & $toolchain.Linker /nologo /wx /machine:arm64 /subsystem:console /entry:VpuCheck /nodefaultlib `
        /incremental:no /opt:ref /dynamicbase /nxcompat /guard:cf /Brepro "/out:$manual\vpu-check.exe" `
        "$work\probe.obj" "$libs\BufferOverflowU.lib" "$libs\kernel32.lib" "$libs\advapi32.lib" `
        "$libs\cfgmgr32.lib" "$libs\bcrypt.lib"
    if ($LASTEXITCODE) { throw 'ARM64 preflight link failed' }
    & $python -B "$source\verify.py" probe
    if ($LASTEXITCODE) { throw 'Unexpected preflight binary' }
    Copy-Item -LiteralPath "$source\README.md","$work\evidence.json" -Destination $manual
    Write-Output "Read-only preflight in $manual. Codec deployment is blocked."
} finally {
    Pop-Location
    foreach ($name in $old.Keys) {
        [Environment]::SetEnvironmentVariable($name, $old[$name], 'Process')
    }
}
