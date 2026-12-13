#include <ntddk.h>
#include <wdf.h>
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>
#include <spb.h>
#include "backlight.h"

typedef struct {
    WDFIOTARGET targets[2];
} LIGHT_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(LIGHT_CONTEXT, LightContext)
DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD AddLight;
static EVT_WDF_DEVICE_PREPARE_HARDWARE PrepareLight;
static EVT_WDF_DEVICE_RELEASE_HARDWARE ReleaseLight;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL QueryLight;

static NTSTATUS OpenTarget(WDFDEVICE device, PUNICODE_STRING name, ULONG share, WDFIOTARGET *result)
{
    WDF_IO_TARGET_OPEN_PARAMS params;
    WDFIOTARGET target;
    NTSTATUS status = WdfIoTargetCreate(device, WDF_NO_OBJECT_ATTRIBUTES, &target);
    if (!NT_SUCCESS(status)) return status;
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&params, name, GENERIC_READ | GENERIC_WRITE);
    params.ShareAccess = share;
    status = WdfIoTargetOpen(target, &params);
    if (!NT_SUCCESS(status)) {
        WdfObjectDelete(target);
        return status;
    }
    *result = target;
    return STATUS_SUCCESS;
}

static NTSTATUS FindBus(WDFIOTARGET hub, LARGE_INTEGER id, int *bus)
{
    RH_QUERY_CONNECTION_PROPERTIES_INPUT_BUFFER query = {0};
    union {
        RH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER header;
        UCHAR bytes[128];
    } reply = {0};
    const ULONG start = FIELD_OFFSET(RH_QUERY_CONNECTION_PROPERTIES_OUTPUT_BUFFER, ConnectionProperties);
    WDF_MEMORY_DESCRIPTOR input, output;
    WDF_REQUEST_SEND_OPTIONS options;
    ULONG_PTR count = 0;
    query.Version = RH_QUERY_CONNECTION_PROPERTIES_INPUT_VERSION;
    query.QueryType = ConnectionIdType;
    query.u.ConnectionId = id;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&input, &query, sizeof(query));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&output, &reply, sizeof(reply));
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, WDF_REL_TIMEOUT_IN_MS(250));
    NTSTATUS status = WdfIoTargetSendIoctlSynchronously(hub, NULL, IOCTL_RH_QUERY_CONNECTION_PROPERTIES,
                                                       &input, &output, &options, &count);
    if (!NT_SUCCESS(status)) return status;
    if (count < start || count > sizeof(reply) ||
        reply.header.Version != RH_QUERY_CONNECTION_PROPERTIES_OUTPUT_VERSION ||
        reply.header.PropertiesLength > count - start) return STATUS_DEVICE_CONFIGURATION_ERROR;
    *bus = MuyuLightBus(reply.bytes + start, reply.header.PropertiesLength);
    return *bus < 0 ? STATUS_DEVICE_CONFIGURATION_ERROR : STATUS_SUCCESS;
}

static void CloseTargets(LIGHT_CONTEXT *context)
{
    for (unsigned bus = 0; bus < 2; ++bus) {
        if (context->targets[bus]) {
            WdfIoTargetClose(context->targets[bus]);
            WdfObjectDelete(context->targets[bus]);
            context->targets[bus] = NULL;
        }
    }
}

static NTSTATUS PrepareLight(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(raw);
    LIGHT_CONTEXT *context = LightContext(device);
    LARGE_INTEGER ids[2] = {0};
    ULONG found = 0;
    for (ULONG index = 0; index < WdfCmResourceListGetCount(translated); ++index) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR resource = WdfCmResourceListGetDescriptor(translated, index);
        if (!resource || resource->Type != CmResourceTypeConnection ||
            resource->u.Connection.Class != CM_RESOURCE_CONNECTION_CLASS_SERIAL ||
            resource->u.Connection.Type != CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C || found == 2)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        ids[found].LowPart = resource->u.Connection.IdLowPart;
        ids[found].HighPart = resource->u.Connection.IdHighPart;
        ++found;
    }
    if (found != 2 || ids[0].QuadPart == ids[1].QuadPart) return STATUS_DEVICE_CONFIGURATION_ERROR;

    UNICODE_STRING path;
    RtlInitUnicodeString(&path, RESOURCE_HUB_DEVICE_NAME);
    WDFIOTARGET hub;
    int buses[2] = {-1, -1};
    NTSTATUS status = OpenTarget(device, &path, FILE_SHARE_READ | FILE_SHARE_WRITE, &hub);
    if (!NT_SUCCESS(status)) return status;
    for (unsigned index = 0; index < 2; ++index) {
        status = FindBus(hub, ids[index], &buses[index]);
        if (!NT_SUCCESS(status)) break;
    }
    WdfIoTargetClose(hub);
    WdfObjectDelete(hub);
    if (!NT_SUCCESS(status)) return status;
    if (buses[0] == buses[1]) return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (unsigned index = 0; index < 2; ++index) {
        WCHAR buffer[RESOURCE_HUB_PATH_CHARS];
        UNICODE_STRING connection;
        RtlInitEmptyUnicodeString(&connection, buffer, sizeof(buffer));
        status = RESOURCE_HUB_CREATE_PATH_FROM_ID(&connection, ids[index].LowPart, ids[index].HighPart);
        if (NT_SUCCESS(status))
            status = OpenTarget(device, &connection, 0, &context->targets[buses[index]]);
        if (!NT_SUCCESS(status)) {
            CloseTargets(context);
            return status;
        }
    }
    return STATUS_SUCCESS;
}

static NTSTATUS ReleaseLight(WDFDEVICE device, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(translated);
    CloseTargets(LightContext(device));
    return STATUS_SUCCESS;
}

static long ReadRegister(void *target, unsigned char address, unsigned char *value)
{
    if (address != 4 && address != 5 && address != 8) return STATUS_INVALID_PARAMETER;
    SPB_TRANSFER_LIST_AND_ENTRIES(2) transfers;
    WDF_MEMORY_DESCRIPTOR input;
    WDF_REQUEST_SEND_OPTIONS options;
    ULONG_PTR count = 0;
    UCHAR data = 0;
    SPB_TRANSFER_LIST_INIT(&transfers.List, 2);
    transfers.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionToDevice, 0, &address, 1);
    transfers.ExtraTransfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionFromDevice, 0, &data, 1);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&input, &transfers, sizeof(transfers));
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, WDF_REL_TIMEOUT_IN_MS(100));
    NTSTATUS status = WdfIoTargetSendIoctlSynchronously((WDFIOTARGET)target, NULL,
        IOCTL_SPB_EXECUTE_SEQUENCE, &input, NULL, &options, &count);
    if (!NT_SUCCESS(status)) return status;
    if (count != 2) return STATUS_DEVICE_DATA_ERROR;
    *value = data;
    return STATUS_SUCCESS;
}

static void QueryLight(WDFQUEUE queue, WDFREQUEST request, size_t outputSize, size_t inputSize, ULONG code)
{
    LIGHT_CONTEXT *context = LightContext(WdfIoQueueGetDevice(queue));
    if (code != IOCTL_MUYU_BACKLIGHT_QUERY || inputSize) {
        WdfRequestComplete(request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
    if (outputSize < sizeof(MUYU_BACKLIGHT)) {
        WdfRequestComplete(request, STATUS_BUFFER_TOO_SMALL);
        return;
    }
    MUYU_BACKLIGHT *snapshot;
    NTSTATUS status = WdfRequestRetrieveOutputBuffer(request, sizeof(*snapshot), (PVOID *)&snapshot, NULL);
    if (NT_SUCCESS(status) &&
        !MuyuReadLights(ReadRegister, context->targets[0], context->targets[1], snapshot))
        status = STATUS_DEVICE_DATA_ERROR;
    WdfRequestCompleteWithInformation(request, status, NT_SUCCESS(status) ? sizeof(*snapshot) : 0);
}

static NTSTATUS AddLight(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);
    static const GUID interfaceId = MUYU_BACKLIGHT_INTERFACE;
    WDF_PNPPOWER_EVENT_CALLBACKS callbacks;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_IO_QUEUE_CONFIG queue;
    WDFDEVICE device;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&callbacks);
    callbacks.EvtDevicePrepareHardware = PrepareLight;
    callbacks.EvtDeviceReleaseHardware = ReleaseLight;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &callbacks);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, LIGHT_CONTEXT);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    NTSTATUS status = WdfDeviceCreate(&init, &attributes, &device);
    if (!NT_SUCCESS(status)) return status;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchSequential);
    queue.PowerManaged = WdfTrue;
    queue.EvtIoDeviceControl = QueryLight;
    status = WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) return status;
    return WdfDeviceCreateDeviceInterface(device, &interfaceId, NULL);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, AddLight);
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
