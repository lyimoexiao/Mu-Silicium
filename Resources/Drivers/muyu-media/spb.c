#include "awprobe.h"
#include <spb.h>

NTSTATUS MuyuAwStatus(NTSTATUS status)
{
    if (status == STATUS_TIMEOUT)
        return STATUS_IO_TIMEOUT;
    if (status != STATUS_SUCCESS && NT_SUCCESS(status))
        return STATUS_IO_DEVICE_ERROR;
    return status;
}

NTSTATUS MuyuAwConnections(const MUYU_AW_CONNECTION *connections, ULONG count, LARGE_INTEGER *ordered)
{
    static const UCHAR prefix[] = {0x8E, 0, 0, 2, 0, 1, 2, 0, 0, 1, 6, 0, 0x80, 0x1A, 6, 0};
    static const char path[] = "\\_SB.IC11";
    static const char paddedPath[] = "\\_SB_.IC11";
    LARGE_INTEGER ids[MUYU_AW_COUNT] = {0};
    if (!ordered)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(ordered, sizeof(ids));
    if (!connections || count != MUYU_AW_COUNT)
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    for (ULONG index = 0; index < count; ++index) {
        const MUYU_AW_CONNECTION *item = &connections[index];
        const UCHAR *properties = item->properties;
        const UCHAR *descriptor = properties + 8;
        if (!item->id.QuadPart || (item->size != 36 && item->size != 37) ||
            properties[0] != 1 || properties[1] || properties[2] || properties[3] ||
            properties[4] != item->size - 8 || properties[5] || properties[6] || properties[7] ||
            descriptor[1] != item->size - 11 || descriptor[17] ||
            descriptor[16] < MUYU_AW_FIRST || descriptor[16] >= MUYU_AW_FIRST + MUYU_AW_COUNT)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        for (ULONG byte = 0; byte < sizeof(prefix); ++byte)
            if (byte != 1 && descriptor[byte] != prefix[byte])
                return STATUS_DEVICE_CONFIGURATION_ERROR;
        const char *expected = item->size == 36 ? path : paddedPath;
        for (ULONG byte = 0; byte < item->size - 26; ++byte)
            if (descriptor[18 + byte] != (UCHAR)expected[byte])
                return STATUS_DEVICE_CONFIGURATION_ERROR;
        ULONG slot = descriptor[16] - MUYU_AW_FIRST;
        if (ids[slot].QuadPart)
            return STATUS_DEVICE_CONFIGURATION_ERROR;
        for (ULONG other = 0; other < index; ++other)
            if (connections[other].id.QuadPart == item->id.QuadPart)
                return STATUS_DEVICE_CONFIGURATION_ERROR;
        ids[slot] = item->id;
    }
    RtlCopyMemory(ordered, ids, sizeof(ids));
    return STATUS_SUCCESS;
}

static NTSTATUS ReadIdentity(WDFIOTARGET target, MUYU_MEDIA_BUS bus, uint8_t address, MUYU_AW_RESULT *result)
{
    SPB_TRANSFER_LIST_AND_ENTRIES(2) sequence = {0};
    WDF_MEMORY_DESCRIPTOR input;
    WDF_REQUEST_SEND_OPTIONS options;
    ULONG_PTR completed = 0;
    uint8_t response[2] = {0};
    const MUYU_ID_READ *request = MuyuIdentity(bus, address);
    if (!target || !request || bus == MuyuCci0Master1)
        return STATUS_INVALID_PARAMETER;
    if (bus == MuyuIC11 && (request->selectorBytes != 1 || request->selector[0] != 0))
        return STATUS_ACCESS_DENIED;
    if (bus == MuyuI2C8 && (request->selectorBytes != 2 || request->selector[0] != 0x30 ||
                           request->selector[1] != 0x0A))
        return STATUS_ACCESS_DENIED;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    uint8_t selector[2] = {request->selector[0], request->selector[1]};
    SPB_TRANSFER_LIST_INIT(&sequence.List, 2);
    sequence.List.Transfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionToDevice, 0, selector, request->selectorBytes);
    sequence.ExtraTransfers[0] = SPB_TRANSFER_LIST_ENTRY_INIT_SIMPLE(
        SpbTransferDirectionFromDevice, 0, response, sizeof(response));
    WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&input, &sequence, sizeof(sequence));
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, WDF_REL_TIMEOUT_IN_MS(100));
    NTSTATUS status = WdfIoTargetSendIoctlSynchronously(target, NULL, IOCTL_SPB_EXECUTE_SEQUENCE,
                                                        &input, NULL, &options, &completed);
    if (status != STATUS_SUCCESS)
        return MuyuAwStatus(status);
    result->bytes = completed > MAXULONG ? MAXULONG : (ULONG)completed;
    if (completed != request->selectorBytes + sizeof(response))
        return STATUS_DEVICE_DATA_ERROR;
    result->observed = ((uint32_t)response[0] << 8) | response[1];
    if (!MuyuCheckIdentity(bus, address, response, sizeof(response)))
        return STATUS_DEVICE_PROTOCOL_ERROR;
    return STATUS_SUCCESS;
}

NTSTATUS MuyuReadSpbIdentity(WDFIOTARGET target, MUYU_MEDIA_BUS bus, uint8_t address, uint16_t *chipId)
{
    MUYU_AW_RESULT result = {0};
    if (!chipId)
        return STATUS_INVALID_PARAMETER;
    NTSTATUS status = ReadIdentity(target, bus, address, &result);
    *chipId = status == STATUS_SUCCESS ? (uint16_t)result.observed : 0;
    return status;
}

void MuyuAwInitReport(MUYU_AW_REPORT *report)
{
    RtlZeroMemory(report, sizeof(*report));
    report->version = MUYU_AW_VERSION;
    for (ULONG slot = 0; slot < MUYU_AW_COUNT; ++slot) {
        report->channel[slot].address = MUYU_AW_FIRST + slot;
        report->channel[slot].status = STATUS_CANCELLED;
    }
}

NTSTATUS MuyuAwProbe(WDFIOTARGET *targets, MUYU_AW_REPORT *report)
{
    if (!report)
        return STATUS_INVALID_PARAMETER;
    MuyuAwInitReport(report);
    if (KeGetCurrentIrql() != PASSIVE_LEVEL)
        return report->status = STATUS_INVALID_DEVICE_STATE;
    for (ULONG slot = 0; slot < MUYU_AW_COUNT; ++slot) {
        if (!targets || !targets[slot])
            return report->status = STATUS_DEVICE_CONFIGURATION_ERROR;
        for (ULONG prior = 0; prior < slot; ++prior)
            if (targets[prior] == targets[slot])
                return report->status = STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    for (ULONG slot = 0; slot < MUYU_AW_COUNT; ++slot) {
        MUYU_AW_RESULT *result = &report->channel[slot];
        report->attempted |= 1U << slot;
        NTSTATUS status = ReadIdentity(targets[slot], MuyuIC11, (uint8_t)result->address, result);
        result->status = status;
        if (status == STATUS_SUCCESS) {
            report->matched |= 1U << slot;
        } else if (status == STATUS_NO_SUCH_DEVICE ||
                   (status == STATUS_DEVICE_PROTOCOL_ERROR && result->bytes == 3)) {
            if (report->status == STATUS_SUCCESS)
                report->status = status;
        } else {
            report->status = status;
            break;
        }
    }
    return report->status;
}
