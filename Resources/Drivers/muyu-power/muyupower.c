#include <ntddk.h>
#include <wdf.h>
#include "power.h"
#include "rails.h"

#ifdef MUYU_WITH_KEYS
NTSTATUS MuyuKeysInit(WDFDEVICE device, void **keys);
void MuyuKeysPoll(void *keys, MUYU_READ_BYTES readBytes, void *context);
void MuyuKeysRelease(void *keys);
#endif

typedef struct {
    PUCHAR core;
    PUCHAR observer;
    MUYU_OBSERVER bus;
    MUYU_RAIL_BUS rails;
    MUYU_RAIL_SNAPSHOT lastRails;
    WDFTIMER timer;
    WDFWAITLOCK lock;
    BOOLEAN active;
    ULONGLONG nextSample;
    MUYU_POWER last;
    void *keys;
} POWER_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(POWER_CONTEXT, PowerContext)
DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD AddPower;
static EVT_WDF_DEVICE_PREPARE_HARDWARE PreparePower;
static EVT_WDF_DEVICE_RELEASE_HARDWARE ReleasePower;
static EVT_WDF_DEVICE_D0_ENTRY StartPower;
static EVT_WDF_DEVICE_D0_EXIT StopPower;
static EVT_WDF_TIMER PollPower;
static EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL QueryPower;

static unsigned long ReadCore(void *opaque, unsigned long offset)
{
    POWER_CONTEXT *context = opaque;
    return READ_REGISTER_ULONG((PULONG)(context->core + offset));
}

static unsigned long ReadObserver(void *opaque, unsigned long offset)
{
    POWER_CONTEXT *context = opaque;
    return READ_REGISTER_ULONG((PULONG)(context->observer + offset));
}

static void SubmitRead(void *opaque, unsigned long offset, unsigned long command)
{
    POWER_CONTEXT *context = opaque;
    WRITE_REGISTER_ULONG((PULONG)(context->observer + offset), command);
}

static void Delay(void)
{
    KeStallExecutionProcessor(1);
}

static NTSTATUS PreparePower(WDFDEVICE device, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(raw);
    POWER_CONTEXT *context = PowerContext(device);
    PHYSICAL_ADDRESS core = {0}, observer = {0};
    if (WdfCmResourceListGetCount(translated) != 2) return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (ULONG index = 0; index < 2; ++index) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR resource = WdfCmResourceListGetDescriptor(translated, index);
        if (!resource || resource->Type != CmResourceTypeMemory ||
            resource->ShareDisposition == CmResourceShareShared) return STATUS_DEVICE_CONFIGURATION_ERROR;
        PHYSICAL_ADDRESS start = resource->u.Memory.Start;
        ULONG length = resource->u.Memory.Length;
        if (start.QuadPart == MUYU_CORE_BASE && length == MUYU_CORE_SIZE)
            core = start;
        else if (start.QuadPart == MUYU_OBSERVER_BASE && length == MUYU_OBSERVER_SIZE &&
                 !(resource->Flags & CM_RESOURCE_MEMORY_READ_ONLY))
            observer = start;
        else
            return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (!core.QuadPart || !observer.QuadPart) return STATUS_DEVICE_CONFIGURATION_ERROR;
    context->core = MmMapIoSpaceEx(core, MUYU_CORE_SIZE, PAGE_READONLY | PAGE_NOCACHE);
    if (!context->core) return STATUS_INSUFFICIENT_RESOURCES;
    context->observer = MmMapIoSpaceEx(observer, MUYU_OBSERVER_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (!context->observer) {
        MmUnmapIoSpace(context->core, MUYU_CORE_SIZE);
        context->core = NULL;
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    context->bus.core = ReadCore;
    context->bus.observer = ReadObserver;
    context->bus.readCommand = SubmitRead;
    context->bus.delay = Delay;
    context->bus.context = context;
    return STATUS_SUCCESS;
}

static void DrainPower(POWER_CONTEXT *context)
{
    WdfWaitLockAcquire(context->lock, NULL);
    context->active = FALSE;
    WdfWaitLockRelease(context->lock);
    WdfTimerStop(context->timer, TRUE);
    RtlZeroMemory(&context->rails, sizeof(context->rails));
    RtlZeroMemory(&context->lastRails, sizeof(context->lastRails));
#ifdef MUYU_WITH_KEYS
    if (context->keys) {
        MuyuKeysRelease(context->keys);
        context->keys = NULL;
    }
#endif
}

static NTSTATUS ReleasePower(WDFDEVICE device, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(translated);
    POWER_CONTEXT *context = PowerContext(device);
    DrainPower(context);
    if (context->observer) MmUnmapIoSpace(context->observer, MUYU_OBSERVER_SIZE);
    if (context->core) MmUnmapIoSpace(context->core, MUYU_CORE_SIZE);
    context->observer = NULL;
    context->core = NULL;
    return STATUS_SUCCESS;
}

static NTSTATUS StartPower(WDFDEVICE device, WDF_POWER_DEVICE_STATE previous)
{
    UNREFERENCED_PARAMETER(previous);
    POWER_CONTEXT *context = PowerContext(device);
    if (!MuyuScanObserver(&context->bus)) return STATUS_DEVICE_NOT_READY;
    const ULONG powerMask = (1UL << MuyuBclChannel) | (1UL << MuyuTypeCChannel);
#ifdef MUYU_WITH_KEYS
    const ULONG keysMask = (1UL << MuyuPonChannel) | (1UL << MuyuGpioChannel);
    if ((context->bus.blocked & keysMask) != keysMask) {
        NTSTATUS status = MuyuKeysInit(device, &context->keys);
        if (!NT_SUCCESS(status)) return status;
    }
#endif
    if (!context->keys && (context->bus.blocked & powerMask) == powerMask) return STATUS_DEVICE_NOT_READY;
    MuyuRailsStart(&context->rails, &context->bus);
    RtlZeroMemory(&context->last, sizeof(context->last));
    context->nextSample = 0;
    context->active = TRUE;
    WdfTimerStart(context->timer, WDF_REL_TIMEOUT_IN_MS(1));
    return STATUS_SUCCESS;
}

static NTSTATUS StopPower(WDFDEVICE device, WDF_POWER_DEVICE_STATE target)
{
    UNREFERENCED_PARAMETER(target);
    DrainPower(PowerContext(device));
    return STATUS_SUCCESS;
}

static void PollPower(WDFTIMER timer)
{
    POWER_CONTEXT *context = PowerContext((WDFDEVICE)WdfTimerGetParentObject(timer));
    ULONGLONG now = KeQueryInterruptTime();
    MUYU_POWER sample = {0};
    MUYU_RAIL_SNAPSHOT supplies = {0};
    ULONG interval = 1000;
#ifdef MUYU_WITH_KEYS
    if (context->keys) {
        MuyuKeysPoll(context->keys, MuyuReadBytes, &context->bus);
        interval = 20;
    }
#endif
    if (now >= context->nextSample) {
        sample.version = 1;
        sample.bclValid = MuyuReadBcl(MuyuReadBytes, &context->bus, &sample.bcl);
        sample.portValid = MuyuReadPort(MuyuReadBytes, &context->bus, &sample.port);
        supplies.version = 1;
        for (unsigned index = 0; index < MuyuRailCount; ++index)
            supplies.result[index] = MuyuReadRail(&context->rails, (MUYU_RAIL_ID)index, &supplies.sample[index]);
        context->nextSample = now + 10000000ULL;
    }
    WdfWaitLockAcquire(context->lock, NULL);
    if (context->active) {
        if (sample.version) {
            sample.sequence = context->last.sequence + 1;
            context->last = sample;
            supplies.sequence = sample.sequence;
            context->lastRails = supplies;
        }
        context->last.blockedChannels = context->bus.blocked;
        WdfTimerStart(timer, WDF_REL_TIMEOUT_IN_MS(interval));
    }
    WdfWaitLockRelease(context->lock);
}

static void QueryPower(WDFQUEUE queue, WDFREQUEST request, size_t outputSize, size_t inputSize, ULONG code)
{
    POWER_CONTEXT *context = PowerContext(WdfIoQueueGetDevice(queue));
    if ((code != IOCTL_MUYU_POWER_QUERY && code != IOCTL_MUYU_RAILS_QUERY) || inputSize) {
        WdfRequestComplete(request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
    BOOLEAN rails = code == IOCTL_MUYU_RAILS_QUERY;
    size_t length = rails ? sizeof(MUYU_RAIL_SNAPSHOT) : sizeof(MUYU_POWER);
    if (outputSize < length) {
        WdfRequestComplete(request, STATUS_BUFFER_TOO_SMALL);
        return;
    }
    PVOID snapshot;
    NTSTATUS status = WdfRequestRetrieveOutputBuffer(request, length, &snapshot, NULL);
    if (NT_SUCCESS(status)) {
        WdfWaitLockAcquire(context->lock, NULL);
        if (!context->active || !context->last.version)
            status = STATUS_DEVICE_NOT_READY;
        else if (rails)
            RtlCopyMemory(snapshot, &context->lastRails, length);
        else
            RtlCopyMemory(snapshot, &context->last, length);
        WdfWaitLockRelease(context->lock);
    }
    WdfRequestCompleteWithInformation(request, status, NT_SUCCESS(status) ? length : 0);
}

static NTSTATUS AddPower(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    UNREFERENCED_PARAMETER(driver);
    static const GUID interfaceId = MUYU_POWER_INTERFACE;
    WDF_PNPPOWER_EVENT_CALLBACKS callbacks;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_IO_QUEUE_CONFIG queue;
    WDF_TIMER_CONFIG timer;
    WDFDEVICE device;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&callbacks);
    callbacks.EvtDevicePrepareHardware = PreparePower;
    callbacks.EvtDeviceReleaseHardware = ReleasePower;
    callbacks.EvtDeviceD0Entry = StartPower;
    callbacks.EvtDeviceD0Exit = StopPower;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &callbacks);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, POWER_CONTEXT);
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    NTSTATUS status = WdfDeviceCreate(&init, &attributes, &device);
    if (!NT_SUCCESS(status)) return status;
    POWER_CONTEXT *context = PowerContext(device);
    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.ParentObject = device;
    status = WdfWaitLockCreate(&attributes, &context->lock);
    if (!NT_SUCCESS(status)) return status;
    WDF_TIMER_CONFIG_INIT(&timer, PollPower);
    timer.AutomaticSerialization = FALSE;
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfTimerCreate(&timer, &attributes, &context->timer);
    if (!NT_SUCCESS(status)) return status;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchSequential);
    queue.PowerManaged = WdfTrue;
    queue.EvtIoDeviceControl = QueryPower;
    status = WdfIoQueueCreate(device, &queue, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) return status;
    return WdfDeviceCreateDeviceInterface(device, &interfaceId, NULL);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, AddPower);
    return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
