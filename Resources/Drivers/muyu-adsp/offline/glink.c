#include "wire.h"

enum {
    Version = 0, VersionAck = 1, Open = 2, Close = 3, OpenAck = 4, Intent = 5,
    Done = 6, Request = 7, Grant = 8, Data = 9, CloseAck = 11, Continue = 12,
    ReadNotify = 13, Reuse = 14
};

enum { NoRequest, AwaitGrant, AwaitIntent, Rejected };

static const char *const Names[] = {"IPCRTR", "PMIC_RTR_ADSP_APPS"};
static const uint32_t Lengths[] = {sizeof("IPCRTR"), sizeof("PMIC_RTR_ADSP_APPS")};

static uint32_t Aligned(uint32_t bytes)
{
    return (bytes + 7) & ~7u;
}

static uint32_t Pending(const GlFifo *fifo)
{
    return (fifo->Head + GlFifoSize - fifo->Tail) % GlFifoSize;
}

static uint32_t Space(const GlFifo *fifo)
{
    return GlFifoSize - GlReserve - Pending(fifo);
}

static int Valid(const GlFifo *fifo)
{
    return fifo->Head < GlFifoSize && fifo->Tail < GlFifoSize &&
           !((fifo->Head | fifo->Tail) & 7) && Pending(fifo) <= GlFifoSize - GlReserve;
}

static void Append(GlFifo *fifo, const uint8_t *data, uint32_t length)
{
    uint32_t size = Aligned(length);
    for (uint32_t index = 0; index < size; ++index)
        fifo->Bytes[(fifo->Head + index) % GlFifoSize] = index < length ? data[index] : 0;
    fifo->Head = (fifo->Head + size) % GlFifoSize;
}

static void Pair(GlFifo *fifo, uint32_t first, uint32_t second)
{
    uint8_t bytes[8];
    GlStore(bytes, first);
    GlStore(bytes + 4, second);
    Append(fifo, bytes, sizeof(bytes));
}

static void Command(GlFifo *fifo, uint32_t op, uint32_t cid, uint32_t parameter)
{
    Pair(fifo, op | (cid << 16), parameter);
}

static uint32_t Peek(const GlFifo *fifo, uint32_t offset)
{
    return GlLoad(fifo->Bytes + (fifo->Tail + offset) % GlFifoSize);
}

static void Copy(const GlFifo *fifo, uint32_t offset, uint8_t *output, uint32_t size)
{
    for (uint32_t index = 0; index < size; ++index)
        output[index] = fifo->Bytes[(fifo->Tail + offset + index) % GlFifoSize];
}

uint32_t MuyuGlinkBarriers(const AdspReport *report, int efiPmicAttempted)
{
    uint32_t reasons = GlNoOwnership;
    if (efiPmicAttempted)
        reasons |= GlEfiAttempt;
    if (!report || report->Version != MUYU_ADSP_ABI || report->State != AdspObserved)
        return reasons | GlBadReport;
    if (report->Present != 127 || !(report->Slave & 2) || (report->Slave & 9) ||
        (report->Master & 1) || (report->InFlags & 1) || (report->OutFlags & 2))
        reasons |= GlBadReport;
    for (uint32_t index = 0; index < 2; ++index) {
        const AdspPipe *pipe = index ? &report->Rx : &report->Tx;
        if (pipe->Size != GlFifoSize || pipe->Head >= GlFifoSize || pipe->Tail >= GlFifoSize ||
            ((pipe->Head | pipe->Tail) & 7) || pipe->Pending > GlFifoSize - GlReserve || pipe->Issues ||
            (pipe->Head + GlFifoSize - pipe->Tail) % GlFifoSize != pipe->Pending)
            reasons |= GlBadReport;
        if (pipe->Head || pipe->Tail || pipe->Pending || pipe->Frames)
            reasons |= GlPriorTraffic;
        if ((pipe->Channels & AdspIpcrtr) || pipe->Qrtr || pipe->SscAnnouncements)
            reasons |= GlRouterSeen;
        if (pipe->Channels & (AdspPmic | AdspLogs))
            reasons |= GlPmicSeen;
        if (pipe->Channels & ~(uint32_t)(AdspIpcrtr | AdspPmic | AdspLogs))
            reasons |= GlOtherChannel;
    }
    return reasons;
}

static GlResult Check(GlSimulation *sim, uint32_t epoch)
{
    if (!sim || !epoch || sim->Epoch != epoch)
        return GlDenied;
    if (sim->Fault != GlOk)
        return sim->Fault;
    if (!Valid(&sim->Tx) || !Valid(&sim->Rx))
        sim->Fault = GlMalformed;
    return sim->Fault;
}

GlResult MuyuGlinkStart(GlSimulation *sim, uint32_t epoch, uint32_t allowed)
{
    if (!sim || !epoch || !allowed || (allowed & ~(uint32_t)(GlAllowRouter | GlAllowPmic)))
        return GlInvalid;
    const uint8_t *storage = (const uint8_t *)sim;
    for (uint32_t index = 0; index < sizeof(*sim); ++index)
        if (storage[index])
            return GlConflict;
    sim->Epoch = epoch;
    sim->Allowed = allowed;
    Command(&sim->Tx, Version, 1, 1);
    return GlOk;
}

GlResult MuyuGlinkStop(GlSimulation *sim, uint32_t epoch)
{
    GlResult result = Check(sim, epoch);
    if (result == GlOk)
        sim->Fault = GlClosed;
    return result;
}

GlResult MuyuGlinkClaim(GlSimulation *sim, GlLease lease)
{
    GlResult result = Check(sim, lease.Epoch);
    if (result != GlOk)
        return result;
    if (!lease.Owner || lease.Channel >= GlChannels || !(sim->Allowed & (1u << lease.Channel)))
        return GlDenied;
    GlChannel *lane = &sim->Lane[lease.Channel];
    if (lane->Owner || lane->Retired || sim->PeerVersion || sim->Agreed ||
        sim->Rx.Head || sim->Rx.Tail || sim->Tx.Tail)
        return GlConflict;
    lane->Owner = lease.Owner;
    lane->Local = 0x21 + lease.Channel;
    return GlOk;
}

static GlResult Access(GlSimulation *sim, GlLease lease)
{
    GlResult result = Check(sim, lease.Epoch);
    if (result != GlOk)
        return result;
    if (!lease.Owner || lease.Channel >= GlChannels)
        return GlDenied;
    GlChannel *lane = &sim->Lane[lease.Channel];
    if (lane->Owner != lease.Owner)
        return GlDenied;
    if (lane->Retired)
        return GlClosed;
    return lane->Remote && lane->Acked ? GlOk : GlWait;
}

GlResult MuyuGlinkSend(GlSimulation *sim, GlLease lease, const uint8_t *data, uint32_t length)
{
    GlResult result = Access(sim, lease);
    if (result != GlOk)
        return result;
    if (!data || !length || length > GlMessage)
        return GlInvalid;
    return GlPrepare(&sim->Lane[lease.Channel], lease.Channel, data, length);
}

GlResult MuyuGlinkRead(GlSimulation *sim, GlLease lease, uint8_t *data, uint32_t capacity, uint32_t *length)
{
    if (!length || !data)
        return GlInvalid;
    *length = 0;
    GlResult result = Access(sim, lease);
    if (result != GlOk)
        return result;
    GlChannel *lane = &sim->Lane[lease.Channel];
    if (!lane->Ready)
        return GlWait;
    if (capacity < lane->Ready)
        return GlFull;
    for (uint32_t index = 0; index < lane->Ready; ++index)
        data[index] = lane->Input[lane->Offset + index];
    *length = lane->Ready;
    lane->Ready = 0;
    return GlOk;
}

GlResult MuyuGlinkFeed(GlSimulation *sim, uint32_t epoch, const uint8_t *bytes, uint32_t length)
{
    GlResult result = Check(sim, epoch);
    if (result != GlOk)
        return result;
    if (!bytes || !length || (length & 7))
        return GlInvalid;
    if (length > Space(&sim->Rx))
        return GlFull;
    Append(&sim->Rx, bytes, length);
    return GlOk;
}

GlResult MuyuGlinkDrain(GlSimulation *sim, uint32_t epoch, uint8_t *bytes, uint32_t capacity, uint32_t *length)
{
    if (!bytes || !length)
        return GlInvalid;
    *length = 0;
    GlResult result = Check(sim, epoch);
    if (result != GlOk)
        return result;
    uint32_t pending = Pending(&sim->Tx);
    if (!pending)
        return GlWait;
    if (pending > capacity)
        return GlFull;
    for (uint32_t index = 0; index < GlChannels; ++index)
        if (sim->Lane[index].Buffered && Pending(&sim->Rx))
            return GlWait;
    Copy(&sim->Tx, 0, bytes, pending);
    *length = pending;
    sim->Tx.Tail = sim->Tx.Head;
    for (uint32_t index = 0; index < GlChannels; ++index) {
        GlChannel *lane = &sim->Lane[index];
        if (lane->Buffered) {
            lane->Buffered = 0;
            lane->Waiting = 1;
        }
    }
    return GlOk;
}

static GlResult Advertise(GlFifo *tx, GlChannel *lane)
{
    if (Space(tx) < 16)
        return GlFull;
    Command(tx, Intent, lane->Local, 1);
    Pair(tx, GlMessage, 1);
    lane->Posted = 1;
    return GlOk;
}

static GlResult Transmit(GlFifo *tx, GlChannel *lane)
{
    if (lane->Requested == AwaitGrant)
        return GlWait;
    GlCredit *best = 0;
    for (uint32_t index = 0; index < GlCredits; ++index) {
        GlCredit *credit = &lane->Credit[index];
        if (!credit->Busy && credit->Size >= lane->Queued && (!best || credit->Size < best->Size))
            best = credit;
    }
    if (!best) {
        if (lane->Requested)
            return GlWait;
        if (Space(tx) < 8)
            return GlFull;
        Command(tx, Request, lane->Local, lane->Queued);
        lane->Requested = AwaitGrant;
        return GlOk;
    }
    uint32_t fragments = (lane->Queued + GlMtu - 1) / GlMtu;
    if (Space(tx) < Aligned(lane->Queued) + 16 * fragments)
        return GlFull;
    for (uint32_t sent = 0; sent < lane->Queued;) {
        uint32_t remaining = lane->Queued - sent;
        uint32_t chunk = remaining > GlMtu ? GlMtu : remaining;
        Command(tx, sent ? Continue : Data, lane->Local, best->Id);
        Pair(tx, chunk, remaining - chunk);
        Append(tx, lane->Output + sent, chunk);
        sent += chunk;
    }
    best->Busy = 1;
    lane->Requested = NoRequest;
    lane->Queued = 0;
    lane->Buffered = best->Id;
    return GlOk;
}

static GlResult Schedule(GlSimulation *sim, uint32_t channel, int control)
{
    GlChannel *lane = &sim->Lane[channel];
    GlFifo *tx = &sim->Tx;
    if (!lane->Owner || lane->Retired)
        return GlWait;
    if (!control) {
        if (!lane->Queued || !lane->Acked || !lane->Remote || lane->Complete || lane->Received)
            return GlWait;
        return Transmit(tx, lane);
    }
    if (!lane->SentOpen) {
        if (channel == GlRouter && !lane->Remote)
            return GlWait;
        if (Space(tx) < 8 + Aligned(Lengths[channel]))
            return GlFull;
        Command(tx, Open, lane->Local, Lengths[channel]);
        Append(tx, (const uint8_t *)Names[channel], Lengths[channel]);
        lane->SentOpen = 1;
        return GlOk;
    }
    if (!lane->Acked || !lane->Remote)
        return GlWait;
    if (lane->Complete && !lane->Ready) {
        if (Space(tx) < (sim->Reuse ? 8u : 24u))
            return GlFull;
        Command(tx, sim->Reuse ? Reuse : Done, lane->Local, 1);
        lane->Complete = lane->Received = 0;
        lane->Posted = sim->Reuse;
        if (!sim->Reuse)
            return Advertise(tx, lane);
        return GlOk;
    }
    if (!lane->Posted && !lane->Complete)
        return Advertise(tx, lane);
    return GlWait;
}

static GlResult AcceptOpen(GlSimulation *sim, uint32_t cid, uint32_t length)
{
    for (uint32_t index = 0; index < GlChannels; ++index)
        if (sim->Lane[index].Remote == cid)
            return GlConflict;
    uint8_t name[32];
    if (!cid || !length || length > sizeof(name))
        return GlMalformed;
    Copy(&sim->Rx, 8, name, length);
    for (uint32_t index = 0; index < GlChannels; ++index) {
        if (Lengths[index] != length)
            continue;
        for (uint32_t part = 0; part < length; ++part)
            if (name[part] != (uint8_t)Names[index][part])
                return GlConflict;
        GlChannel *lane = &sim->Lane[index];
        if (!lane->Owner || lane->Remote || lane->Retired)
            return GlConflict;
        if (Space(&sim->Tx) < 8)
            return GlFull;
        lane->Remote = cid;
        Command(&sim->Tx, OpenAck, cid, 0);
        return GlOk;
    }
    return GlConflict;
}

static GlResult AcceptCredits(GlChannel *lane, const GlFifo *rx, uint32_t count)
{
    uint32_t available = 0;
    for (uint32_t index = 0; index < GlCredits; ++index)
        available += !lane->Credit[index].Id;
    if (available < count)
        return GlConflict;
    for (uint32_t index = 0; index < count; ++index) {
        uint32_t size = Peek(rx, 8 + 8 * index);
        uint32_t id = Peek(rx, 12 + 8 * index);
        if (!id || !size)
            return GlMalformed;
        for (uint32_t slot = 0; slot < GlCredits; ++slot)
            if (lane->Credit[slot].Id == id)
                return GlConflict;
        for (uint32_t prior = 0; prior < index; ++prior)
            if (Peek(rx, 12 + 8 * prior) == id)
                return GlConflict;
    }
    uint32_t slot = 0;
    for (uint32_t index = 0; index < count; ++index) {
        while (lane->Credit[slot].Id)
            ++slot;
        GlCredit *credit = &lane->Credit[slot++];
        credit->Size = Peek(rx, 8 + 8 * index);
        credit->Id = Peek(rx, 12 + 8 * index);
        if (credit->Size >= lane->Queued && lane->Requested >= AwaitIntent)
            lane->Requested = NoRequest;
    }
    return GlOk;
}

static GlResult AcceptData(GlSimulation *sim, uint32_t channel, uint32_t op, uint32_t id)
{
    GlChannel *lane = &sim->Lane[channel];
    uint32_t chunk = Peek(&sim->Rx, 8);
    uint32_t left = Peek(&sim->Rx, 12);
    if (!lane->Posted || id != 1 || (op == Data) != (lane->Received == 0))
        return GlConflict;
    if (!chunk || chunk > GlMessage - lane->Received || left > GlMessage - lane->Received - chunk ||
        (op == Continue && lane->Left != chunk + left))
        return GlMalformed;
    Copy(&sim->Rx, 16, lane->Input + lane->Received, chunk);
    lane->Received += chunk;
    lane->Left = left;
    if (!left) {
        lane->Complete = 1;
        lane->Posted = 0;
        GlDispatch(lane, channel);
        if (lane->Ambiguous && lane->Buffered)
            return GlConflict;
    }
    return GlOk;
}

static GlResult Handle(GlSimulation *sim, uint32_t op, uint32_t cid, uint32_t value)
{
    GlFifo *tx = &sim->Tx;
    if (op == Version || op == VersionAck) {
        if (cid != 1 || sim->Agreed)
            return GlConflict;
        if (op == Version) {
            if (sim->PeerVersion)
                return GlConflict;
            if (Space(tx) < 8)
                return GlFull;
            sim->PeerVersion = 1;
            sim->Reuse = value & 1;
            Command(tx, VersionAck, 1, sim->Reuse);
        } else {
            if (value > 1 || (sim->PeerVersion && value != sim->Reuse))
                return GlConflict;
            sim->Reuse = value;
            sim->Agreed = 1;
        }
        return GlOk;
    }
    if (!sim->Agreed)
        return GlConflict;
    if (op == Open)
        return AcceptOpen(sim, cid, value);
    if (op == ReadNotify)
        return !cid && !value ? GlOk : GlMalformed;
    if (!cid)
        return GlMalformed;
    uint32_t index = 0;
    while (index < GlChannels) {
        GlChannel *candidate = &sim->Lane[index];
        if ((op == OpenAck ? candidate->Local : candidate->Remote) == cid)
            break;
        ++index;
    }
    if (index == GlChannels)
        return GlConflict;
    GlChannel *lane = &sim->Lane[index];
    if (!lane->Owner || lane->Retired)
        return GlConflict;
    if (op == OpenAck) {
        if (value || !lane->SentOpen || lane->Acked)
            return GlConflict;
        lane->Acked = 1;
        return GlOk;
    }
    if (op == Close) {
        if (value || lane->Received || lane->Waiting || Pending(tx))
            return GlConflict;
        lane->Retired = 1;
        lane->Queued = 0;
        Command(tx, CloseAck, cid, 0);
        return GlOk;
    }
    if (op == Intent && lane->SentOpen && lane->Remote)
        return AcceptCredits(lane, &sim->Rx, value);
    if (!lane->Acked || !lane->Remote)
        return GlConflict;
    switch (op) {
    case Data:
    case Continue:
        return AcceptData(sim, index, op, value);
    case Reuse:
    case Done:
        if ((op == Reuse && !sim->Reuse) || value == lane->Buffered)
            return GlConflict;
        for (uint32_t slot = 0; slot < GlCredits; ++slot) {
            GlCredit *credit = &lane->Credit[slot];
            if (credit->Id == value && credit->Busy) {
                credit->Busy = 0;
                if (op == Done)
                    credit->Id = credit->Size = 0;
                return GlOk;
            }
        }
        return GlConflict;
    case Request:
        if (!value)
            return GlMalformed;
        if (Space(tx) < 8)
            return GlFull;
        Command(tx, Grant, lane->Local, 0);
        return GlOk;
    case Grant:
        if (value > 1 || lane->Requested != AwaitGrant)
            return GlConflict;
        lane->Requested = value ? AwaitIntent : Rejected;
        for (uint32_t slot = 0; slot < GlCredits; ++slot)
            if (lane->Credit[slot].Size >= lane->Queued && !lane->Credit[slot].Busy)
                lane->Requested = NoRequest;
        return GlOk;
    default:
        return GlMalformed;
    }
}

static GlResult Receive(GlSimulation *sim)
{
    GlFifo *rx = &sim->Rx;
    uint32_t first = Peek(rx, 0);
    uint32_t op = first & 0xffff;
    uint32_t value = Peek(rx, 4);
    uint32_t length = 8;
    if (op == Open) {
        if (!value || value > 32)
            return GlMalformed;
        length += Aligned(value);
    } else if (op == Intent) {
        if (!value || value > GlCredits)
            return GlMalformed;
        length += 8 * value;
    } else if (op == Data || op == Continue) {
        if (Pending(rx) < 16)
            return GlWait;
        uint32_t chunk = Peek(rx, 8);
        if (!chunk || chunk > GlMessage)
            return GlMalformed;
        length = 16 + Aligned(chunk);
    }
    if (Pending(rx) < length)
        return GlWait;
    GlResult result = Handle(sim, op, first >> 16, value);
    if (result == GlOk)
        rx->Tail = (rx->Tail + length) % GlFifoSize;
    return result;
}

GlResult MuyuGlinkPump(GlSimulation *sim, uint32_t epoch)
{
    GlResult result = Check(sim, epoch);
    if (result != GlOk)
        return result;
    if (Pending(&sim->Rx)) {
        result = Receive(sim);
        if (result == GlConflict || result == GlMalformed)
            sim->Fault = result;
        return result;
    }
    if (!sim->Agreed)
        return GlWait;
    GlResult idle = GlWait;
    for (int control = 1; control >= 0; --control) {
        for (uint32_t step = 0; step < GlChannels; ++step) {
            uint32_t index = (sim->Next + step) % GlChannels;
            result = Schedule(sim, index, control);
            if (result == GlOk) {
                sim->Next = (index + 1) % GlChannels;
                return GlOk;
            }
            if (result == GlFull)
                idle = GlFull;
        }
        if (idle == GlFull)
            return idle;
    }
    return idle;
}
