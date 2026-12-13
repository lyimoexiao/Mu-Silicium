param(
    [Parameter(Mandatory)][string]$LlvmBin,
    [Parameter(Mandatory)][string]$Wdk,
    [Parameter(Mandatory)][string]$Reference,
    [string]$OutDir = "$PSScriptRoot\..\pe-work\radio\safe",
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
$source = (Resolve-Path -LiteralPath "$PSScriptRoot\..\Resources\Drivers\muyu-radio").Path
$wdkRoot = (Resolve-Path -LiteralPath $Wdk).Path
$headers = "$wdkRoot\Include\$kit\km"
$libs = "$wdkRoot\Lib\$kit\km\ARM64"
$framework = "$wdkRoot\Lib\wdf\kmdf\ARM64\1.33"
$compiler = (Resolve-Path -LiteralPath "$LlvmBin\clang-cl.exe").Path
$sign = "$Sdk\bin\$kit\x64\signtool.exe"
$output = (New-Item -ItemType Directory -Force -Path $OutDir).FullName
if ($output.TrimEnd('\') -eq [IO.Path]::GetFullPath("$PSScriptRoot\..\pe-work\radio")) {
    throw 'Choose a separate output directory to preserve the previously delivered UART packages.'
}
$stage = (New-Item -ItemType Directory -Force -Path "$output\src").FullName
$referenceRoot = (Resolve-Path -LiteralPath $Reference).Path
$hashes = @{
    'src/uke_qup_uart.c' = '6D2FDC3CA37B0D6B120E43AD6117E71F96C3E2BD06B53FEF0FD081BCE3B3A8FA'
    'src/uke_qup_uart_hw.c' = 'BE3F7BA0768AC74FAED29D67E09493ABFADDF1B7AA25E4F05CD23AA5BE90913A'
    'src/uke_qup_uart_hw.h' = 'A2EA617BC6EA09DF449FC3CAABB7EA692F9A8C85A644976C5630671F9D2EA517'
    'tests/uke_qup_uart_host_test.c' = '01E962167D15D586ACEA5BCB004AACB93C8CE929AA4EE64F2CF85056980F4FFF'
}
foreach ($entry in $hashes.GetEnumerator()) {
    $path = "$referenceRoot\drivers\uke-qup-uart\$($entry.Key)"
    if ((Get-FileHash -LiteralPath $path).Hash -ne $entry.Value) {
        throw "Unexpected $path. Use the uke-woa-repository 7051f4a6 snapshot."
    }
    Copy-Item -LiteralPath $path -Destination $stage
}
if ((Get-FileHash -LiteralPath "$referenceRoot\LICENSE").Hash -ne 'D1F13DEDC341618C07FD0D756FA6095EAA1B9A78182D857C68E837280BA3F22C') {
    throw 'Unexpected reference license'
}
$upstream = [IO.File]::ReadAllText("$stage\uke_qup_uart.c").Replace("`r`n", "`n")

function Get-MuyuUartSection([string]$Begin, [string]$End) {
    $first = $upstream.IndexOf($Begin, [StringComparison]::Ordinal)
    if ($first -lt 0) { throw "Missing UART source marker $Begin" }
    $last = if (!$End) { $upstream.Length } else {
        $upstream.IndexOf($End, $first + $Begin.Length, [StringComparison]::Ordinal)
    }
    if ($last -le $first) { throw "Missing UART source marker $End" }
    return $upstream.Substring($first, $last - $first)
}

$context = (Get-MuyuUartSection '#define UKE_UART_RX_RING_SIZE' '#pragma pack(push, 1)') +
    (Get-MuyuUartSection 'typedef struct _UKE_UART_DEV_CTX' '    PVOID            GccVotePageVa;') +
    "    MUYU_BOARD Board;`n" +
    (Get-MuyuUartSection '    UKE_UART_HW_CONFIG HwCfg;' 'static VOID UkeUartInitTelemetryPath')
$line = Get-MuyuUartSection 'static VOID UkeUartUpdateManualRfrLocked' 'static NTSTATUS UkeUartReconfigureLinePassive'
$interrupt = (Get-MuyuUartSection 'static VOID UkeUartRingPushLocked' '        BOOLEAN snapOk = FALSE;') +
    "        UkeUartWriteParamDword(L`"UartDmaIfEnRo`", ctx->DmaIfEnRo);`n    }`n}`n" +
    (Get-MuyuUartSection 'static VOID UkeUartSetupOptionalComSymLink' 'static VOID UkeUartResetDmaFsm')
$interrupt = $interrupt.Replace('if (sIrq & UKE_S_IRQ_RX_DATA_MASK) {', @'
if (sIrq & UKE_S_IRQ_RX_DATA_MASK) {
        if (sIrq & UKE_S_IRQ_RX_FIFO_LAST) {
            UkeWrite32(ctx, UKE_GENI_S_IRQ_CLEAR, UKE_S_IRQ_RX_FIFO_LAST);
            sIrq &= ~UKE_S_IRQ_RX_FIFO_LAST;
        }
'@)
$interrupt = $interrupt.Replace('if (ctx->SeBase != NULL && ctx->ClocksReady) {',
    'if (ctx->SeBase != NULL && ctx->ClocksReady && VotesPresent(&ctx->Board)) {')
$io = (Get-MuyuUartSection 'NTSTATUS UkeUartEvtD0Exit(' 'NTSTATUS UkeUartEvtApplyConfig(') +
    (Get-MuyuUartSection 'static NTSTATUS UkeUartHandleBaudIoctl' '')
$io = $io.Replace('canStopHw = (ctx->SeBase != NULL && ctx->ClocksReady)',
    'canStopHw = (ctx->SeBase != NULL && ctx->ClocksReady && VotesPresent(&ctx->Board))')
$io = $io.Replace('UkeUartInitTelemetryPath(RegistryPath);', '')
$io = $io.Replace('irqCfg.EvtInterruptDisable =', "irqCfg.EvtInterruptEnable = MuyuEnableInterrupt;`n    irqCfg.EvtInterruptDisable =")
$io = $io.Replace('WDF_OBJECT_ATTRIBUTES_INIT(&dpcAttrs);', "dpcCfg.AutomaticSerialization = FALSE;`n    WDF_OBJECT_ATTRIBUTES_INIT(&dpcAttrs);")
$io = $io.Replace('WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);', "wiCfg.AutomaticSerialization = FALSE;`n    WDF_OBJECT_ATTRIBUTES_INIT(&wiAttrs);")
$io = $io.Replace('    (void)WdfDeviceCreateDeviceInterface(', "    if (MUYU_UART_PORT == 5)`n        (void)WdfDeviceCreateDeviceInterface(")
$io = $io.Replace('    ctx->LineCfg.CtsFlowControl = UKE_FALSE;', '    ctx->LineCfg.CtsFlowControl = (MUYU_UART_PORT == 10);')
$io = $io.Replace('    ctx->HandFlow.FlowReplace = SERIAL_RTS_CONTROL;', @'
    ctx->HandFlow.FlowReplace = (MUYU_UART_PORT == 10) ? SERIAL_RTS_HANDSHAKE : SERIAL_RTS_CONTROL;
    if (MUYU_UART_PORT == 10)
        ctx->HandFlow.ControlHandShake |= SERIAL_CTS_HANDSHAKE;
'@)
$io = $io.Replace('    return STATUS_SUCCESS;' + "`n}`n`nNTSTATUS UkeUartEvtFileOpen", "    ReleaseBoard(ctx);`n    return STATUS_SUCCESS;`n}`n`nNTSTATUS UkeUartEvtFileOpen")
if (!$io.Contains('ReleaseBoard(ctx);') -or !$io.Contains('MuyuEnableInterrupt;') -or
    !$interrupt.Contains('VotesPresent(&ctx->Board)') -or !$io.Contains('VotesPresent(&ctx->Board)') -or
    !$io.Contains('dpcCfg.AutomaticSerialization = FALSE;') -or $context.Contains('UKE_ARB')) {
    throw 'Unable to specialize UART callbacks'
}
$driver = [IO.File]::ReadAllText("$source\muyuuart.c") + $context + $line + $interrupt + $io
$writes = [regex]::Matches($driver, '\bWRITE_REGISTER_\w+\s*\([^;]+;')
if ($writes.Count -ne 1 -or !$writes[0].Value.Contains('Ctx->SeBase + Offset') -or
    [regex]::Matches($driver, '\bPAGE_READWRITE\b').Count -ne 1 -or
    !$driver.Contains('MapPage(MUYU_ENGINE, ctx->SeSpan, PAGE_READWRITE)') -or
    $driver -match 'UkeUartBuildTlmm|AddedBranch|GccVotePageVa') {
    throw 'UART diagnostics must only write to the validated serial engine.'
}
foreach ($part in 'context','line','interrupt','io') {
    [IO.File]::WriteAllText("$stage\uart_$part.inc", (Get-Variable -Name $part -ValueOnly))
}

function Invoke-MuyuUartHostTest([string]$Test, [string]$Name, [int]$Port) {
    $program = "$output\$Name.exe"
    Push-Location $stage
    try {
        & $compiler --target=x86_64-pc-windows-msvc /nologo /O2 /std:c11 "/DMUYU_UART_PORT=$Port" `
            "/I$stage" "/I$source" $Test "$stage\uke_qup_uart_hw.c" "/Fe$program"
        if ($LASTEXITCODE) { throw "Failed to compile $Name" }
        & $program
        if ($LASTEXITCODE) { throw "$Name failed" }
    } finally {
        Pop-Location
    }
}

Invoke-MuyuUartHostTest "$stage\uke_qup_uart_host_test.c" 'uke-uart-test' 5
$controllers = @(
    @{ Port=5; Hardware='QCOM0616'; Description='two-wire debug UART5'; Required='0x083C0000'
       Class='Ports'; Guid='{4D36E978-E325-11CE-BFC1-08002BE10318}'
       PortReg="AddReg = Port`n`n[Port]`nHKR,,PortSubClass,1,01" },
    @{ Port=10; Hardware='MYUU0010'; Description='four-wire UART10 transport'; Required='0x0000004F'
       Class='System'; Guid='{4D36E97D-E325-11CE-BFC1-08002BE10318}'; PortReg='' }
)
foreach ($spec in $controllers) {
    $port = $spec.Port
    $name = "muyuuart$port"
    Invoke-MuyuUartHostTest "$source\test_uart.c" "test-uart$port" $port
    $package = (New-Item -ItemType Directory -Force -Path "$output\drivers\$name").FullName
    $inf = [IO.File]::ReadAllText("$source\muyuuart.inf.in").Replace('@SERVICE@', $name)
    foreach ($key in 'Hardware','Description','Class','Guid','PortReg','Required') {
        $inf = $inf.Replace("@$($key.ToUpperInvariant())@", $spec[$key])
    }
    if ($inf -match '@[A-Z]+@') { throw 'Unresolved UART INF value' }
    [IO.File]::WriteAllText("$package\$name.inf", ($inf -replace '\r?\n', "`r`n"), [Text.Encoding]::ASCII)
    Copy-Item -LiteralPath "$referenceRoot\LICENSE" -Destination "$package\uke-LICENSE.txt"
    $objects = foreach ($unit in "$source\muyuuart.c","$stage\uke_qup_uart_hw.c") {
        $object = "$stage\$name-$([IO.Path]::GetFileNameWithoutExtension($unit)).obj"
        & $compiler --target=aarch64-pc-windows-msvc /nologo /c /kernel /O2 /Gy /GS /Zl /std:c11 `
            /D_ARM64_ /DARM64 /D_KERNEL_MODE /DUKE_KERNEL_BUILD=1 /D_WIN32_WINNT=0x0A00 `
            "/DMUYU_UART_PORT=$port" "/I$stage" "/imsvc$headers" "/imsvc$headers\crt" "/imsvc$headers\sercx\2.0" `
            "/imsvc$wdkRoot\Include\wdf\kmdf\1.33" "/imsvc$Sdk\Include\$kit\shared" `
            @compileFlags -Wno-invalid-token-paste "/Fo$object" $unit | Out-Host
        if ($LASTEXITCODE) { throw "Failed to compile $unit" }
        $object
    }
    & $toolchain.Linker @linkFlags "/out:$package\$name.sys" @objects `
        "$framework\wdfdriverentry.lib" "$framework\wdfldr.lib" "$libs\sercx\2.0\sercxstubs.lib" `
        "$libs\ntoskrnl.lib" "$libs\hal.lib" "$libs\libcntpr.lib" "$libs\bufferoverflowfastfailk.lib"
    if ($LASTEXITCODE) { throw "$name link failed" }
    if ($SignThumbprint) {
        & $sign sign /fd SHA256 /sha1 $SignThumbprint "$package\$name.sys"
        if ($LASTEXITCODE) { throw "$name signing failed" }
    }
    & "$wdkRoot\bin\$kit\x86\Inf2Cat.exe" "/driver:$package" /os:10_GE_ARM64
    if ($LASTEXITCODE) { throw "$name catalog generation failed" }
    if ($SignThumbprint) {
        & $sign sign /fd SHA256 /sha1 $SignThumbprint "$package\$name.cat"
        if ($LASTEXITCODE) { throw "$name catalog signing failed" }
    } else {
        Write-Output "Unsigned ARM64 driver and catalog ready for signing in $package"
    }
}
