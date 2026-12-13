#pragma once

#include <acpiioct.h>

#define MUYU_BRANCH_BYTES 0x48U

typedef struct {
    PHYSICAL_ADDRESS engine;
    PHYSICAL_ADDRESS branch;
    ULONG gsi;
} MUYU_RESOURCES;

typedef enum {
    ClockReady, ClockNoVotes, ClockOff, ClockNoXo, ClockQueryFailed, ClockMapFailed
} MUYU_CLOCK_RESULT;

typedef struct {
    MUYU_CLOCK_RESULT result;
    ULONG votes;
    ULONG branch;
    ULONG slot;
} MUYU_CLOCK;

static NTSTATUS controller_resources(WDFCMRESLIST raw, WDFCMRESLIST translated, MUYU_RESOURCES *out)
{
    MUYU_RESOURCES resources = {0};
    const USHORT access = CM_RESOURCE_MEMORY_READ_ONLY | CM_RESOURCE_MEMORY_WRITE_ONLY;
    if (WdfCmResourceListGetCount(raw) != 3 || WdfCmResourceListGetCount(translated) != 3)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (ULONG index = 0; index < 3; ++index) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR original = WdfCmResourceListGetDescriptor(raw, index);
        PCM_PARTIAL_RESOURCE_DESCRIPTOR resource = WdfCmResourceListGetDescriptor(translated, index);
        if (!original || !resource || original->Type != resource->Type)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        if (resource->Type == CmResourceTypeInterrupt && !resources.gsi &&
            !(original->Flags & (CM_RESOURCE_INTERRUPT_LATCHED | CM_RESOURCE_INTERRUPT_MESSAGE)) &&
            original->ShareDisposition == CmResourceShareDeviceExclusive) {
            resources.gsi = original->u.Interrupt.Vector;
            continue;
        }
        if (resource->Type != CmResourceTypeMemory ||
            original->u.Memory.Start.QuadPart != resource->u.Memory.Start.QuadPart ||
            original->u.Memory.Length != resource->u.Memory.Length ||
            ((original->Flags ^ resource->Flags) & access))
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        if (!resources.engine.QuadPart && resource->u.Memory.Length == UKE_GENI_SE_SPAN &&
            (resource->Flags & access) == CM_RESOURCE_MEMORY_READ_WRITE)
            resources.engine = resource->u.Memory.Start;
        else if (!resources.branch.QuadPart && resource->u.Memory.Length == MUYU_BRANCH_BYTES &&
                 (resource->Flags & access) == CM_RESOURCE_MEMORY_READ_ONLY)
            resources.branch = resource->u.Memory.Start;
        else
            return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    if (!resources.engine.QuadPart || !resources.branch.QuadPart || !resources.gsi)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    *out = resources;
    return STATUS_SUCCESS;
}

static NTSTATUS read_votes(WDFDEVICE device, ULONG *votes)
{
    ACPI_EVAL_INPUT_BUFFER_V1 query = {0};
    ACPI_EVAL_OUTPUT_BUFFER_V1 reply = {0};
    WDF_MEMORY_DESCRIPTOR input, output;
    WDF_REQUEST_SEND_OPTIONS options;
    ULONG_PTR count = 0;
    *votes = 0;
    query.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE_V1;
    RtlCopyMemory(query.MethodName, "GCLK", 4);
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&input, &query, sizeof(query));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&output, &reply, sizeof(reply));
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, WDF_REL_TIMEOUT_IN_MS(25));
    NTSTATUS status = WdfIoTargetSendIoctlSynchronously(WdfDeviceGetIoTarget(device), NULL,
        IOCTL_ACPI_EVAL_METHOD_V1, &input, &output, &options, &count);
    if (status == STATUS_TIMEOUT)
        return STATUS_IO_TIMEOUT;
    if (status != STATUS_SUCCESS)
        return NT_SUCCESS(status) ? STATUS_IO_DEVICE_ERROR : status;
    if (count != sizeof(reply) || reply.Length != count ||
        reply.Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE_V1 || reply.Count != 1 ||
        reply.Argument[0].Type != ACPI_METHOD_ARGUMENT_INTEGER ||
        reply.Argument[0].DataLength != sizeof(ULONG) || reply.Argument[0].Argument == MAXULONG)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    *votes = reply.Argument[0].Argument;
    return STATUS_SUCCESS;
}

static NTSTATUS sample_clocks(WDFDEVICE device, PULONG branch, ULONG mask, MUYU_CLOCK *clock, ULONG *xo)
{
    clock->result = ClockQueryFailed;
    clock->branch = MAXULONG;
    NTSTATUS status = read_votes(device, &clock->votes);
    if (status != STATUS_SUCCESS)
        return status;
    clock->result = ClockNoVotes;
    if (!mask || (clock->votes & mask) != mask)
        return STATUS_DEVICE_NOT_READY;
    clock->result = ClockOff;
    clock->branch = READ_REGISTER_ULONG(branch);
    if ((clock->branch & 0xD0000000U) || !UkeI2cIsBranchClockReady(clock->branch, 0))
        return STATUS_DEVICE_NOT_READY;
    clock->result = ClockNoXo;
    ULONG dfs = READ_REGISTER_ULONG(branch + 0x20 / sizeof(ULONG));
    if (dfs == MAXULONG)
        return STATUS_DEVICE_NOT_READY;
    ULONG slots = 0;
    for (ULONG index = 0; index < ((dfs & 1) ? 8U : 1U); ++index) {
        ULONG offset = (dfs & 1) ? 0x28 + 4 * index : 0x10;
        ULONG config = READ_REGISTER_ULONG(branch + offset / sizeof(ULONG));
        if (config == MAXULONG)
            return STATUS_DEVICE_NOT_READY;
        if ((config & 0x371FU) == 1U)
            slots |= 1U << index;
    }
    if (!slots)
        return STATUS_DEVICE_NOT_READY;
    *xo = slots;
    return STATUS_SUCCESS;
}

static NTSTATUS inspect_clocks(WDFDEVICE device, const MUYU_RESOURCES *resources, ULONG mask,
                               MUYU_CLOCK *clock)
{
    ULONG first = 0, second = 0;
    clock->result = ClockMapFailed;
    clock->branch = MAXULONG;
    clock->slot = 0;
    PULONG branch = MmMapIoSpaceEx(resources->branch, MUYU_BRANCH_BYTES, PAGE_READONLY | PAGE_NOCACHE);
    if (!branch)
        return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS status = sample_clocks(device, branch, mask, clock, &first);
    if (status == STATUS_SUCCESS)
        status = sample_clocks(device, branch, mask, clock, &second);
    MmUnmapIoSpace(branch, MUYU_BRANCH_BYTES);
    if (status == STATUS_SUCCESS) {
        clock->slot = first & second;
        if (!clock->slot)
            return STATUS_DEVICE_NOT_READY;
        clock->result = ClockReady;
    }
    return status;
}

static NTSTATUS guarded_engine(WDFDEVICE device, const MUYU_RESOURCES *resources, ULONG mask,
                               BOOLEAN writable, MUYU_CLOCK *clock, PVOID *mapped)
{
    ULONG first, second;
    *mapped = NULL;
    clock->result = ClockMapFailed;
    clock->slot = MAXULONG;
    PULONG branch = MmMapIoSpaceEx(resources->branch, MUYU_BRANCH_BYTES, PAGE_READONLY | PAGE_NOCACHE);
    if (!branch)
        return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS status = sample_clocks(device, branch, mask, clock, &first);
    if (status == STATUS_SUCCESS) {
        PULONG engine = MmMapIoSpaceEx(resources->engine, UKE_GENI_SE_SPAN,
                                      (writable ? PAGE_READWRITE : PAGE_READONLY) | PAGE_NOCACHE);
        if (!engine) {
            clock->result = ClockMapFailed;
            status = STATUS_INSUFFICIENT_RESOURCES;
        } else {
            status = sample_clocks(device, branch, mask, clock, &second);
            if (status == STATUS_SUCCESS) {
                clock->slot = READ_REGISTER_ULONG(engine + UKE_GENI_CLK_SEL / sizeof(ULONG));
                if (clock->slot > 7 || !(first & second & (1U << clock->slot)))
                    status = STATUS_DEVICE_NOT_READY;
            }
            if (status == STATUS_SUCCESS) {
                clock->result = ClockReady;
                *mapped = engine;
            } else {
                MmUnmapIoSpace(engine, UKE_GENI_SE_SPAN);
            }
        }
    }
    MmUnmapIoSpace(branch, MUYU_BRANCH_BYTES);
    return status;
}
