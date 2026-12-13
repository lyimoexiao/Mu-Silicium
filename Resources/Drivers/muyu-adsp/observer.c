#include "observer.h"

_Static_assert(sizeof(AdspWord) == 4 && sizeof(AdspReport) == 104, "Unexpected report layout");

typedef struct {
    AdspReadWord Read;
    const void *Context;
} Source;

typedef struct {
    AdspWord Offset;
    AdspWord Length;
} Item;

typedef struct {
    AdspWord Base;
    AdspWord Length;
    AdspWord Free;
    AdspWord Cached;
    AdspWord Line;
    Item In;
    Item Out;
    Item Desc;
    Item Tx;
    Item Rx;
} Layout;

static AdspWord Word(const Source *source, AdspWord offset)
{
    return source->Read(source->Context, offset);
}

static int AdspHosts(AdspWord hosts)
{
    return hosts == 0x00020000u || hosts == 2;
}

static AdspState FindPartition(const Source *source, Layout *layout)
{
    const AdspWord toc = MUYU_SMEM_SIZE - 4096;
    AdspWord count = Word(source, toc + 8);
    if (Word(source, toc) != 0x434f5424 || Word(source, toc + 4) != 1 ||
        !count || count > (4096 - 32) / 48)
        return AdspBadToc;
    for (AdspWord index = 0; index < count; ++index) {
        AdspWord entry = toc + 32 + 48 * index;
        if (!AdspHosts(Word(source, entry + 12)))
            continue;
        if (layout->Length)
            return AdspDuplicate;
        layout->Base = Word(source, entry);
        layout->Length = Word(source, entry + 4);
        layout->Line = Word(source, entry + 16);
        if (!layout->Base || layout->Base >= toc || layout->Length < 32 ||
            layout->Length > toc - layout->Base || ((layout->Base | layout->Length) & 7))
            return AdspBadPartition;
    }
    if (!layout->Length)
        return AdspPartitionMissing;
    for (AdspWord index = 0; index < count; ++index) {
        AdspWord entry = toc + 32 + 48 * index;
        AdspWord base = Word(source, entry);
        AdspWord size = Word(source, entry + 4);
        if (!size || AdspHosts(Word(source, entry + 12)))
            continue;
        if (base < layout->Base + layout->Length && (base >= layout->Base || size > layout->Base - base))
            return AdspBadPartition;
    }
    AdspWord base = layout->Base;
    layout->Free = Word(source, base + 12);
    layout->Cached = Word(source, base + 16);
    if (Word(source, base) != 0x54525024 || !AdspHosts(Word(source, base + 4)) ||
        Word(source, base + 8) != layout->Length || layout->Free < 32 ||
        layout->Free > layout->Cached || layout->Cached > layout->Length ||
        ((layout->Free | layout->Cached) & 7))
        return AdspBadPartition;
    return AdspObserved;
}

static AdspState Items(const Source *source, Layout *layout, AdspReport *report, int cached)
{
    AdspWord position = cached ? layout->Length : 32;
    AdspWord limit = cached ? layout->Cached : layout->Free;
    AdspWord header = 16;
    if (cached && position != limit) {
        if (layout->Line < 16 || layout->Line > 4096 || (layout->Line & (layout->Line - 1)))
            return AdspBadPartition;
        header = layout->Line;
    }
    for (AdspWord count = 0; position != limit; ++count) {
        AdspWord remaining = cached ? position - limit : limit - position;
        if (count >= 1024 || remaining < header)
            return AdspBadEntry;
        AdspWord entry = layout->Base + (cached ? position - header : position);
        AdspWord tag = Word(source, entry);
        AdspWord length = Word(source, entry + 4);
        AdspWord padding = Word(source, entry + 8);
        AdspWord prefix = padding >> 16;
        AdspWord suffix = padding & 0xffff;
        if ((tag & 0xffff) != 0xa5a5 || suffix >= length || (length & 7) || (prefix & 7) ||
            prefix > remaining - 16 || (cached && prefix > header - 16))
            return AdspBadEntry;
        AdspWord span = cached ? header : 16 + prefix;
        if (length > remaining - span)
            return AdspBadEntry;
        Item *item = 0;
        AdspWord mask = 0;
        switch (tag >> 16) {
        case 443: item = &layout->In; mask = AdspIn; break;
        case 429: item = &layout->Out; mask = AdspOut; break;
        case 478: item = &layout->Desc; mask = AdspDesc; break;
        case 479: item = &layout->Tx; mask = AdspTx; break;
        case 480: item = &layout->Rx; mask = AdspRx; break;
        }
        if (item) {
            if (report->Present & mask)
                return AdspDuplicate;
            report->Present |= mask;
            if (cached)
                return AdspCached;
            item->Offset = entry + span;
            item->Length = length - suffix;
        }
        position = cached ? position - span - length : position + span + length;
    }
    return AdspObserved;
}

static int MatchName(const char *buffer, const char *name)
{
    while (*name && *buffer == *name) {
        ++name;
        ++buffer;
    }
    return !*name && !*buffer;
}

static AdspState Smp2p(const Source *source, Item item, int inbound, AdspReport *report)
{
    if (!item.Length)
        return AdspObserved;
    AdspWord base = item.Offset;
    if (item.Length < 340 || Word(source, base) != 0x504d5324 ||
        (Word(source, base + 4) & 255) != 1 ||
        Word(source, base + 8) != (inbound ? 2u : 0x20000u))
        return AdspBadSmp2p;
    AdspWord counts = Word(source, base + 12);
    AdspWord entries = counts >> 16;
    if ((counts & 0xffff) != 16 || entries > 16)
        return AdspBadSmp2p;
    AdspWord flag = inbound ? AdspSlave : AdspMaster;
    AdspWord *value = inbound ? &report->Slave : &report->Master;
    AdspWord *flags = inbound ? &report->InFlags : &report->OutFlags;
    *flags = Word(source, base + 16);
    for (AdspWord index = 0; index < entries; ++index) {
        AdspWord offset = base + 20 + index * 20;
        AdspWord name[4];
        for (AdspWord part = 0; part < 4; ++part)
            name[part] = Word(source, offset + 4 * part);
        if (MatchName((const char *)name, inbound ? "slave-kernel" : "master-kernel")) {
            if (report->Present & flag)
                return AdspDuplicate;
            report->Present |= flag;
            *value = Word(source, offset + 16);
        }
    }
    return AdspObserved;
}

static int ReadPipe(const Source *source, AdspWord offset, AdspPipe *pipe)
{
    if (!pipe->Size)
        return 1;
    pipe->Tail = Word(source, offset);
    pipe->Head = Word(source, offset + 4);
    if (pipe->Size < 64 || ((pipe->Size | pipe->Head | pipe->Tail) & 7) ||
        pipe->Head >= pipe->Size || pipe->Tail >= pipe->Size)
        return 0;
    pipe->Pending = (pipe->Head + pipe->Size - pipe->Tail) % pipe->Size;
    return 1;
}

static AdspState Sample(const Source *source, Layout *layout, AdspReport *report)
{
    AdspState state = FindPartition(source, layout);
    if (state == AdspObserved)
        state = Items(source, layout, report, 0);
    if (state == AdspObserved)
        state = Items(source, layout, report, 1);
    if (state != AdspObserved)
        return state;
    report->Tx.Size = layout->Tx.Length;
    report->Rx.Size = layout->Rx.Length;
    if (layout->Desc.Length) {
        if (layout->Desc.Length < 32)
            return AdspBadFifo;
        int txValid = ReadPipe(source, layout->Desc.Offset, &report->Tx);
        int rxValid = ReadPipe(source, layout->Desc.Offset + 8, &report->Rx);
        if (!txValid || !rxValid)
            return AdspBadFifo;
    }
    state = Smp2p(source, layout->In, 1, report);
    if (state == AdspObserved)
        state = Smp2p(source, layout->Out, 0, report);
    if (state != AdspObserved)
        return state;
    AdspWord glink = AdspDesc | AdspTx | AdspRx;
    if (!(report->Present & AdspSlave))
        return AdspSlaveMissing;
    if (report->Slave & 1)
        return AdspFault;
    if ((report->Slave & 8) || (report->Master & 1) || (report->InFlags & 1) || (report->OutFlags & 2))
        return AdspStopping;
    if (!(report->Slave & 2))
        return AdspNotReady;
    return (report->Present & glink) == glink ? AdspObserved : AdspGlinkMissing;
}

typedef struct {
    const Source *Memory;
    Item Fifo;
    AdspWord Start;
} Ring;

static AdspWord Peek(const Ring *ring, AdspWord relative)
{
    return Word(ring->Memory, ring->Fifo.Offset + (ring->Start + relative) % ring->Fifo.Length);
}

static AdspWord Channel(const Ring *ring, AdspWord length)
{
    AdspWord buffer[8] = {0};
    if (length > sizeof(buffer))
        return 0;
    for (AdspWord part = 0; part < length; part += 4)
        buffer[part / 4] = Peek(ring, 8 + part);
    const char *name = (const char *)buffer;
    if (length == sizeof("IPCRTR") && MatchName(name, "IPCRTR"))
        return AdspIpcrtr;
    if (length == sizeof("PMIC_RTR_ADSP_APPS") && MatchName(name, "PMIC_RTR_ADSP_APPS"))
        return AdspPmic;
    if (length == sizeof("PMIC_LOGS_ADSP_APPS") && MatchName(name, "PMIC_LOGS_ADSP_APPS"))
        return AdspLogs;
    if (length == sizeof("fastrpcglink-apps-dsp") && MatchName(name, "fastrpcglink-apps-dsp"))
        return AdspFastRpc;
    if (length == sizeof("adsp_apps") && MatchName(name, "adsp_apps"))
        return AdspGpr;
    return 0;
}

static int Qrtr(const Ring *ring, AdspWord length, AdspPipe *pipe)
{
    if (length < 16 || (length & 3))
        return 0;
    AdspWord version = Peek(ring, 16);
    AdspWord header, type, size, port;
    if (version == 1 && length >= 32) {
        header = 32;
        type = Peek(ring, 20);
        size = Peek(ring, 36);
        port = Peek(ring, 44);
    } else if ((version & 255) == 3) {
        header = 16 + (version >> 24);
        type = (version >> 8) & 255;
        size = Peek(ring, 20);
        port = Peek(ring, 28) >> 16;
        if (port == 0xfffe)
            port = 0xfffffffe;
    } else {
        return 0;
    }
    if (!size || (header & 3) || header > length || size > length - header ||
        ((size + 3) & ~3u) != length - header)
        return 0;
    if (type == 4) {
        if (size != 20 || port != 0xfffffffe || Peek(ring, 16 + header) != type)
            return 0;
        if (Peek(ring, 20 + header) == 400)
            ++pipe->SscAnnouncements;
    }
    ++pipe->Qrtr;
    return 1;
}

static void Inspect(const Source *source, Item fifo, AdspPipe *pipe)
{
    Ring ring = {source, fifo, pipe->Tail};
    AdspWord remaining = pipe->Pending;
    AdspWord router = 0x10000;
    while (remaining && pipe->Frames < 64) {
        AdspWord first = Peek(&ring, 0);
        AdspWord command = first & 0xffff;
        AdspWord cid = first >> 16;
        AdspWord parameter = Peek(&ring, 4);
        AdspWord bytes = 8;
        switch (command) {
        case 0:
            router = 0x10000;
            break;
        case 2: {
            if (!parameter || parameter > 256 || parameter > remaining - 8)
                goto truncated;
            AdspWord channel = Channel(&ring, parameter);
            pipe->Channels |= channel;
            if (channel == AdspIpcrtr)
                router = cid;
            else if (cid == router)
                router = 0x10000;
            bytes += parameter;
            break;
        }
        case 3:
            if (cid == router)
                router = 0x10000;
            break;
        case 5:
            if (parameter > (remaining - 8) / 8)
                goto truncated;
            bytes += parameter * 8;
            break;
        case 9:
        case 12: {
            if (remaining < 16)
                goto truncated;
            AdspWord chunk = Peek(&ring, 8);
            if (chunk > remaining - 16)
                goto truncated;
            bytes = 16 + chunk;
            if (command == 9 && cid == router && !Peek(&ring, 12) && !Qrtr(&ring, chunk, pipe))
                pipe->Issues |= AdspBadQrtr;
            break;
        }
        case 1: case 4: case 6: case 7: case 8: case 11: case 13: case 14: case 15:
            break;
        default:
            pipe->Issues |= AdspUnsupported;
            return;
        }
        bytes = (bytes + 7) & ~7u;
        ring.Start = (ring.Start + bytes) % fifo.Length;
        remaining -= bytes;
        ++pipe->Frames;
    }
    if (remaining)
        pipe->Issues |= AdspBatchLimit;
    return;
truncated:
    pipe->Issues |= AdspTruncated;
}

static int Equal(const void *first, const void *second, AdspWord bytes)
{
    const unsigned char *left = first, *right = second;
    for (AdspWord index = 0; index < bytes; ++index)
        if (left[index] != right[index])
            return 0;
    return 1;
}

void MuyuAdspObserve(AdspReadWord readWord, const void *context, AdspWord bytes, AdspReport *report)
{
    if (!report)
        return;
    *report = (AdspReport){.Version = MUYU_ADSP_ABI, .State = AdspInvalidSource};
    if (!readWord || !context || bytes != MUYU_SMEM_SIZE)
        return;
    Source source = {readWord, context};
    for (AdspWord attempt = 1; attempt <= 3; ++attempt) {
        Layout before = {0}, after = {0};
        AdspReport initial = {0}, final = {0};
        initial.State = Sample(&source, &before, &initial);
        AdspReport observed = initial;
        if (initial.State == AdspObserved) {
            Inspect(&source, before.Tx, &observed.Tx);
            Inspect(&source, before.Rx, &observed.Rx);
        }
        final.State = Sample(&source, &after, &final);
        if (Equal(&before, &after, sizeof(before)) && Equal(&initial, &final, sizeof(initial))) {
            *report = observed;
            report->Version = MUYU_ADSP_ABI;
            report->Attempts = attempt;
            return;
        }
    }
    report->State = AdspUnstable;
    report->Attempts = 3;
}
