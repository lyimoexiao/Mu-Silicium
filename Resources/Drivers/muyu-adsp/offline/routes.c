#include "wire.h"

#define QRTR_CONTROL 0xfffffffeu
#define QRTR_BROADCAST 0xffffffffu

static int GetProperty(uint32_t opcode, uint32_t property)
{
    if (opcode == 0x30)
        return property == 0 || property == 2 || property == 4 || property == 7 || property == 9;
    return opcode == 0x32 && (property == 0 || property == 1 || property == 3);
}

static int QmiEnvelope(const uint8_t *data, uint32_t length)
{
    if (length < 7 || GlLoad16(data + 5) != length - 7)
        return 0;
    uint32_t offset = 7;
    while (offset < length) {
        if (length - offset < 3)
            return 0;
        uint32_t size = GlLoad16(data + offset + 1);
        offset += 3;
        if (size > length - offset)
            return 0;
        offset += size;
    }
    return 1;
}

GlResult GlPrepare(GlChannel *lane, uint32_t channel, const uint8_t *data, uint32_t length)
{
    if (lane->Queued || lane->Buffered || lane->Waiting || lane->Ready)
        return GlWait;
    uint32_t offset = 0;
    if (channel == GlPmic) {
        if (length != 24 || GlLoad(data) != 32778 || GlLoad(data + 4) != 1 ||
            GlLoad(data + 12) || GlLoad(data + 20) ||
            !GetProperty(GlLoad(data + 8), GlLoad(data + 16)))
            return GlDenied;
        lane->Opcode = GlLoad(data + 8);
        lane->Property = GlLoad(data + 16);
    } else {
        if (lane->Ambiguous || !lane->Port)
            return GlDenied;
        if (length > GlMessage - 32 || !QmiEnvelope(data, length) || data[0] ||
            GlLoad16(data + 3) != 0x20 || GlLoad16(data + 1) <= lane->Transaction)
            return GlInvalid;
        lane->Transaction = GlLoad16(data + 1);
        const uint32_t header[] = {1, 1, GlLocalNode, GlSscPort, 0, length, lane->Node, lane->Port};
        offset = sizeof(header);
        for (uint32_t index = 0; index < offset; index += 4)
            GlStore(lane->Output + index, header[index / 4]);
    }
    for (uint32_t index = 0; index < length; ++index)
        lane->Output[offset + index] = data[index];
    lane->Queued = offset + length;
    while (lane->Queued & 3)
        lane->Output[lane->Queued++] = 0;
    return GlOk;
}

static uint32_t Expand(uint32_t value)
{
    return value >= 0xfffe ? value | 0xffff0000u : value;
}

static void Revoke(GlChannel *lane)
{
    lane->Ambiguous = 1;
    lane->Port = 0;
    lane->Waiting = 0;
    lane->Queued = 0;
}

static int Qrtr(GlChannel *lane)
{
    const uint8_t *packet = lane->Input;
    uint32_t length = lane->Received;
    uint32_t offset, type, node, port, target, destination, size;
    if (length < 16 || (length & 3))
        return 0;
    if (GlLoad(packet) == 1 && length >= 32) {
        offset = 32;
        type = GlLoad(packet + 4);
        node = GlLoad(packet + 8);
        port = GlLoad(packet + 12);
        if (GlLoad(packet + 16))
            return 0;
        size = GlLoad(packet + 20);
        target = GlLoad(packet + 24);
        destination = GlLoad(packet + 28);
    } else if (packet[0] == 3 && !packet[2]) {
        offset = 16 + packet[3];
        type = packet[1];
        size = GlLoad(packet + 4);
        node = Expand(GlLoad16(packet + 8));
        port = Expand(GlLoad16(packet + 10));
        target = Expand(GlLoad16(packet + 12));
        destination = Expand(GlLoad16(packet + 14));
    } else {
        return 0;
    }
    if (offset > length || !size || size > length - offset || ((size + 3) & ~3u) != length - offset ||
        !node || node == GlLocalNode || node >= QRTR_CONTROL || lane->Ambiguous)
        return 0;
    const uint8_t *body = packet + offset;
    if (type == 1) {
        if (target != GlLocalNode || destination != GlSscPort || !lane->Port ||
            node != lane->Node || port != lane->Port || !QmiEnvelope(body, size))
            return 0;
        uint32_t message = GlLoad16(body + 3);
        if (body[0] == 2 && message == 0x20 && lane->Waiting &&
            GlLoad16(body + 1) == lane->Transaction)
            lane->Waiting = 0;
        else if (body[0] != 4 || (message != 0x21 && message != 0x22))
            return 0;
        lane->Offset = offset;
        lane->Ready = size;
        return 1;
    }
    if ((target != GlLocalNode && target != QRTR_BROADCAST) ||
        port != QRTR_CONTROL || destination != QRTR_CONTROL || size < 4 || GlLoad(body) != type)
        return 0;
    if ((type == 2 || type == 3) && node == lane->Node) {
        Revoke(lane);
        return 1;
    }
    if (size != 20 || (type != 4 && type != 5) || GlLoad(body + 4) != 400 || GlLoad(body + 12) != node)
        return 0;
    uint32_t instance = GlLoad(body + 8);
    uint32_t servicePort = GlLoad(body + 16);
    if (!servicePort || servicePort >= QRTR_CONTROL)
        return 0;
    int same = node == lane->Node && servicePort == lane->Port && instance == lane->Instance;
    if (type == 5) {
        if (same)
            Revoke(lane);
    } else if (lane->Port && !same) {
        Revoke(lane);
    } else {
        lane->Node = node;
        lane->Port = servicePort;
        lane->Instance = instance;
    }
    return 1;
}

void GlDispatch(GlChannel *lane, uint32_t channel)
{
    if (channel == GlRouter) {
        if (!Qrtr(lane))
            ++lane->Dropped;
        return;
    }
    const uint8_t *packet = lane->Input;
    if (!lane->Waiting || lane->Received != 24 || GlLoad(packet) != 32778 ||
        GlLoad(packet + 4) != 1 || GlLoad(packet + 8) != lane->Opcode ||
        GlLoad(packet + 12) != lane->Property) {
        ++lane->Dropped;
        return;
    }
    lane->Waiting = 0;
    lane->Offset = 0;
    lane->Ready = 24;
}
