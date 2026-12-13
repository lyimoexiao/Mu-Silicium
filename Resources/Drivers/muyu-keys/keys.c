#include <ntddk.h>
#include <wdf.h>
#include <vhf.h>
#include "sample.h"

typedef struct {
    VHFHANDLE hid;
    WDFKEY parameters;
    MUYU_KEY_FILTER filter;
    UCHAR sent;
    ULONG reports;
    ULONG failures;
    ULONGLONG nextSample;
} MUYU_KEYS;

static UCHAR Descriptor[] = {
    0x05, 0x0c, 0x09, 0x01, 0xa1, 0x01, 0x85, 0x01,
    0x09, 0xe9, 0x09, 0xea, 0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x95, 0x06, 0x81, 0x03, 0xc0,
    0x05, 0x01, 0x09, 0x80, 0xa1, 0x01, 0x85, 0x02,
    0x09, 0x81, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01,
    0x95, 0x01, 0x81, 0x02, 0x95, 0x07, 0x81, 0x03, 0xc0
};

static void Publish(MUYU_KEYS *state, PCWSTR name, ULONG value)
{
    if (!state->parameters) return;
    UNICODE_STRING property;
    RtlInitUnicodeString(&property, name);
    (void)WdfRegistryAssignULong(state->parameters, &property, value);
}

NTSTATUS MuyuKeysInit(WDFDEVICE device, void **keys)
{
    *keys = NULL;
    MUYU_KEYS *state = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*state), 'KyUM');
    if (!state) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS status = WdfDriverOpenParametersRegistryKey(WdfDeviceGetDriver(device),
        KEY_SET_VALUE, WDF_NO_OBJECT_ATTRIBUTES, &state->parameters);
    if (!NT_SUCCESS(status)) state->parameters = NULL;
    VHF_CONFIG config;
    VHF_CONFIG_INIT(&config, WdfDeviceWdmGetDeviceObject(device), sizeof(Descriptor), Descriptor);
    config.VendorID = 0x2717;
    config.ProductID = 0x4d42;
    config.VersionNumber = 0x0100;
    status = VhfCreate(&config, &state->hid);
    if (NT_SUCCESS(status)) {
        status = VhfStart(state->hid);
        if (!NT_SUCCESS(status)) {
            VhfDelete(state->hid, TRUE);
            state->hid = NULL;
        }
    } else {
        state->hid = NULL;
    }
    Publish(state, L"KeysVhfStatus", (ULONG)status);
    *keys = state;
    return STATUS_SUCCESS;
}

static void SendKeys(MUYU_KEYS *state, UCHAR mask, UCHAR next)
{
    if (!state->hid || !((state->sent ^ next) & mask)) return;
    UCHAR data[2] = {1, (UCHAR)(next & mask)};
    if (mask == PowerKey) {
        data[0] = 2;
        data[1] = !!(next & mask);
    }
    HID_XFER_PACKET packet = {0};
    packet.reportId = data[0];
    packet.reportBuffer = data;
    packet.reportBufferLen = sizeof(data);
    NTSTATUS status = VhfReadReportSubmit(state->hid, &packet);
    if (NT_SUCCESS(status)) {
        state->sent = (UCHAR)((state->sent & ~mask) | (next & mask));
        ++state->reports;
    } else {
        ++state->failures;
    }
}

void MuyuKeysPoll(void *keys, MUYU_READ_BYTES readBytes, void *context)
{
    MUYU_KEYS *state = keys;
    if (!state) return;
    UCHAR next = SampleKeys(&state->filter, readBytes, context);
    SendKeys(state, VolumeUp | VolumeDown, next);
    SendKeys(state, PowerKey, next);
    ULONGLONG now = KeQueryInterruptTime();
    if (now < state->nextSample) return;
    state->nextSample = now + 50000000ULL;
    ULONG seconds;
    int valid = ReadRtc(readBytes, context, &seconds);
    Publish(state, L"RtcSeconds", seconds);
    Publish(state, L"RtcValid", (ULONG)valid);
    Publish(state, L"KeysValid", state->filter.valid);
    Publish(state, L"KeysEnabled", state->filter.enabled);
    Publish(state, L"KeysReports", state->reports);
    Publish(state, L"KeysFailures", state->failures);
}

void MuyuKeysRelease(void *keys)
{
    MUYU_KEYS *state = keys;
    if (!state) return;
    SendKeys(state, VolumeUp | VolumeDown, 0);
    SendKeys(state, PowerKey, 0);
    if (state->hid) VhfDelete(state->hid, TRUE);
    if (state->parameters) WdfRegistryClose(state->parameters);
    ExFreePoolWithTag(state, 'KyUM');
}
