#include <ntddk.h>
#include <wdf.h>
#include <reshub.h>
#include <spb.h>
#include <spbcx.h>
#include "spb_bus.h"
#include "gclk.h"

typedef struct {
    const MUYU_PORT *port;
    MUYU_RESOURCES resources;
    BOOLEAN stopped;
} CONTROLLER;

typedef struct {
    const MUYU_PORT *port;
    UCHAR address;
} TARGET;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(CONTROLLER, ControllerContext)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(TARGET, TargetContext)
DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD add_controller;
static EVT_WDF_DEVICE_PREPARE_HARDWARE prepare;
static EVT_WDF_DEVICE_D0_ENTRY enter;
static EVT_SPB_TARGET_CONNECT connect_target;
static EVT_SPB_CONTROLLER_READ reject_single;
static EVT_SPB_CONTROLLER_WRITE reject_single;
static EVT_SPB_CONTROLLER_SEQUENCE sequence;

static BOOLEAN matches_id(WDFDEVICE device, const MUYU_PORT *port)
{
    WCHAR ids[512];
    ULONG bytes;
    WCHAR id[] = L"ACPI\\MYUI0000";
    UNICODE_STRING expected;
    id[RTL_NUMBER_OF(id) - 2] = L"0123456789ABCDEF"[port->number];
    RtlInitUnicodeString(&expected, id);
    if (!NT_SUCCESS(WdfDeviceQueryProperty(device, DevicePropertyHardwareID,
                                          sizeof(ids), ids, &bytes)) ||
        bytes > sizeof(ids) || bytes % sizeof(WCHAR))
        return FALSE;
    ULONG first = 0;
    for (ULONG end = 0; end < bytes / sizeof(WCHAR); ++end) {
        if (!ids[end]) {
            if (first == end)
                break;
            UNICODE_STRING actual;
            RtlInitUnicodeString(&actual, ids + first);
            if (RtlEqualUnicodeString(&actual, &expected, TRUE))
                return TRUE;
            first = end + 1;
        }
    }
    return FALSE;
}

static NTSTATUS prepare(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    CONTROLLER *controller = ControllerContext(device);
    MUYU_RESOURCES resources;
    controller->port = NULL;
    if (controller_resources(raw, translated, &resources) != STATUS_SUCCESS)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    const MUYU_PORT *port = MuyuPort(resources.engine.QuadPart);
    if (!port || resources.branch.QuadPart != port->branch ||
        resources.gsi != port->gsi || !matches_id(device, port))
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    controller->resources = resources;
    controller->port = port;
    return STATUS_SUCCESS;
}

static NTSTATUS enter(WDFDEVICE device, WDF_POWER_DEVICE_STATE previous)
{
    UNREFERENCED_PARAMETER(previous);
    CONTROLLER *controller = ControllerContext(device);
    const MUYU_PORT *port = controller->port;
    if (!port)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    MUYU_CLOCK clock = {0};
    NTSTATUS status = inspect_clocks(device, &controller->resources, port->votes, &clock);
    WDFKEY key;
    if (NT_SUCCESS(WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_SET_VALUE,
                                                     WDF_NO_OBJECT_ATTRIBUTES, &key))) {
        WCHAR fields[][16] = { L"ClockVotes0", L"SeBranch0", L"XoMask0", L"ClockResult0", L"ClockStatus0" };
        ULONG values[] = { clock.votes, clock.branch, clock.slot, clock.result, (ULONG)status };
        for (ULONG index = 0; index < RTL_NUMBER_OF(fields); ++index) {
            UNICODE_STRING name;
            RtlInitUnicodeString(&name, fields[index]);
            fields[index][name.Length / sizeof(WCHAR) - 1] = L"0123456789ABCDEF"[port->number];
            WdfRegistryAssignULong(key, &name, values[index]);
        }
        WdfRegistryClose(key);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS connect_target(WDFDEVICE device, SPBTARGET target)
{
    SPB_CONNECTION_PARAMETERS connection;
    TARGET *client = TargetContext(target);
    const MUYU_PORT *port = ControllerContext(device)->port;
    SPB_CONNECTION_PARAMETERS_INIT(&connection);
    SpbTargetGetConnectionParameters(target, &connection);
    PRH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER properties = connection.ConnectionParameters;
    if (!properties || properties->PropertiesLength > 29 ||
        !MuyuTarget(port, (const UCHAR *)properties, 8 + properties->PropertiesLength, &client->address))
        return STATUS_INVALID_PARAMETER;
    client->port = port;
    return STATUS_SUCCESS;
}

static uke_u32 read_register(void *base, uke_u32 offset)
{
    return READ_REGISTER_ULONG((PULONG)base + offset / sizeof(ULONG));
}

static void write_register(void *base, uke_u32 offset, uke_u32 value)
{
    WRITE_REGISTER_ULONG((PULONG)base + offset / sizeof(ULONG), value);
}

static void wait_register(void *base)
{
    UNREFERENCED_PARAMETER(base);
    KeStallExecutionProcessor(5);
}

static NTSTATUS status_for(MUYU_RESULT result)
{
    switch (result) {
    case BusReady: return STATUS_SUCCESS;
    case BusDenied: return STATUS_ACCESS_DENIED;
    case BusNack: return STATUS_NO_SUCH_DEVICE;
    case BusTimeout:
    case BusStuck: return STATUS_IO_TIMEOUT;
    case BusShortRead: return STATUS_DEVICE_DATA_ERROR;
    case BusBadFifo:
    case BusTransferError: return STATUS_IO_DEVICE_ERROR;
    default: return STATUS_DEVICE_NOT_READY;
    }
}

static NTSTATUS execute(WDFDEVICE device, TARGET *client, const UCHAR *selector,
                        ULONG tx, UCHAR *output, ULONG rx, MUYU_RESULT *result)
{
    const MUYU_PORT *port = client->port;
    CONTROLLER *controller = ControllerContext(device);
    static const MUYU_RESULT reasons[] = {
        BusReady, BusClockOff, BusClockOff, BusNoXo, BusClockQueryFailed, BusMapFailed
    };
    MUYU_CLOCK clock = {0};
    MUYU_ENGINE engine = { .read = read_register, .write = write_register, .wait = wait_register };
    NTSTATUS status = guarded_engine(device, &controller->resources, port->votes, TRUE, &clock, &engine.context);
    if (status != STATUS_SUCCESS) {
        *result = reasons[clock.result];
        return status;
    }
    engine.slot = clock.slot;
    *result = MuyuRead(&engine, port, client->address, selector, tx, output, rx);
    if (engine.stopped)
        controller->stopped = TRUE;
    MmUnmapIoSpace(engine.context, UKE_GENI_SE_SPAN);
    return status_for(*result);
}

static NTSTATUS guarded_read(WDFDEVICE device, TARGET *client, const UCHAR *selector,
                             ULONG tx, UCHAR *output, ULONG rx)
{
    CONTROLLER *controller = ControllerContext(device);
    if (!client->port || client->port != controller->port ||
        !MuyuAllowed(client->port, client->address, selector, tx, rx))
        return STATUS_ACCESS_DENIED;
    if (controller->stopped)
        return STATUS_DEVICE_NOT_READY;
    WDFKEY key;
    DECLARE_CONST_UNICODE_STRING(maskName, L"EnabledBuses");
    ULONG mask = 0;
    NTSTATUS status = WdfDriverOpenParametersRegistryKey(WdfGetDriver(), KEY_QUERY_VALUE | KEY_SET_VALUE,
                                                          WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status))
        return status;
    MUYU_RESULT result = BusDenied;
    if (NT_SUCCESS(WdfRegistryQueryULong(key, &maskName, &mask)) && MuyuEnabled(client->port, mask)) {
        status = execute(device, client, selector, tx, output, rx, &result);
    } else {
        status = STATUS_ACCESS_DENIED;
    }
    WCHAR field[] = L"Result0";
    UNICODE_STRING name;
    field[RTL_NUMBER_OF(field) - 2] = L"0123456789ABCDEF"[client->port->number];
    RtlInitUnicodeString(&name, field);
    WdfRegistryAssignULong(key, &name, result);
    RtlCopyMemory(field, L"Status", 6 * sizeof(WCHAR));
    WdfRegistryAssignULong(key, &name, (ULONG)status);
    WdfRegistryClose(key);
    return status;
}

static PUCHAR transfer_buffer(SPBREQUEST request, ULONG index, SPB_TRANSFER_DIRECTION direction, ULONG *length)
{
    SPB_TRANSFER_DESCRIPTOR transfer;
    PMDL mdl = NULL;
    SPB_TRANSFER_DESCRIPTOR_INIT(&transfer);
    SpbRequestGetTransferParameters(request, index, &transfer, &mdl);
    if (!mdl || mdl->Next || transfer.Direction != direction || transfer.DelayInUs ||
        transfer.TransferLength < 1 || transfer.TransferLength > 2 ||
        MmGetMdlByteCount(mdl) != transfer.TransferLength)
        return NULL;
    *length = (ULONG)transfer.TransferLength;
    return MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
}

static VOID reject_single(WDFDEVICE device, SPBTARGET target, SPBREQUEST request, size_t length)
{
    UNREFERENCED_PARAMETER(device);
    UNREFERENCED_PARAMETER(target);
    UNREFERENCED_PARAMETER(length);
    WdfRequestSetInformation((WDFREQUEST)request, 0);
    SpbRequestComplete(request, STATUS_NOT_SUPPORTED);
}

static VOID sequence(WDFDEVICE device, SPBTARGET target, SPBREQUEST request, ULONG count)
{
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    ULONG tx = 0, rx = 0;
    if (count == 2 && KeGetCurrentIrql() == PASSIVE_LEVEL &&
        WdfRequestGetRequestorMode((WDFREQUEST)request) == KernelMode) {
        PUCHAR command = transfer_buffer(request, 0, SpbTransferDirectionToDevice, &tx);
        PUCHAR output = transfer_buffer(request, 1, SpbTransferDirectionFromDevice, &rx);
        if (command && output) {
            UCHAR selector[2] = { command[0], tx == 2 ? command[1] : 0 };
            status = guarded_read(device, TargetContext(target), selector, tx, output, rx);
        }
    }
    WdfRequestSetInformation((WDFREQUEST)request, NT_SUCCESS(status) ? tx + rx : 0);
    SpbRequestComplete(request, status);
}

static NTSTATUS add_controller(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);
    WDF_PNPPOWER_EVENT_CALLBACKS callbacks;
    WDF_OBJECT_ATTRIBUTES attributes;
    SPB_CONTROLLER_CONFIG config;
    WDFDEVICE device;
    NTSTATUS status = SpbDeviceInitConfig(init);
    if (!NT_SUCCESS(status))
        return status;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&callbacks);
    callbacks.EvtDevicePrepareHardware = prepare;
    callbacks.EvtDeviceD0Entry = enter;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &callbacks);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, CONTROLLER);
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
    status = SpbDeviceInitialize(device, &config);
    if (!NT_SUCCESS(status))
        return status;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, TARGET);
    SpbControllerSetTargetAttributes(device, &attributes);
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, add_controller);
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
