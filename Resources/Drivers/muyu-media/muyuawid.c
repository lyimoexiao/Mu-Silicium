#include "awprobe.h"
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>

typedef struct {
    LARGE_INTEGER ids[MUYU_AW_COUNT];
    MUYU_AW_REPORT report;
    BOOLEAN ready;
    BOOLEAN issued;
} AW_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AW_CONTEXT, AwContext)
DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD AddDevice;
static EVT_WDF_DEVICE_PREPARE_HARDWARE Prepare;
static EVT_WDF_DEVICE_RELEASE_HARDWARE Release;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL Control;

static NTSTATUS OpenTarget(WDFDEVICE device, PCUNICODE_STRING path, ULONG share, WDFIOTARGET *result)
{
    WDFIOTARGET target;
    WDF_IO_TARGET_OPEN_PARAMS params;
    NTSTATUS status = WdfIoTargetCreate(device, WDF_NO_OBJECT_ATTRIBUTES, &target);
    if (status != STATUS_SUCCESS)
        return MuyuAwStatus(status);
    WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&params, path, GENERIC_READ | GENERIC_WRITE);
    params.ShareAccess = share;
    status = WdfIoTargetOpen(target, &params);
    if (status != STATUS_SUCCESS) {
        WdfObjectDelete(target);
        return MuyuAwStatus(status);
    }
    *result = target;
    return STATUS_SUCCESS;
}

static void CloseTarget(WDFIOTARGET target)
{
    WdfIoTargetClose(target);
    WdfObjectDelete(target);
}

static NTSTATUS QueryConnection(WDFIOTARGET hub, MUYU_AW_CONNECTION *item)
{
    RH_QUERY_CONNECTION_PROPERTIES_INPUT_BUFFER query = {0};
    WDF_MEMORY_DESCRIPTOR input, output;
    WDF_REQUEST_SEND_OPTIONS options;
    query.Version = RH_QUERY_CONNECTION_PROPERTIES_INPUT_VERSION;
    query.QueryType = ConnectionIdType;
    query.u.ConnectionId = item->id;
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&input, &query, sizeof(query));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&output, item->properties, sizeof(item->properties));
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, WDF_REL_TIMEOUT_IN_MS(250));
    return MuyuAwStatus(WdfIoTargetSendIoctlSynchronously(hub, NULL, IOCTL_RH_QUERY_CONNECTION_PROPERTIES,
                                                         &input, &output, &options, &item->size));
}

static NTSTATUS Prepare(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(raw);
    AW_CONTEXT *context = AwContext(device);
    MUYU_AW_CONNECTION items[MUYU_AW_COUNT] = {0};
    DECLARE_CONST_UNICODE_STRING(path, RESOURCE_HUB_DEVICE_NAME);
    WDFIOTARGET hub;
    RtlZeroMemory(context, sizeof(*context));
    if (WdfCmResourceListGetCount(translated) != MUYU_AW_COUNT)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (ULONG index = 0; index < MUYU_AW_COUNT; ++index) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR resource = WdfCmResourceListGetDescriptor(translated, index);
        if (!resource || resource->Type != CmResourceTypeConnection ||
            resource->u.Connection.Class != CM_RESOURCE_CONNECTION_CLASS_SERIAL ||
            resource->u.Connection.Type != CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        items[index].id.LowPart = resource->u.Connection.IdLowPart;
        items[index].id.HighPart = resource->u.Connection.IdHighPart;
        if (!items[index].id.QuadPart)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        for (ULONG other = 0; other < index; ++other)
            if (items[index].id.QuadPart == items[other].id.QuadPart)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    NTSTATUS status = OpenTarget(device, &path, FILE_SHARE_READ | FILE_SHARE_WRITE, &hub);
    if (status != STATUS_SUCCESS)
        return status;
    for (ULONG index = 0; index < MUYU_AW_COUNT; ++index) {
        status = QueryConnection(hub, &items[index]);
        if (status != STATUS_SUCCESS)
            break;
    }
    CloseTarget(hub);
    if (status != STATUS_SUCCESS)
        return status;
    status = MuyuAwConnections(items, MUYU_AW_COUNT, context->ids);
    context->ready = status == STATUS_SUCCESS;
    return status;
}

static NTSTATUS Release(WDFDEVICE device, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(translated);
    RtlZeroMemory(AwContext(device), sizeof(AW_CONTEXT));
    return STATUS_SUCCESS;
}

static NTSTATUS ProbeOnce(WDFDEVICE device, AW_CONTEXT *context)
{
    WDFIOTARGET targets[MUYU_AW_COUNT] = {0};
    MUYU_AW_REPORT *report = &context->report;
    if (context->issued)
        return STATUS_INVALID_DEVICE_STATE;
    context->issued = TRUE;
    for (ULONG slot = 0; slot < MUYU_AW_COUNT; ++slot) {
        WCHAR buffer[RESOURCE_HUB_PATH_CHARS];
        UNICODE_STRING path;
        LARGE_INTEGER id = context->ids[slot];
        RtlInitEmptyUnicodeString(&path, buffer, sizeof(buffer));
        NTSTATUS status = RESOURCE_HUB_CREATE_PATH_FROM_ID(&path, id.LowPart, id.HighPart);
        if (status == STATUS_SUCCESS)
            status = OpenTarget(device, &path, 0, &targets[slot]);
        if (status != STATUS_SUCCESS) {
            MuyuAwInitReport(report);
            report->openFailed = 1U << slot;
            report->status = report->channel[slot].status = MuyuAwStatus(status);
            break;
        }
    }
    if (!report->openFailed)
        MuyuAwProbe(targets, report);
    for (ULONG slot = 0; slot < MUYU_AW_COUNT; ++slot)
        if (targets[slot])
            CloseTarget(targets[slot]);
    return report->status;
}

static void Control(WDFQUEUE queue, WDFREQUEST request, size_t outputBytes, size_t inputBytes, ULONG code)
{
    WDFDEVICE device = WdfIoQueueGetDevice(queue);
    AW_CONTEXT *context = AwContext(device);
    NTSTATUS status;
    ULONG_PTR returned = 0;
    if (!context->ready || KeGetCurrentIrql() != PASSIVE_LEVEL)
        status = STATUS_INVALID_DEVICE_STATE;
    else if (code != IOCTL_MUYU_AW_PROBE && code != IOCTL_MUYU_AW_REPORT)
        status = STATUS_INVALID_DEVICE_REQUEST;
    else if (inputBytes || outputBytes != (code == IOCTL_MUYU_AW_REPORT ? sizeof(context->report) : 0))
        status = STATUS_INVALID_PARAMETER;
    else if (WdfRequestIsCanceled(request))
        status = STATUS_CANCELLED;
    else if (code == IOCTL_MUYU_AW_PROBE)
        status = ProbeOnce(device, context);
    else if (!context->issued)
        status = STATUS_DEVICE_NOT_READY;
    else {
        PVOID output = NULL;
        status = MuyuAwStatus(WdfRequestRetrieveOutputBuffer(request, sizeof(context->report), &output, NULL));
        if (status == STATUS_SUCCESS) {
            RtlCopyMemory(output, &context->report, sizeof(context->report));
            returned = sizeof(context->report);
        }
    }
    WdfRequestCompleteWithInformation(request, status, returned);
}

static NTSTATUS AddDevice(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\MuyuAwId");
    DECLARE_CONST_UNICODE_STRING(link, L"\\DosDevices\\Global\\MuyuAwId");
    DECLARE_CONST_UNICODE_STRING(acl, L"D:P(A;;GA;;;SY)(A;;GR;;;BA)");
    WDF_PNPPOWER_EVENT_CALLBACKS callbacks;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_IO_QUEUE_CONFIG queue;
    WDFDEVICE device;
    WdfDeviceInitSetDeviceType(init, FILE_DEVICE_UNKNOWN);
    WdfDeviceInitSetIoType(init, WdfDeviceIoBuffered);
    WdfDeviceInitSetCharacteristics(init, FILE_DEVICE_SECURE_OPEN, TRUE);
    WdfDeviceInitSetExclusive(init, TRUE);
    NTSTATUS status = WdfDeviceInitAssignName(init, &name);
    if (!NT_SUCCESS(status))
        return status;
    status = WdfDeviceInitAssignSDDLString(init, &acl);
    if (!NT_SUCCESS(status))
        return status;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&callbacks);
    callbacks.EvtDevicePrepareHardware = Prepare;
    callbacks.EvtDeviceReleaseHardware = Release;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &callbacks);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, AW_CONTEXT);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfDeviceCreate(&init, &attributes, &device);
    if (!NT_SUCCESS(status))
        return status;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchSequential);
    queue.PowerManaged = WdfTrue;
    queue.EvtIoDeviceControl = Control;
    status = WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status))
        return status;
    return WdfDeviceCreateSymbolicLink(device, &link);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, AddDevice);
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
