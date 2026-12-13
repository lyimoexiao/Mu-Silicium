param(
    [string]$OutDir = "$PSScriptRoot\..\pe-work\thp20\panel",
    [string]$Wdk = "$PSScriptRoot\..\.wdk\c",
    [string]$Sdk = "${env:ProgramFiles(x86)}\Windows Kits\10",
    [string]$LlvmBin,
    [string]$Linker,
    [string]$Zig,
    [string]$SignThumbprint
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\muyu_kmdf.ps1"
$toolchain = Get-MuyuKmdfToolchain -Linker $Linker
if (!$LlvmBin) {
    $LlvmBin = Get-Item "$PSScriptRoot\..\.tools\llvm-*\clang*\bin" | Select-Object -Last 1 -ExpandProperty FullName
}
if (!$Zig) {
    $Zig = Get-Item "$PSScriptRoot\..\.tools\zig-*\zig.exe" | Select-Object -Last 1 -ExpandProperty FullName
}
$version = '10.0.26100.0'
$source = (Resolve-Path "$PSScriptRoot\..\Resources\Drivers\muyu-gpu\panel").Path
$work = (New-Item -ItemType Directory -Force -Path $OutDir).FullName
$package = (New-Item -ItemType Directory -Force -Path "$work\Panel").FullName
$driver = (New-Item -ItemType Directory -Force -Path "$package\Driver").FullName
if (Get-ChildItem -LiteralPath $driver -Force | Where-Object { $_.Name -notin 'MuyuPanel.inf','MuyuPanel.sys','MuyuPanel.cat' }) {
    throw 'Use a dedicated empty panel package directory'
}
if (Test-Path -LiteralPath "$driver\MuyuPanel.cat") {
    throw 'Existing catalog found. Use a new OutDir for each signed build.'
}
$dsc = Get-Content "$PSScriptRoot\..\Platforms\Xiaomi\muyuPkg\muyu.dsc" -Raw
$edid = [byte[]]([regex]::Match($dsc,'PcdFrameBufferEdid\|\{([^}]+)\}').Groups[1].Value.Split(',') |
    ForEach-Object { [Convert]::ToByte($_.Trim(),16) })
if ($edid.Length -ne 128 -or (($edid | Measure-Object -Sum).Sum % 256) -or $edid[126] -or
    [BitConverter]::ToString($edid,8,4) -ne '36-B9-81-00' -or
    [BitConverter]::ToString($edid,54,10) -ne '04-AD-80-A0-C0-58-3D-80-30-20' -or
    $edid[21] -ne 0x18 -or $edid[22] -ne 0x10 -or
    [BitConverter]::ToString($edid,66,2) -ne 'EF-A3') {
    throw 'Expected the muyu 3200x2136 firmware EDID'
}
[IO.File]::WriteAllText("$work\edid.h", "static const UCHAR PanelEdid[128] = {$($edid -join ',')};`n")
$oldEnv = @{}
foreach ($key in 'TEMP','TMP','ZIG_GLOBAL_CACHE_DIR','ZIG_LOCAL_CACHE_DIR') {
    $oldEnv[$key] = [Environment]::GetEnvironmentVariable($key)
}
try {
    $env:TEMP = $env:TMP = (New-Item -ItemType Directory -Force -Path "$work\temp").FullName
    $env:ZIG_GLOBAL_CACHE_DIR = "$work\zig-global"
    $env:ZIG_LOCAL_CACHE_DIR = "$work\zig-local"
    $headers = "$Wdk\Include\$version\km"
    $common = @('/nologo','/c','/std:c11','/GS','/Gy','/O2','/WX','/DWINNT=1','/D_KERNEL_MODE',
        '/D_WIN32_WINNT=0x0A00','/DNTDDI_VERSION=0x0A00000F','/D_NO_CRT_STDIO_INLINE',
        "/I$source","/I$work","/imsvc$headers","/imsvc$headers\crt",
        "/imsvc$Wdk\Include\$version\shared","/imsvc$Sdk\Include\$version\shared",
        "/imsvc$Sdk\Include\$version\ucrt",'-Wno-invalid-token-paste')
    foreach ($unit in 'panel','vidpn') {
        & "$LlvmBin\clang-cl.exe" @common --target=aarch64-pc-windows-msvc /kernel /Zl /guard:cf `
            /D_ARM64_=1 /DARM64=1 "/Fo$work\$unit.obj" "$source\$unit.c"
        if ($LASTEXITCODE) { throw "Compile failed for $unit" }
    }
    & "$Sdk\bin\$version\x64\rc.exe" /nologo /i "$Sdk\Include\$version\um" /i "$Sdk\Include\$version\shared" `
        /fo "$work\panel.res" "$source\panel.rc"
    if ($LASTEXITCODE) { throw 'Version resource failed' }
    $libs = foreach ($name in 'ntoskrnl','hal','libcntpr','bufferoverflowfastfailk','displib','aux_klib','wdm') {
        "$Wdk\Lib\$version\km\arm64\$name.lib"
    }
    & $toolchain.Linker /nologo /wx /machine:arm64 /driver /subsystem:native,10.00 /entry:GsDriverEntry `
        /nodefaultlib /release /opt:ref /opt:icf /integritycheck /guard:cf /dynamicbase /nxcompat `
        "/out:$driver\MuyuPanel.sys" "/map:$work\panel.map" "$work\panel.obj" "$work\vidpn.obj" "$work\panel.res" @libs
    if ($LASTEXITCODE) { throw 'Panel KMDOD link failed' }
    $imports = & "$LlvmBin\llvm-readobj.exe" --coff-imports --file-headers "$driver\MuyuPanel.sys" | Out-String
    if ($LASTEXITCODE -or $imports -notmatch 'IMAGE_FILE_MACHINE_ARM64' -or
        $imports -notmatch 'IMAGE_SUBSYSTEM_NATIVE' -or $imports -notmatch 'MmMapIoSpaceEx' -or
        (Get-Content -LiteralPath "$work\panel.map" -Raw) -notmatch '\bDxgkInitializeDisplayOnlyDriver\b' -or
        $imports -match 'HalGetBusData|IoConnectInterrupt|WRITE_REGISTER|MmMapIoSpace\s+\(') {
        throw 'Unexpected KMDOD image'
    }
    [IO.File]::WriteAllText("$work\imports.txt",$imports)
    & "$LlvmBin\clang-cl.exe" @common --target=x86_64-pc-windows-msvc /D_AMD64_=1 /DAMD64=1 `
        "/Fo$work\offline.obj" "$source\offline.c"
    if ($LASTEXITCODE) { throw 'KMDOD mock harness compile failed' }
    & "$LlvmBin\clang-cl.exe" /nologo --target=x86_64-pc-windows-msvc "$work\offline.obj" `
        "/Fe$work\offline.exe" /link /opt:ref
    if ($LASTEXITCODE) { throw 'KMDOD mock harness link failed' }
    & "$work\offline.exe"
    if ($LASTEXITCODE) { throw 'KMDOD mock harness failed' }
    Copy-Item -LiteralPath "$source\MuyuPanel.inf" -Destination $driver
    & $Zig cc -target aarch64-windows-gnu -O2 -s -municode -DUNICODE -D_UNICODE "$source\loader.c" -o "$package\panel-test.exe" `
        -luser32 -lgdi32 -lcfgmgr32 -ladvapi32
    if ($LASTEXITCODE) { throw 'Panel loader failed' }
    if ($SignThumbprint) {
        . "$PSScriptRoot\muyu_catalog.ps1"
        New-MuyuDriverCatalog -Path $driver -Thumbprint $SignThumbprint -Wdk $Wdk -Sdk $Sdk
    } else {
        & "$Wdk\bin\$version\x86\Inf2Cat.exe" "/driver:$driver" /os:10_GE_ARM64
        if ($LASTEXITCODE) { throw 'Panel Inf2Cat failed' }
    }
    $catalogs = @(Get-ChildItem -LiteralPath $driver -Filter '*.cat' -File)
    if ($catalogs.Count -ne 1) { throw 'Expected exactly one panel catalog' }
    if ($catalogs[0].Name -cne 'MuyuPanel.cat') {
        $temporary = Join-Path $driver 'MuyuPanel.cat.tmp'
        Rename-Item -LiteralPath $catalogs[0].FullName -NewName 'MuyuPanel.cat.tmp'
        Rename-Item -LiteralPath $temporary -NewName 'MuyuPanel.cat'
    }
    if (!(Test-Path -LiteralPath "$driver\MuyuPanel.cat") -or
        (Get-ChildItem -LiteralPath $driver -Filter '*.cat' -File).Name -cne 'MuyuPanel.cat') {
        throw 'Panel catalog does not match MuyuPanel.inf'
    }
    Get-ChildItem -LiteralPath $package -Recurse -File | Get-FileHash
} finally {
    foreach ($key in $oldEnv.Keys) { [Environment]::SetEnvironmentVariable($key, $oldEnv[$key]) }
}
