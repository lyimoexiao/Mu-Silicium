#include "bridge.h"

_Static_assert(sizeof(unsigned long) == 4, "Windows ULONG required");

typedef struct {
    const MUYU_BRIDGE_SOURCE *Source;
    uint64_t Generation;
    uint32_t Link;
    uint32_t Buses;
    unsigned Selected;
    unsigned Regions;
} TRANSACTION;

static MUYU_BRIDGE_STATUS Lock(TRANSACTION *transaction, const MUYU_BRIDGE_SOURCE *source)
{
    if (!source || !source->TryEnter || !source->Leave || !source->Sample || !source->ReadProtected)
        return MuyuBridgeInvalid;
    if (source->TryEnter(source->Context) != 1)
        return MuyuBridgeBusy;
    transaction->Source = source;
    transaction->Generation = 0;
    return MuyuBridgeOk;
}

static int UniqueWindow(const MUYU_BRIDGE_SAMPLE *sample, unsigned *selected)
{
    if (!sample->Outbound || !sample->Implemented || sample->Implemented > 32 ||
        sample->RegionCount != sample->Implemented)
        return 0;
    unsigned matches = 0;
    for (unsigned index = 0; index < sample->RegionCount; ++index) {
        const MUYU_BRIDGE_REGION *region = &sample->Outbound[index];
        const MUYU_CFG0_WINDOW *window = &region->Window;
        if (!(window->Control2 & 0x80000000u))
            continue;
        if (window->Control2 != MuyuExpectedCfg0.Control2)
            return 0;
        uint64_t start = (uint64_t)window->BaseHigh << 32 | window->BaseLow;
        uint64_t end = (uint64_t)region->UpperLimit << 32 | window->Limit;
        if (start > end)
            return 0;
        if (start <= 0x601fffff && end >= 0x60000000) {
            if (start != MuyuExpectedCfg0.BaseLow || end != MuyuExpectedCfg0.Limit ||
                window->Control1 != MuyuExpectedCfg0.Control1 ||
                window->TargetLow != MuyuExpectedCfg0.TargetLow || window->TargetHigh)
                return 0;
            *selected = index;
            ++matches;
        } else if (window->Control1 != 0 && window->Control1 != 2) {
            return 0;
        }
    }
    return matches == 1;
}

static MUYU_BRIDGE_STATUS Check(TRANSACTION *transaction, unsigned bus, unsigned offset)
{
    const MUYU_BRIDGE_SOURCE *source = transaction->Source;
    MUYU_BRIDGE_SAMPLE sample = {0};
    MUYU_CFG_READ read;
    unsigned selected = 0;
    if (source->Sample(source->Context, &sample) != 1 || !sample.Generation ||
        sample.Elbi == UINT32_MAX || !(sample.Elbi & 0x400) ||
        sample.Ltssm == UINT32_MAX || !(sample.Ltssm & 0x100) ||
        !UniqueWindow(&sample, &selected) || bus > 1 || offset > 252 ||
        !MuyuPlanConfigRead(&sample.State, 0, 1, 0, 0, 4, &read) ||
        !MuyuPlanConfigRead(&sample.State, 0, bus, 0, offset, 4, &read) ||
        read.Address != (bus ? 0x60100000u : 0x60000000u) + offset)
        return MuyuBridgeUnsafe;
    uint32_t speed = (sample.State.LinkStatus >> 16) & 15;
    uint32_t width = (sample.State.LinkStatus >> 20) & 63;
    if (!speed || speed > 3 || !width || width > 2)
        return MuyuBridgeUnsafe;
    if (transaction->Generation && (transaction->Generation != sample.Generation ||
        transaction->Selected != selected || transaction->Regions != sample.RegionCount ||
        transaction->Link != sample.State.LinkStatus || transaction->Buses != sample.State.BusNumbers))
        return MuyuBridgeChanged;
    transaction->Generation = sample.Generation;
    transaction->Selected = selected;
    transaction->Regions = sample.RegionCount;
    transaction->Link = sample.State.LinkStatus;
    transaction->Buses = sample.State.BusNumbers;
    return MuyuBridgeOk;
}

static MUYU_BRIDGE_STATUS Load(TRANSACTION *transaction, unsigned bus, unsigned offset, uint32_t *value)
{
    MUYU_BRIDGE_STATUS status = Check(transaction, bus, offset);
    if (status != MuyuBridgeOk)
        return status;
    const MUYU_BRIDGE_SOURCE *source = transaction->Source;
    uint32_t data = UINT32_MAX;
    if (source->ReadProtected(source->Context, bus, offset, &data) != 1 || data == UINT32_MAX)
        return MuyuBridgeReadFailed;
    if (offset == 4 && (data & 4))
        return MuyuBridgeBusMaster;
    if (!offset && ((uint16_t)data < 2 || (uint16_t)data == 0xffff ||
        (data >> 16) == 0xffff || (bus == 1 && data != 0x110717cb)))
        return MuyuBridgeIdentity;
    *value = data;
    return MuyuBridgeOk;
}

static MUYU_BRIDGE_STATUS Field(TRANSACTION *transaction, unsigned bus, unsigned offset, uint8_t *header)
{
    uint32_t data;
    MUYU_BRIDGE_STATUS status = Load(transaction, bus, offset, &data);
    if (status != MuyuBridgeOk)
        return status;
    for (unsigned index = 0; index < 4; ++index)
        header[offset + index] = (uint8_t)(data >> (8 * index));
    return MuyuBridgeOk;
}

static MUYU_BRIDGE_STATUS Header(TRANSACTION *transaction, unsigned bus, uint8_t *header)
{
    const unsigned offsets[] = {0, 4, 8, 12, bus ? 0x2c : 0x18, 0x34};
    for (unsigned index = 0; index < sizeof(offsets) / sizeof(offsets[0]); ++index) {
        MUYU_BRIDGE_STATUS status = Field(transaction, bus, offsets[index], header);
        if (status != MuyuBridgeOk)
            return status;
    }
    if (header[14] != (bus ? 0 : 1) || !(header[6] & 16))
        return MuyuBridgeIdentity;
    uint64_t occupied = 0;
    unsigned next = header[0x34];
    while (next) {
        if (next < 0x40 || next > 0xfc || (next & 3) || (occupied & (UINT64_C(1) << (next >> 2))))
            return MuyuBridgeIdentity;
        MUYU_BRIDGE_STATUS status = Field(transaction, bus, next, header);
        if (status != MuyuBridgeOk)
            return status;
        unsigned length = 4;
        if (header[next] == 0x10) {
            unsigned version = header[next + 2] & 15;
            if (version != 1 && version != 2)
                return MuyuBridgeIdentity;
            length = version == 2 ? ((header[next + 3] & 1) ? 0x3c : 0x34) : (bus ? 0x14 : 0x24);
            if (next + length > 256)
                return MuyuBridgeIdentity;
            status = Field(transaction, bus, next + 16, header);
            if (status != MuyuBridgeOk)
                return status;
            if (!bus && (header[next + 19] & 0x20) == 0)
                return MuyuBridgeIdentity;
        } else if (header[next] == 5) {
            length = 10 + ((header[next + 2] & 0x80) ? 4 : 0) + ((header[next + 3] & 1) ? 10 : 0);
        }
        if (next + length > 256)
            return MuyuBridgeIdentity;
        uint64_t mask = ((UINT64_C(1) << ((length + 3) / 4)) - 1) << (next / 4);
        if (mask & occupied)
            return MuyuBridgeIdentity;
        occupied |= mask;
        next = header[next + 1];
    }
    return MuyuBridgeOk;
}

static uint32_t Id(const uint8_t *bytes)
{
    return bytes[0] | (uint32_t)bytes[1] << 8 | (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static MUYU_BRIDGE_STATUS Identify(TRANSACTION *transaction, MUYU_BRIDGE_ID *result)
{
    uint8_t headers[2][256] = {0};
    MUYU_BRIDGE_STATUS status = Header(transaction, 0, headers[0]);
    if (status == MuyuBridgeOk && (Id(headers[0] + 0x18) != transaction->Buses ||
        headers[0][10] != 4 || headers[0][11] != 6))
        status = MuyuBridgeIdentity;
    if (status == MuyuBridgeOk)
        status = Header(transaction, 1, headers[1]);
    if (status == MuyuBridgeOk && (!MuyuCheckEndpoint(headers[0], 256, headers[1], 256, &result->Identity) ||
        result->Identity.LinkSpeed != ((transaction->Link >> 16) & 15) ||
        result->Identity.LinkWidth != ((transaction->Link >> 20) & 63)))
        status = MuyuBridgeIdentity;
    if (status == MuyuBridgeOk) {
        result->Generation = transaction->Generation;
        result->RootId = Id(headers[0]);
        result->EndpointId = Id(headers[1]);
    }
    return status;
}

static MUYU_BRIDGE_STATUS Confirm(TRANSACTION *transaction, const MUYU_BRIDGE_ID *result)
{
    MUYU_BRIDGE_STATUS status = MuyuBridgeOk;
    for (unsigned bus = 0; bus < 2 && status == MuyuBridgeOk; ++bus) {
        uint32_t value;
        status = Load(transaction, bus, 0, &value);
        if (status == MuyuBridgeOk && value != (bus ? result->EndpointId : result->RootId))
            status = MuyuBridgeChanged;
        if (status == MuyuBridgeOk)
            status = Load(transaction, bus, 4, &value);
    }
    return status == MuyuBridgeOk ? Check(transaction, 1, 0) : status;
}

MUYU_BRIDGE_STATUS MuyuBridgeIdentify(const MUYU_BRIDGE_SOURCE *source, MUYU_BRIDGE_ID *identity)
{
    if (!identity)
        return MuyuBridgeInvalid;
    TRANSACTION transaction;
    MUYU_BRIDGE_STATUS status = Lock(&transaction, source);
    if (status != MuyuBridgeOk)
        return status;
    MUYU_BRIDGE_ID result = {0};
    status = Identify(&transaction, &result);
    if (status == MuyuBridgeOk)
        status = Confirm(&transaction, &result);
    source->Leave(source->Context);
    if (status == MuyuBridgeOk)
        *identity = result;
    return status;
}

unsigned long MuyuBridgeReadConfig(void *context, unsigned long busOffset, unsigned long slot,
                                   void *buffer, unsigned long offset, unsigned long length)
{
    if (!context || !buffer || busOffset > 1 || slot > 255 || !length || offset > 255 || length > 256 - offset)
        return 0;
    uint8_t *bytes = buffer;
    if (slot) {
        for (unsigned index = 0; index < length; ++index)
            bytes[index] = 0xff;
        return length;
    }
    const MUYU_BRIDGE_SOURCE *source = context;
    TRANSACTION transaction;
    if (Lock(&transaction, source) != MuyuBridgeOk)
        return 0;
    uint8_t pending[256];
    MUYU_BRIDGE_ID result = {0};
    MUYU_BRIDGE_STATUS status = Identify(&transaction, &result);
    uint32_t data = busOffset ? result.EndpointId : result.RootId;
    for (unsigned index = 0; index < length && status == MuyuBridgeOk; ++index) {
        unsigned position = offset + index;
        if (position >= 4 && (!index || !(position & 3)))
            status = Load(&transaction, busOffset, position & ~3u, &data);
        if (status == MuyuBridgeOk)
            pending[index] = (uint8_t)(data >> (8 * (position & 3)));
    }
    if (status == MuyuBridgeOk)
        status = Confirm(&transaction, &result);
    source->Leave(source->Context);
    if (status != MuyuBridgeOk)
        return 0;
    for (unsigned index = 0; index < length; ++index)
        bytes[index] = pending[index];
    return length;
}

unsigned long MuyuBridgeDenyWrite(void *context, unsigned long busOffset, unsigned long slot,
                                  void *buffer, unsigned long offset, unsigned long length)
{
    (void)context;
    (void)busOffset;
    (void)slot;
    (void)buffer;
    (void)offset;
    (void)length;
    return 0;
}
