param(
    [string]$LlvmBin,
    [string]$Wdk,
    [string]$Sdk = "${env:ProgramFiles(x86)}\Windows Kits\10",
    [string]$Python,
    [string]$Linker
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$source = Join-Path $repo 'Resources\Drivers\muyu-media'
$out = (New-Item -ItemType Directory -Force -Path "$repo\pe-work\media-next").FullName
$reference = Join-Path $repo 'pe-work\uke-latest'
$audio = Join-Path $reference 'drivers\uke-audio\src'
$helpers = Join-Path $reference 'drivers\uke-qup-i2c\src'
$controller = Join-Path $repo 'Resources\Drivers\muyu-spb'
$build = (New-Item -ItemType Directory -Force -Path "$out\build").FullName
$package = (New-Item -ItemType Directory -Force -Path "$build\manual\muyuawid").FullName
$kit = '10.0.26100.0'
if (!$Python) {
    $Python = "$repo\.venv\Scripts\python.exe"
    if (!(Test-Path -LiteralPath $Python)) { $Python = 'python' }
}
if (!$Wdk) { $Wdk = Join-Path $repo '.wdk\c' }
if (!$LlvmBin) {
    $LlvmBin = (Get-Item -Path "$repo\.tools\llvm-*\clang+llvm-*\bin\clang-cl.exe" |
        Select-Object -Last 1).DirectoryName
}
$files = @{
    "$reference\SOURCE-SNAPSHOT.json" = 'D84AFB7630EB213A927744D34B32DBE6EE729FC7395ADE2E02946D581EB26161'
    "$audio\uke_audio_ar_proto.c" = 'B789FDE7F1E5B8914E0FF46AB9A58EB3FE5E255A2014C7DD56A6C41CBDCC713C'
    "$audio\uke_audio_proto.h" = 'E27164DD9C0C9D0093F79C15C4FD92CD0245482587FF869F7C15A27F08E7D8B2'
    "$reference\LICENSE" = 'D1F13DEDC341618C07FD0D756FA6095EAA1B9A78182D857C68E837280BA3F22C'
}
foreach ($entry in $files.GetEnumerator()) {
    if ((Get-FileHash -LiteralPath $entry.Key).Hash -ne $entry.Value) {
        throw "Unreviewed uke reference $($entry.Key)"
    }
}
. "$PSScriptRoot\muyu_kmdf.ps1"
$toolchain = Get-MuyuKmdfToolchain -Linker $Linker
$linkFlags = $toolchain.Link
$manifest = (Get-Content -Raw -LiteralPath "$reference\SOURCE-SNAPSHOT.json" | ConvertFrom-Json).files
foreach ($file in 'uke_qup_i2c_hw.c','uke_qup_i2c_hw.h') {
    $record = @($manifest | Where-Object path -EQ "drivers/uke-qup-i2c/src/$file")
    if ($record.Count -ne 1 -or (Get-FileHash -LiteralPath "$helpers\$file").Hash -ne $record[0].sha256) {
        throw "Unexpected I2C reference $file"
    }
}
$tempBefore = $env:TEMP
$tmpBefore = $env:TMP
try {
    $env:TEMP = $out
    $env:TMP = $out
    & $Python -B "$source\prepare.py" $out
    if ($LASTEXITCODE) { throw 'OEM media validation failed' }
    $common = @('/nologo','/c','/O2','/Gy','/Zl','/Brepro','/std:c11','/W4','/WX',"/I$out","/I$audio")
    $wdkFlags = @('/D_KERNEL_MODE','/D_WIN32_WINNT=0x0A00','/DUNICODE','/D_UNICODE',
        "/imsvc$Wdk\Include\$kit\km", "/imsvc$Wdk\Include\$kit\km\crt",
        "/imsvc$Wdk\Include\wdf\kmdf\1.33", "/imsvc$Sdk\Include\$kit\shared",
        '-Wno-invalid-token-paste') + $toolchain.Compile
    $kernel = @('--target=aarch64-pc-windows-msvc','/kernel','/GS','/D_ARM64_','/DARM64') + $wdkFlags
    $armObjects = @()
    $testObjects = @()
    foreach ($unit in 'identity','camera','audio','spb') {
        $armObjects += "$out\$unit-arm64.obj"
        & "$LlvmBin\clang-cl.exe" @common @kernel "/Fo$out\$unit-arm64.obj" "$source\$unit.c"
        if ($LASTEXITCODE) { throw "ARM64 compilation failed for $unit" }
        if ($unit -ne 'spb') {
            $testObjects += "$out\$unit-x64.obj"
            & "$LlvmBin\clang-cl.exe" @common --target=x86_64-pc-windows-msvc /GS- `
                "/Fo$out\$unit-x64.obj" "$source\$unit.c"
            if ($LASTEXITCODE) { throw "Host compilation failed for $unit" }
        }
    }
    $exports = @('MuyuIdentity','MuyuCheckIdentity','MuyuAmplifier','MuyuWcdChannel','MuyuCameraPlan',
        'MuyuCameraControls','MuyuCameraSupplyMatch','MuyuPreview','MuyuAudioPacket',
        'MuyuAudioAccepted','MuyuAudioCleanupPacket','MuyuAudioRingMap','MuyuAudioRingSubmit',
        'MuyuAudioRingUnmap','MuyuAudioRingReply')
    $exportFlags = $exports | ForEach-Object { "/export:$_" }
    & "$LlvmBin\lld-link.exe" /nologo /dll /noentry /nodefaultlib /noimplib /machine:x64 `
        "/out:$out\media-test.dll" @testObjects @exportFlags
    if ($LASTEXITCODE) { throw 'Host linkage failed' }
    & $Python -B "$source\verify.py" $out
    if ($LASTEXITCODE) { throw 'Media verification failed' }
    & "$LlvmBin\llvm-lib.exe" /machine:arm64 "/out:$out\muyu-media.lib" @armObjects
    if ($LASTEXITCODE) { throw 'ARM64 archive failed' }
    $headers = & "$LlvmBin\llvm-readobj.exe" --file-headers "$out\muyu-media.lib"
    if ($LASTEXITCODE -or @($headers | Select-String 'Machine: IMAGE_FILE_MACHINE_ARM64').Count -ne 4) {
        throw 'Unexpected archive architecture'
    }
    $symbols = & "$LlvmBin\llvm-nm.exe" --defined-only "$out\muyu-media.lib"
    if ($LASTEXITCODE) { throw 'ARM64 symbol lookup failed' }
    $allApi = $exports + 'MuyuReadSpbIdentity'
    foreach ($name in $allApi) {
        if (!($symbols -match " T $name$")) { throw "Missing ARM64 symbol $name" }
    }
    $libraries = "$Wdk\Lib\$kit\km\ARM64"
    $framework = "$Wdk\Lib\wdf\kmdf\ARM64\1.33"
    $includeApi = $allApi | ForEach-Object { "/include:$_" }
    & "$LlvmBin\clang-cl.exe" @common @kernel "/Fo$out\link-test.obj" "$source\link_test.c"
    if ($LASTEXITCODE) { throw 'Link test compilation failed' }
    & "$LlvmBin\lld-link.exe" /dll /noentry /nologo /subsystem:native /nodefaultlib /opt:ref `
        /machine:arm64 /noimplib /guard:cf "/out:$out\verify-arm64.dll" @includeApi `
        "$out\link-test.obj" "$out\muyu-media.lib" "$framework\wdfdriverentry.lib" `
        "$framework\wdfldr.lib" "$libraries\ntoskrnl.lib" "$libraries\hal.lib" `
        "$libraries\bufferoverflowfastfailk.lib"
    if ($LASTEXITCODE) { throw 'ARM64 WDK linkage failed' }
    $imports = & "$LlvmBin\llvm-readobj.exe" --coff-imports "$out\verify-arm64.dll"
    if ($LASTEXITCODE -or !($imports -match 'KeGetCurrentIrql') -or
        ($imports -match 'MmMapIoSpace|ZwWriteFile|ZwSetValueKey|ZwLoadDriver|HalSetBusData')) {
        throw 'Unexpected kernel imports'
    }
    $imports | Set-Content -LiteralPath "$out\link-imports.txt"
    & "$PSScriptRoot\iasl\iasl.exe" -we -p "$out\media" "$out\media.asl"
    if ($LASTEXITCODE) { throw 'Standalone media resources failed ACPI validation' }
    & "$LlvmBin\clang-cl.exe" @common @kernel "/Fo$build\muyuawid.obj" "$source\muyuawid.c"
    if ($LASTEXITCODE) { throw 'ARM64 AW client compilation failed' }
    & $toolchain.Linker @linkFlags /Brepro "/out:$package\muyuawid.sys" "$build\muyuawid.obj" `
        "$out\spb-arm64.obj" "$out\identity-arm64.obj" "$framework\wdfdriverentry.lib" `
        "$framework\wdfldr.lib" "$libraries\ntoskrnl.lib" "$libraries\hal.lib" `
        "$libraries\bufferoverflowfastfailk.lib"
    if ($LASTEXITCODE) { throw 'ARM64 AW client link failed' }
    $inf = Get-Content -Raw -LiteralPath "$source\muyuawid.inf"
    [IO.File]::WriteAllText("$package\muyuawid.inf", ($inf -replace '\r?\n', "`r`n"), [Text.Encoding]::ASCII)
    & "$Wdk\bin\$kit\x86\Inf2Cat.exe" "/driver:$package" /os:10_GE_ARM64
    if ($LASTEXITCODE) { throw 'ARM64 AW catalog generation failed' }
    & "$LlvmBin\clang-cl.exe" @common --target=aarch64-pc-windows-msvc /D_ARM64_ /D_WIN32_WINNT=0x0A00 `
        /guard:cf "/imsvc$Sdk\Include\$kit\um" "/imsvc$Sdk\Include\$kit\shared" `
        "/imsvc$Sdk\Include\$kit\ucrt" "/Fo$build\awquery.obj" "$source\awquery.c"
    if ($LASTEXITCODE) { throw 'ARM64 AW query compilation failed' }
    & $toolchain.Linker /nologo /wx /machine:arm64 /subsystem:console /entry:QueryAw /nodefaultlib `
        /incremental:no /opt:ref /dynamicbase /nxcompat /guard:cf /Brepro "/out:$build\manual\aw-query.exe" `
        "$build\awquery.obj" "$Sdk\Lib\$kit\um\arm64\BufferOverflowU.lib" "$Sdk\Lib\$kit\um\arm64\kernel32.lib"
    if ($LASTEXITCODE) { throw 'ARM64 AW query link failed' }
    $mockObjects = @()
    $mockFlags = $wdkFlags | Where-Object { $_ -ne '/guard:cf' }
    foreach ($unit in "$source\test_aw.c","$controller\spb_bus.c","$helpers\uke_qup_i2c_hw.c") {
        $object = "$build\$([IO.Path]::GetFileNameWithoutExtension($unit))-x64.obj"
        & "$LlvmBin\clang-cl.exe" @common @mockFlags --target=x86_64-pc-windows-msvc /GS- /D_AMD64_ `
            /DUKE_KERNEL_BUILD=1 "/I$helpers" "/I$controller" "/Fo$object" $unit
        if ($LASTEXITCODE) { throw "AW mock compilation failed for $unit" }
        $mockObjects += $object
    }
    & "$LlvmBin\clang-cl.exe" @common --target=x86_64-pc-windows-msvc /MT `
        "/Fo$build\test_awquery-x64.obj" "$source\test_awquery.c"
    if ($LASTEXITCODE) { throw 'AW query mock compilation failed' }
    & "$LlvmBin\lld-link.exe" /nologo /dll /noimplib /machine:x64 /opt:ref "/out:$build\aw-test.dll" `
        @mockObjects "$out\identity-x64.obj" "$build\test_awquery-x64.obj" libcmt.lib libvcruntime.lib `
        libucrt.lib kernel32.lib /export:RunAwCase /export:MuyuAwConnections /export:RunQueryTests
    if ($LASTEXITCODE) { throw 'AW mock linkage failed' }
    & $Python -B "$source\verify_aw.py" $out --bundle
    if ($LASTEXITCODE) { throw 'AW verification failed' }
    Copy-Item -LiteralPath "$reference\LICENSE" -Destination "$out\uke-LICENSE.txt"
    Write-Output "PASS ARM64 WDK library with four objects, $($allApi.Count) linked APIs and a no-entry import check"
    Get-FileHash -LiteralPath "$out\muyu-media.lib","$package\muyuawid.sys","$build\manual\aw-query.exe" |
        Format-List Hash,Path
} finally {
    $env:TEMP = $tempBefore
    $env:TMP = $tmpBefore
}
