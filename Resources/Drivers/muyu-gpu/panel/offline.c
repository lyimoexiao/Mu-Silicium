#include "panel.h"
#include "handoff.h"
#include <aux_klib.h>
#include <stdio.h>

static UCHAR evidence[MYDP_LIMIT];
static ULONGLONG armed;
static ULONG maps, unmaps, acquired, released, paths = 1;
static BOOLEAN available, pinned = TRUE, failedMap, acquireFails;
static UCHAR frame[FrameBytes + 32], pixels[FrameBytes];
static DXGK_DISPLAY_INFORMATION post;
static DXGK_VIDPN_INTERFACE vid;
static DXGK_VIDPNTOPOLOGY_INTERFACE topology;
static DXGK_VIDPNSOURCEMODESET_INTERFACE srcOps;
static DXGK_VIDPNTARGETMODESET_INTERFACE tgtOps;
static D3DKMDT_VIDPN_SOURCE_MODE source;
static D3DKMDT_VIDPN_TARGET_MODE target;
static D3DKMDT_VIDPN_PRESENT_PATH path;
static union { CM_RESOURCE_LIST list; UCHAR space[512]; } resources;
static const WCHAR *hardwareId;

static NTSTATUS HardwareId(PVOID buffer, ULONG size, PULONG used)
{
    *used = (ULONG)((wcslen(hardwareId) + 1) * sizeof(WCHAR));
    if (*used > size) return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory(buffer, hardwareId, *used);
    return STATUS_SUCCESS;
}

static NTSTATUS QueryKey(PKEY_VALUE_PARTIAL_INFORMATION entry)
{
    if (!armed) return STATUS_ACCESS_DENIED;
    entry->Type = REG_QWORD;
    entry->DataLength = sizeof(armed);
    RtlCopyMemory(entry->Data, &armed, sizeof(armed));
    return STATUS_SUCCESS;
}

static PUCHAR Map(PHYSICAL_ADDRESS pa, SIZE_T bytes, ULONG flags)
{
    ++maps;
    return pa.QuadPart == FRAME_BASE && bytes == FrameBytes && flags == (PAGE_READWRITE | PAGE_WRITECOMBINE) &&
        !failedMap ? frame + 16 : NULL;
}

#undef KeGetCurrentIrql
#undef KeAreAllApcsDisabled
#undef RtlInitUnicodeString
#define KeGetCurrentIrql() PASSIVE_LEVEL
#define KeAreAllApcsDisabled() FALSE
#define RtlInitUnicodeString(...) ((void)0)
#define ZwOpenKey(key, ...) (*(key) = (HANDLE)1, STATUS_SUCCESS)
#define ZwQueryValueKey(key, name, type, entry, ...) QueryKey(entry)
#define ZwDeleteValueKey(...) (armed = 0, STATUS_SUCCESS)
#define ZwSetValueKey(...) ((void)0)
#define ZwClose(...) ((void)0)
#define ExAllocatePool2(...) evidence
#define ExFreePoolWithTag(...) ((void)0)
#define AuxKlibGetSystemFirmwareTable(provider, id, dest, size, result) (*(result) = MYDP_LIMIT, STATUS_SUCCESS)
#define AuxKlibInitialize() STATUS_SUCCESS
#define DxgkInitializeDisplayOnlyDriver(...) STATUS_SUCCESS
#define IoGetDeviceProperty(pdo, type, size, buffer, used) HardwareId(buffer, size, used)
#define MmMapIoSpaceEx Map
#define MmUnmapIoSpace(address, size) ((void)(unmaps += (address) == frame + 16 && (size) == FrameBytes))
#define ExInitializeRundownProtection(...) ((void)(available = TRUE))
#define ExWaitForRundownProtectionRelease(...) ((void)(available = FALSE))
#define ExAcquireRundownProtection(...) available
#define ExReleaseRundownProtection(...) ((void)0)
#include "panel.c"
#include "vidpn.c"

static NTSTATUS APIENTRY GetDevice(HANDLE handle, PDXGK_DEVICE_INFO info)
{
    info->TranslatedResourceList = &resources.list;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY Acquire(HANDLE handle, PDXGK_DISPLAY_INFORMATION display)
{
    ++acquired;
    if (acquireFails) {
        RtlZeroMemory(display, sizeof(*display));
        return STATUS_DEVICE_NOT_READY;
    }
    *display = post;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY GetVid(D3DKMDT_HVIDPN handle, DXGK_VIDPN_INTERFACE_VERSION version,
                                const DXGK_VIDPN_INTERFACE **api)
{
    *api = &vid;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY GetTopo(D3DKMDT_HVIDPN handle, D3DKMDT_HVIDPNTOPOLOGY *result,
                                 const DXGK_VIDPNTOPOLOGY_INTERFACE **ops)
{
    *result = (D3DKMDT_HVIDPNTOPOLOGY)1;
    *ops = &topology;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY Count(D3DKMDT_HVIDPNTOPOLOGY topo, SIZE_T *result)
{
    *result = paths;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY First(D3DKMDT_HVIDPNTOPOLOGY topo, const D3DKMDT_VIDPN_PRESENT_PATH **result)
{
    *result = &path;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY ReleasePath(D3DKMDT_HVIDPNTOPOLOGY topo, const D3DKMDT_VIDPN_PRESENT_PATH *current)
{
    ++released;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY GetSource(D3DKMDT_HVIDPN handle, UINT id, D3DKMDT_HVIDPNSOURCEMODESET *set,
                                   const DXGK_VIDPNSOURCEMODESET_INTERFACE **ops)
{
    *ops = &srcOps;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY GetTarget(D3DKMDT_HVIDPN handle, UINT id, D3DKMDT_HVIDPNTARGETMODESET *set,
                                   const DXGK_VIDPNTARGETMODESET_INTERFACE **ops)
{
    *ops = &tgtOps;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY PinnedSource(D3DKMDT_HVIDPNSOURCEMODESET set, const D3DKMDT_VIDPN_SOURCE_MODE **mode)
{
    *mode = pinned ? &source : NULL;
    return pinned ? STATUS_SUCCESS : STATUS_GRAPHICS_MODE_NOT_PINNED;
}

static NTSTATUS APIENTRY PinnedTarget(D3DKMDT_HVIDPNTARGETMODESET set, const D3DKMDT_VIDPN_TARGET_MODE **mode)
{
    *mode = pinned ? &target : NULL;
    return pinned ? STATUS_SUCCESS : STATUS_GRAPHICS_MODE_NOT_PINNED;
}

static NTSTATUS APIENTRY FreeSource(D3DKMDT_HVIDPN handle, D3DKMDT_HVIDPNSOURCEMODESET set)
{
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY FreeTarget(D3DKMDT_HVIDPN handle, D3DKMDT_HVIDPNTARGETMODESET set)
{
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY ReleaseSource(D3DKMDT_HVIDPNSOURCEMODESET set, const D3DKMDT_VIDPN_SOURCE_MODE *mode)
{
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY ReleaseTarget(D3DKMDT_HVIDPNTARGETMODESET set, const D3DKMDT_VIDPN_TARGET_MODE *mode)
{
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY CreateSource(D3DKMDT_HVIDPNSOURCEMODESET set, D3DKMDT_VIDPN_SOURCE_MODE **mode)
{
    *mode = &source;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY CreateTarget(D3DKMDT_HVIDPNTARGETMODESET set, D3DKMDT_VIDPN_TARGET_MODE **mode)
{
    *mode = &target;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY AddSource(D3DKMDT_HVIDPNSOURCEMODESET set, D3DKMDT_VIDPN_SOURCE_MODE *mode)
{
    return SourceValid(mode) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

static NTSTATUS APIENTRY AddTarget(D3DKMDT_HVIDPNTARGETMODESET set, D3DKMDT_VIDPN_TARGET_MODE *mode)
{
    return mode->Preference == D3DKMDT_MP_PREFERRED ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

static NTSTATUS APIENTRY AssignSource(D3DKMDT_HVIDPN handle, UINT id, D3DKMDT_HVIDPNSOURCEMODESET set)
{
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY AssignTarget(D3DKMDT_HVIDPN handle, UINT id, D3DKMDT_HVIDPNTARGETMODESET set)
{
    return STATUS_SUCCESS;
}

static void Checksum(void)
{
    evidence[9] = 0;
    UCHAR sum = 0;
    for (ULONG index = 0; index < MYDP_LIMIT; ++index) sum += evidence[index];
    evidence[9] = (UCHAR)-sum;
}

static unsigned checks;
#define CHECK(condition) do { ++checks; if (!(condition)) { printf("FAIL line %u: %s\n", __LINE__, #condition); return 1; } } while (0)

int main(void)
{
    PVOID context = NULL;
    hardwareId = L"ACPI\\MYUG0735";
    CHECK(!NT_SUCCESS(Add(NULL, &context)) && !context);
    hardwareId = L"ACPI\\MYUD00010";
    CHECK(!NT_SUCCESS(Add(NULL, &context)) && !context);
    hardwareId = L"ACPI\\MYUD0001";
    CHECK(!Add(NULL, &context) && context);
    ULONG words[] = {MYDP_TABLE, 76, 1, 0, 0, 0, 0, 0, 0, 1, 3200, 2136, 12800, 1, 27340800,
                     0xe3940000, 0, 0x1234, 1};
    ULONGLONG ticks = 0x100001234ull;
    RtlCopyMemory(evidence, words, sizeof(words));
    Checksum();
    CHECK(VerifiedTicks(evidence, sizeof(evidence)) == ticks);
    CHECK(!VerifiedTicks(evidence, 75) && !VerifiedTicks(evidence, 77));
    for (ULONG index = 0; index < 76; ++index) {
        evidence[index] ^= 1;
        CHECK(!VerifiedTicks(evidence, 76));
        evidence[index] ^= 1;
    }
    for (ULONG index = 36; index < 68; index += 4) {
        evidence[index] ^= 1;
        Checksum();
        CHECK(!VerifiedTicks(evidence, 76));
        evidence[index] ^= 1;
    }
    Checksum();
    resources.list.Count = 1;
    PCM_PARTIAL_RESOURCE_LIST list = &resources.list.List[0].PartialResourceList;
    list->Count = 2;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = list->PartialDescriptors;
    desc[0].Type = desc[1].Type = CmResourceTypeMemory;
    desc[0].Flags = desc[1].Flags = CM_RESOURCE_MEMORY_READ_ONLY;
    desc[0].u.Memory.Start.QuadPart = 0x0ae01000;
    desc[0].u.Memory.Length = 0x46000;
    desc[1].u.Memory.Start.QuadPart = 0x0af08000;
    desc[1].u.Memory.Length = 0x2000;
    PANEL panel = {0};
    DXGKRNL_INTERFACE dx = {0};
    dx.DxgkCbGetDeviceInformation = GetDevice;
    dx.DxgkCbAcquirePostDisplayOwnership = Acquire;
    dx.DxgkCbQueryVidPnInterface = GetVid;
    ULONG sources, children;
    CHECK(!NT_SUCCESS(Start(&panel, NULL, &dx, &sources, &children)) && !acquired);
    armed = 42;
    CHECK(!NT_SUCCESS(Start(&panel, NULL, &dx, &sources, &children)) && !acquired && !armed);
    armed = ticks;
    desc[1].Flags = 0;
    CHECK(!NT_SUCCESS(Start(&panel, NULL, &dx, &sources, &children)) && !acquired);
    desc[1].Flags = CM_RESOURCE_MEMORY_READ_ONLY;
    desc[1].Type = CmResourceTypeInterrupt;
    CHECK(!ResourcesValid(&resources.list));
    desc[1].Type = CmResourceTypeMemory;
    armed = ticks;
    CHECK(NT_SUCCESS(Start(&panel, NULL, &dx, &sources, &children)) && acquired == 1 &&
          maps == 1 && panel.postFromFirmware);
    DXGK_DISPLAY_INFORMATION firmware = {0};
    CHECK(!ReleasePost(&panel, 0, &firmware) && firmware.PhysicAddress.QuadPart == FRAME_BASE);
    post.Width = WidthPx;
    post.Height = HeightPx;
    post.Pitch = PitchBytes;
    post.PhysicAddress.QuadPart = FRAME_BASE;
    post.ColorFormat = D3DDDIFMT_X8R8G8B8;
    DXGK_DISPLAY_INFORMATION wrong = post;
    wrong.PhysicAddress.HighPart = 1;
    CHECK(!PostValid(&wrong));
    wrong = post;
    wrong.Pitch += 4;
    CHECK(!PostValid(&wrong));
    wrong = post;
    wrong.ColorFormat = D3DDDIFMT_R8G8B8;
    CHECK(!PostValid(&wrong));
    wrong = post;
    wrong.ColorFormat = D3DDDIFMT_A8R8G8B8;
    CHECK(PostValid(&wrong));
    armed = ticks;
    failedMap = TRUE;
    CHECK(!NT_SUCCESS(Start(&panel, NULL, &dx, &sources, &children)) && !panel.frame && !panel.key);
    failedMap = FALSE;
    armed = ticks;
    CHECK(NT_SUCCESS(Start(&panel, NULL, &dx, &sources, &children)) && sources == 1 && children == 1);
    CHECK(!panel.committed && !armed && maps == 3 && unmaps == 1);
    DXGK_CHILD_DESCRIPTOR child[2];
    CHECK(Children(&panel, child, sizeof(child[0])) == STATUS_BUFFER_TOO_SMALL);
    CHECK(!Children(&panel, child, sizeof(child)) && child[0].ChildDeviceType == TypeVideoOutput);
    CHECK(child[0].ChildCapabilities.HpdAwareness == HpdAwarenessAlwaysConnected && !child[1].ChildDeviceType);
    DXGK_CHILD_STATUS state = {0};
    state.Type = StatusConnection;
    CHECK(!ChildStatus(&panel, &state, TRUE) && state.HotPlug.Connected);
    vid.pfnGetTopology = GetTopo;
    topology.pfnGetNumPaths = Count;
    topology.pfnAcquireFirstPathInfo = First;
    topology.pfnReleasePathInfo = ReleasePath;
    vid.pfnAcquireSourceModeSet = vid.pfnCreateNewSourceModeSet = GetSource;
    vid.pfnAcquireTargetModeSet = vid.pfnCreateNewTargetModeSet = GetTarget;
    vid.pfnReleaseSourceModeSet = FreeSource;
    vid.pfnReleaseTargetModeSet = FreeTarget;
    vid.pfnAssignSourceModeSet = AssignSource;
    vid.pfnAssignTargetModeSet = AssignTarget;
    srcOps.pfnAcquirePinnedModeInfo = PinnedSource;
    tgtOps.pfnAcquirePinnedModeInfo = PinnedTarget;
    srcOps.pfnReleaseModeInfo = ReleaseSource;
    tgtOps.pfnReleaseModeInfo = ReleaseTarget;
    srcOps.pfnCreateNewModeInfo = CreateSource;
    tgtOps.pfnCreateNewModeInfo = CreateTarget;
    srcOps.pfnAddMode = AddSource;
    tgtOps.pfnAddMode = AddTarget;
    path.ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
    path.ContentTransformation.Scaling = D3DKMDT_VPPS_IDENTITY;
    DXGKARG_ENUMVIDPNCOFUNCMODALITY enumeration = {0};
    enumeration.hConstrainingVidPn = (D3DKMDT_HVIDPN)1;
    pinned = FALSE;
    CHECK(!Enumerate(&panel, &enumeration) && SourceValid(&source));
    CHECK(target.VideoSignalInfo.ActiveSize.cx == WidthPx && target.VideoSignalInfo.ActiveSize.cy == HeightPx);
    DXGKARG_COMMITVIDPN commit = {0};
    commit.hFunctionalVidPn = enumeration.hConstrainingVidPn;
    CHECK(!NT_SUCCESS(Commit(&panel, &commit)) && !panel.committed);
    pinned = TRUE;
    paths = 2;
    CHECK(!NT_SUCCESS(Commit(&panel, &commit)) && !panel.committed);
    paths = 1;
    path.ContentTransformation.Rotation = D3DKMDT_VPPR_ROTATE90;
    CHECK(!NT_SUCCESS(Commit(&panel, &commit)) && !panel.committed);
    path.ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
    source.Format.Graphics.PrimSurfSize.cx = 2560;
    CHECK(!NT_SUCCESS(Commit(&panel, &commit)) && !panel.committed);
    source.Format.Graphics.PrimSurfSize.cx = WidthPx;
    target.VideoSignalInfo.ActiveSize.cy = 1600;
    CHECK(!NT_SUCCESS(Commit(&panel, &commit)) && !panel.committed);
    target.VideoSignalInfo.ActiveSize.cy = HeightPx;
    CHECK(!Commit(&panel, &commit) && panel.committed && released == 6);
    DXGKARG_PRESENT_DISPLAYONLY present = {0};
    present.pSource = pixels;
    present.Pitch = PitchBytes;
    present.BytesPerPixel = 4;
    for (ULONG index = 0; index < FrameBytes; ++index)
        pixels[index] = (UCHAR)(index * 7 + index / PitchBytes + (index % PitchBytes >= 6400));
    CHECK(!Present(&panel, &present) && panel.first);
    CHECK(!memcmp(pixels, frame + 16, FrameBytes));
    RECT rect = {1599, 0, 1601, 1};
    RtlFillMemory(pixels, FrameBytes, 0xa5);
    present.NumDirtyRects = 1;
    present.pDirtyRect = &rect;
    UCHAR before = frame[16 + 6395], after = frame[16 + 6404];
    CHECK(!Present(&panel, &present));
    CHECK(frame[16 + 6395] == before && frame[16 + 6404] == after &&
          frame[16 + 6396] == 0xa5 && frame[16 + 6403] == 0xa5);
    ULONG frames = panel.presents;
    rect.left = 0;
    rect.right = 2;
    rect.bottom = 2;
    present.Pitch = PitchBytes + 4;
    present.pSource = pixels;
    CHECK(!Present(&panel, &present) && panel.presents == frames + 1);
    present.Pitch = PitchBytes;
    rect.right = 3201;
    CHECK(!NT_SUCCESS(Present(&panel, &present)));
    rect.right = 3200;
    rect.left = -1;
    CHECK(!NT_SUCCESS(Present(&panel, &present)));
    present.NumDirtyRects = 0;
    D3DKMT_MOVE_RECT move = {{0, 0}, {3199, 2135, 3200, 2136}};
    present.NumMoves = 1;
    present.pMoves = &move;
    CHECK(!Present(&panel, &present) && frame[FrameBytes + 15] == 0xa5);
    present.Pitch = -1;
    CHECK(!NT_SUCCESS(Present(&panel, &present)));
    present.Pitch = PitchBytes;
    present.Flags.Rotate = 1;
    CHECK(!NT_SUCCESS(Present(&panel, &present)));
    for (unsigned index = 0; index < 16; ++index) CHECK(!frame[index] && !frame[FrameBytes + 16 + index]);
    DXGK_DISPLAY_INFORMATION returned = {0};
    CHECK(!ReleasePost(&panel, 0, &returned) && PostValid(&returned) && !panel.frame && unmaps == 2);
    CHECK(!NT_SUCCESS(Present(&panel, &present)) && !Stop(&panel) && unmaps == 2);
    CHECK(!NT_SUCCESS(Start(&panel, NULL, &dx, &sources, &children)) && maps == 3);
    PANEL fallback = {0};
    DXGK_DISPLAY_INFORMATION recovered = {0};
    armed = ticks;
    acquireFails = TRUE;
    CHECK(!Start(&fallback, NULL, &dx, &sources, &children) && fallback.postFromFirmware &&
          fallback.post.PhysicAddress.QuadPart == FRAME_BASE && fallback.post.Pitch == PitchBytes);
    CHECK(!ReleasePost(&fallback, 0, &recovered) && recovered.PhysicAddress.QuadPart == FRAME_BASE);
    acquireFails = FALSE;
    printf("PASS %u KMDOD checks, synthetic firmware and WDK callbacks only\n", checks);
    return 0;
}
