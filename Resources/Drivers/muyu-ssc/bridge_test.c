#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <assert.h>

static BOOL MockIo(HANDLE device, DWORD code, LPVOID input, DWORD size, LPVOID output,
                   DWORD capacity, LPDWORD bytes, LPOVERLAPPED overlapped);

#define DeviceIoControl MockIo
#include "bridge.c"
#undef DeviceIoControl

static unsigned step, reverseCalls;
static uint32_t fd;

static void Listener(UKE_ADSP_FASTRPC_INVOKE_IO *call)
{
    assert(call->Handle == UKE_FRPC_HANDLE_LISTENER && call->Sc == UKE_FASTRPC_SCALARS(4, 2, 2));
    assert(call->BufOff[2] == 11520 && call->BufOff[3] == 11552 && call->BufLen[3] == 4096);
    uint32_t previous[4];
    memcpy(previous, call->Data, sizeof(previous));
    assert(previous[0] == reverseCalls && previous[3] == 4096);
    if (reverseCalls) {
        assert(!previous[1] && previous[2] == call->BufLen[1]);
        UKE_FRPC_IOBUF reply[UKE_FRPC_MAX_IOBUFS];
        BOOL read = reverseCalls == 2 || reverseCalls == 5;
        assert(UkeFrpcDecodeInbufs(call->Data + call->BufOff[1], previous[2], read ? 2 : 1, reply));
        assert(reply[0].Len >= sizeof(fd));
        uint32_t value;
        memcpy(&value, reply[0].Ptr, sizeof(value));
        if (reverseCalls == 2) {
            assert(value == 4 && reply[1].Len >= value && !memcmp(reply[1].Ptr, "642\n", value));
        } else if (reverseCalls == 5) {
            assert(value == expected[1].size && reply[1].Len >= value);
            assert(!memcmp(reply[1].Ptr, "qsh_camera_aon_front_1.json", 27));
            SetEvent(bridge.StopEvent);
        } else {
            assert(value && value < UKE_FRPC_MAX_FDS);
            fd = value;
        }
    }
    uint32_t prim[2];
    UKE_FRPC_IOBUF parts[3] = {{(uint8_t *)prim, sizeof(prim)}};
    uint32_t scalars, inputs;
    if (reverseCalls == 5) {
        prim[0] = fd;
        prim[1] = 0;
        inputs = 1;
        scalars = UKE_FASTRPC_SCALARS(3, 1, 1);
    } else if (reverseCalls == 1 || reverseCalls == 4) {
        prim[0] = fd;
        prim[1] = 2048;
        inputs = 1;
        scalars = UKE_FASTRPC_SCALARS(4, 1, 2);
    } else {
        const char *name = reverseCalls == 0 ? "/sys/devices/soc0/soc_id" :
                           reverseCalls == 2 ? "/mnt/vendor/persist/sensors/registry/registry/DIR" :
                                              "/odm/etc/sensors/config/json.lst";
        prim[0] = (uint32_t)strlen(name) + 1;
        prim[1] = 2;
        parts[1].Ptr = (const uint8_t *)name;
        parts[1].Len = prim[0];
        parts[2].Ptr = (const uint8_t *)"r";
        parts[2].Len = 2;
        inputs = 3;
        scalars = UKE_FASTRPC_SCALARS(0, 3, 1);
    }
    uint32_t length = UkeFrpcEncodeOutbufs(inputs, parts, call->Data + call->BufOff[3], call->BufLen[3]);
    assert(length > 0);
    uint32_t next[] = {++reverseCalls, UKE_FRPC_HANDLE_APPS_STD, scalars, length};
    memcpy(call->Data + call->BufOff[2], next, sizeof(next));
}

static BOOL MockIo(HANDLE device, DWORD code, LPVOID input, DWORD size, LPVOID output,
                   DWORD capacity, LPDWORD bytes, LPOVERLAPPED overlapped)
{
    assert(!overlapped && ++step < 20);
    *bytes = capacity;
    if (code == IOCTL_UKE_ADSP_QRTR_ANNOUNCE_TFTP) {
        assert(device == bridge.TftpAdspHandle && step == 1 && !size && !capacity);
    } else if (code == IOCTL_UKE_ADSP_QRTR_RECV) {
        UKE_ADSP_QRTR_PACKET_IO *packet = output;
        const char rrq[] = "\0\1/readonly/odm/etc/sensors/config/sm8635_irq.json\0octet";
        assert(device == bridge.TftpAdspHandle && step == 2 && size == sizeof(*packet) && capacity == size);
        assert(((UKE_ADSP_QRTR_PACKET_IO *)input)->LocalPort == 0x1000);
        packet->LocalPort = 0x1000;
        packet->RemoteNode = 5;
        packet->RemotePort = 55;
        packet->Length = sizeof(rrq);
        memcpy(packet->Data, rrq, sizeof(rrq));
    } else if (code == IOCTL_UKE_ADSP_QRTR_SEND) {
        UKE_ADSP_QRTR_PACKET_IO *packet = input;
        assert(device == bridge.TftpAdspHandle && step == 3 && size == sizeof(*packet) && !capacity);
        assert(packet->LocalPort == 0x1001 && packet->RemoteNode == 5 && packet->RemotePort == 55);
        assert(!memcmp(packet->Data, "\0\3\0\1", 4));
        uint8_t digest[32];
        assert(!BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0, packet->Data + 4, packet->Length - 4, digest, 32));
        const Input *entry = NULL;
        for (size_t index = 0; index < ARRAYSIZE(expected); ++index)
            if (!strcmp(expected[index].name, "sm8635_irq.json")) entry = &expected[index];
        assert(entry && !memcmp(entry->digest, digest, 32));
        SetEvent(bridge.StopEvent);
    } else if (code == IOCTL_UKE_ADSP_FASTRPC_ATTACH) {
        const UKE_ADSP_FASTRPC_ATTACH_REQ *request = input;
        UKE_ADSP_FASTRPC_ATTACH_RSP response = {0, 1, 1, 0};
        assert(device == bridge.FastRpcAdspHandle && step == 1 && size == sizeof(*request));
        assert(request->PdType == UKE_FASTRPC_PD_SENSORS && capacity == sizeof(response));
        memcpy(output, &response, capacity);
    } else {
        UKE_ADSP_FASTRPC_INVOKE_IO *call = input;
        assert(device == bridge.FastRpcAdspHandle && code == IOCTL_UKE_ADSP_FASTRPC_INVOKE);
        assert(input == output && size == sizeof(*call) && capacity == size);
        assert(call->PdType == UKE_FASTRPC_PD_SENSORS && call->ClientId == 1);
        if (step == 2) {
            assert(!call->Handle && !strcmp((char *)call->Data + call->BufOff[1], "adsp_default_listener"));
            call->Data[call->BufOff[2]] = 17;
        } else if (step == 3) assert(call->Handle == 17 && !call->Sc);
        else if (step == 4) assert(!call->Handle && call->Sc == UKE_FASTRPC_SCALARS(1, 1, 2));
        else if (step == 5) assert(call->Handle == 3 && call->Sc == UKE_FASTRPC_SCALARS(3, 0, 0));
        else Listener(call);
    }
    return TRUE;
}

int wmain(int argc, wchar_t **argv)
{
    assert(argc == 2 && CheckRegistry(argv[1]) && MuyuPrepareRegistry());
    bridge.StopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    bridge.TftpAdspHandle = CreateEventW(NULL, TRUE, FALSE, NULL);
    bridge.FastRpcAdspHandle = CreateEventW(NULL, TRUE, FALSE, NULL);
    assert(bridge.StopEvent && bridge.TftpAdspHandle && bridge.FastRpcAdspHandle);
    assert(!TftpWorkerThread(&bridge) && step == 3 && bridge.TftpSrv.RrqCount == 1);
    ResetEvent(bridge.StopEvent);
    step = 0;
    assert(!FastRpcWorkerThread(&bridge) && reverseCalls == 6 && bridge.FrpcSrv.OpenOkCount == 3);
    CloseHandle(bridge.StopEvent);
    puts("PASS simulated TFTP RRQ/DATA and sensors PD attach/listener, soc_id 642, persist DIR and ODM json.lst");
    return 0;
}
