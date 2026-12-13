param(
    [Parameter(Mandatory)][string]$LlvmBin,
    [Parameter(Mandatory)][string]$Wdk,
    [Parameter(Mandatory)][string]$Reference,
    [Parameter(Mandatory)][string]$OutDir,
    [string]$Sdk = "${env:ProgramFiles(x86)}\Windows Kits\10",
    [string]$SignThumbprint,
    [string]$Linker
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\muyu_kmdf.ps1"
$toolchain = Get-MuyuKmdfToolchain -Linker $Linker
$compileFlags = $toolchain.Compile
$linkFlags = $toolchain.Link
$kit = '10.0.26100.0'
$headers = "$Wdk\Include\$kit\km"
$libs = "$Wdk\Lib\$kit\km\ARM64"
$framework = "$Wdk\Lib\wdf\kmdf\ARM64\1.33"
$sign = "$Sdk\bin\$kit\x64\signtool.exe"
$manifest = Join-Path $Reference 'SOURCE-SNAPSHOT.json'
if ((Get-FileHash -LiteralPath $manifest).Hash -ne 'B44E9BE106862D54AD9F76ED0F732ADCDCF4A1AE3C77CE548C6E04E31CF0AD7C') {
    throw 'Expected the uke-woa-repository 7051f4a6 source snapshot'
}
$snapshot = (Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json).files
$output = (New-Item -ItemType Directory -Force -Path $OutDir).FullName
$port = Join-Path $PSScriptRoot '..\Resources\Drivers\muyu-sensors'

function Read-MuyuReference([string]$RelativePath) {
    $entry = @($snapshot | Where-Object path -EQ $RelativePath)
    $path = Join-Path $Reference $RelativePath
    if ($entry.Count -ne 1 -or (Get-FileHash -LiteralPath $path).Hash -ne $entry[0].sha256) {
        throw "Unverified reference file $RelativePath"
    }
    return [IO.File]::ReadAllText((Resolve-Path -LiteralPath $path).Path)
}

function Set-MuyuFunctionBody([string]$Source, [string]$Name, [string]$Body) {
    $pattern = "(?ms)(^\w[^\r\n]*\b$Name\([^;{}]*\)\s*\{).*?^}"
    if ([regex]::Matches($Source, $pattern).Count -ne 1) { throw "Unexpected definition of $Name" }
    return [regex]::Replace($Source, $pattern, ('${1}' + "`n    $Body`n}"))
}

function Set-MuyuSourceRegion([string]$Source, [string]$Begin, [string]$End, [string]$Replacement) {
    $first = $Source.IndexOf($Begin.Replace("`r`n", "`n"), [StringComparison]::Ordinal)
    if ($first -lt 0) { throw "Unexpected source layout at $Begin" }
    $last = $Source.IndexOf($End.Replace("`r`n", "`n"), $first, [StringComparison]::Ordinal)
    if ($last -le $first) { throw "Unexpected source layout at $End" }
    return $Source.Substring(0, $first) + $Replacement + "`n" + $Source.Substring($last)
}

function Test-MuyuSensorSignature([string]$BasePath) {
    $image = [IO.File]::ReadAllBytes("$BasePath.sys")
    $peOffset = [BitConverter]::ToInt32($image, 60)
    if ([BitConverter]::ToUInt16($image, $peOffset + 4) -ne 0xAA64 -or
        [BitConverter]::ToUInt16($image, $peOffset + 24) -ne 0x20B) { throw "Expected ARM64 PE32+ in $BasePath" }
    $checksum = $peOffset + 88
    $directory = $peOffset + 168
    $certificate = [BitConverter]::ToInt32($image, $directory)
    $length = [BitConverter]::ToInt32($image, $directory + 4)
    if ($certificate -le $directory + 8 -or $certificate + $length -ne $image.Length -or
        $length -ne [BitConverter]::ToInt32($image, $certificate)) { throw "Unexpected security directory in $BasePath" }
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        [void]$sha.TransformBlock($image, 0, $checksum, $null, 0)
        [void]$sha.TransformBlock($image, $checksum + 4, $directory - $checksum - 4, $null, 0)
        [void]$sha.TransformFinalBlock($image, $directory + 8, $certificate - $directory - 8)
        $digest = [BitConverter]::ToString($sha.Hash).Replace('-', '')
    } finally { $sha.Dispose() }
    $infDigest = (Get-FileHash -Algorithm SHA256 -LiteralPath "$BasePath.inf").Hash
    foreach ($extension in 'sys','cat') {
        $message = [Security.Cryptography.Pkcs.SignedCms]::new()
        if ($extension -eq 'sys') {
            $message.Decode([byte[]]$image[($certificate + 8)..($image.Length - 1)])
        } else {
            $message.Decode([IO.File]::ReadAllBytes("$BasePath.cat"))
        }
        $message.CheckSignature($true)
        if ($message.SignerInfos.Count -ne 1 -or $message.SignerInfos[0].Certificate.Thumbprint -ne $SignThumbprint) {
            throw "Unexpected signer on $BasePath.$extension"
        }
        $content = [BitConverter]::ToString($message.ContentInfo.Content).Replace('-', '')
        if (($extension -eq 'sys' -and !$content.EndsWith("0420$digest")) -or
            ($extension -eq 'cat' -and (!$content.Contains("0420$infDigest") -or !$content.Contains("0420$digest")))) {
            throw "Digest mismatch for $BasePath.$extension"
        }
    }
    Write-Output "PASS $BasePath ARM64, SYS/CAT signatures, pinned signer, INF and SYS SHA256 digests"
}

function ConvertTo-MuyuHallGpio([string]$Source) {
    $Source = Set-MuyuSourceRegion $Source '    ULONG64          TrackedIntrMask' '} UKE_GPIO_CONTEXT' ''
    $Source = Set-MuyuSourceRegion $Source 'static __inline ULONG UkeGpioReadReg' 'static VOID UkeGpioWriteDiagDword' ''
    $Source = Set-MuyuSourceRegion $Source 'static VOID UkeGpioDumpHwDiag' 'static NTSTATUS UkeGpioPrepareController' @'
#define MUYU_FIRST_PIN 99U
#define MUYU_HALL_OFFSET (MUYU_FIRST_PIN * UKE_TLMM_PIN_STRIDE)
#define MUYU_HALL_LENGTH (2U * UKE_TLMM_PIN_STRIDE)
'@
    $Source = $Source.Replace('ctx->MapLength = desc->u.Memory.Length;', @'
ctx->PhysBase.QuadPart += MUYU_HALL_OFFSET;
                ctx->MapLength = MUYU_HALL_LENGTH;
'@)
    $Source = $Source.Replace('static NTSTATUS UkeGpioPrepareController',
        [IO.File]::ReadAllText("$port\radio-pins.inc") + "`nstatic NTSTATUS UkeGpioPrepareController")
    $Source = $Source.Replace('UkeGpioDumpHwDiag(ctx);', @'
UkeGpioWritePassiveDiag(L"MappedBase", ctx->PhysBase.LowPart);
    MuyuSnapshotRadioPins(ctx->PhysBase);
'@)
    $Source = Set-MuyuSourceRegion $Source 'static NTSTATUS UkeGpioConnectIoPins' 'static NTSTATUS UkeGpioWriteGpioPinsUsingMask' ''
    $Source = Set-MuyuSourceRegion $Source 'static VOID UkeGpioTransferInterruptContext' 'static NTSTATUS UkeGpioQueryControllerBasicInformation' ([IO.File]::ReadAllText("$port\gpio-input.inc"))
    foreach ($callback in 'EnableInterrupt','DisableInterrupt','MaskInterrupts','ClearActiveInterrupts','UnmaskInterrupt','ReconfigureInterrupt','WriteGpioPinsUsingMask') {
        $Source = Set-MuyuFunctionBody $Source "UkeGpio$callback" 'return STATUS_NOT_SUPPORTED;'
    }
    $Source = Set-MuyuFunctionBody $Source UkeGpioQueryActiveInterrupts 'QueryActiveParameters->ActiveMask = 0; return STATUS_SUCCESS;'
    $Source = Set-MuyuFunctionBody $Source UkeGpioQueryEnabledInterrupts 'QueryEnabledParameters->EnabledMask = 0; return STATUS_SUCCESS;'
    if ($Source.Contains('WRITE_REGISTER_') -or !$Source.Contains('ctx->MapLength = MUYU_HALL_LENGTH;') -or
        !$Source.Contains('MuyuSnapshotRadioPins(ctx->PhysBase);')) {
        throw 'Failed to restrict GPIO to firmware-configured inputs'
    }
    return $Source
}

function ConvertTo-MuyuHall([string]$Source) {
    $Source = Set-MuyuSourceRegion $Source 'static WCHAR g_UkeHallTracePathBuf' 'static VOID UkeHallInitTelemetryPath(' ''
    $Source = Set-MuyuSourceRegion $Source 'static BOOLEAN UkeHallReadParamDword(' 'static VOID UkeHallRecordStepEx(' ''
    $Source = Set-MuyuSourceRegion $Source '    ULONG diagMask = 0U;' '    UkeHallWriteParamDword(L"FailStep", 0);' '    UkeHallInitTelemetryPath(RegistryPath);'
    $Source = $Source.Replace('    UkeHallTraceDirect(0xF000U | (Step & 0xFFFU), (ULONG)Status);', '')
    $Source = Set-MuyuFunctionBody $Source UkeHallLoadConfig @'
Ctx->DiagMask = 0U;
    Ctx->ActiveLowMask = UKE_HALL_DEFAULT_ACTIVE_LOW;
    Ctx->DebounceMs = UKE_HALL_DEFAULT_DEBOUNCE_MS;
    Ctx->EnableNativeLidSwitch = 0U;
    Ctx->EnableSleepOnLidClose = 0U;
    Ctx->SyncSlateModeReg = 0U;
    UkeHallWriteParamDword(L"HallDiagMask", Ctx->DiagMask);
    UkeHallWriteParamDword(L"HallActiveLowMask", Ctx->ActiveLowMask);
'@
    $Source = $Source.Replace('ctx->EnableNativeLidSwitch = 1U;', 'ctx->EnableNativeLidSwitch = 0U;')
    $Source = Set-MuyuSourceRegion $Source "    {`n        NTSTATUS sysBtnIfSt =" '    VHF_CONFIG_INIT(' ''
    $Source = $Source.Replace('if (desc->Type == CmResourceTypeConnection &&', @'
if (!desc) return STATUS_DEVICE_CONFIGURATION_ERROR;
        if (desc->Type == CmResourceTypeConnection &&
'@)
    $Source = Set-MuyuSourceRegion $Source '            desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_GPIO_IO &&' '            ctx->GpioIoConnId[ctx->GpioIoCount].LowPart' @'
            desc->u.Connection.Type == CM_RESOURCE_CONNECTION_TYPE_GPIO_IO) {
            if (ctx->GpioIoCount >= UKE_HALL_MAX_GPIO_IO) return STATUS_DEVICE_CONFIGURATION_ERROR;
'@
    $Source = $Source.Replace('if (ctx->GpioIoCount == 0U) {', @'
if (ctx->GpioIoCount != 2U ||
        ctx->GpioIoConnId[0].QuadPart == ctx->GpioIoConnId[1].QuadPart) {
'@)
    $Source = Set-MuyuSourceRegion $Source '        UkeHallDecodeGpioMasks(2U, 1U, 1U' '    if (Ctx->GpioIoCount == 0U' "        return STATUS_DEVICE_NOT_READY;`n    }`n"
    $Source = $Source.Replace('UCHAR pinMask = 0U;', "UCHAR pinMask = 0U;`n    ULONG_PTR transferred = 0;")
    $Source = $Source.Replace('NULL, &outDesc, &reqOpts, NULL);', 'NULL, &outDesc, &reqOpts, &transferred);')
    $Source = $Source.Replace('*OutMask = pinMask;', @'
if (transferred != sizeof(pinMask)) return STATUS_DEVICE_DATA_ERROR;
        *OutMask = pinMask;
'@)
    $Source = $Source.Replace('UkeHallTraceDirect(Step, Extra);', 'UkeHallWriteParamDword(L"DiagDetail", Extra);')
    $Source = Set-MuyuFunctionBody $Source UkeHallSyncConvertibleSlateMode 'UNREFERENCED_PARAMETER(Ctx);'
    $Source = $Source.Replace('isInitial || changed || ForceEmit || irqSnap', 'isInitial || changed || ForceEmit || Ctx->LastGpioReadStatus != (ULONG)status || irqSnap')
    $Source = $Source.Replace('isInitial = !Ctx->InitialSampled;', "Ctx->DebounceFilter.HasCandidate = 0U;`n        isInitial = !Ctx->InitialSampled;")
    if (!$Source.Contains('&reqOpts, &transferred)') -or !$Source.Contains('ctx->GpioIoCount != 2U') -or $Source.Contains('ZwWriteFile') -or
        $Source.Contains('WdfDeviceCreateDeviceInterface(device, &GUID_UKE_DEVICE')) { throw 'Unexpected Hall source' }
    return $Source
}

function ConvertTo-MuyuTsens([string]$Source) {
    $Source = Set-MuyuSourceRegion $Source '    for (c = 0U; c < UKE_TSENS_CTRL_COUNT; ++c) {
        if (ctx->Ctrls[c].SrotVa' '    ctx->DiagStep = 2U;' ''
    $Source = Set-MuyuSourceRegion $Source '    WdfWaitLockRelease(ctx->DataLock);

    if (ctx->ResMask == 0U)' '    UkeTsensPublishTelemetry(ctx);
    return STATUS_SUCCESS;' @'
    if (memoryCount != 6U || ctx->ResMask != 0x3FU) {
        UkeTsensPublishTelemetry(ctx);
        UkeTsensUnmapAll(ctx);
        WdfWaitLockRelease(ctx->DataLock);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    WdfWaitLockRelease(ctx->DataLock);
'@
    $Source = $Source.Replace('ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);', "ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);`n    ULONG memoryCount = 0;")
    $Source = Set-MuyuSourceRegion $Source '        if (span > UKE_TSENS_MMIO_SPAN)' '        for (c = 0U; c < UKE_TSENS_CTRL_COUNT; ++c)' "        ++memoryCount;`n        if (span != 0x1FFU) continue;"
    $Source = $Source.Replace('RtlZeroMemory(&nextSnap, sizeof(nextSnap));', "RtlZeroMemory(&nextSnap, sizeof(nextSnap));`n    Ctx->EnabledMask = 0U;")
    $Source = $Source.Replace('if ((Ctx->EnabledMask & (1U << c)) == 0U) {', @'
UKE_TSENS_CTRL_MAP *map = &Ctx->Ctrls[c];
        if (!map->SrotVa || map->SrotSpan < 8U) continue;
        map->HwVer = READ_REGISTER_ULONG((volatile ULONG *)(map->SrotVa + UKE_TSENS_SROT_HW_VER_REG));
        map->CtrlReg = READ_REGISTER_ULONG((volatile ULONG *)(map->SrotVa + UKE_TSENS_SROT_CTRL_REG));
        if (map->HwVer == MAXULONG || map->CtrlReg == MAXULONG ||
            !(map->CtrlReg & UKE_TSENS_CTRL_TSENS_EN_BIT)) {
'@)
    $Source = $Source.Replace('for (s = 0U; s < spec->SensorCount; ++s)', "Ctx->EnabledMask |= (1U << c);`n        for (s = 0U; s < spec->SensorCount; ++s)")
    $Source = $Source.Replace('{ L"ValidSensorCount", Ctx->Snapshot.ValidCount },', @'
{ L"Ctrl0",            Ctx->Ctrls[0].CtrlReg },
        { L"Ctrl1",            Ctx->Ctrls[1].CtrlReg },
        { L"Ctrl2",            Ctx->Ctrls[2].CtrlReg },
        { L"ValidMaskLo",      Ctx->Snapshot.ValidMaskLo },
        { L"ValidMaskHi",      Ctx->Snapshot.ValidMaskHi },
        { L"ValidSensorCount", Ctx->Snapshot.ValidCount },
'@)
    $Source = $Source.Replace('if (pc == 2ULL ||', 'if (pc <= 5ULL ||')
    if (!$Source.Contains('map->CtrlReg == MAXULONG') -or $Source.Contains('WRITE_REGISTER_')) { throw 'Unexpected TSENS source' }
    return $Source
}

$license = Read-MuyuReference 'LICENSE'
$packages = @(
    @{ Name='gpio'; Helper='hw'; Original='UKEG0001'; Hardware='QCOM050D'; Libs=@('msgpioclxstub.lib') },
    @{ Name='hall'; Helper='proto'; Original='UKEH0001'; Hardware='MYUH0001'; Libs=@('vhfkm.lib','libcntpr.lib') },
    @{ Name='tsens'; Helper='hw'; Original='UKET0002'; Hardware='MYUT0002'; Libs=@('libcntpr.lib','wmilib.lib') }
)
foreach ($spec in $packages) {
    $component = $spec.Name
    $name = "uke_$component"
    $helper = "${name}_$($spec.Helper)"
    $root = "drivers/uke-$component"
    $stage = (New-Item -ItemType Directory -Path "$output\sensor-src\$name" -Force).FullName
    $package = (New-Item -ItemType Directory -Path "$output\drivers\$name" -Force).FullName
    $main = (Read-MuyuReference "$root/src/$name.c").Replace("`r`n", "`n")
    $support = Read-MuyuReference "$root/src/$helper.c"
    $header = Read-MuyuReference "$root/src/$helper.h"
    $inf = (Read-MuyuReference "$root/$name.inf").Replace("`r`n", "`n")
    if ($component -eq 'gpio') {
        $main = ConvertTo-MuyuHallGpio $main
        $support = Set-MuyuFunctionBody $support UkeGpioBankReservedMask 'return bankId == 3U ? ~0x18ULL : ~0ULL;'
        $support = Set-MuyuFunctionBody $support UkeGpioResolvePinWindow @'
if (!outTileOffset || physStart != UKE_TLMM_DIRECT_PHYS_BASE || physLength != 0x300000U)
        return 0;
    *outTileOffset = 0;
    return 1;
'@
    }
    if ($component -eq 'hall') {
        $main = ConvertTo-MuyuHall $main
    }
    if ($component -eq 'tsens') {
        $main = ConvertTo-MuyuTsens $main
    }
    $main = $main.Replace('PAGE_READWRITE | PAGE_NOCACHE','PAGE_READONLY | PAGE_NOCACHE')
    if ($main.Contains('PAGE_READWRITE') -or $main.Contains('WRITE_REGISTER_')) { throw "Unexpected writes in $name" }
    $inf = $inf.Replace("ACPI\$($spec.Original)", "ACPI\$($spec.Hardware)")
    $inf = $inf.Replace('UKE SM7675', 'muyu SM8635').Replace('SM7675', 'SM8635').Replace('Xiaomi Pad 7 ', 'Xiaomi Pad 7 Pro ')
    $inf = $inf.Replace('xiaomi-uke', 'xiaomi-muyu').Replace('Xiaomi-UKE Community', 'muyu WinPE').Replace('Xiaomi Uke WoA', 'muyu WinPE')
    $inf = $inf.Replace('Uke Hall Sensor Driver Disk', 'muyu Hall Sensor Driver Disk').Replace('TLMM GPIO Controller', 'TLMM GPIO 99/100 (input only)')
    $inf = $inf -replace '(?m)^ProviderName\s*=.*$', 'ProviderName = "muyu WinPE"'
    $inf = $inf.Replace('NTarm64.10.0...16299', 'NTarm64.10.0...26100')
    $version = if ($component -eq 'gpio') { '1.0.12.3' } else { '1.0.12.2' }
    $inf = $inf -replace '(?m)^DriverVer\s*=.*$', "DriverVer   = 12/13/2026,$version"
    if (!$inf.Contains("ACPI\$($spec.Hardware)") -or ([regex]::Matches($inf, 'ACPI\\')).Count -ne 1) { throw "Unexpected $component ACPI match" }
    [IO.File]::WriteAllText("$stage\$name.c", $main)
    [IO.File]::WriteAllText("$stage\$helper.c", $support)
    [IO.File]::WriteAllText("$stage\$helper.h", $header)
    [IO.File]::WriteAllText("$package\$name.inf", ($inf -replace '\r?\n', "`r`n"), [Text.Encoding]::ASCII)
    [IO.File]::WriteAllText("$package\uke-LICENSE.txt", $license)
    $objects = foreach ($unit in $name,$helper) {
        $object = "$stage\$unit.obj"
        & "$LlvmBin\clang-cl.exe" --target=aarch64-pc-windows-msvc /nologo /c /kernel /O2 /Gy /GS /Zl /std:c11 `
            /D_ARM64_ /DARM64 /D_KERNEL_MODE /DUKE_KERNEL_BUILD=1 /D_WIN32_WINNT=0x0A00 /DUNICODE /D_UNICODE `
            "/imsvc$headers" "/imsvc$headers\crt" "/imsvc$Wdk\Include\wdf\kmdf\1.33" "/imsvc$Sdk\Include\$kit\shared" `
            @compileFlags -Wno-invalid-token-paste "/Fo$object" "$stage\$unit.c" | Out-Host
        if ($LASTEXITCODE) { throw "Compilation failed for $unit" }
        $object
    }
    $dependencies = @($spec.Libs | ForEach-Object { Join-Path $libs $_ })
    & $toolchain.Linker @linkFlags "/out:$package\$name.sys" @objects @dependencies `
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
        Test-MuyuSensorSignature "$package\$name"
    }
}
