#include <ntddk.h>
#include <wdf.h>
#include "observer.h"

typedef struct {
    PHYSICAL_ADDRESS Base;
} ADSP_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(ADSP_CONTEXT, AdspContext)
DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD AddDevice;
static EVT_WDF_DEVICE_PREPARE_HARDWARE Prepare;
static EVT_WDF_DEVICE_RELEASE_HARDWARE Release;
static EVT_WDF_IO_QUEUE_IO_READ ReadReport;

static AdspWord ReadSmem(const void *context, AdspWord offset)
{
    if ((offset & 3) || offset > MUYU_SMEM_SIZE - 4)
        return 0;
    return READ_REGISTER_ULONG((volatile ULONG *)((const UCHAR *)context + offset));
}

static NTSTATUS Prepare(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(raw);
    if (WdfCmResourceListGetCount(translated) != 1)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    PCM_PARTIAL_RESOURCE_DESCRIPTOR resource = WdfCmResourceListGetDescriptor(translated, 0);
    if (!resource || resource->Type != CmResourceTypeMemory ||
        (resource->Flags & CM_RESOURCE_MEMORY_WRITEABILITY_MASK) != CM_RESOURCE_MEMORY_READ_ONLY ||
        resource->u.Memory.Start.QuadPart != MUYU_SMEM_BASE ||
        resource->u.Memory.Length != MUYU_SMEM_SIZE)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    AdspContext(device)->Base = resource->u.Memory.Start;
    return STATUS_SUCCESS;
}

static NTSTATUS Release(WDFDEVICE device, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(translated);
    AdspContext(device)->Base.QuadPart = 0;
    return STATUS_SUCCESS;
}

static void ReadReport(WDFQUEUE queue, WDFREQUEST request, size_t length)
{
    PHYSICAL_ADDRESS base = AdspContext(WdfIoQueueGetDevice(queue))->Base;
    if (base.QuadPart != MUYU_SMEM_BASE || length != sizeof(AdspReport)) {
        WdfRequestComplete(request, STATUS_INVALID_PARAMETER);
        return;
    }
    PVOID output = NULL;
    NTSTATUS status = WdfRequestRetrieveOutputBuffer(request, sizeof(AdspReport), &output, NULL);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(request, status);
        return;
    }
    PVOID smem = MmMapIoSpaceEx(base, MUYU_SMEM_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (!smem) {
        WdfRequestComplete(request, STATUS_INSUFFICIENT_RESOURCES);
        return;
    }
    MuyuAdspObserve(ReadSmem, smem, MUYU_SMEM_SIZE, output);
    MmUnmapIoSpace(smem, MUYU_SMEM_SIZE);
    WdfRequestCompleteWithInformation(request, STATUS_SUCCESS, sizeof(AdspReport));
}

static NTSTATUS AddDevice(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);
    DECLARE_CONST_UNICODE_STRING(name, L"\\Device\\MuyuAdsp");
    DECLARE_CONST_UNICODE_STRING(link, L"\\DosDevices\\Global\\MuyuAdsp");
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
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, ADSP_CONTEXT);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfDeviceCreate(&init, &attributes, &device);
    if (!NT_SUCCESS(status))
        return status;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchSequential);
    queue.PowerManaged = WdfTrue;
    queue.EvtIoRead = ReadReport;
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
