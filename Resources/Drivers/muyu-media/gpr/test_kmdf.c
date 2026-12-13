#include "session.h"

uint32_t MockTransport(void *target, uint32_t code, void *input, uint32_t sent, void *output,
                       uint32_t capacity, uint32_t *received, uint32_t timeout);

static struct {
    KIRQL irql;
    ULONG count;
    NTSTATUS status;
    ULONG_PTR length;
    MUYU_GPR scratch;
} fixture;

static NTSTATUS FakeSend(WDFIOTARGET target, WDFREQUEST request, ULONG code, PWDF_MEMORY_DESCRIPTOR input,
                         PWDF_MEMORY_DESCRIPTOR output, PWDF_REQUEST_SEND_OPTIONS options, ULONG_PTR *bytes)
{
    ++fixture.count;
    if (request || fixture.irql || !target || !bytes || !options || options->Size != sizeof(*options) ||
        options->Flags != WDF_REQUEST_SEND_OPTION_TIMEOUT || options->Timeout >= 0 ||
        options->Timeout % 10000 || (input && input->Type != WdfMemoryDescriptorTypeBuffer) ||
        (output && output->Type != WdfMemoryDescriptorTypeBuffer))
        return STATUS_INVALID_PARAMETER;
    if (target == (WDFIOTARGET)&fixture) {
        *bytes = fixture.length;
        return fixture.status;
    }
    uint32_t received = 0;
    uint32_t result = MockTransport(target, code, input ? input->u.BufferType.Buffer : NULL,
        input ? input->u.BufferType.Length : 0, output ? output->u.BufferType.Buffer : NULL,
        output ? output->u.BufferType.Length : 0, &received, (uint32_t)(options->Timeout / -10000));
    *bytes = received;
    return (NTSTATUS)result;
}

#define KeGetCurrentIrql() (fixture.irql)
#define WdfIoTargetSendIoctlSynchronously FakeSend
#include "kmdf.c"

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)

int TestWdf(void)
{
    uint32_t count = 123;
    void *output = &fixture.scratch.output;
    UKE_ADSP_GPR_XCHG_REQ *request = &fixture.scratch.input.request;
    UKE_ADSP_GLINK_MSG *message = &fixture.scratch.input.tx;
    const uint32_t status = IOCTL_UKE_ADSP_GET_STATUS, size = sizeof(UKE_ADSP_STATUS);
    const uint32_t exchange = IOCTL_UKE_ADSP_GPR_XCHG, reply = sizeof(UKE_ADSP_GPR_XCHG_RSP);
    const uint32_t receive = IOCTL_UKE_ADSP_GLINK_RECV, send = IOCTL_UKE_ADSP_GLINK_SEND;
    fixture.irql = DISPATCH_LEVEL;
    CHECK(MuyuGprWdfIoctl(&fixture, status, NULL, 0, output, size, &count, 250) == (uint32_t)STATUS_INVALID_DEVICE_STATE);
    CHECK(!count);
    fixture.irql = PASSIVE_LEVEL;
    CHECK(MuyuGprWdfIoctl(NULL, status, NULL, 0, output, size, &count, 250) == (uint32_t)STATUS_INVALID_DEVICE_STATE);
    CHECK(MuyuGprWdfIoctl(&fixture, status, NULL, 0, output, size, NULL, 250) == (uint32_t)STATUS_INVALID_DEVICE_STATE);
    CHECK(MuyuGprWdfIoctl(&fixture, IOCTL_UKE_ADSP_QRTR_RECV, NULL, 0, output, size, &count, 250) ==
          (uint32_t)STATUS_INVALID_DEVICE_REQUEST);
    CHECK(MuyuGprWdfIoctl(&fixture, status, NULL, 0, output, size, &count, 0) == (uint32_t)STATUS_INVALID_PARAMETER);
    CHECK(MuyuGprWdfIoctl(&fixture, status, NULL, 0, output, size - 1, &count, 250) == (uint32_t)STATUS_INVALID_PARAMETER);
    CHECK(MuyuGprWdfIoctl(&fixture, status, NULL, 0, NULL, size, &count, 250) == (uint32_t)STATUS_INVALID_PARAMETER);
    request->SrcPort = 0x2010;
    request->DstPort = 1;
    request->Token = 1;
    request->TimeoutMs = 2000;
    request->DstDomain = 2;
    request->Opcode = 0x0100100F;
    CHECK(MuyuGprWdfIoctl(&fixture, exchange, request, sizeof(*request), output, reply, &count, 2250) ==
          (uint32_t)STATUS_INVALID_PARAMETER);
    request->Opcode = 0x01001021;
    request->SrcPort = 0x2000;
    CHECK(MuyuGprWdfIoctl(&fixture, exchange, request, sizeof(*request), output, reply, &count, 2250) ==
          (uint32_t)STATUS_INVALID_PARAMETER);
    RtlZeroMemory(message, sizeof(*message));
    message->TimeoutMs = 10;
    message->ChannelIndex = UKE_ADSP_CH_PMIC_RTR;
    CHECK(MuyuGprWdfIoctl(&fixture, receive, message, sizeof(*message), output, sizeof(*message), &count, 35) ==
          (uint32_t)STATUS_INVALID_PARAMETER);
    message->ChannelIndex = UKE_ADSP_CH_ADSP_APPS;
    message->Length = 68;
    CHECK(MuyuGprWdfIoctl(&fixture, receive, message, sizeof(*message), output, sizeof(*message), &count, 35) ==
          (uint32_t)STATUS_INVALID_PARAMETER);
    CHECK(MuyuGprWdfIoctl(&fixture, send, message, sizeof(*message), NULL, 0, &count, 35) ==
          (uint32_t)STATUS_INVALID_PARAMETER);
    CHECK(!fixture.count);
    fixture.length = (1ULL << 32) + size;
    CHECK(MuyuGprWdfIoctl(&fixture, status, NULL, 0, output, size, &count, 250) == (uint32_t)STATUS_DEVICE_DATA_ERROR);
    CHECK(!count);
    fixture.length = size;
    fixture.status = STATUS_TIMEOUT;
    CHECK(MuyuGprWdfIoctl(&fixture, status, NULL, 0, output, size, &count, 250) == (uint32_t)STATUS_TIMEOUT);
    CHECK(!count);
    fixture.status = STATUS_SUCCESS;
    CHECK(MuyuGprWdfIoctl(&fixture, status, NULL, 0, output, size, &count, 250) == STATUS_SUCCESS);
    CHECK(count == size && fixture.count == 3);
    return 0;
}
