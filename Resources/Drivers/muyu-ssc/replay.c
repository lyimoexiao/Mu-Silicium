#include "discovery.h"
#include "uke_ssc_proto.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef enum {
    Good, NoService, BadService, ShortStatus, ShortPacket, Oversize, Truncated, WrongPeer, WrongPort,
    WrongClient, WrongTxn, Rejected, WrongType, BadSource, NoId, DuplicateId, NoAttributes, MismatchedAttributes,
    NonFinite, MissingAxis, WrongSampleId, Disconnect, Cancel, Early, Retry, DuplicateAck, SendFailure,
    Unavailable, DuplicateResult, SscFailure, LateService
} Scenario;

typedef UKE_ADSP_QRTR_PACKET_IO Packet;
static struct {
    Scenario scenario;
    Packet packets[96];
    unsigned head, tail, lookups, streams, changes, disabled, stopLookup;
    ULONGLONG time;
    volatile LONG cancelled;
} mock;

static const char *const names[] = {"accel", "gyro", "ambient_light", "ambient_light_back", "mag"};

static ULONGLONG WINAPI Clock(void)
{
    return mock.time;
}

static void WINAPI Delay(DWORD milliseconds)
{
    mock.time += milliseconds;
}

static void TestObservation(void)
{
    AdspReport report = {0};
    assert(sizeof(report) == 104);
    assert(ValidActivePath(UKE_ADSP_USER_PATH_W) && !ValidActivePath(MUYU_ADSP_LINK));
    assert(!ValidActivePath(L"\\\\.\\muyuadsp") && !ValidActivePath(L"\\\\.\\GLOBALROOT\\Device\\MuyuAdsp"));
    report.Version = MUYU_ADSP_ABI;
    report.State = AdspObserved;
    assert(PrintObservation(&report, sizeof(report)) == SSC_OK);
    report.Rx.SscAnnouncements = 1;
    assert(PrintObservation(&report, sizeof(report)) == SSC_OK);
    report.Tx.Issues = AdspTruncated;
    assert(PrintObservation(&report, sizeof(report)) == SSC_DATA);
    report.Tx.Issues = 0;
    report.State = AdspNotReady;
    assert(PrintObservation(&report, sizeof(report)) == SSC_DATA);
    assert(PrintObservation(&report, sizeof(report) - 1) == SSC_ABI);
    report.Version++;
    assert(PrintObservation(&report, sizeof(report)) == SSC_ABI);
    puts("PASS passive observer ABI, 104-byte report and 6 synthetic states");
}

static Packet *NextPacket(void)
{
    assert(mock.tail < ARRAYSIZE(mock.packets));
    Packet *packet = &mock.packets[mock.tail++];
    packet->LocalPort = SSC_PORT;
    packet->RemoteNode = 5;
    packet->RemotePort = 44;
    return packet;
}

static void WriteId(uint8_t *data, uint8_t id)
{
    data[0] = 0x09;
    memset(data + 1, id, 8);
    data[9] = 0x11;
    memset(data + 10, id, 8);
}

static void Reply(const uint8_t *data)
{
    Packet *packet = NextPacket();
    uint8_t reply[] = {2, data[1], data[2], 32, 0, 18, 0, 2, 4, 0, 0, 0, 0, 0, 16, 8, 0, 42, 0, 0, 0, 0, 0, 0, 0};
    if (mock.scenario == WrongTxn) reply[1] ^= 1;
    if (mock.scenario == Rejected) reply[10] = 1;
    memcpy(packet->Data, reply, sizeof(reply));
    packet->Length = sizeof(reply);
    if (mock.scenario == DuplicateResult || mock.scenario == SscFailure) {
        uint8_t extra[] = {2, 4, 0, 0, 0, 0, 0};
        if (mock.scenario == SscFailure) {
            extra[0] = 17;
            extra[3] = 4;
        }
        memcpy(packet->Data + packet->Length, extra, sizeof(extra));
        packet->Data[5] += (uint8_t)sizeof(extra);
        packet->Length += (uint32_t)sizeof(extra);
    }
}

static void Event(uint8_t source, uint32_t event, const uint8_t *payload, uint8_t length)
{
    Packet *packet = NextPacket();
    uint8_t header[] = {4, 0, 0, 34, 0, 0, 0, 1, 8, 0, 42, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0};
    unsigned size = 38 + length;
    header[5] = (uint8_t)(size + 16);
    header[19] = (uint8_t)(size + 2);
    header[21] = (uint8_t)size;
    if (mock.scenario == WrongClient) header[10] = 41;
    memcpy(packet->Data, header, sizeof(header));
    uint8_t *body = packet->Data + sizeof(header);
    body[0] = 10;
    body[1] = 18;
    WriteId(body + 2, source);
    body[20] = 18;
    body[21] = (uint8_t)(16 + length);
    body[22] = 13;
    memcpy(body + 23, &event, sizeof(event));
    body[27] = 17;
    body[28] = 123;
    body[36] = 26;
    body[37] = length;
    memcpy(body + 38, payload, length);
    packet->Length = (uint32_t)sizeof(header) + size;
    if (mock.scenario == WrongPeer) ++packet->RemoteNode;
    if (mock.scenario == WrongPort) ++packet->LocalPort;
    if (mock.scenario == Truncated) --packet->Length;
    if (mock.scenario == Oversize) packet->Length = sizeof(packet->Data) + 1;
}

static void LookupEvent(const uint8_t *request)
{
    ++mock.lookups;
    if (mock.scenario == Retry && mock.lookups == 1) return;
    assert(request[35] == 10 && request[36] <= 31);
    char type[32] = {0};
    memcpy(type, request + 37, request[36]);
    assert(KnownType(type));
    unsigned index = 0;
    while (index < ARRAYSIZE(names) && strcmp(names[index], type)) ++index;
    assert(index < ARRAYSIZE(names));
    uint8_t id = (uint8_t)(index + 1);
    if (mock.scenario == DuplicateId) id = 1;
    if (mock.scenario == NoId) id = 0;
    if (mock.scenario == WrongType) type[0] = 'X';
    uint8_t payload[64] = {10, request[36]};
    memcpy(payload + 2, type, request[36]);
    unsigned offset = request[36] + 2;
    payload[offset] = 18;
    payload[offset + 1] = 18;
    WriteId(payload + offset + 2, id);
    Event(mock.scenario == BadSource ? 1 : 0xab, 768, payload, (uint8_t)(offset + 20));
}

static void Respond(Packet *request)
{
    assert(request->Length >= 45 && request->Length < sizeof(request->Data));
    assert(request->LocalPort == SSC_PORT && request->RemoteNode == 5 && request->RemotePort == 44);
    assert(request->Data[0] == 0 && request->Data[3] == 32 && request->Data[5] == request->Length - 7);
    uint8_t *payload = request->Data + 12;
    uint32_t message;
    memcpy(&message, payload + 21, 4);
    uint8_t id = payload[3];
    if (message == 10) {
        if (id == 0xab) ++mock.stopLookup;
        else ++mock.disabled;
        return;
    }
    if (mock.scenario != Early) Reply(request->Data);
    if (mock.scenario == DuplicateAck) Reply(request->Data);
    if (message == 512) {
        assert(id == 0xab);
        LookupEvent(payload);
    } else if (message == 1) {
        if (mock.scenario == NoAttributes) return;
        uint8_t attr[] = {10, 12, 8, 0, 18, 8, 10, 6, 18, 4, 't', 'e', 's', 't',
                          10, 8, 8, 3, 18, 4, 10, 2, 40, 1};
        if (mock.scenario == MismatchedAttributes) attr[3] = 2;
        if (mock.scenario == Unavailable) attr[sizeof(attr) - 1] = 0;
        Event(id, 128, attr, sizeof(attr));
    } else {
        assert(message == 513 || message == 514);
        BOOL light = id == 3 || id == 4;
        assert((message == 514) == light);
        if (light) ++mock.changes;
        else ++mock.streams;
        uint8_t sample[] = {10, 12, 0, 0, 128, 63, 0, 0, 0, 64, 0, 0, 64, 64, 16, 3};
        if (mock.scenario == NonFinite) sample[5] = 127;
        if (mock.scenario == WrongSampleId) id = 5;
        if (mock.scenario == MissingAxis || light) sample[1] = 4;
        Event(id, 1025, sample, sample[1] == 4 ? 6 : sizeof(sample));
    }
    if (mock.scenario == Early) Reply(request->Data);
}

static BOOL WINAPI MockControl(HANDLE handle, DWORD code, LPVOID input, DWORD size,
                               LPVOID output, DWORD capacity, LPDWORD bytes, LPOVERLAPPED overlapped)
{
    assert(!handle && !overlapped);
    *bytes = capacity;
    switch (code) {
    case IOCTL_UKE_ADSP_GET_STATUS:
        assert(!size && capacity == sizeof(UKE_ADSP_STATUS));
        if (mock.scenario == ShortStatus) --*bytes;
        return TRUE;
    case IOCTL_UKE_ADSP_QRTR_LOOKUP: {
        const UKE_ADSP_QRTR_LOOKUP_REQ *lookup = input;
        UKE_ADSP_QRTR_LOOKUP_RSP service = {1, 400, 1, 5, 44};
        assert(size == sizeof(*lookup) && capacity == sizeof(service));
        assert(lookup->Service == 400 && lookup->Instance == UINT32_MAX);
        if (mock.scenario == NoService || (mock.scenario == LateService && mock.time < 66000)) service.Found = 0;
        if (mock.scenario == BadService) service.Service = 4096;
        memcpy(output, &service, sizeof(service));
        return TRUE;
    }
    case IOCTL_UKE_ADSP_QRTR_SEND:
        assert(size == sizeof(Packet) && !output && !capacity);
        if (mock.scenario == SendFailure && !mock.tail) {
            ++mock.tail;
            SetLastError(ERROR_IO_DEVICE);
            return FALSE;
        }
        Respond(input);
        return TRUE;
    case IOCTL_UKE_ADSP_QRTR_RECV: {
        Packet *request = input;
        assert(size == sizeof(Packet) && capacity == sizeof(Packet));
        assert(request->LocalPort == SSC_PORT && request->TimeoutMs == 100);
        if (mock.scenario == Disconnect && mock.streams) {
            SetLastError(ERROR_DEVICE_NOT_CONNECTED);
            return FALSE;
        }
        if (mock.scenario == Cancel && mock.streams) mock.cancelled = 1;
        if (mock.head == mock.tail) {
            mock.time += request->TimeoutMs;
            SetLastError(ERROR_SEM_TIMEOUT);
            return FALSE;
        }
        if (mock.scenario == ShortPacket) --*bytes;
        ++mock.time;
        memcpy(output, &mock.packets[mock.head++], capacity);
        return TRUE;
    }
    default:
        assert(0);
        return FALSE;
    }
}

int main(void)
{
    const struct {
        Scenario scenario;
        int mode, expected;
        const char *type;
    } cases[] = {
        {Good, SSC_STATUS, SSC_OK, NULL}, {Good, SSC_DISCOVER, SSC_OK, NULL}, {Good, SSC_SAMPLE, SSC_OK, NULL},
        {NoService, SSC_STATUS, SSC_NO_SERVICE, NULL}, {BadService, SSC_STATUS, SSC_ABI, NULL},
        {ShortStatus, SSC_STATUS, SSC_ABI, NULL}, {ShortPacket, SSC_DISCOVER, SSC_ABI, "gyro"},
        {Oversize, SSC_DISCOVER, SSC_ABI, "gyro"}, {Truncated, SSC_DISCOVER, SSC_TIMEOUT, "gyro"},
        {WrongPeer, SSC_DISCOVER, SSC_TIMEOUT, "gyro"}, {WrongPort, SSC_DISCOVER, SSC_TIMEOUT, "gyro"},
        {WrongClient, SSC_DISCOVER, SSC_TIMEOUT, "gyro"}, {WrongTxn, SSC_DISCOVER, SSC_TIMEOUT, "gyro"},
        {Rejected, SSC_DISCOVER, SSC_QMI, "gyro"}, {WrongType, SSC_DISCOVER, SSC_TIMEOUT, "gyro"},
        {BadSource, SSC_DISCOVER, SSC_TIMEOUT, "gyro"}, {NoId, SSC_DISCOVER, SSC_TIMEOUT, "gyro"},
        {DuplicateId, SSC_DISCOVER, SSC_TIMEOUT, NULL}, {NoAttributes, SSC_DISCOVER, SSC_TIMEOUT, "gyro"},
        {MismatchedAttributes, SSC_DISCOVER, SSC_QMI, "gyro"}, {NonFinite, SSC_SAMPLE, SSC_TIMEOUT, "accel"},
        {MissingAxis, SSC_SAMPLE, SSC_TIMEOUT, "accel"}, {WrongSampleId, SSC_SAMPLE, SSC_TIMEOUT, "accel"},
        {Disconnect, SSC_SAMPLE, SSC_IO, "accel"}, {Cancel, SSC_SAMPLE, SSC_CANCELLED, "accel"},
        {Early, SSC_SAMPLE, SSC_OK, "ambient_light_back"}, {Retry, SSC_DISCOVER, SSC_OK, "mag"},
        {DuplicateAck, SSC_SAMPLE, SSC_OK, "ambient_light"}, {SendFailure, SSC_DISCOVER, SSC_IO, "gyro"},
        {Unavailable, SSC_SAMPLE, SSC_TIMEOUT, "accel"}, {DuplicateResult, SSC_DISCOVER, SSC_TIMEOUT, "mag"},
        {SscFailure, SSC_DISCOVER, SSC_QMI, "gyro"}, {NoService, SSC_DISCOVER, SSC_NO_SERVICE, "accel"},
        {LateService, SSC_DISCOVER, SSC_OK, "gyro"}
    };
    TestObservation();
    Transport transport = {NULL, MockControl, Clock, Delay, &mock.cancelled};
    for (unsigned index = 0; index < ARRAYSIZE(cases); ++index) {
        memset(&mock, 0, sizeof(mock));
        mock.scenario = cases[index].scenario;
        mock.time = 65534;
        int result = ReadTransportStatus(&transport);
        if (!result) result = Discover(&transport, cases[index].mode, cases[index].type, 4);
        printf("case=%u result=%d expected=%d\n", index, result, cases[index].expected);
        if (result != cases[index].expected) return 1;
        if (cases[index].mode == SSC_STATUS || mock.scenario == NoService) assert(!mock.tail && !mock.stopLookup);
        else assert(mock.stopLookup == 1);
        if (mock.scenario == LateService) assert(mock.time >= 66000);
        if (mock.scenario == Unavailable) assert(!mock.disabled && !mock.streams);
        else if (cases[index].mode == SSC_SAMPLE) assert(mock.disabled == (cases[index].type ? 1U : 5U));
        if (mock.scenario == Good && cases[index].mode == SSC_SAMPLE)
            assert(mock.streams == 3 && mock.changes == 2);
        if (mock.scenario == Retry) assert(mock.lookups == 2);
    }
    printf("PASS %zu synthetic ADSP/QRTR/QMI scenarios\n", ARRAYSIZE(cases));
    return 0;
}
