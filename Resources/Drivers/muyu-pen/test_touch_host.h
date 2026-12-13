#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <ntstatus.h>
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define MUYU_THP 1
#define NT_SUCCESS(status) ((NTSTATUS)(status) >= 0)
#define NT_ASSERT assert
#define Trace(...) ((void)0)
#define REPORTID_FINGER 1
#define FINGER_STATUS 1
#define ReportPen(...) unexpectedCall()
#define ReportObjects ReportObjectsInternal
#define MuyuRecord(name, value) ((void)0)
typedef int TOUCH_SCREEN_PROPERTIES, WDFQUEUE, WDFTIMER;
#include <nt36xxx/muyu_thp.h>
#include "types.inc"
#include "muyu_pen_touch.h"

_Static_assert(TOUCH_READ_BYTES == 5435 && MUYU_PEN_WIRE_BYTES == TOUCH_READ_BYTES, "wire length");
_Static_assert(DEFAULT_SPB_BUFFER_SIZE >= TOUCH_READ_BYTES, "test assumes the preallocated THP buffer");
_Static_assert(MUYU_FRAME_BYTES == 5433, "event length");

_Static_assert(sizeof(HID_INPUT_REPORT) == 62, "packed THP HID input report");
static HID_INPUT_REPORT latest;
static int blocked, sent, filterReads;
static uint64_t nowUs;
static MuyuPenState *pen;
static MuyuPenRead routed;
static NTSTATUS pageStatus, busStatus;
static ULONG_PTR transferred;
static unsigned reads, opens;
static int locks, loadCalibration;
static uint8_t wire[TOUCH_READ_BYTES], eventGuard[MUYU_FRAME_BYTES + 2];
static unsigned unexpected;

static NTSTATUS unexpectedCall(void)
{
    ++unexpected;
    return STATUS_UNSUCCESSFUL;
}

static NTSTATUS TchSendReport(WDFQUEUE queue, HID_INPUT_REPORT *report)
{
    assert(!queue && !locks && report->TouchReport.ContactCount <= MUYU_CONTACTS);
    if (blocked)
        return STATUS_DEVICE_BUSY;
    latest = *report;
    ++sent;
    return STATUS_SUCCESS;
}

typedef struct {
    int SpbLock;
    UCHAR ReadMemory[DEFAULT_SPB_BUFFER_SIZE];
} SPB_CONTEXT;
typedef struct {
    FT5X_CONTROLLER_CONTEXT *TouchContext;
    SPB_CONTEXT I2CContext;
    REPORT_CONTEXT ReportContext;
    LONG PollEnabled;
    BOOLEAN PollRecorded;
} MOCK_DEVICE, *PDEVICE_EXTENSION;
static MOCK_DEVICE device;
static ULONG waitMs;

#define nt36xxx_set_page(bus, address) (assert((bus) == &device.I2CContext && (address) == EVENT_BUF_ADDR), pageStatus)
#define WdfWaitLockAcquire(lock, timeout) (assert(locks == (lock)), ++locks)
#define WdfWaitLockRelease(lock) (assert(locks == (lock) + 1), --locks)
#define SpbDoWriteDataSynchronously(...) unexpectedCall()
#define WdfMemoryCreate(attrs, pool, tag, size, memory, dest) (*(dest) = NULL, unexpectedCall())
#define WdfObjectDelete(memory) unexpectedCall()
#define WdfMemoryGetBuffer(buffer, size) (buffer)
#define WDF_MEMORY_DESCRIPTOR_INIT_HANDLE(desc, memory, offset) ((desc)->buffer = NULL, (desc)->count = 0, unexpectedCall())
#define WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(desc, data, bytes) ((desc)->buffer = (data), (desc)->count = (bytes))
#define WDF_REQUEST_SEND_OPTIONS_INIT(options, flags) (*(options) = 0)
#define WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(options, value) (*(options) = (value))
#define WDF_REL_TIMEOUT_IN_MS(delay) (delay)
#define WdfIoTargetSendReadSynchronously(target, request, desc, offset, opts, count) receive(desc, opts, count)
#define GetDeviceContext(handle) (&device)
#define WdfTimerStart(timer, delay) (assert((timer) == 1), waitMs = (delay))
#define KeQueryInterruptTimePrecise(counter) (*(counter) = nowUs * 10u)
typedef void *WDFMEMORY;
typedef int WDF_REQUEST_SEND_OPTIONS;
typedef struct { PUCHAR buffer; ULONG count; } WDF_MEMORY_DESCRIPTOR;

static NTSTATUS receive(WDF_MEMORY_DESCRIPTOR *descriptor, int *timeout, ULONG_PTR *completed)
{
    assert(locks == 2 && *timeout == 500);
    assert(descriptor->count == sizeof(wire) && descriptor->buffer == device.I2CContext.ReadMemory);
    ++reads;
    memcpy(descriptor->buffer, wire, min(transferred, sizeof(wire)));
    *completed = transferred;
    return busStatus;
}

typedef int WDFKEY;
typedef const wchar_t *UNICODE_STRING;
#define RTL_CONSTANT_STRING(name) (name)
#define PASSIVE_LEVEL 0
#define KeGetCurrentIrql() PASSIVE_LEVEL
#define WdfDriverOpenParametersRegistryKey(driver, mode, attrs, key) (*(key) = 1, ++opens, STATUS_SUCCESS)
#define WdfRegistryClose(key) assert((key) == 1)
#define WdfRegistryQueryULong(key, name, target) (assert(!wcscmp(*(name), L"CalTarget")), *(target) = 2, STATUS_SUCCESS)
#define WdfRegistryQueryValue(key, name, len, dest, count, type) getMapping(*(name), dest, count, type)

static NTSTATUS getMapping(UNICODE_STRING name, MUYU_CALIBRATION *dest, ULONG *count, ULONG *type)
{
    assert(!wcscmp(name, L"CalMatrix"));
    if (!loadCalibration)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    *dest = (MUYU_CALIBRATION){2, 0, {65536, 0, 0}, {0, 65536, 0}};
    *count = sizeof(*dest);
    *type = REG_BINARY;
    return STATUS_SUCCESS;
}

#include "callback.inc"
