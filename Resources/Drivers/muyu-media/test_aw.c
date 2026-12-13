#include "awprobe.h"
#define RESHUB_USE_HELPER_ROUTINES
#include <reshub.h>
#include <spb.h>
#include "spb_bus.h"

typedef enum {
    Transfer, Open, Create, Query, Hub, Missing, NotI2c, Path
} FAULT;

typedef struct {
    ULONG slot;
    BOOLEAN open;
    BOOLEAN deleted;
} MOCK_TARGET;

static struct {
    const MUYU_PORT *port;
    const MUYU_AW_CONNECTION *items;
    CM_PARTIAL_RESOURCE_DESCRIPTOR resources[MUYU_AW_COUNT];
    MOCK_TARGET targets[MUYU_AW_COUNT + 1];
    FAULT fault;
    ULONG slot;
    NTSTATUS status;
    ULONG_PTR bytes;
    ULONG observed;
    ULONG created;
    ULONG queries;
    ULONG reads;
    KIRQL irql;
    BOOLEAN canceled;
    ULONG line;
    NTSTATUS completed;
    ULONG_PTR returned;
    MUYU_AW_REPORT report;
} mock;

#define CHECK(test) do { if (!(test) && !mock.line) mock.line = __LINE__; } while (0)

static NTSTATUS FakeCreate(WDFIOTARGET *output)
{
    if (mock.fault == Create && mock.created == mock.slot + 1)
        return mock.status;
    CHECK(mock.created <= MUYU_AW_COUNT);
    if (mock.created > MUYU_AW_COUNT)
        return STATUS_INVALID_PARAMETER;
    *output = (WDFIOTARGET)&mock.targets[mock.created++];
    return STATUS_SUCCESS;
}

static NTSTATUS FakePath(PUNICODE_STRING path, ULONG low, ULONG high)
{
    for (ULONG index = 0; index < MUYU_AW_COUNT; ++index) {
        const MUYU_AW_CONNECTION *item = &mock.items[index];
        if (item->id.LowPart != low || (ULONG)item->id.HighPart != high)
            continue;
        UCHAR address = 0;
        CHECK(MuyuTarget(mock.port, item->properties, (ULONG)item->size, &address));
        CHECK(address >= MUYU_AW_FIRST && address < MUYU_AW_FIRST + MUYU_AW_COUNT);
        if (mock.fault == Path && address == MUYU_AW_FIRST + mock.slot)
            return mock.status;
        path->Buffer[0] = address;
        path->Length = sizeof(WCHAR);
        return STATUS_SUCCESS;
    }
    CHECK(FALSE);
    return STATUS_INVALID_PARAMETER;
}

static NTSTATUS FakeOpen(WDFIOTARGET handle, const WDF_IO_TARGET_OPEN_PARAMS *params)
{
    MOCK_TARGET *target = (MOCK_TARGET *)handle;
    CHECK(params->Type == WdfIoTargetOpenByName && params->CreateDisposition == FILE_OPEN);
    if (target == mock.targets) {
        CHECK(params->ShareAccess == (FILE_SHARE_READ | FILE_SHARE_WRITE));
        CHECK(params->TargetDeviceName.Length == sizeof(RESOURCE_HUB_DEVICE_NAME) - sizeof(WCHAR));
        if (mock.fault == Hub)
            return mock.status;
    } else {
        CHECK(!params->ShareAccess && !mock.reads && mock.targets[0].deleted);
        CHECK(params->TargetDeviceName.Length == sizeof(WCHAR));
        target->slot = params->TargetDeviceName.Buffer[0] - MUYU_AW_FIRST;
        CHECK(target->slot == mock.created - 2);
        if (mock.fault == Open && target->slot == mock.slot)
            return mock.status;
    }
    target->open = TRUE;
    return STATUS_SUCCESS;
}

static void FakeClose(WDFIOTARGET handle, BOOLEAN remove)
{
    MOCK_TARGET *target = (MOCK_TARGET *)handle;
    CHECK(!target->deleted && target->open != remove);
    target->open = FALSE;
    target->deleted = remove;
}

static NTSTATUS FakeSend(WDFIOTARGET handle, WDFREQUEST request, ULONG code,
                         PWDF_MEMORY_DESCRIPTOR input, PWDF_MEMORY_DESCRIPTOR output,
                         PWDF_REQUEST_SEND_OPTIONS options, ULONG_PTR *bytes)
{
    MOCK_TARGET *target = (MOCK_TARGET *)handle;
    CHECK(target->open && !request && !mock.irql);
    CHECK(input->Type == WdfMemoryDescriptorTypeBuffer && options->Flags == WDF_REQUEST_SEND_OPTION_TIMEOUT);
    if (target == mock.targets) {
        CHECK(code == IOCTL_RH_QUERY_CONNECTION_PROPERTIES && options->Timeout == WDF_REL_TIMEOUT_IN_MS(250));
        CHECK(output && output->Type == WdfMemoryDescriptorTypeBuffer && mock.queries < MUYU_AW_COUNT);
        if (!output || mock.queries >= MUYU_AW_COUNT)
            return STATUS_INVALID_PARAMETER;
        const RH_QUERY_CONNECTION_PROPERTIES_INPUT_BUFFER *query = input->u.BufferType.Buffer;
        const MUYU_AW_CONNECTION *item = &mock.items[mock.queries++];
        CHECK(input->u.BufferType.Length == sizeof(*query) && query->Version == 1);
        CHECK(query->QueryType == ConnectionIdType && query->u.ConnectionId.QuadPart == item->id.QuadPart);
        CHECK(output->u.BufferType.Length == sizeof(item->properties));
        if (mock.fault == Query && mock.queries == mock.slot + 1)
            return mock.status;
        RtlCopyMemory(output->u.BufferType.Buffer, item->properties, sizeof(item->properties));
        *bytes = item->size;
        return STATUS_SUCCESS;
    }
    CHECK(code == IOCTL_SPB_EXECUTE_SEQUENCE && options->Timeout == WDF_REL_TIMEOUT_IN_MS(100));
    CHECK(!output && mock.created == MUYU_AW_COUNT + 1 && target->slot == mock.reads);
    CHECK(input->u.BufferType.Length == sizeof(SPB_TRANSFER_LIST_AND_ENTRIES(2)));
    const SPB_TRANSFER_LIST *sequence = input->u.BufferType.Buffer;
    CHECK(sequence->Size == sizeof(*sequence) && !sequence->Reserved && sequence->TransferCount == 2);
    const SPB_TRANSFER_LIST_ENTRY *command = sequence->Transfers;
    const SPB_TRANSFER_LIST_ENTRY *reply = (const SPB_TRANSFER_LIST_ENTRY *)(sequence + 1);
    CHECK(command->Direction == SpbTransferDirectionToDevice && !command->DelayInUs);
    CHECK(reply->Direction == SpbTransferDirectionFromDevice && !reply->DelayInUs);
    CHECK(command->Buffer.Format == SpbTransferBufferFormatSimple && reply->Buffer.Format == SpbTransferBufferFormatSimple);
    const UCHAR *selector = command->Buffer.Simple.Buffer;
    CHECK(MuyuAllowed(mock.port, (UCHAR)(MUYU_AW_FIRST + target->slot), selector,
                      command->Buffer.Simple.BufferCb, reply->Buffer.Simple.BufferCb));
    CHECK(command->Buffer.Simple.BufferCb == 1 && selector[0] == 0 && reply->Buffer.Simple.BufferCb == 2);
    BOOLEAN inject = mock.fault == Transfer && mock.reads == mock.slot;
    ++mock.reads;
    UCHAR *buffer = reply->Buffer.Simple.Buffer;
    ULONG observed = inject ? mock.observed : 0x2113;
    buffer[0] = (UCHAR)(observed >> 8);
    buffer[1] = (UCHAR)observed;
    *bytes = inject ? mock.bytes : 3;
    return inject ? mock.status : STATUS_SUCCESS;
}

static NTSTATUS FakeOutput(WDFREQUEST request, size_t size, PVOID *buffer)
{
    CHECK(request == (WDFREQUEST)&mock && size == sizeof(mock.report));
    *buffer = &mock.report;
    return STATUS_SUCCESS;
}

static void FakeComplete(WDFREQUEST request, NTSTATUS status, ULONG_PTR returned)
{
    CHECK(request == (WDFREQUEST)&mock && mock.completed == STATUS_PENDING);
    mock.completed = status;
    mock.returned = returned;
}

#define WdfObjectGetTypedContextWorker(handle, type) (handle)
#define WdfIoQueueGetDevice(queue) ((WDFDEVICE)(queue))
#define WdfRequestIsCanceled(request) (mock.canceled)
#define WdfRequestRetrieveOutputBuffer(request, size, buffer, length) FakeOutput(request, size, buffer)
#define WdfRequestCompleteWithInformation FakeComplete
#define WdfIoTargetCreate(device, attributes, output) ((void)(device), FakeCreate(output))
#define WdfIoTargetOpen FakeOpen
#define WdfIoTargetClose(handle) FakeClose(handle, FALSE)
#define WdfObjectDelete(handle) FakeClose(handle, TRUE)
#define WdfCmResourceListGetCount(list) ((void)(list), mock.fault == Missing ? 3U : MUYU_AW_COUNT)
#define WdfCmResourceListGetDescriptor(list, index) (&mock.resources[index])
#define RESOURCE_HUB_CREATE_PATH_FROM_ID FakePath
#define WdfIoTargetSendIoctlSynchronously FakeSend
#define KeGetCurrentIrql() (mock.irql)
#define DRIVER_INITIALIZE static __attribute__((unused)) DRIVER_INITIALIZE
#include "spb.c"
#include "muyuawid.c"

static NTSTATUS Dispatch(AW_CONTEXT *context, ULONG code, ULONG input, ULONG output)
{
    mock.completed = STATUS_PENDING;
    Control((WDFQUEUE)context, (WDFREQUEST)&mock, output, input, code);
    CHECK(mock.completed != STATUS_PENDING);
    CHECK(mock.returned == (code == IOCTL_MUYU_AW_REPORT && !mock.completed ? sizeof(mock.report) : 0));
    return mock.completed;
}

int RunAwCase(const MUYU_AW_CONNECTION *items, FAULT fault, ULONG slot, NTSTATUS status,
              ULONG_PTR bytes, ULONG observed, NTSTATUS *result, MUYU_AW_REPORT *report)
{
    AW_CONTEXT context = {0};
    WDFDEVICE device = (WDFDEVICE)&context;
    RtlZeroMemory(&mock, sizeof(mock));
    mock.items = items;
    mock.port = MuyuPort(0x0088C000);
    CHECK(mock.port && MuyuEnabled(mock.port, 0x800) && !MuyuEnabled(mock.port, 0));
    mock.fault = fault;
    mock.slot = slot;
    mock.status = status;
    mock.bytes = bytes;
    mock.observed = observed;
    for (ULONG index = 0; index < MUYU_AW_COUNT; ++index) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR resource = &mock.resources[index];
        resource->Type = CmResourceTypeConnection;
        resource->u.Connection.Class = CM_RESOURCE_CONNECTION_CLASS_SERIAL;
        resource->u.Connection.Type = fault == NotI2c && index == slot ?
            CM_RESOURCE_CONNECTION_TYPE_SERIAL_SPI : CM_RESOURCE_CONNECTION_TYPE_SERIAL_I2C;
        resource->u.Connection.IdLowPart = items[index].id.LowPart;
        resource->u.Connection.IdHighPart = items[index].id.HighPart;
    }
    *result = Prepare(device, NULL, (WDFCMRESLIST)mock.resources);
    CHECK(mock.created <= 1 && !mock.reads);
    if (*result == STATUS_SUCCESS) {
        CHECK(mock.queries == MUYU_AW_COUNT && mock.targets[0].deleted);
        CHECK(Dispatch(&context, IOCTL_MUYU_AW_REPORT, 0, sizeof(*report)) == STATUS_DEVICE_NOT_READY);
        CHECK(Dispatch(&context, IOCTL_MUYU_AW_PROBE, 1, 0) == STATUS_INVALID_PARAMETER);
        CHECK(Dispatch(&context, IOCTL_MUYU_AW_PROBE, 0, 1) == STATUS_INVALID_PARAMETER);
        CHECK(Dispatch(&context, IOCTL_MUYU_AW_REPORT, 0, sizeof(*report) - 1) == STATUS_INVALID_PARAMETER);
        CHECK(Dispatch(&context, IOCTL_MUYU_AW_REPORT, 1, sizeof(*report)) == STATUS_INVALID_PARAMETER);
        CHECK(Dispatch(&context, IOCTL_SPB_EXECUTE_SEQUENCE, 0, 0) == STATUS_INVALID_DEVICE_REQUEST);
        mock.canceled = TRUE;
        CHECK(Dispatch(&context, IOCTL_MUYU_AW_PROBE, 0, 0) == STATUS_CANCELLED);
        mock.canceled = FALSE;
        mock.irql = DISPATCH_LEVEL;
        CHECK(Dispatch(&context, IOCTL_MUYU_AW_PROBE, 0, 0) == STATUS_INVALID_DEVICE_STATE);
        CHECK(MuyuAwProbe(NULL, report) == STATUS_INVALID_DEVICE_STATE);
        mock.irql = PASSIVE_LEVEL;
        WDFIOTARGET duplicate[MUYU_AW_COUNT] = {(WDFIOTARGET)device, (WDFIOTARGET)device};
        CHECK(MuyuAwProbe(duplicate, report) == STATUS_DEVICE_CONFIGURATION_ERROR);
        CHECK(MuyuAwProbe(NULL, report) == STATUS_DEVICE_CONFIGURATION_ERROR);
        CHECK(!mock.reads && mock.created == 1 && !context.issued);
        *result = Dispatch(&context, IOCTL_MUYU_AW_PROBE, 0, 0);
        ULONG reads = mock.reads, created = mock.created;
        CHECK(Dispatch(&context, IOCTL_MUYU_AW_REPORT, 0, sizeof(*report)) == STATUS_SUCCESS);
        *report = mock.report;
        CHECK(report->status == *result && report->version == MUYU_AW_VERSION);
        CHECK(report->attempted == (1U << reads) - 1);
        CHECK(Dispatch(&context, IOCTL_MUYU_AW_PROBE, 0, 0) == STATUS_INVALID_DEVICE_STATE);
        CHECK(Dispatch(&context, IOCTL_MUYU_AW_REPORT, 0, sizeof(*report)) == STATUS_SUCCESS);
        CHECK(mock.reads == reads && mock.created == created);
        for (ULONG index = 0; index < sizeof(*report); ++index)
            CHECK(((UCHAR *)report)[index] == ((UCHAR *)&mock.report)[index]);
    } else {
        CHECK(!context.ready && Dispatch(&context, IOCTL_MUYU_AW_PROBE, 0, 0) == STATUS_INVALID_DEVICE_STATE);
        CHECK(!mock.reads);
    }
    CHECK(Release(device, NULL) == STATUS_SUCCESS);
    CHECK(Dispatch(&context, IOCTL_MUYU_AW_REPORT, 0, sizeof(*report)) == STATUS_INVALID_DEVICE_STATE);
    for (ULONG index = 0; index < mock.created; ++index)
        CHECK(mock.targets[index].deleted && !mock.targets[index].open);
    return (int)mock.line;
}
