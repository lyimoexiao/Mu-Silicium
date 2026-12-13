#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <winioctl.h>
#include <assert.h>
#include <stdio.h>
#include "uke_qup_i2c_hw.h"
#include <acpiioct.h>

typedef LONG NTSTATUS;
typedef LARGE_INTEGER PHYSICAL_ADDRESS;
typedef void *WDFDEVICE;
typedef struct { void *buffer; ULONG length; } WDF_MEMORY_DESCRIPTOR;
typedef struct { ULONG flags, timeout; } WDF_REQUEST_SEND_OPTIONS;
typedef struct {
    ULONG Type, Flags, ShareDisposition;
    union {
        struct { PHYSICAL_ADDRESS Start; ULONG Length; } Memory;
        struct { ULONG Vector; } Interrupt;
    } u;
} RESOURCE, *PCM_PARTIAL_RESOURCE_DESCRIPTOR;
typedef struct { ULONG count; RESOURCE entries[5]; } LIST, *WDFCMRESLIST;

enum { CmResourceTypeMemory = 3, CmResourceTypeInterrupt = 2, CmResourceShareDeviceExclusive = 1,
       CM_RESOURCE_INTERRUPT_LATCHED = 1, CM_RESOURCE_INTERRUPT_MESSAGE = 2,
       CM_RESOURCE_MEMORY_READ_WRITE = 0, CM_RESOURCE_MEMORY_READ_ONLY = 1, CM_RESOURCE_MEMORY_WRITE_ONLY = 2,
       WDF_REQUEST_SEND_OPTION_TIMEOUT = 1 };
#define NT_SUCCESS(status) ((status) >= 0)
#define MAXULONG 0xFFFFFFFFUL
#define WdfCmResourceListGetCount(list) ((list)->count)
#define WdfCmResourceListGetDescriptor(list, pos) (&(list)->entries[pos])
#define WdfDeviceGetIoTarget(device) (device)
#define WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(desc, ptr, size) (*(desc) = (WDF_MEMORY_DESCRIPTOR){ptr, size})
#define WDF_REQUEST_SEND_OPTIONS_INIT(opts, value) ((opts)->flags = (value))
#define WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(opts, value) ((opts)->timeout = (value))
#define WDF_REL_TIMEOUT_IN_MS(value) (value)

typedef enum {
    Valid, Zero, Missing, AllOnes, BadSignature, BadCount, BadLength, BadType, BadWidth,
    ShortReply, LongReply, Timeout, Error, Pending, Off, InvalidBranch, InvalidDfs, InvalidConfig, LostXo
} FAULT;
static struct {
    ULONG branch[18], engine[UKE_GENI_SE_SPAN / 4], mask, missing;
    unsigned calls, engineReads, branchReads, maps, live, failMap, when;
    BOOLEAN writable, clocksOnly;
    FAULT fault;
} mock;

static NTSTATUS WdfIoTargetSendIoctlSynchronously(WDFDEVICE target, void *request, ULONG ioctl,
    WDF_MEMORY_DESCRIPTOR *input, WDF_MEMORY_DESCRIPTOR *output, WDF_REQUEST_SEND_OPTIONS *options,
    ULONG_PTR *bytes)
{
    ACPI_EVAL_INPUT_BUFFER_V1 *query = input->buffer;
    ACPI_EVAL_OUTPUT_BUFFER_V1 *reply = output->buffer;
    assert(target == &mock && !request && ioctl == IOCTL_ACPI_EVAL_METHOD_V1);
    assert(input->length == sizeof(*query) && sizeof(*query) == 8 && output->length == sizeof(*reply));
    assert(query->Signature == ACPI_EVAL_INPUT_BUFFER_SIGNATURE_V1 && !memcmp(query->MethodName, "GCLK", 4));
    assert(options->flags == WDF_REQUEST_SEND_OPTION_TIMEOUT && options->timeout == 25);
    assert(++mock.calls <= 2 && mock.maps == (mock.clocksOnly ? 1 : mock.calls) && !mock.engineReads);
    reply->Signature = ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE_V1;
    reply->Count = 1;
    *bytes = reply->Length = sizeof(*reply);
    reply->Argument[0].Type = ACPI_METHOD_ARGUMENT_INTEGER;
    reply->Argument[0].DataLength = sizeof(ULONG);
    reply->Argument[0].Argument = mock.mask;
    if (mock.calls == mock.when) {
        switch (mock.fault) {
        case Valid: break;
        case Zero: reply->Argument[0].Argument = 0; break;
        case Missing: reply->Argument[0].Argument &= ~mock.missing; break;
        case AllOnes: reply->Argument[0].Argument = MAXULONG; break;
        case BadSignature: reply->Signature ^= 1; break;
        case BadCount: ++reply->Count; break;
        case BadLength: --reply->Length; break;
        case BadType: reply->Argument[0].Type = ACPI_METHOD_ARGUMENT_STRING; break;
        case BadWidth: reply->Argument[0].DataLength = 8; break;
        case ShortReply: --*bytes; break;
        case LongReply: ++*bytes; break;
        case Timeout: return STATUS_TIMEOUT;
        case Error: return STATUS_UNSUCCESSFUL;
        case Pending: return STATUS_PENDING;
        case Off: mock.branch[0] = 0x80000002; break;
        case InvalidBranch: mock.branch[0] = MAXULONG; break;
        case InvalidDfs: mock.branch[8] = MAXULONG; break;
        case InvalidConfig: mock.branch[17] = MAXULONG; break;
        case LostXo: mock.branch[10] = 0; break;
        }
    }
    return STATUS_SUCCESS;
}

static PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS address, ULONG size, ULONG flags)
{
    assert(++mock.maps <= 2);
    if (mock.maps == 1) {
        assert(address.QuadPart == 0x118284 && size == sizeof(mock.branch));
        assert(flags == (PAGE_READONLY | PAGE_NOCACHE));
    } else {
        assert(address.QuadPart == 0xA8C000 && size == sizeof(mock.engine));
        assert(flags == ((mock.writable ? PAGE_READWRITE : PAGE_READONLY) | PAGE_NOCACHE));
    }
    if (mock.failMap == mock.maps)
        return NULL;
    mock.live |= mock.maps;
    return mock.maps == 1 ? mock.branch : mock.engine;
}

static void MmUnmapIoSpace(PVOID address, ULONG size)
{
    unsigned bit = address == mock.branch ? 1 : 2;
    assert(address == mock.branch || address == mock.engine);
    assert((mock.live & bit) && size == (bit == 1 ? sizeof(mock.branch) : sizeof(mock.engine)));
    mock.live &= ~bit;
}

static ULONG READ_REGISTER_ULONG(PULONG address)
{
    if (address == mock.engine + UKE_GENI_CLK_SEL / sizeof(ULONG)) {
        assert(mock.calls == 2 && mock.live == 3 && mock.branchReads == 2);
        ++mock.engineReads;
    } else {
        assert((mock.live & 1) && address >= mock.branch && address < mock.branch + 18);
        if (address == mock.branch)
            ++mock.branchReads;
    }
    return *address;
}

#include "gclk.h"

static MUYU_RESOURCES resources;
static unsigned cases;

static void test_resources(void)
{
    LIST raw = { .count = 3 };
    raw.entries[0].Type = raw.entries[2].Type = CmResourceTypeMemory;
    raw.entries[0].u.Memory.Start.QuadPart = 0x118284;
    raw.entries[0].u.Memory.Length = 0x48;
    raw.entries[0].Flags = CM_RESOURCE_MEMORY_READ_ONLY;
    raw.entries[1].Type = CmResourceTypeInterrupt;
    raw.entries[1].ShareDisposition = CmResourceShareDeviceExclusive;
    raw.entries[1].u.Interrupt.Vector = 0x184;
    raw.entries[2].u.Memory.Start.QuadPart = 0xA8C000;
    raw.entries[2].u.Memory.Length = 0x4000;
    LIST translated = raw;
    translated.entries[1].u.Interrupt.Vector = 99;
    assert(!controller_resources(&raw, &translated, &resources) && resources.gsi == 0x184);
    for (unsigned count = 0; count <= 5; ++count) {
        if (count != 3) {
            raw.count = translated.count = count;
            assert(controller_resources(&raw, &translated, &resources) == STATUS_DEVICE_CONFIGURATION_ERROR);
        }
    }
    raw.count = translated.count = 3;
    translated.entries[0].Flags = 0;
    assert(controller_resources(&raw, &translated, &resources) == STATUS_DEVICE_CONFIGURATION_ERROR);
    translated = raw;
    translated.entries[2].u.Memory.Start.QuadPart++;
    assert(controller_resources(&raw, &translated, &resources) == STATUS_DEVICE_CONFIGURATION_ERROR);
    translated = raw;
    raw.entries[1].Flags = CM_RESOURCE_INTERRUPT_LATCHED;
    assert(controller_resources(&raw, &translated, &resources) == STATUS_DEVICE_CONFIGURATION_ERROR);
    raw = translated;
    raw.entries[0] = translated.entries[0] = raw.entries[2];
    assert(controller_resources(&raw, &translated, &resources) == STATUS_DEVICE_CONFIGURATION_ERROR);
}

static void setup(ULONG mask)
{
    memset(&mock, 0, sizeof(mock));
    mock.mask = mask;
    mock.branch[8] = 1;
    mock.branch[10] = 1;
}

static void check_guard(BOOLEAN success)
{
    PVOID mapped = (PVOID)&mock;
    MUYU_CLOCK clock = {0};
    NTSTATUS status = guarded_engine(&mock, &resources, mock.mask, mock.writable, &clock, &mapped);
    if (success) {
        assert(!status && mapped == mock.engine && mock.engineReads == 1 && mock.calls == 2);
        assert(clock.result == ClockReady && clock.votes == mock.mask && mock.live == 2);
        MmUnmapIoSpace(mapped, UKE_GENI_SE_SPAN);
    } else {
        assert(!NT_SUCCESS(status) && !mapped && clock.result != ClockReady);
        if (mock.fault != Valid) {
            assert(mock.calls == mock.when && !mock.engineReads);
            if (mock.fault == Timeout)
                assert(status == STATUS_IO_TIMEOUT);
            if (mock.fault == Error)
                assert(status == STATUS_UNSUCCESSFUL);
        }
    }
    assert(!mock.live);
    ++cases;
}

static void check_clocks(BOOLEAN success)
{
    MUYU_CLOCK clock = {0};
    mock.clocksOnly = TRUE;
    NTSTATUS status = inspect_clocks(&mock, &resources, mock.mask, &clock);
    assert(mock.maps == 1 && !mock.engineReads && !mock.live);
    if (success) {
        assert(status == STATUS_SUCCESS && mock.calls == 2 && mock.branchReads == 2);
        assert(clock.result == ClockReady && clock.slot == 1 && clock.votes == mock.mask);
    } else {
        assert(!NT_SUCCESS(status) && clock.result != ClockReady && !clock.slot);
    }
    ++cases;
}

int main(void)
{
    const ULONG masks[] = {0x023C0000, 0x007C0000, 0x10F, 0x8F, 0x1F};
    test_resources();
    for (unsigned pos = 0; pos < 5; ++pos) {
        ULONG mask = masks[pos];
        setup(mask);
        check_clocks(TRUE);
        setup(mask);
        mock.failMap = 1;
        check_clocks(FALSE);
        for (ULONG state = 0; state < 16; ++state) {
            setup(mask);
            mock.branch[0] = state << 28;
            check_clocks(state == 0 || state == 2);
            setup(mask);
            mock.branch[0] = state << 28;
            check_guard(state == 0 || state == 2);
        }
        for (unsigned when = 1; when <= 2; ++when) {
            for (int fault = Zero; fault <= LostXo; ++fault) {
                if (fault == Missing)
                    continue;
                setup(mask);
                mock.fault = (FAULT)fault;
                mock.when = when;
                check_guard(FALSE);
                setup(mask);
                mock.fault = (FAULT)fault;
                mock.when = when;
                check_clocks(FALSE);
            }
            for (ULONG bit = 1; bit; bit <<= 1) {
                if (mask & bit) {
                    setup(mask);
                    mock.fault = Missing;
                    mock.when = when;
                    mock.missing = bit;
                    check_guard(FALSE);
                }
            }
            setup(mask);
            mock.failMap = when;
            check_guard(FALSE);
        }
        for (ULONG slot = 0; slot < 8; ++slot) {
            setup(mask);
            mock.engine[UKE_GENI_CLK_SEL / 4] = slot;
            mock.branch[10 + slot] = 1;
            mock.writable = TRUE;
            check_guard(TRUE);
        }
        setup(mask);
        mock.branch[8] = 0;
        mock.branch[4] = 1;
        check_guard(TRUE);
        setup(mask);
        mock.engine[UKE_GENI_CLK_SEL / 4] = MAXULONG;
        check_guard(FALSE);
    }
    printf("PASS strict raw/translated resources and %u GCLK cases across five vote masks, both samples and map cleanup\n", cases);
    return 0;
}
