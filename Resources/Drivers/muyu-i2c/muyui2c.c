#include "diagnostics.h"
#include <spbcx.h>
#include "../muyu-spb/gclk.h"

typedef struct {
    MUYU_RESOURCES resources;
    BOOLEAN attempted;
} MUYU_CONTROLLER;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(MUYU_CONTROLLER, MuyuContext)
DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD add_controller;
static EVT_WDF_DEVICE_PREPARE_HARDWARE prepare;
static EVT_WDF_DEVICE_D0_ENTRY enter;
static EVT_SPB_TARGET_CONNECT connect_target;
static EVT_SPB_CONTROLLER_READ reject_single;
static EVT_SPB_CONTROLLER_WRITE reject_single;
static EVT_SPB_CONTROLLER_SEQUENCE sequence;

static uke_u32 read_engine(void *base, uke_u32 offset)
{
    return READ_REGISTER_ULONG((PULONG)base + offset / sizeof(ULONG));
}

static void write_engine(void *base, uke_u32 offset, uke_u32 value)
{
    WRITE_REGISTER_ULONG((PULONG)base + offset / sizeof(ULONG), value);
}

static void wait_engine(void *base)
{
    UNREFERENCED_PARAMETER(base);
    KeStallExecutionProcessor(5);
}

static NTSTATUS prepare(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    MUYU_CONTROLLER *controller = MuyuContext(device);
    UKE_I2C_HW_CONFIG config;
    MUYU_RESOURCES resources;
    RtlZeroMemory(&controller->resources, sizeof(controller->resources));
    if (controller_resources(raw, translated, &resources) != STATUS_SUCCESS ||
        resources.engine.QuadPart != MUYU_SE3 || resources.branch.QuadPart != MUYU_BRANCH ||
        resources.gsi != MUYU_SE3_GSI || !UkeI2cLookupHardwareConfig(MUYU_SE3, &config) ||
        config.VoteMask != MUYU_VOTE_MASK || config.HaltRegOffset != 0x18284 ||
        config.CmdRcgrOffset != 0x18290)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    controller->resources = resources;
    return STATUS_SUCCESS;
}

static NTSTATUS probe(WDFDEVICE device, PUCHAR frame)
{
    static const MUYU_RESULT reasons[] = {
        MuyuReady, MuyuNoVotes, MuyuClockOff, MuyuNoXo, MuyuClockQueryFailed, MuyuMapFailed
    };
    MUYU_CLOCK clock = {0};
    MUYU_BUS bus = { .read = read_engine, .write = write_engine, .wait = wait_engine };
    NTSTATUS status = guarded_engine(device, &MuyuContext(device)->resources, MUYU_VOTE_MASK,
                                     frame != NULL, &clock, &bus.context);
    MUYU_RESULT result = reasons[clock.result];
    if (status == STATUS_SUCCESS) {
        bus.slot = clock.slot;
        result = frame ? MuyuReadFrame(&bus, frame) : MuyuInspect(&bus);
        MmUnmapIoSpace(bus.context, UKE_GENI_SE_SPAN);
        if (result == MuyuNack)
            status = STATUS_NO_SUCH_DEVICE;
        else if (result == MuyuTimeout || result == MuyuStuck)
            status = STATUS_IO_TIMEOUT;
        else if (result != MuyuReady)
            status = result < MuyuNack ? STATUS_DEVICE_NOT_READY : STATUS_IO_DEVICE_ERROR;
    }
    record(L"ClockVotes", clock.votes);
    record(L"SeBranch", clock.branch);
    record(L"XoSlot", clock.slot);
    record(L"Revision", bus.revision);
    record(L"Interfaces", bus.interfaces);
    record(L"Lines", bus.lines);
    record(L"RxDepth", bus.depth);
    record(L"Irq", bus.irq);
    record(L"Received", bus.received);
    record(L"Result", result);
    record(L"ProbeStatus", status);
    return status;
}

static NTSTATUS enter(WDFDEVICE device, WDF_POWER_DEVICE_STATE previous)
{
    UNREFERENCED_PARAMETER(previous);
    MUYU_CONTROLLER *controller = MuyuContext(device);
    MUYU_CLOCK clock = {0};
    NTSTATUS status = inspect_clocks(device, &controller->resources, MUYU_VOTE_MASK, &clock);
    record(L"ClockVotes3", clock.votes);
    record(L"SeBranch3", clock.branch);
    record(L"XoMask3", clock.slot);
    record(L"ClockResult3", clock.result);
    record(L"ClockStatus3", status);
    return STATUS_SUCCESS;
}

static NTSTATUS connect_target(WDFDEVICE device, SPBTARGET target)
{
    UNREFERENCED_PARAMETER(device);
    SPB_CONNECTION_PARAMETERS connection;
    SPB_CONNECTION_PARAMETERS_INIT(&connection);
    SpbTargetGetConnectionParameters(target, &connection);
    PRH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER properties = connection.ConnectionParameters;
    if (!properties || properties->PropertiesLength > 28 ||
        !MuyuConnection((const uke_u8 *)properties, 8 + properties->PropertiesLength))
        return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

static VOID reject_single(WDFDEVICE device, SPBTARGET target, SPBREQUEST request, size_t length)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(target);
    UNREFERENCED_PARAMETER(length);
    SpbRequestComplete(request, STATUS_NOT_SUPPORTED);
}

static BOOLEAN consume_permission(void)
{
    WDFKEY key;
    ULONG value = 0;
    DECLARE_CONST_UNICODE_STRING(name, L"ArmOnce");
    if (!NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(),
        KEY_QUERY_VALUE | KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &key)))
        return FALSE;
    NTSTATUS status = WdfRegistryQueryULong(key, &name, &value);
    if (NT_SUCCESS(status) && value == 1)
        status = WdfRegistryAssignULong(key, &name, 0);
    WdfRegistryClose(key);
    return NT_SUCCESS(status) && value == 1;
}

static PUCHAR transfer_buffer(SPBREQUEST request, ULONG index, SPB_TRANSFER_DIRECTION direction, ULONG length)
{
    SPB_TRANSFER_DESCRIPTOR transfer;
    PMDL mdl = NULL;
    SPB_TRANSFER_DESCRIPTOR_INIT(&transfer);
    SpbRequestGetTransferParameters(request, index, &transfer, &mdl);
    if (!mdl || mdl->Next || MmGetMdlByteCount(mdl) != length ||
        transfer.Direction != direction || transfer.TransferLength != length || transfer.DelayInUs)
        return NULL;
    return MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
}

static VOID sequence(WDFDEVICE device, SPBTARGET target, SPBREQUEST request, ULONG count)
{
    MUYU_CONTROLLER *controller = MuyuContext(device);
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    UNREFERENCED_PARAMETER(target);
    WdfRequestSetInformation((WDFREQUEST)request, 0);
    if (count == 2 && KeGetCurrentIrql() == PASSIVE_LEVEL &&
        WdfRequestGetRequestorMode((WDFREQUEST)request) == KernelMode) {
        PUCHAR command = transfer_buffer(request, 0, SpbTransferDirectionToDevice, 1);
        PUCHAR output = transfer_buffer(request, 1, SpbTransferDirectionFromDevice, UKE_KBD_I2C_READ_LEN);
        if (command && output && *command == UKE_KBD_I2C_READ_CMD_BYTE) {
            status = STATUS_ACCESS_DENIED;
            if (!controller->attempted && consume_permission()) {
                UCHAR frame[UKE_KBD_I2C_READ_LEN] = { 0 };
                controller->attempted = TRUE;
                status = probe(device, frame);
                if (NT_SUCCESS(status)) {
                    RtlCopyMemory(output, frame, sizeof(frame));
                    WdfRequestSetInformation((WDFREQUEST)request, 1 + sizeof(frame));
                }
                RtlSecureZeroMemory(frame, sizeof(frame));
            }
        }
    }
    record(L"SequenceStatus", status);
    SpbRequestComplete(request, status);
}

static NTSTATUS add_controller(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    WDFDEVICE device;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_PNPPOWER_EVENT_CALLBACKS callbacks;
    SPB_CONTROLLER_CONFIG config;
    UNREFERENCED_PARAMETER(driver);
    NTSTATUS status = SpbDeviceInitConfig(init);
    if (!NT_SUCCESS(status))
        return status;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&callbacks);
    callbacks.EvtDevicePrepareHardware = prepare;
    callbacks.EvtDeviceD0Entry = enter;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &callbacks);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, MUYU_CONTROLLER);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfDeviceCreate(&init, &attributes, &device);
    if (!NT_SUCCESS(status))
        return status;
    SPB_CONTROLLER_CONFIG_INIT(&config);
    config.ControllerDispatchType = WdfIoQueueDispatchSequential;
    config.PowerManaged = WdfTrue;
    config.EvtSpbTargetConnect = connect_target;
    config.EvtSpbIoRead = reject_single;
    config.EvtSpbIoWrite = reject_single;
    config.EvtSpbIoSequence = sequence;
    return SpbDeviceInitialize(device, &config);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, add_controller);
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
