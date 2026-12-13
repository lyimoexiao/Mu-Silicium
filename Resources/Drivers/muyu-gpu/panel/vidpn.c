#include "panel.h"

static void Signal(D3DKMDT_VIDEO_SIGNAL_INFO *signal)
{
    RtlZeroMemory(signal, sizeof(*signal));
    signal->VideoStandard = D3DKMDT_VSS_OTHER;
    signal->ActiveSize.cx = WidthPx;
    signal->ActiveSize.cy = HeightPx;
    signal->TotalSize = signal->ActiveSize;
    signal->ScanLineOrdering = D3DDDI_VSSLO_PROGRESSIVE;
    signal->PixelRate = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    signal->HSyncFreq.Numerator = signal->HSyncFreq.Denominator = D3DKMDT_FREQUENCY_NOTSPECIFIED;
    signal->VSyncFreq = signal->HSyncFreq;
}

NTSTATUS APIENTRY PanelMonitor(HANDLE adapter, const DXGKARG_RECOMMENDMONITORMODES *args)
{
    const DXGK_MONITORSOURCEMODESET_INTERFACE *ops = args->pMonitorSourceModeSetInterface;
    D3DKMDT_MONITOR_SOURCE_MODE *mode = NULL;
    if (args->VideoPresentTargetId || !ops) return STATUS_INVALID_PARAMETER;
    NTSTATUS status = ops->pfnCreateNewModeInfo(args->hMonitorSourceModeSet, &mode);
    if (!NT_SUCCESS(status)) return status;
    Signal(&mode->VideoSignalInfo);
    mode->ColorBasis = D3DKMDT_CB_SRGB;
    mode->ColorCoeffDynamicRanges.FirstChannel = 8;
    mode->ColorCoeffDynamicRanges.SecondChannel = 8;
    mode->ColorCoeffDynamicRanges.ThirdChannel = 8;
    mode->ColorCoeffDynamicRanges.FourthChannel = 0;
    mode->Origin = D3DKMDT_MCO_DRIVER;
    mode->Preference = D3DKMDT_MP_PREFERRED;
    status = ops->pfnAddMode(args->hMonitorSourceModeSet, mode);
    if (!NT_SUCCESS(status)) ops->pfnReleaseModeInfo(args->hMonitorSourceModeSet, mode);
    return status == STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET ? STATUS_SUCCESS : status;
}

static BOOLEAN SourceValid(const D3DKMDT_VIDPN_SOURCE_MODE *mode)
{
    return mode->Type == D3DKMDT_RMT_GRAPHICS &&
        mode->Format.Graphics.PrimSurfSize.cx == WidthPx &&
        mode->Format.Graphics.PrimSurfSize.cy == HeightPx &&
        mode->Format.Graphics.VisibleRegionSize.cx == WidthPx &&
        mode->Format.Graphics.VisibleRegionSize.cy == HeightPx &&
        mode->Format.Graphics.Stride == PitchBytes &&
        (mode->Format.Graphics.PixelFormat == D3DDDIFMT_A8R8G8B8 ||
         mode->Format.Graphics.PixelFormat == D3DDDIFMT_X8R8G8B8) &&
        mode->Format.Graphics.PixelValueAccessMode == D3DKMDT_PVAM_DIRECT;
}

typedef enum { Inspect, Populate, RequirePinned } MODE_ACTION;

static NTSTATUS SourceModes(const DXGK_VIDPN_INTERFACE *api, D3DKMDT_HVIDPN vidpn, MODE_ACTION action)
{
    D3DKMDT_HVIDPNSOURCEMODESET set = NULL;
    const DXGK_VIDPNSOURCEMODESET_INTERFACE *ops = NULL;
    const D3DKMDT_VIDPN_SOURCE_MODE *pinned = NULL;
    NTSTATUS status = api->pfnAcquireSourceModeSet(vidpn, 0, &set, &ops);
    if (!NT_SUCCESS(status)) return status;
    status = ops->pfnAcquirePinnedModeInfo(set, &pinned);
    if (pinned && NT_SUCCESS(status)) {
        status = SourceValid(pinned) ? STATUS_SUCCESS : STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
        ops->pfnReleaseModeInfo(set, pinned);
    }
    api->pfnReleaseSourceModeSet(vidpn, set);
    if (!NT_SUCCESS(status) || pinned) return status;
    if (action == RequirePinned) return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    if (action == Inspect) return STATUS_SUCCESS;
    status = api->pfnCreateNewSourceModeSet(vidpn, 0, &set, &ops);
    if (!NT_SUCCESS(status)) return status;
    D3DKMDT_VIDPN_SOURCE_MODE *mode = NULL;
    status = ops->pfnCreateNewModeInfo(set, &mode);
    if (NT_SUCCESS(status)) {
        mode->Type = D3DKMDT_RMT_GRAPHICS;
        mode->Format.Graphics.PrimSurfSize.cx = WidthPx;
        mode->Format.Graphics.PrimSurfSize.cy = HeightPx;
        mode->Format.Graphics.VisibleRegionSize = mode->Format.Graphics.PrimSurfSize;
        mode->Format.Graphics.Stride = PitchBytes;
        mode->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
        mode->Format.Graphics.ColorBasis = D3DKMDT_CB_SRGB;
        mode->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
        status = ops->pfnAddMode(set, mode);
        if (!NT_SUCCESS(status)) ops->pfnReleaseModeInfo(set, mode);
        else status = api->pfnAssignSourceModeSet(vidpn, 0, set);
    }
    if (!NT_SUCCESS(status)) api->pfnReleaseSourceModeSet(vidpn, set);
    return status;
}

static NTSTATUS TargetModes(const DXGK_VIDPN_INTERFACE *api, D3DKMDT_HVIDPN vidpn, MODE_ACTION action)
{
    D3DKMDT_HVIDPNTARGETMODESET set = NULL;
    const DXGK_VIDPNTARGETMODESET_INTERFACE *ops = NULL;
    const D3DKMDT_VIDPN_TARGET_MODE *pinned = NULL;
    NTSTATUS status = api->pfnAcquireTargetModeSet(vidpn, 0, &set, &ops);
    if (!NT_SUCCESS(status)) return status;
    status = ops->pfnAcquirePinnedModeInfo(set, &pinned);
    if (pinned && NT_SUCCESS(status)) {
        const D3DKMDT_VIDEO_SIGNAL_INFO *signal = &pinned->VideoSignalInfo;
        status = signal->ActiveSize.cx == WidthPx && signal->ActiveSize.cy == HeightPx &&
            signal->ScanLineOrdering == D3DDDI_VSSLO_PROGRESSIVE ?
            STATUS_SUCCESS : STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET_MODE;
        ops->pfnReleaseModeInfo(set, pinned);
    }
    api->pfnReleaseTargetModeSet(vidpn, set);
    if (!NT_SUCCESS(status) || pinned) return status;
    if (action == RequirePinned) return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET_MODE;
    if (action == Inspect) return STATUS_SUCCESS;
    status = api->pfnCreateNewTargetModeSet(vidpn, 0, &set, &ops);
    if (!NT_SUCCESS(status)) return status;
    D3DKMDT_VIDPN_TARGET_MODE *mode = NULL;
    status = ops->pfnCreateNewModeInfo(set, &mode);
    if (NT_SUCCESS(status)) {
        Signal(&mode->VideoSignalInfo);
        mode->Preference = D3DKMDT_MP_PREFERRED;
        status = ops->pfnAddMode(set, mode);
        if (!NT_SUCCESS(status)) ops->pfnReleaseModeInfo(set, mode);
        else status = api->pfnAssignTargetModeSet(vidpn, 0, set);
    }
    if (!NT_SUCCESS(status)) api->pfnReleaseTargetModeSet(vidpn, set);
    return status;
}

static BOOLEAN PathValid(const D3DKMDT_VIDPN_PRESENT_PATH *path, BOOLEAN constrained)
{
    UINT rotation = path->ContentTransformation.Rotation;
    UINT scaling = path->ContentTransformation.Scaling;
    return !path->VidPnSourceId && !path->VidPnTargetId &&
        (rotation == D3DKMDT_VPPR_IDENTITY || rotation == D3DKMDT_VPPR_NOTSPECIFIED ||
         (constrained && rotation == D3DKMDT_VPPR_UNPINNED)) &&
        (scaling == D3DKMDT_VPPS_IDENTITY || scaling == D3DKMDT_VPPS_NOTSPECIFIED ||
         (constrained && scaling == D3DKMDT_VPPS_UNPINNED));
}

static NTSTATUS Topology(PANEL *panel, D3DKMDT_HVIDPN vidpn, MODE_ACTION action,
                         const DXGKARG_ENUMVIDPNCOFUNCMODALITY *args, BOOLEAN *connected)
{
    const DXGK_VIDPN_INTERFACE *api = NULL;
    D3DKMDT_HVIDPNTOPOLOGY topo = NULL;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *ops = NULL;
    const D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
    SIZE_T count = 0;
    *connected = FALSE;
    if (!vidpn) return STATUS_GRAPHICS_INVALID_VIDPN;
    NTSTATUS status = panel->dx.DxgkCbQueryVidPnInterface(vidpn, DXGK_VIDPN_INTERFACE_VERSION_V1, &api);
    if (!NT_SUCCESS(status)) return status;
    status = api->pfnGetTopology(vidpn, &topo, &ops);
    if (!NT_SUCCESS(status)) return status;
    status = ops->pfnGetNumPaths(topo, &count);
    if (!NT_SUCCESS(status) || !count) return status;
    if (count != 1) return STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;
    status = ops->pfnAcquireFirstPathInfo(topo, &path);
    if (!NT_SUCCESS(status)) return status;
    if (!path) return STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY;
    if (!PathValid(path, action != RequirePinned)) {
        status = STATUS_GRAPHICS_INVALID_VIDPN_PRESENT_PATH;
    } else {
        status = SourceModes(api, vidpn, args && args->EnumPivotType == D3DKMDT_EPT_VIDPNSOURCE ?
                             Inspect : action);
        if (NT_SUCCESS(status))
            status = TargetModes(api, vidpn, args && args->EnumPivotType == D3DKMDT_EPT_VIDPNTARGET ?
                                 Inspect : action);
        if (NT_SUCCESS(status) && args) {
            D3DKMDT_VIDPN_PRESENT_PATH updated = *path;
            BOOLEAN changed = FALSE;
            if (args->EnumPivotType != D3DKMDT_EPT_SCALING &&
                path->ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED) {
                RtlZeroMemory(&updated.ContentTransformation.ScalingSupport,
                              sizeof(updated.ContentTransformation.ScalingSupport));
                updated.ContentTransformation.ScalingSupport.Identity = 1;
                changed = TRUE;
            }
            if (args->EnumPivotType != D3DKMDT_EPT_ROTATION &&
                path->ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED) {
                RtlZeroMemory(&updated.ContentTransformation.RotationSupport,
                              sizeof(updated.ContentTransformation.RotationSupport));
                updated.ContentTransformation.RotationSupport.Identity = 1;
                changed = TRUE;
            }
            if (changed) status = ops->pfnUpdatePathSupportInfo(topo, &updated);
        }
    }
    ops->pfnReleasePathInfo(topo, path);
    *connected = NT_SUCCESS(status);
    return status;
}

NTSTATUS APIENTRY Supported(HANDLE adapter, DXGKARG_ISSUPPORTEDVIDPN *args)
{
    BOOLEAN connected;
    NTSTATUS status = args->hDesiredVidPn ?
        Topology(adapter, args->hDesiredVidPn, Inspect, NULL, &connected) : STATUS_SUCCESS;
    args->IsVidPnSupported = NT_SUCCESS(status);
    if (status == STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY ||
        status == STATUS_GRAPHICS_INVALID_VIDPN_PRESENT_PATH ||
        status == STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE ||
        status == STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_TARGET_MODE) return STATUS_SUCCESS;
    return status;
}

NTSTATUS APIENTRY Enumerate(HANDLE adapter, const DXGKARG_ENUMVIDPNCOFUNCMODALITY *args)
{
    BOOLEAN connected;
    NTSTATUS status = Topology(adapter, args->hConstrainingVidPn, Populate, args, &connected);
    Report(adapter, L"Enumerate", status);
    return status;
}

NTSTATUS APIENTRY Commit(HANDLE adapter, const DXGKARG_COMMITVIDPN *args)
{
    PANEL *panel = adapter;
    BOOLEAN connected = FALSE;
    if (args->AffectedVidPnSourceId && args->AffectedVidPnSourceId != D3DDDI_ID_ALL)
        return STATUS_INVALID_PARAMETER;
    NTSTATUS status = args->Flags.PathPoweredOff ? STATUS_SUCCESS :
        Topology(panel, args->hFunctionalVidPn, RequirePinned, NULL, &connected);
    if (NT_SUCCESS(status)) InterlockedExchange(&panel->committed, connected);
    Report(panel, L"Commit", status);
    Report(panel, L"Active", panel->committed);
    return status;
}

NTSTATUS APIENTRY Update(HANDLE adapter, const DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *args)
{
    return PathValid(&args->VidPnPresentPathInfo, FALSE) ?
        STATUS_SUCCESS : STATUS_GRAPHICS_INVALID_VIDPN_PRESENT_PATH;
}
