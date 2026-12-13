#include "panel.h"
#include "handoff.h"
#include "edid.h"
#include <aux_klib.h>

enum {
    DtsHalfWidth = 0x640,
    DtsHeight = 0x858,
    DtsHFront = 0x71,
    DtsHBack = 0x10,
    DtsHPulse = 0x10,
    DtsVFront = 0x1A,
    DtsVBack = 0x92,
    DtsVPulse = 0x02,
    DtsHTotal = DtsHalfWidth + DtsHFront + DtsHBack + DtsHPulse,
    DtsVTotal = DtsHeight + DtsVFront + DtsVBack + DtsVPulse
};

_Static_assert(DtsVTotal == 2310, "unexpected dual-DSI vertical timing");
_Static_assert(DtsHTotal == 1745, "unexpected dual-DSI source timing");

void Report(PANEL *panel, PCWSTR name, ULONG value)
{
    if (panel->key && KeGetCurrentIrql() == PASSIVE_LEVEL && !KeAreAllApcsDisabled()) {
        UNICODE_STRING field;
        RtlInitUnicodeString(&field, name);
        ZwSetValueKey(panel->key, &field, 0, REG_DWORD, &value, sizeof(value));
    }
}

static NTSTATUS Arm(PANEL *panel)
{
    UNICODE_STRING path, arm;
    RtlInitUnicodeString(&path, L"\\Registry\\Machine\\" PANEL_PATH);
    RtlInitUnicodeString(&arm, L"Arm");
    OBJECT_ATTRIBUTES attrs;
    InitializeObjectAttributes(&attrs, &path, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    NTSTATUS status = ZwOpenKey(&panel->key, KEY_QUERY_VALUE | KEY_SET_VALUE, &attrs);
    if (!NT_SUCCESS(status)) return status;
    ULONG buffer[8] = {0}, size = 0;
    PKEY_VALUE_PARTIAL_INFORMATION entry = (PKEY_VALUE_PARTIAL_INFORMATION)buffer;
    status = ZwQueryValueKey(panel->key, &arm, KeyValuePartialInformation, entry, sizeof(buffer), &size);
    if (!NT_SUCCESS(status) || entry->Type != REG_QWORD || entry->DataLength != 8 ||
        !NT_SUCCESS(ZwDeleteValueKey(panel->key, &arm))) return STATUS_ACCESS_DENIED;
    ULONGLONG expected = QuadAt(entry->Data);
    if (!expected) return STATUS_ACCESS_DENIED;
    UCHAR *table = ExAllocatePool2(POOL_FLAG_NON_PAGED, MYDP_LIMIT, 'pDyM');
    if (!table) return STATUS_INSUFFICIENT_RESOURCES;
    status = AuxKlibGetSystemFirmwareTable(ACPI_PROVIDER, MYDP_TABLE, table, MYDP_LIMIT, &size);
    if (NT_SUCCESS(status) && VerifiedTicks(table, size) != expected)
        status = STATUS_DEVICE_CONFIGURATION_ERROR;
    if (NT_SUCCESS(status)) RtlCopyMemory(panel->evidence, table, MYDP_LIMIT);
    ExFreePoolWithTag(table, 'pDyM');
    return status;
}

static BOOLEAN ResourcesValid(const CM_RESOURCE_LIST *list)
{
    if (!list || list->Count != 1) return FALSE;
    const CM_PARTIAL_RESOURCE_LIST *resources = &list->List[0].PartialResourceList;
    ULONG seen = 0;
    for (ULONG index = 0; index < resources->Count; ++index) {
        const CM_PARTIAL_RESOURCE_DESCRIPTOR *item = &resources->PartialDescriptors[index];
        if (item->Type == CmResourceTypeNull || item->Type == CmResourceTypeDevicePrivate) continue;
        if (item->Type != CmResourceTypeMemory ||
            !(item->Flags & CM_RESOURCE_MEMORY_READ_ONLY) ||
            (item->Flags & CM_RESOURCE_MEMORY_WRITE_ONLY)) return FALSE;
        ULONGLONG start = item->u.Memory.Start.QuadPart;
        ULONG length = item->u.Memory.Length;
        if (start == 0x0AE01000 && length == 0x46000 && !(seen & 1)) seen |= 1;
        else if (start == 0x0AF08000 && length == 0x2000 && !(seen & 2)) seen |= 2;
        else return FALSE;
    }
    return seen == 3;
}

static BOOLEAN PostValid(const DXGK_DISPLAY_INFORMATION *post)
{
    return post->Width == WidthPx && post->Height == HeightPx && post->Pitch == PitchBytes &&
        post->PhysicAddress.QuadPart == FRAME_BASE &&
        (post->ColorFormat == D3DDDIFMT_X8R8G8B8 || post->ColorFormat == D3DDDIFMT_A8R8G8B8);
}

static NTSTATUS FirmwarePost(PANEL *panel)
{
    if (!VerifiedTicks(panel->evidence, MYDP_LIMIT)) return STATUS_DEVICE_CONFIGURATION_ERROR;
    panel->post.TargetId = 0;
    panel->post.Width = WordAt(panel->evidence + 40);
    panel->post.Height = WordAt(panel->evidence + 44);
    panel->post.Pitch = WordAt(panel->evidence + 48);
    panel->post.ColorFormat = WordAt(panel->evidence + 52) == 1 ?
        D3DDDIFMT_X8R8G8B8 : D3DDDIFMT_UNKNOWN;
    panel->post.PhysicAddress.QuadPart = QuadAt(panel->evidence + 60);
    panel->postFromFirmware = PostValid(&panel->post);
    return panel->postFromFirmware ? STATUS_SUCCESS : STATUS_DEVICE_CONFIGURATION_ERROR;
}

static NTSTATUS Add(const PDEVICE_OBJECT pdo, PVOID *context)
{
    WCHAR ids[256] = {0};
    ULONG used;
    *context = NULL;
    NTSTATUS status = IoGetDeviceProperty(pdo, DevicePropertyHardwareID, sizeof(ids), ids, &used);
    if (!NT_SUCCESS(status)) return status;
    static const WCHAR wanted[] = L"ACPI\\MYUD0001";
    BOOLEAN matched = FALSE;
    for (ULONG offset = 0; offset + sizeof(wanted) <= used;) {
        if (RtlEqualMemory((PUCHAR)ids + offset, wanted, sizeof(wanted))) matched = TRUE;
        while (offset < used && ids[offset / sizeof(WCHAR)]) offset += sizeof(WCHAR);
        offset += sizeof(WCHAR);
    }
    if (!matched) return STATUS_NO_SUCH_DEVICE;
    *context = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(PANEL), 'pDyM');
    return *context ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

static NTSTATUS Start(const PVOID context, PDXGK_START_INFO startInfo, PDXGKRNL_INTERFACE dx,
                      PULONG sources, PULONG children)
{
    PANEL *panel = context;
    DXGK_DEVICE_INFO info = {0};
    *sources = *children = 0;
    if (panel->key || panel->frame || !dx->DxgkCbGetDeviceInformation ||
        !dx->DxgkCbAcquirePostDisplayOwnership || !dx->DxgkCbQueryVidPnInterface)
        return STATUS_INVALID_DEVICE_STATE;
    NTSTATUS status = Arm(panel);
    Report(panel, L"Handoff", status);
    if (!NT_SUCCESS(status)) goto failed;
    status = dx->DxgkCbGetDeviceInformation(dx->DeviceHandle, &info);
    if (NT_SUCCESS(status) && !ResourcesValid(info.TranslatedResourceList))
        status = STATUS_DEVICE_CONFIGURATION_ERROR;
    Report(panel, L"Resources", status);
    if (!NT_SUCCESS(status)) goto failed;
    panel->dx = *dx;
    RtlZeroMemory(&panel->post, sizeof(panel->post));
    status = dx->DxgkCbAcquirePostDisplayOwnership(dx->DeviceHandle, &panel->post);
    Report(panel, L"AcquirePost", status);
    panel->postFromFirmware = FALSE;
    if (!NT_SUCCESS(status) || !PostValid(&panel->post)) {
        NTSTATUS acquire = status;
        status = FirmwarePost(panel);
        Report(panel, L"FirmwarePost", status);
        Report(panel, L"PostSource", NT_SUCCESS(status) ? 1 : 0);
        if (!NT_SUCCESS(status)) {
            status = NT_SUCCESS(acquire) ? STATUS_DEVICE_CONFIGURATION_ERROR : acquire;
            goto failed;
        }
    } else {
        Report(panel, L"PostSource", 0);
    }
    Report(panel, L"Width", panel->post.Width);
    Report(panel, L"Height", panel->post.Height);
    Report(panel, L"Pitch", panel->post.Pitch);
    Report(panel, L"Format", panel->post.ColorFormat);
    Report(panel, L"BaseLow", panel->post.PhysicAddress.LowPart);
    Report(panel, L"BaseHigh", panel->post.PhysicAddress.HighPart);
    if (!PostValid(&panel->post)) {
        status = STATUS_DEVICE_CONFIGURATION_ERROR;
        goto failed;
    }
    panel->frame = MmMapIoSpaceEx(panel->post.PhysicAddress, FrameBytes, PAGE_READWRITE | PAGE_WRITECOMBINE);
    if (!panel->frame) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto failed;
    }
    ExInitializeRundownProtection(&panel->access);
    panel->first = panel->system = panel->committed = 0;
    panel->presents = 0;
    panel->powered = panel->visible = 1;
    *sources = *children = 1;
    Report(panel, L"PostOwned", 1);
    Report(panel, L"Start", STATUS_SUCCESS);
    return STATUS_SUCCESS;
failed:
    Report(panel, L"Start", status);
    if (panel->key) ZwClose(panel->key);
    panel->key = NULL;
    return status;
}

static NTSTATUS Stop(const PVOID context)
{
    PANEL *panel = context;
    InterlockedExchange(&panel->committed, 0);
    InterlockedExchange(&panel->system, 0);
    if (panel->frame) {
        ExWaitForRundownProtectionRelease(&panel->access);
        MmUnmapIoSpace(panel->frame, FrameBytes);
        panel->frame = NULL;
    }
    Report(panel, L"PostOwned", 0);
    Report(panel, L"Stopped", 1);
    if (panel->key) ZwClose(panel->key);
    panel->key = NULL;
    return STATUS_SUCCESS;
}

static NTSTATUS ReleasePost(PVOID context, UINT target, PDXGK_DISPLAY_INFORMATION display)
{
    PANEL *panel = context;
    if (!panel->frame || !PostValid(&panel->post) || (target && target != D3DDDI_ID_UNINITIALIZED))
        return STATUS_INVALID_DEVICE_STATE;
    *display = panel->post;
    display->TargetId = 0;
    Report(panel, L"ReleasePost", 1);
    return Stop(panel);
}

static NTSTATUS Remove(const PVOID context)
{
    Stop(context);
    ExFreePoolWithTag(context, 'pDyM');
    return STATUS_SUCCESS;
}

static NTSTATUS Children(const PVOID context, PDXGK_CHILD_DESCRIPTOR child, ULONG size)
{
    if (size < 2 * sizeof(*child)) return STATUS_BUFFER_TOO_SMALL;
    RtlZeroMemory(child, size);
    child->ChildDeviceType = TypeVideoOutput;
    child->ChildCapabilities.Type.VideoOutput.InterfaceTechnology = D3DKMDT_VOT_INTERNAL;
    child->ChildCapabilities.Type.VideoOutput.MonitorOrientationAwareness = D3DKMDT_MOA_NONE;
    child->ChildCapabilities.HpdAwareness = HpdAwarenessAlwaysConnected;
    return STATUS_SUCCESS;
}

static NTSTATUS ChildStatus(const PVOID context, PDXGK_CHILD_STATUS child, BOOLEAN passive)
{
    if (child->ChildUid) return STATUS_INVALID_PARAMETER;
    if (child->Type == StatusConnection) child->HotPlug.Connected = TRUE;
    else if (child->Type == StatusRotation) child->Rotation.Angle = 0;
    else return STATUS_NOT_SUPPORTED;
    return STATUS_SUCCESS;
}

static NTSTATUS Descriptor(const PVOID context, ULONG uid, PDXGK_DEVICE_DESCRIPTOR desc)
{
    if (uid) return STATUS_INVALID_PARAMETER;
    if (desc->DescriptorOffset) return STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA;
    if (!desc->DescriptorBuffer || desc->DescriptorLength < sizeof(PanelEdid)) return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory(desc->DescriptorBuffer, PanelEdid, sizeof(PanelEdid));
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY Caps(HANDLE adapter, const DXGKARG_QUERYADAPTERINFO *args)
{
    if (args->Type != DXGKQAITYPE_DRIVERCAPS) return STATUS_NOT_SUPPORTED;
    DXGK_DRIVERCAPS *caps = args->pOutputData;
    if (!caps || args->OutputDataSize < sizeof(*caps)) return STATUS_BUFFER_TOO_SMALL;
    RtlZeroMemory(caps, sizeof(*caps));
    caps->WDDMVersion = DXGKDDI_WDDMv1_2;
    caps->SupportNonVGA = TRUE;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VidCaps(HANDLE adapter, DXGKARG_QUERYVIDPNHWCAPABILITY *args)
{
    if (args->SourceId || args->TargetId) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(&args->VidPnHWCaps, sizeof(args->VidPnHWCaps));
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY Visibility(HANDLE adapter, const DXGKARG_SETVIDPNSOURCEVISIBILITY *args)
{
    PANEL *panel = adapter;
    if (args->VidPnSourceId && args->VidPnSourceId != D3DDDI_ID_ALL) return STATUS_INVALID_PARAMETER;
    InterlockedExchange(&panel->visible, args->Visible);
    Report(panel, L"Visible", args->Visible);
    return STATUS_SUCCESS;
}

static NTSTATUS Power(const PVOID context, ULONG uid, DEVICE_POWER_STATE state, POWER_ACTION action)
{
    PANEL *panel = context;
    if (uid == DISPLAY_ADAPTER_HW_ID) InterlockedExchange(&panel->powered, state == PowerDeviceD0);
    return STATUS_SUCCESS;
}

static BOOLEAN InBounds(RECT rect)
{
    return rect.left >= 0 && rect.top >= 0 && rect.right > rect.left && rect.bottom > rect.top &&
        rect.right <= WidthPx && rect.bottom <= HeightPx;
}

static void CopyRows(PUCHAR frame, const UCHAR *source, ULONG sourcePitch, ULONG width, ULONG height)
{
    for (ULONG row = 0; row < height; ++row)
        RtlCopyMemory(frame + row * PitchBytes, source + row * sourcePitch, width * 4);
}

static NTSTATUS Blit(PUCHAR frame, const DXGKARG_PRESENT_DISPLAYONLY *args, BOOLEAN first)
{
    if (!frame || !args->pSource || args->VidPnSourceId || args->BytesPerPixel != 4 ||
        args->Pitch < (LONG)(WidthPx * 4) || args->Flags.Value || args->NumDirtyRects > 65536 ||
        args->NumMoves > 65536 || (args->NumMoves && !args->pMoves) ||
        (args->NumDirtyRects && !args->pDirtyRect)) return STATUS_INVALID_PARAMETER;
    const ULONG sourcePitch = (ULONG)args->Pitch;
    ULONG count = args->NumMoves + args->NumDirtyRects;
    for (ULONG index = 0; index < count; ++index) {
        RECT rect = index < args->NumMoves ? args->pMoves[index].DestRect :
            args->pDirtyRect[index - args->NumMoves];
        if (!InBounds(rect)) return STATUS_INVALID_PARAMETER;
    }
    if (first || !count) {
        CopyRows(frame, args->pSource, sourcePitch, WidthPx, HeightPx);
    } else {
        for (ULONG index = 0; index < count; ++index) {
            RECT rect = index < args->NumMoves ? args->pMoves[index].DestRect :
                args->pDirtyRect[index - args->NumMoves];
            if (!InBounds(rect)) return STATUS_INVALID_PARAMETER;
            ULONG destOffset = rect.top * PitchBytes + rect.left * 4;
            ULONG sourceOffset = rect.top * sourcePitch + rect.left * 4;
            CopyRows(frame + destOffset, (const UCHAR *)args->pSource + sourceOffset, sourcePitch,
                     rect.right - rect.left, rect.bottom - rect.top);
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY Present(HANDLE adapter, const DXGKARG_PRESENT_DISPLAYONLY *args)
{
    PANEL *panel = adapter;
    if (!ExAcquireRundownProtection(&panel->access)) return STATUS_DEVICE_NOT_READY;
    NTSTATUS status = STATUS_SUCCESS;
    if (!panel->committed || !panel->frame || panel->system) status = STATUS_DEVICE_NOT_READY;
    else if (panel->visible && panel->powered) {
        __try {
            status = Blit(panel->frame, args, !panel->first);
            KeMemoryBarrier();
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            status = GetExceptionCode();
        }
        if (!NT_SUCCESS(status)) Report(panel, L"PresentError", status);
        else {
            LONG frames = InterlockedIncrement(&panel->presents);
            if (!InterlockedExchange(&panel->first, 1)) Report(panel, L"Presented", 1);
            if (frames == 1 || !(frames % 60)) Report(panel, L"PresentCount", (ULONG)frames);
        }
    }
    ExReleaseRundownProtection(&panel->access);
    return status;
}

static NTSTATUS SystemEnable(PVOID context, UINT target, PDXGKARG_SYSTEM_DISPLAY_ENABLE_FLAGS flags,
                             UINT *width, UINT *height, D3DDDIFORMAT *format)
{
    PANEL *panel = context;
    if (!panel->frame || !panel->powered || (target && target != D3DDDI_ID_UNINITIALIZED))
        return STATUS_DEVICE_NOT_READY;
    InterlockedExchange(&panel->system, 1);
    *width = WidthPx;
    *height = HeightPx;
    *format = panel->post.ColorFormat;
    return STATUS_SUCCESS;
}

static VOID SystemWrite(PVOID context, PVOID source, UINT width, UINT height, UINT stride, UINT left, UINT top)
{
    PANEL *panel = context;
    if (!panel->system || !panel->frame || !source || !width || !height ||
        left >= WidthPx || top >= HeightPx || width > WidthPx - left || height > HeightPx - top ||
        stride < width * 4 || stride > PitchBytes) return;
    if (!ExAcquireRundownProtection(&panel->access)) return;
    CopyRows(panel->frame + top * PitchBytes + left * 4, source, stride, width, height);
    KeMemoryBarrier();
    ExReleaseRundownProtection(&panel->access);
}

static NTSTATUS Request(const PVOID context, ULONG source, PVIDEO_REQUEST_PACKET packet)
{
    return STATUS_NOT_IMPLEMENTED;
}

static NTSTATUS Interface(const PVOID context, PQUERY_INTERFACE query)
{
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS APIENTRY Recommend(HANDLE adapter, const DXGKARG_RECOMMENDFUNCTIONALVIDPN *args)
{
    return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN;
}

static NTSTATUS APIENTRY Position(HANDLE adapter, const DXGKARG_SETPOINTERPOSITION *args)
{
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS APIENTRY Shape(HANDLE adapter, const DXGKARG_SETPOINTERSHAPE *args)
{
    return STATUS_NOT_SUPPORTED;
}

static VOID Reset(const PVOID context) {}
static VOID Unload(VOID) {}

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    NTSTATUS status = AuxKlibInitialize();
    if (!NT_SUCCESS(status)) return status;
    KMDDOD_INITIALIZATION_DATA init = {0};
    init.Version = DXGKDDI_INTERFACE_VERSION;
    init.DxgkDdiAddDevice = Add;
    init.DxgkDdiStartDevice = Start;
    init.DxgkDdiStopDevice = Stop;
    init.DxgkDdiRemoveDevice = Remove;
    init.DxgkDdiDispatchIoRequest = Request;
    init.DxgkDdiQueryChildRelations = Children;
    init.DxgkDdiQueryChildStatus = ChildStatus;
    init.DxgkDdiQueryDeviceDescriptor = Descriptor;
    init.DxgkDdiSetPowerState = Power;
    init.DxgkDdiResetDevice = Reset;
    init.DxgkDdiUnload = Unload;
    init.DxgkDdiQueryInterface = Interface;
    init.DxgkDdiQueryAdapterInfo = Caps;
    init.DxgkDdiSetPointerPosition = Position;
    init.DxgkDdiSetPointerShape = Shape;
    init.DxgkDdiIsSupportedVidPn = Supported;
    init.DxgkDdiRecommendFunctionalVidPn = Recommend;
    init.DxgkDdiEnumVidPnCofuncModality = Enumerate;
    init.DxgkDdiSetVidPnSourceVisibility = Visibility;
    init.DxgkDdiCommitVidPn = Commit;
    init.DxgkDdiUpdateActiveVidPnPresentPath = Update;
    init.DxgkDdiRecommendMonitorModes = PanelMonitor;
    init.DxgkDdiQueryVidPnHWCapability = VidCaps;
    init.DxgkDdiPresentDisplayOnly = Present;
    init.DxgkDdiStopDeviceAndReleasePostDisplayOwnership = ReleasePost;
    init.DxgkDdiSystemDisplayEnable = SystemEnable;
    init.DxgkDdiSystemDisplayWrite = SystemWrite;
    return DxgkInitializeDisplayOnlyDriver(driver, path, &init);
}
