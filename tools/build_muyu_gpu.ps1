param(
    [string]$Reference = "$PSScriptRoot\..\pe-work\gpu\kmd",
    [string]$OutDir = "$PSScriptRoot\..\pe-work\gpu\build",
    [string]$Firmware = "$PSScriptRoot\..\pe-work\gpu",
    [string]$UserDrivers,
    [string]$SignThumbprint,
    [string]$Zig,
    [string]$Wdk = "$PSScriptRoot\..\.wdk\c",
    [string]$Sdk = "${env:ProgramFiles(x86)}\Windows Kits\10",
    [string]$LlvmBin,
    [string]$Linker
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\muyu_kmdf.ps1"
. "$PSScriptRoot\muyu_catalog.ps1"
$toolchain = Get-MuyuKmdfToolchain -Linker $Linker
$version = '10.0.26100.0'
$driverVersion = '2.18.4.6'
$checkout = '72450021b60d7e5e748636610caaa2d409ac88fc'
if ((git -C $Reference rev-parse HEAD) -ne $checkout -or
    (git -C $Reference status --porcelain --untracked-files=all)) {
    throw "Expected clean MuxYang/uke-woa-adreno732 at $checkout"
}
if (!$LlvmBin) {
    $LlvmBin = Get-Item "$PSScriptRoot\..\.tools\llvm-*\clang*\bin" | Select-Object -Last 1 -ExpandProperty FullName
}
$output = (New-Item -ItemType Directory -Path $OutDir -Force).FullName
$source = (New-Item -ItemType Directory -Path "$output\source\src" -Force).FullName
$blobs = (New-Item -ItemType Directory -Path "$output\firmware\adreno735" -Force).FullName
$expected = @{
    'vendor_a\firmware\gen71100_gmu.bin' = '435C7BAC9A328B8A100DF930B84B65B4D579E42BE44785D0E60E3729291BB864'
    'vendor_a\firmware\gen71100_sqe.fw' = 'EEE95622AA1E487E96DE55469A65C5642CE9B8C724F9DA768C79FE54DF760EFF'
    'odm_a\firmware\gen71100_zap.mbn' = '5CC22E4AC7CB56CF6DE079FB69F544B010E345F877D861DFA5A3C6EFF3B72CF4'
}
foreach ($file in $expected.Keys) {
    if ((Get-FileHash -LiteralPath "$Firmware\$file").Hash -ne $expected[$file]) {
        throw "Unexpected muyu firmware $file"
    }
    Copy-Item -LiteralPath "$Firmware\$file" -Destination $blobs
}
$stock = Get-Content -LiteralPath "$PSScriptRoot\..\Resources\DTBs\muyu.dts" -Raw
$cfg = Get-Content -LiteralPath "$Reference\src\uke_a732_cfg.h" -Raw
$levels = [regex]::Matches($stock, 'qcom,gpu-pwrlevel@\d+ \{([^}]+)\}')
$bus = [regex]::Match($stock, 'qcom,kgsl-3d0@3d00000 \{[^}]+?qcom,bus-table-ddr = <([^>]+)>').Groups[1].Value.Split(' ')
if ($levels.Count -ne 11 -or $bus.Count -ne 10 -or !$stock.Contains('qcom,chipid = <0x43030b00>;')) {
    throw 'Unexpected SM8635 power table or chip ID'
}
foreach ($region in '0x9899a000 0x00 0x2000','0x81c60000 0x00 0x20000','0xe3940000 0x00 0x2b00000') {
    if (!$stock.Contains("reg = <0x00 $region>;")) { throw "Unexpected muyu reserved memory $region" }
}
if (!$cfg.Contains('UKE_PA_ZAP_REGION       0x9899A000ULL')) { throw 'Unexpected ZAP base' }
foreach ($index in 2..10) {
    $block = $levels[$index].Groups[1].Value
    $numbers = foreach ($property in 'gpu-freq','level','bus-freq','acd-level') {
        [Convert]::ToUInt32([regex]::Match($block, "qcom,$property = <0x([0-9a-f]+)>").Groups[1].Value, 16)
    }
    $bandwidth = [Convert]::ToUInt32($bus[$numbers[2]], 16)
    if ($cfg -notmatch "\{\s*$($numbers[0])ULL,\s*$($numbers[1])u,\s*${bandwidth}u,\s*\d+u,\s*1u,\s*$($numbers[3])u\s*\}") {
        throw "Unmatched GPU operating point $index"
    }
}
foreach ($name in 'LICENSE','NOTICE.md','README.md','a740_pm4.h') {
    Copy-Item -LiteralPath "$Reference\$name" -Destination "$output\source"
}
$scanout = [IO.File]::ReadAllText("$Reference\mdp_scanout.h")
if ($stock -notmatch 'reg-names = "mdp_phys", "vbif_phys", "regdma_phys", "ipcc_reg";\s*reg = <0xae00000 0x84000 ' -or
    !$scanout.Contains('#define MDP_BASE_PA             0x0AE01000ULL') -or
    !$scanout.Contains('#define MDP_SIZE                0x0008F000U')) {
    throw 'Unexpected muyu MDSS aperture or upstream MDP layout'
}
$scanout = $scanout.Replace('#define MDP_SIZE                0x0008F000U', @'
#define MDP_SIZE                0x00046000U
_Static_assert(MDP_BASE_PA >= 0x0AE00000ULL && MDP_BASE_PA + MDP_SIZE <= 0x0AE84000ULL, "MDP outside mdp_phys");

static inline int MuyuMdpOffsetValid(uint32_t offset)
{
    return (offset & 3u) == 0u && offset <= MDP_SIZE - sizeof(uint32_t);
}
'@)
[IO.File]::WriteAllText("$output\source\mdp_scanout.h", $scanout)
function Set-MuyuRenderDdiBody([string]$Code, [string]$Name, [string]$Body) {
    $pattern = "(?ms)^static (?:NTSTATUS |VOID )(?:APIENTRY )?$Name\([^;{}]*\)\n\{\n(?<body>.*?)^\}"
    $definitions = [regex]::Matches($Code, $pattern)
    if ($definitions.Count -ne 1) { throw "Unexpected display DDI $Name" }
    $bodySpan = $definitions[0].Groups['body']
    return $Code.Remove($bodySpan.Index, $bodySpan.Length).Insert($bodySpan.Index, $Body + "`n")
}

foreach ($unit in Get-ChildItem -LiteralPath "$Reference\src" -File) {
    $text = [IO.File]::ReadAllText($unit.FullName)
    $text = $text.Replace('Adreno 732', 'Adreno 735').Replace('Adreno732.sys', 'Adreno735.sys')
    $text = $text.Replace('A732.1000.0001', 'A735.1000.0001').Replace('UKE_A732_GPU_ID         732ULL', 'UKE_A732_GPU_ID         735ULL')
    $text = $text.Replace('SM7675 / uke', 'SM8635 / muyu').Replace('ADRENO732_3D','ADRENO735_3D')
    if ($unit.Name -eq 'adreno732.rc') {
        $text = $text.Replace('2,18,4,3', $driverVersion.Replace('.', ',')).Replace('2.18.4.3', $driverVersion)
        $text = $text.Replace('Kernel-Mode Display & 3D Driver', 'Render-Only 3D Driver')
    }
    if ($unit.Name -eq 'hw.c') {
        $text = $text.Replace('static BOOLEAN g_DisableHw3D = FALSE;', 'static BOOLEAN g_DisableHw3D = TRUE;')
        $text = $text.Replace('MmMapIoSpaceEx(a, sz, PAGE_READWRITE | PAGE_NOCACHE);', @'
MmMapIoSpaceEx(a, sz,
        ((pa == PA_TSENS2 || pa == PA_CMD_DB || pa == PA_GICD) ? PAGE_READONLY : PAGE_READWRITE) | PAGE_NOCACHE);
'@)
        $text = $text.Replace('svCmdEn = R32(g_Rsc, RSC_TCS_OFF + 0x2Cu);', @'
svCmdEn = R32(g_Rsc, RSC_TCS_OFF + 0x2Cu);
    if (svIrqEn == MAXULONG || svCmdEn != 0u || (R32(g_Rsc, RSC_TCS_OFF + 4u) & 1u)) {
        LogPrint("hw: skipping occupied RPMh TCS0\n");
        return FALSE;
    }
'@)
        if (!$text.Contains('pa == PA_TSENS2') -or !$text.Contains('skipping occupied RPMh')) {
            throw 'Missing shared resource guards'
        }
        $text = $text.Replace('\\??\\C:\\Windows\\System32\\drivers\\adreno732\\', '\\SystemRoot\\System32\\drivers\\adreno735\\')
        $text = $text.Replace('\\??\\C:\\Users\\Public\\gen71100_', '\\SystemRoot\\System32\\drivers\\adreno735\\gen71100_')
        $text = $text.Replace('\\??\\C:\\Users\\Public\\adreno740_crash.log', '\\SystemRoot\\Temp\\adreno735_crash.log')
        $text = $text.Replace('"ACV", 0u, 1u, 8u, 16500000u', '"ACV", 0u, 1u, 8u, 10687500u')
        $text = $text.Replace('ULONG metaPages = (ehSz + hSz', @'
if (ehSz == 0 || hSz == 0 || ehSz > zapLen || hOff > zapLen || hSz > zapLen - hOff ||
            (!reloc && (zlo < PA_ZAP_REGION || zhi > PA_ZAP_REGION + SZ_ZAP_REGION))) return FALSE;
        for (ULONG index = 0; index < phnum; ++index) {
            const UCHAR *header = fwBuf + phoff + index * 32u;
            ULONG memSize = Le32(header + 20u);
            if (Le32(header) != 1u || ((Le32(header + 24u) >> 24) & 7u) == 2u || !memSize) continue;
            ULONG fileSize = Le32(header + 16u), offset = Le32(header + 4u);
            if (fileSize > memSize || offset > zapLen || fileSize > zapLen - offset) return FALSE;
        }
        ULONG metaPages = (ehSz + hSz
'@)
        if ([regex]::Matches($text, [regex]::Escape('\\SystemRoot\\System32\\drivers\\adreno735\\gen71100_')).Count -ne 6) {
            throw 'Unexpected firmware reader paths'
        }
    }
    if ($unit.Name -eq 'ddi.c') {
        $text = $text.Replace("`r`n","`n")
        $old = @'
                    (void)ZwSetValueKey(hParam, &valName, 0u, REG_DWORD, &zero, sizeof(zero));
                    (void)ZwFlushKey(hParam);
                    HwSetDisableHw3D(FALSE);
                    LogPrint("DriverEntry: TryHw3DOnce consumed -> Hw3D enabled for this load\n");
'@
        $replacement = @'
                    HwSetDisableHw3D(TRUE);
                    NTSTATUS saved = ZwSetValueKey(hParam, &valName, 0u, REG_DWORD, &zero, sizeof(zero));
                    if (NT_SUCCESS(saved)) saved = ZwFlushKey(hParam);
                    if (NT_SUCCESS(saved)) HwSetDisableHw3D(FALSE);
                    LogPrint("DriverEntry: TryHw3DOnce saved=0x%08x\n", saved);
'@
        if (!$text.Contains($old)) { throw 'Unexpected one-shot 3D policy' }
        $text = $text.Replace($old, $replacement)
        $begin = $text.IndexOf('    st = DispStart(&a->Dxgk, a->DpuLine);')
        $end = $text.IndexOf('    LogFlush();', $begin)
        if ($begin -lt 0 -or $end -le $begin -or !$text.Substring($begin,$end-$begin).Contains('*NumChildren = 2;')) {
            throw 'Unexpected display start sequence'
        }
        $text = $text.Substring(0,$begin) + @'
    *NumSources = 0;
    *NumChildren = 0;
    a->Started = TRUE;
    LogPrint("StartDevice: Adreno 735 WDDM 2.7 render-only NumSources=0 NumChildren=0 POST=untouched disable3d=%u\n",
             HwIsDisableHw3D() ? 1u : 0u);
'@ + "`n" + $text.Substring($end)
        $text = $text.Replace('    DispStop();', '').Replace('return dualLine && DispVblankIsr();', 'return FALSE;')
        $text = Set-MuyuRenderDdiBody $text 'TgSetPowerState' @'
    if (Uid == DISPLAY_ADAPTER_HW_ID && Ctx != NULL && ((A740_ADAPTER *)Ctx)->Started && HwReady()) {
        EngNotifyFState(Ps == PowerDeviceD0 ? 0u : 2u);
    }
    return STATUS_SUCCESS;
'@
        $text = Set-MuyuRenderDdiBody $text 'TgQueryChildRelations' @'
    if (Size && !Rel) return STATUS_INVALID_PARAMETER;
    if (Size) RtlZeroMemory(Rel, Size);
    return STATUS_SUCCESS;
'@
        $text = Set-MuyuRenderDdiBody $text 'TgIsSupportedVidPn' @'
    if (!A) return STATUS_INVALID_PARAMETER;
    A->IsVidPnSupported = (A->hDesiredVidPn == NULL);
    return STATUS_SUCCESS;
'@
        $text = Set-MuyuRenderDdiBody $text 'TgStopDeviceAndReleasePostDisplayOwnership' @'
    if (Info) RtlZeroMemory(Info, sizeof(*Info));
    return TgStopDevice(Ctx);
'@
        $text = Set-MuyuRenderDdiBody $text 'TgSystemDisplayWrite' '    return;'
        foreach ($name in 'QueryInterface','QueryChildStatus','QueryDeviceDescriptor','SystemDisplayEnable',
                          'RecommendFunctionalVidPn','RecommendVidPnTopology','RecommendMonitorModes',
                          'EnumVidPnCofuncModality','CommitVidPn','SetVidPnSourceAddress','SetVidPnSourceVisibility',
                          'UpdateActiveVidPnPresentPath','GetScanLine','QueryVidPnHWCapability','UpdateMonitorLinkInfo',
                          'DisplayDetectControl','QueryConnectionChange','GetMultiPlaneOverlayCaps','GetPostCompositionCaps',
                          'CheckMultiPlaneOverlaySupport3','SetVidPnSourceAddressWithMultiPlaneOverlay3') {
            $text = Set-MuyuRenderDdiBody $text "Tg$name" '    return STATUS_NOT_SUPPORTED;'
        }
        $text = $text -replace '(?m)^ +DispVsyncEnable(?:Source)?\([^\n]+;', '        return STATUS_NOT_SUPPORTED;'
        $text = $text -replace '(?m)^ +c->(?:SupportSmoothRotation|SupportDirectFlip|SupportMultiPlaneOverlay(?:ImmediateFlip)?|MaxOverlayPlanes|GammaRampCaps\.\w+|FlipCaps\.(?:FlipImmediateMmIo|FlipIndependent)|MaxQueued(?:MultiPlaneOverlay)?FlipOnVSync|MaxQueuedMultiPlaneOverlayFlipVSync|MemoryManagementCaps\.SectionBackedPrimary) = [^\n]+\n', ''
        $flipCap = 'c->FlipCaps.FlipOnVSyncMmIo = 1;'
        if ([regex]::Matches($text, 'c->FlipCaps\b').Count -ne 1 -or !$text.Contains($flipCap)) {
            throw 'WDDM 2.7 render initialization requires only the FlipOnVSyncMmIo bit on muyu'
        }
        $text = $text.Replace($flipCap, @'
c->FlipCaps.FlipOnVSyncMmIo = 1;
        LogPrint("QueryAdapterInfo render-only WDDM=0x%x FlipCaps=0x%x\n", c->WDDMVersion, c->FlipCaps.Value);
'@)
        $text = $text.Replace('c->MiscCaps.IndependentVidPnVSyncControl = 1u;', 'c->MiscCaps.IndependentVidPnVSyncControl = 0u;')
        $text = $text.Replace('d[0].Flags.DirectFlip = TRUE;', 'd[0].Flags.DirectFlip = FALSE;')
        if ($text -match 'Disp(Start|Stop|VblankIsr|VsyncEnable|QueryInterface|SetPowerState|GetPostInfo|System|Commit)|SupportDirectFlip = TRUE|Flags\.DirectFlip = TRUE|SupportMultiPlaneOverlay = TRUE' -or
            !$text.Contains('HwIsr(&queueDpc, dualLine)') -or !$text.Contains('c->MemoryManagementCaps.GpuMmuSupported = 1;') -or
            !$text.Contains('c->PresentationCaps.NoScreenToScreenBlt = 1;') -or !$text.Contains('st = EngStart(FenceDone, a);')) {
            throw 'Unexpected render-only DDI or GPU interrupt policy'
        }
    }
    if ($unit.Name -eq 'log.c') {
        $text = $text.Replace('\\??\\C:\\Users\\Public\\adreno732', '\\SystemRoot\\Temp\\adreno735')
    }
    if ($unit.Name -eq 'dp.c') {
        $core = '#include "dp_hw_core.c"'
        $end = $text.IndexOf($core)
        if ($end -lt 0 -or !$text.Contains('static VOID DpKernelIoOpen(') -or
            !$text.Contains('VOID DpRequestAltModeResync(VOID)')) {
            throw 'Unexpected DP host and kernel boundary'
        }
        $hostCode = $text.Substring(0, $end + $core.Length)
        $text = @'
#ifdef _KERNEL_MODE
#include "adreno740.h"
#include "dp.h"
#include "dp_hw_core.h"

VOID DpInitAndProbe(VOID) {}
VOID DpRequestAltModeResync(VOID) {}
VOID DpStop(VOID) {}
VOID DpStopVideoStream(VOID) {}
BOOLEAN DpIsConnected(VOID) { return FALSE; }
BOOLEAN DpGetEdid(PUCHAR buffer, ULONG length, PULONG written)
{
    if (written) *written = 0;
    return FALSE;
}
BOOLEAN DpGetPreferredTiming(A740_DP_TIMING *timing)
{
    if (timing) RtlZeroMemory(timing, sizeof(*timing));
    return FALSE;
}
ULONG DpGetSupportedTimings(A740_DP_TIMING *modes, ULONG count) { return 0; }
const A740_DP_STATE *DpGetState(VOID)
{
    static const A740_DP_STATE disconnected = {0};
    return &disconnected;
}
NTSTATUS DpPrepareVideoStream(const A740_DP_TIMING *timing) { return STATUS_NOT_SUPPORTED; }
NTSTATUS DpCommitSendVideo(VOID) { return STATUS_NOT_SUPPORTED; }
NTSTATUS DpStartVideoStream(const A740_DP_TIMING *timing) { return STATUS_NOT_SUPPORTED; }
NTSTATUS DpAudioConfigure(uint32_t rate, uint32_t channels, uint32_t bits, BOOLEAN enable)
{
    return STATUS_NOT_SUPPORTED;
}
int a740_dpu9_dp_setup_pipeline(const A740_DP_HW_IO *io, const A740_DP_TIMING *timing,
                               uint32_t address, uint32_t stride) { return -1; }
void a740_dpu9_dp_flip_dual(const A740_DP_HW_IO *io, uint32_t address, uint32_t stride,
                            uint32_t width, int dual) {}
void a740_dpu9_dp_disable(const A740_DP_HW_IO *io) {}
#else
'@ + "`n" + $hostCode + "`n#endif`n"
    }
    if ($unit.Name -eq 'disp.c') {
        $text = $text.Replace("`r`n","`n")
        $begin = $text.IndexOf('static uint32_t DispMdpIoRd32(')
        $end = $text.IndexOf('static VOID DispDpResetCloneSwapState(VOID)', $begin)
        if ($begin -lt 0 -or $end -le $begin -or !$text.Substring($begin,$end-$begin).Contains('DispDpMakeMdpIo(')) {
            throw 'Unexpected DP display callbacks'
        }
        $text = $text.Substring(0,$begin) + @'
static VOID DispDpMakeMdpIo(A740_DP_HW_IO *io)
{
    RtlZeroMemory(io, sizeof(*io));
}

'@ + "`n" + $text.Substring($end)
        foreach ($anchor in 'static volatile UCHAR          *g_VbifRtVa = NULL;', 'PHYSICAL_ADDRESS vbifPa;', 'if (g_VbifRtVa != NULL)') {
            $start = $text.IndexOf($anchor)
            if ($start -lt 0) { throw "Missing DP-only VBIF code at $anchor" }
            $begin = $text.LastIndexOf('#ifdef ADRENO_TARGET_UKE', $start)
            $end = $text.IndexOf('#endif', $start)
            if ($begin -lt 0 -or $end -lt 0 -or $end - $begin -gt 350) { throw 'Unexpected VBIF block' }
            $text = $text.Remove($begin, $end + 6 - $begin)
        }
        $text = $text.Replace('MmioR32(g_MdpVa,', 'MuyuMdpRead(g_MdpVa,').Replace('MmioW32(g_MdpVa,', 'MuyuMdpWrite(g_MdpVa,')
        $text = $text.Replace('MmioR32(mdp,', 'MuyuMdpRead(mdp,').Replace('MmioW32(mdp,', 'MuyuMdpWrite(mdp,')
        $anchor = 'static BOOLEAN IsG116GateOpen(volatile UCHAR *Cc, BOOLEAN RequireEsc0)'
        if (!$text.Contains($anchor) -or $text -match 'g_VbifRtVa|DispMdpIo(?:Rd|Wr)32|Mmio[RW]32\(\s*(?:g_MdpVa|mdp)\s*,' -or
            !$text.Contains('MuyuMdpRead(mdp, mdp_off)') -or !$text.Contains('MuyuMdpWrite(mdp, mdp_off, val)')) {
            throw 'Unexpected MDP access path'
        }
        $text = $text.Replace($anchor, @'
_Static_assert(DPU9_MPO_LM1_OFF + DPU9_MPO_LM_STAGE0_BASE +
    (DPU9_MPO_MAX_PLANES - 1u) * DPU9_MPO_LM_STAGE_STRIDE + DPU9_MPO_LM_BLEND_ALPHA +
    sizeof(ULONG) <= MDP_SIZE, "LM1 blend registers outside MDP");

static __inline ULONG MuyuMdpRead(volatile UCHAR *base, ULONG offset)
{
    return base && MuyuMdpOffsetValid(offset) ? MmioR32(base, offset) : 0u;
}

static __inline VOID MuyuMdpWrite(volatile UCHAR *base, ULONG offset, ULONG value)
{
    if (base && MuyuMdpOffsetValid(offset)) MmioW32(base, offset, value);
}

'@ + "`n" + $anchor)
        $begin = $text.IndexOf('/* Mainline sm8550.dtsi: mdss@ae00000')
        $end = $text.IndexOf('#ifndef ADRENO_TARGET_UKE', $begin)
        if ($begin -lt 0 -or $end -le $begin -or !$text.Substring($begin,$end-$begin).Contains('static BOOLEAN DispSetupMdssSmmuBypass(VOID)')) {
            throw 'Unexpected display SMMU setup function'
        }
        $text = $text.Substring(0,$begin) + @'
static BOOLEAN DispSetupMdssSmmuBypass(VOID)
{
    LogPrint("disp: retaining firmware scanout and SMMU routes\n");
    return FALSE;
}

'@ + "`n" + $text.Substring($end)
        $begin = $text.IndexOf('    if (g_PostInfo.Width == 0 || g_PostInfo.Height == 0) {')
        $end = $text.IndexOf('    g_PostInfo.TargetId = 0;', $begin)
        if ($begin -lt 0 -or $end -le $begin) { throw 'Missing display ownership checks' }
        $text = $text.Substring(0,$begin) + @'
    if (!g_DispDxgk.DxgkCbAcquirePostDisplayOwnership || !NT_SUCCESS(st) ||
        g_PostInfo.Width != SHENG_FB_WIDTH || g_PostInfo.Height != SHENG_FB_HEIGHT ||
        g_PostInfo.PhysicAddress.QuadPart != (LONGLONG)SHENG_FB_PA_DEFAULT ||
        g_PostInfo.Pitch < SHENG_FB_PITCH || (g_PostInfo.Pitch & 3u) ||
        g_PostInfo.Pitch > 0x02B00000u / SHENG_FB_HEIGHT) {
        LogPrint("disp: invalid firmware framebuffer handoff\n");
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (g_PostInfo.ColorFormat == D3DDDIFMT_UNKNOWN) g_PostInfo.ColorFormat = D3DDDIFMT_X8R8G8B8;
'@ + "`n" + $text.Substring($end)
        $text = $text.Replace('    DpInitAndProbe();', '    LogPrint("disp: external DP probe disabled on muyu\n");')
        if ($text.Contains('g_MdssSmmuActive = TRUE') -or $text.Contains('MmMapIoSpaceEx(smmuPa') -or
            $text.Contains('DpInitAndProbe();') -or !$text.Contains('invalid firmware framebuffer handoff')) {
            throw 'Unexpected display handoff code'
        }
        $begin = $text.IndexOf('    static const struct { UINT w; UINT h; } kScaledInternal[] = {')
        $end = $text.IndexOf('    UINT modeW[32], modeH[32], modeStride[32];')
        if ($begin -lt 0 -or $end -le $begin -or !$text.Substring($begin,$end-$begin).Contains('{ 2560u, 1600u }')) {
            throw 'Unexpected internal source modes'
        }
        $text = $text.Remove($begin, $end - $begin)
        $begin = $text.IndexOf('    if (TargetMask == (1u << 1) && FilterW > 0u && FilterH > 0u) {')
        $end = $text.IndexOf('        if ((TargetMask & 2u) != 0u) {')
        if ($begin -lt 0 -or $end -le $begin -or !$text.Substring($begin,$end-$begin).Contains('kScaledInternal[si]')) {
            throw 'Unexpected source mode selection'
        }
        $text = $text.Substring(0,$begin) + @'
    _Static_assert(SHENG_FB_WIDTH == 3200u && SHENG_FB_HEIGHT == 2136u, "Unexpected muyu panel");
    if ((TargetMask & 1u) != 0u) {
        static volatile LONG loggedNative;
        APPEND_SRC_MODE(panelW, panelH, panelStride);
        if (InterlockedCompareExchange(&loggedNative, 1, 0) == 0) {
            LogPrint("disp: muyu native-only src=%u mask=%u rot=%u %ux%u stride=%u\n",
                     SrcId, TargetMask, (UINT)PathRot, panelW, panelH, panelStride);
        }
    } else if (TargetMask == (1u << 1) && FilterW > 0u && FilterH > 0u) {
        APPEND_SRC_MODE(FilterW, FilterH, FilterW * 4u);
    } else {
'@ + "`n" + $text.Substring($end)
        $anchor = '    for (UINT srcId = 0u; srcId < 2u; srcId++) {'
        $text = $text.Replace($anchor, $anchor + @'

        if ((srcTgtMask[srcId] & 1u) && hasPinnedSrc[srcId] &&
            (pinnedSrcW[srcId] != SHENG_FB_WIDTH || pinnedSrcH[srcId] != SHENG_FB_HEIGHT)) {
            static volatile LONG loggedMismatch;
            if (InterlockedCompareExchange(&loggedMismatch, 1, 0) == 0) {
                LogPrint("disp: muyu reject pinned src=%u %ux%u rot=%u pivot=%u\n",
                         srcId, pinnedSrcW[srcId], pinnedSrcH[srcId], (UINT)srcRot[srcId], (UINT)A->EnumPivotType);
            }
            return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
        }
'@)
        $begin = $text.IndexOf('                if (!isDedicatedDp) {')
        $end = $text.IndexOf('                    p.ContentTransformation.ScalingSupport.Centered = 1;')
        if ($begin -lt 0 -or $end -le $begin) { throw 'Unexpected VidPN scaling support' }
        $text = $text.Substring(0,$begin) + "                if (path->VidPnTargetId == 1u && !isDedicatedDp) {`n" + $text.Substring($end)
        $begin = $text.IndexOf('    path->ContentTransformation.ScalingSupport.Identity = 1u;')
        $end = $text.IndexOf('    path->ContentTransformation.Rotation = PinIdentity ?')
        if ($begin -lt 0 -or $end -le $begin -or !$text.Substring($begin,$end-$begin).Contains('if (TgtId == 0u)')) {
            throw 'Unexpected topology scaling support'
        }
        $text = $text.Substring(0,$begin) + "    path->ContentTransformation.ScalingSupport.Identity = 1u;`n" + $text.Substring($end)
        $anchor = '    if (hasTgt0 && a740_rot_is_pinned(tgt0Rot)) {'
        $text = $text.Replace($anchor, @'
    if (hasTgt0 && (UINT)tgt0Src < 2u && !A->Flags.PathPowerTransition && !A->Flags.PathPoweredOff &&
        srcW[tgt0Src] && srcH[tgt0Src] &&
        (srcW[tgt0Src] != SHENG_FB_WIDTH || srcH[tgt0Src] != SHENG_FB_HEIGHT)) {
        LogPrint("disp: muyu non-native commit src=%ld %ux%u hz=%u rot=%u\n",
                 tgt0Src, srcW[tgt0Src], srcH[tgt0Src], hz, tgt0Rot);
    }
'@ + "`n" + $anchor)
        if ($text.Contains('kScaledInternal') -or !$text.Contains('muyu reject pinned') -or
            !$text.Contains('muyu non-native commit') -or $text.Contains('path->ContentTransformation.ScalingSupport.Centered')) {
            throw 'Unexpected muyu native mode policy'
        }
        $anchor = '        edid[54] = 0xE0; edid[55] = 0xAA;'
        if (!$text.Contains($anchor)) { throw 'Missing native 60 Hz EDID timing' }
        $text = $text.Replace($anchor, "        RtlFillMemory(&edid[38], 16u, 0x01);`n" + $anchor)
        $text = $text.Replace('edid[8]  = 0x61; edid[9]  = 0xA9;', 'edid[8]  = 0x36; edid[9]  = 0xB9;')
        $text = $text.Replace('edid[10] = 0x00; edid[11] = 0x67;', 'edid[10] = 0x81; edid[11] = 0x00;')
        $text = $text.Replace('edid[66] = 0xED; edid[67] = 0x9E;', 'edid[66] = 0xEF; edid[67] = 0xA3;')
        $text = $text.Replace('"Xiaomi Pad 7\n", 13', '"muyu O81\n    ", 13')
        $text = $text.Replace('\\DosDevices\\UkeBacklight', '\\DosDevices\\MuyuBacklight')
        if (!$text.Contains('edid[10] = 0x81; edid[11] = 0x00;') -or !$text.Contains('edid[66] = 0xEF; edid[67] = 0xA3;')) {
            throw 'Unexpected EDID format'
        }
    }
    [IO.File]::WriteAllText("$source\$($unit.Name)", $text)
}
[IO.File]::WriteAllText("$source\muyu_render.c", @'
#include "adreno740.h"

VOID DispScanoutLock(VOID) {}
VOID DispScanoutUnlock(VOID) {}
VOID DispScanoutWork(VOID) {}
VOID DispAllocDestroyed(A740_ALLOCATION *allocation) {}
VOID DispLogMpoState(VOID) {}
VOID DispPresentRects(A740_ALLOCATION *dst, const UCHAR *pixels, const RECT *rects, ULONG count) {}
UINT DispGetSourceRefreshHz(UINT sourceId) { return 0u; }
VOID DispWaitBoNotScanning(A740_BO *buffer, ULONG timeout, BOOLEAN skip) {}
BOOLEAN DispIsOwnerAsidScanning(USHORT asid) { return FALSE; }
BOOLEAN DispMdssSmmuStage1Active(VOID) { return FALSE; }
VOID DispMdssUnmapIova(ULONG iova) {}
BOOLEAN DispNeedsContiguousScanout(SIZE_T size, BOOLEAN hint, BOOLEAN seen, BOOLEAN critical) { return FALSE; }
BOOLEAN DispNeedsWcScanout(SIZE_T size, BOOLEAN hint, BOOLEAN seen, BOOLEAN critical) { return FALSE; }
'@)
$headers = "$Wdk\Include\$version\km"
$flags = @('--target=aarch64-pc-windows-msvc','/nologo','/c','/kernel','/std:c11','/GS','/Gy','/Zl','/O2','/guard:cf',
    '/D_ARM64_=1','/DARM64=1','/DWINNT=1','/D_KERNEL_MODE','/D_WIN32_WINNT=0x0A00','/DNTDDI_VERSION=0x0A00000F',
    '/DADRENO_TARGET_UKE=1','/DPOOL_ZERO_DOWN_LEVEL_SUPPORT=1','/D_NO_CRT_STDIO_INLINE',
    "/I$source","/I$output\source","/imsvc$headers","/imsvc$headers\crt",
    "/imsvc$Wdk\Include\$version\shared","/imsvc$Sdk\Include\$version\shared","/imsvc$Sdk\Include\$version\ucrt",'-Wno-invalid-token-paste')
$objects = foreach ($unit in 'a740_sched','ddi','muyu_render','eng','hw','log','msm') {
    & "$LlvmBin\clang-cl.exe" @flags "/Fo$output\$unit.obj" "$source\$unit.c" | Out-Host
    if ($LASTEXITCODE) { throw "Compilation failed for $unit" }
    "$output\$unit.obj"
}
& "$LlvmBin\clang.exe" --target=aarch64-pc-windows-msvc -c "$source\smc_arm64.S" -o "$output\smc_arm64.obj"
if ($LASTEXITCODE) { throw 'ARM64 SMCCC assembly failed' }
& "$Sdk\bin\$version\x64\rc.exe" /nologo /fo "$output\adreno735.res" "$source\adreno732.rc"
if ($LASTEXITCODE) { throw 'Resource compilation failed' }
$libraries = foreach ($name in 'ntoskrnl','hal','libcntpr','bufferoverflowfastfailk','ntstrsafe','displib','wdm') {
    "$Wdk\Lib\$version\km\arm64\$name.lib"
}
& $toolchain.Linker /nologo /wx /machine:arm64 /driver /subsystem:native,10.00 /entry:GsDriverEntry /nodefaultlib `
    /release /opt:ref /opt:icf /integritycheck /guard:cf /dynamicbase /nxcompat "/out:$output\Adreno735.sys" `
    @objects "$output\smc_arm64.obj" "$output\adreno735.res" @libraries
if ($LASTEXITCODE) { throw 'Adreno735.sys link failed' }
$metadata = (Get-Item -LiteralPath "$output\Adreno735.sys").VersionInfo
if ($metadata.FileVersion -ne $driverVersion -or $metadata.ProductVersion -ne $driverVersion -or
    $metadata.FileDescription -notlike '*Render-Only*') {
    throw 'Unexpected Adreno735 resource version or driver description'
}
$imageText = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes("$output\Adreno735.sys"))
if (!$imageText.Contains('render-only NumSources=0 NumChildren=0 POST=untouched') -or
    $imageText -match 'AcquirePostDisplayOwnership|disp: DPU9|disp: QueryDeviceDescriptor|disp: started |disp: CommitVidPn') {
    throw 'Expected a render-only Adreno735.sys without a display backend'
}
Get-FileHash "$output\Adreno735.sys"

if ($Zig) {
    $probe = "$PSScriptRoot\..\Resources\Drivers\muyu-gpu\check.c"
    $shaders = (New-Item -ItemType Directory -Force "$output\source\shaders").FullName
    foreach ($stage in 'vs','ps') {
        & "$Sdk\bin\$version\x64\fxc.exe" /nologo /WX /Ges /O3 /T "${stage}_5_0" /E $stage `
            /Vn "triangle_$stage" /Fh "$shaders\triangle_$stage.h" "$PSScriptRoot\..\Resources\Drivers\muyu-gpu\triangle.hlsl"
        if ($LASTEXITCODE) { throw "GPU diagnostic shader compilation failed for $stage" }
    }
    & $Zig cc -target aarch64-windows-gnu -O2 -s -Wall -Werror "-I$shaders" $probe -luser32 -lgdi32 -lcfgmgr32 -ladvapi32 -o "$output\muyu-gpu.exe"
    if ($LASTEXITCODE) { throw 'GPU diagnostic build failed' }
    & $Zig cc -target x86_64-windows-gnu -O2 -s -Wall -Werror -DMUYU_HOST_CONTROL "-I$shaders" $probe -luser32 -o "$output\control.exe"
    if ($LASTEXITCODE) { throw 'GPU software control build failed' }
    & "$output\control.exe"
    if ($LASTEXITCODE) { throw 'GPU software control failed' }
    $suite = (New-Item -ItemType Directory -Force "$output\source\tests").FullName
    foreach ($test in Get-ChildItem "$Reference\tests\test_*_host.c") {
        $text = [IO.File]::ReadAllText($test.FullName)
        $extra = @()
        switch -Regex ($test.Name) {
            'disp_mpo' {
                $extra += "$source\disp_mpo.c"
                $mock = '    MOCK_MDP *m = (MOCK_MDP *)ctx;'
                if ([regex]::Matches($text, [regex]::Escape($mock)).Count -ne 2) { throw 'Unexpected MPO MMIO mocks' }
                $text = "#include `"../mdp_scanout.h`"`nstatic uint32_t maxMdpOffset;`n" + $text
                $text = $text.Replace($mock, $mock + @'

    CHECK(MuyuMdpOffsetValid(off));
    if (off > maxMdpOffset) maxMdpOffset = off;
'@)
                $text = $text.Replace('    if (g_Fail == 0) {', @'
    printf("muyu MDP highest tested DWORD offset 0x%X, map length 0x%X\n", maxMdpOffset, MDP_SIZE);
    CHECK(maxMdpOffset == 0x4506Cu);
    CHECK(MuyuMdpOffsetValid(MDP_SIZE - 4u));
    CHECK(!MuyuMdpOffsetValid(MDP_SIZE - 1u));
    CHECK(!MuyuMdpOffsetValid(MDP_SIZE));
    CHECK(!MuyuMdpOffsetValid(0xFFFFFFFCu));
    if (g_Fail == 0) {
'@)
                $split = $text.IndexOf('static void test_per_pipe_partial_geometry_update(void)')
                if ($split -lt 0) { throw 'Unexpected MPO test' }
                $end = $text.IndexOf("`n}", $split)
                if ($end -le $split) { throw 'Missing MPO test boundary' }
                $text = $text.Substring(0,$split) + $text.Substring($split,$end-$split).Replace('DMA0','DMA1') + $text.Substring($end)
            }
            'dp_linux' { $extra += "$source\dp.c" }
            'mainline_perf|wave2' { $extra += "$source\a740_sched.c" }
        }
        [IO.File]::WriteAllText("$suite\$($test.Name)", $text)
        $binary = "$suite\$($test.BaseName).exe"
        & $Zig cc -O1 -DADRENO_TARGET_UKE=1 "-I$source" "-I$output\source" "$suite\$($test.Name)" @extra -o $binary
        if ($LASTEXITCODE) { throw "Host test compilation failed for $test" }
        & $binary | Set-Content "$suite\$($test.BaseName).log"
        if ($LASTEXITCODE) { throw "Host test failed for $test" }
        Write-Output "PASS $($test.Name)"
    }
}

if ($UserDrivers) {
    $userPath = (Resolve-Path -LiteralPath $UserDrivers).Path
    $catalog = "$userPath\adreno732.cat"
    if ((Get-FileHash -LiteralPath $catalog).Hash -ne 'C59DACB628ADD98786911DA7BBD4727E45F2D79197767086B2027DB285F977A7') {
        throw 'Expected the 20261211132701 UKE GPU release catalog'
    }
    $members = @(Get-ChildItem "$userPath\*.dll","$userPath\*.json" -File)
    if ($members.Count -ne 10) { throw 'Expected eight DLLs and two ICD files' }
    Test-MuyuCatalog $catalog '08299FF59EE233FA166F4922993D43239325B032' $members
    $package = (New-Item -ItemType Directory -Path "$output\manual\Adreno735" -Force).FullName
    Copy-Item -LiteralPath "$output\Adreno735.sys" -Destination $package
    Copy-Item "$blobs\*" -Destination $package
    foreach ($file in $members) {
        if ($file.Extension -eq '.dll') {
            Copy-Item -LiteralPath $file.FullName -Destination $package
        } else {
            $icd = Get-Content -LiteralPath $file.FullName -Raw | ConvertFrom-Json
            $library = [IO.Path]::GetFileName($icd.ICD.library_path)
            if ($library -notin $members.Name) { throw "Missing Vulkan ICD $library" }
            $icd.ICD.library_path = ".\$library"
            [IO.File]::WriteAllText("$package\$($file.Name)", ($icd | ConvertTo-Json -Depth 4))
        }
    }
    $inf = [IO.File]::ReadAllText("$Reference\Adreno732.inf").Replace("`r`n","`n")
    $driverVer = [regex]::Matches($inf, '(?im)^[ \t]*DriverVer[ \t]*=[^\n]*$')
    if ($driverVer.Count -ne 1 -or $driverVer[0].Value -cne 'DriverVer   = 12/12/2026,2.18.4.3') {
        throw 'Unexpected upstream GPU INF DriverVer'
    }
    $inf = $inf.Replace($driverVer[0].Value, "DriverVer   = 12/13/2026,$driverVersion")
    $inf = $inf.Replace("`n%Desc%=Adreno732_Inst,ACPI\UKE0732", '').Replace('QCOM0732','MYUG0735')
    $inf = $inf.Replace('Adreno732','Adreno735').Replace('Adreno 732','Adreno 735').Replace('A732.','A735.')
    $inf = $inf.Replace('Provider="Uke"', 'Provider="muyu development"')
    $inf = $inf.Replace('Adreno735_Kmd=12', "Adreno735_Kmd=12`nFirmware=12,adreno735")
    $inf = $inf.Replace('CopyFiles=Adreno735_Kmd,', 'CopyFiles=Adreno735_Kmd,Firmware,')
    $names = @(Get-ChildItem -LiteralPath $blobs -File | Sort-Object Name | Select-Object -ExpandProperty Name)
    if ($names.Count -ne 3) { throw 'Unexpected firmware set' }
    $inf = $inf.Replace('[SourceDisksFiles]', "[SourceDisksFiles]`n" + (($names | ForEach-Object { "$_=1" }) -join "`n"))
    $inf = $inf.Replace('[Adreno735_Kmd]', "[Firmware]`n" + ($names -join "`n") + "`n`n[Adreno735_Kmd]")
    $inf = $inf.Replace('ServiceBinary=%12%\Adreno735.sys', @'
ServiceBinary=%12%\Adreno735.sys
AddReg=MuyuParams

[MuyuParams]
HKR,Parameters,DisableHw3D,0x00010001,1
HKR,Parameters,TryHw3DOnce,0x00010001,1
'@)
    if (($inf -split 'ACPI\\').Count -ne 2 -or !$inf.Contains('ACPI\MYUG0735') -or !$inf.Contains('TryHw3DOnce')) {
        throw 'Unexpected display INF'
    }
    [IO.File]::WriteAllText("$package\Adreno735.inf", ($inf -replace '\r?\n', "`r`n"), [Text.Encoding]::ASCII)
    if ($SignThumbprint) { New-MuyuDriverCatalog $package $SignThumbprint $Wdk $Sdk }
}
