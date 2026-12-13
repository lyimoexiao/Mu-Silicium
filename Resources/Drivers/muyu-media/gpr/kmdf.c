#include "session.h"

static int ControlCommand(const UKE_ADSP_GPR_XCHG_REQ *request)
{
    if (!request->Token || request->Reserved || request->DstDomain != 2 || request->TimeoutMs != 2000 ||
        (request->SrcPort != 0x2010 && request->SrcPort != 0x2020) || request->TxPayloadLen > 488)
        return 0;
    if (request->DstPort != 1)
        return request->SrcPort == 0x2010 && request->DstPort == 0x6011 &&
               request->Opcode == 0x01001006 && request->TxPayloadLen >= 40;
    switch (request->Opcode) {
    case 0x01001021: return !request->TxPayloadLen;
    case 0x0100100C: return request->TxPayloadLen == 20;
    case 0x0100100D: return request->TxPayloadLen == 4;
    case 0x01001000:
    case 0x01001006: return request->TxPayloadLen >= 40;
    default:
        return request->Opcode >= 0x01001001 && request->Opcode <= 0x01001004 && request->TxPayloadLen == 40;
    }
}

static int PcmCommand(const UKE_ADSP_GLINK_MSG *message, int send)
{
    if (message->ChannelIndex != UKE_ADSP_CH_ADSP_APPS || message->Reserved || message->TimeoutMs != 10)
        return 0;
    if (!send)
        return !message->Length;
    uint32_t header[6];
    RtlCopyMemory(header, message->Data, sizeof(header));
    if (header[0] != ((message->Length << 8) | 0x60U) || header[1] != 0x302 || !header[4])
        return 0;
    return (message->Length == 68 && header[2] == 0x2010 && header[3] == 0x6011 && header[5] == 0x0400100A) ||
           (message->Length == 56 && header[2] == 0x2020 && header[3] == 0x6204 && header[5] == 0x0400100B);
}

uint32_t MuyuGprWdfIoctl(void *target, uint32_t code, void *input, uint32_t sent,
                        void *output, uint32_t capacity, uint32_t *received, uint32_t timeoutMs)
{
    if (!received)
        return STATUS_INVALID_DEVICE_STATE;
    *received = 0;
    if (!target || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_INVALID_DEVICE_STATE;
    if ((!!input != !!sent) || (!!output != !!capacity))
        return STATUS_INVALID_PARAMETER;
    switch (code) {
    case IOCTL_UKE_ADSP_GET_STATUS:
        if (sent || capacity != sizeof(UKE_ADSP_STATUS) || timeoutMs != 250)
            return STATUS_INVALID_PARAMETER;
        break;
    case IOCTL_UKE_ADSP_GPR_XCHG:
        if (sent != sizeof(UKE_ADSP_GPR_XCHG_REQ) || capacity != sizeof(UKE_ADSP_GPR_XCHG_RSP) ||
            timeoutMs != 2250 || !ControlCommand(input))
            return STATUS_INVALID_PARAMETER;
        break;
    case IOCTL_UKE_ADSP_GLINK_SEND:
    case IOCTL_UKE_ADSP_GLINK_RECV:
        if (sent != sizeof(UKE_ADSP_GLINK_MSG) ||
            capacity != (code == IOCTL_UKE_ADSP_GLINK_SEND ? 0U : sizeof(UKE_ADSP_GLINK_MSG)) ||
            timeoutMs != 35 || !PcmCommand(input, code == IOCTL_UKE_ADSP_GLINK_SEND))
            return STATUS_INVALID_PARAMETER;
        break;
    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    WDF_MEMORY_DESCRIPTOR source, destination;
    WDF_REQUEST_SEND_OPTIONS options;
    if (input)
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&source, input, sent);
    if (output)
        WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&destination, output, capacity);
    WDF_REQUEST_SEND_OPTIONS_INIT(&options, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(&options, WDF_REL_TIMEOUT_IN_MS(timeoutMs));
    ULONG_PTR transferred = 0;
    NTSTATUS status = WdfIoTargetSendIoctlSynchronously((WDFIOTARGET)target, NULL, code,
        input ? &source : NULL, output ? &destination : NULL, &options, &transferred);
    if (status != STATUS_SUCCESS)
        return status;
    if (transferred != capacity)
        return STATUS_DEVICE_DATA_ERROR;
    *received = (uint32_t)transferred;
    return STATUS_SUCCESS;
}
