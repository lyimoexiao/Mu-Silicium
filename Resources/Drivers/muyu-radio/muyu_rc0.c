#include "muyu_rc0.h"

const MUYU_CFG0_WINDOW MuyuExpectedCfg0 = {
    4, 0x80000000u, 0x60100000, 0, 0x60100fff, 0x01000000, 0
};

_Static_assert(sizeof(MUYU_CFG0_WINDOW) == 7 * sizeof(uint32_t), "Unexpected iATU layout");

static int MatchesCfg0(const MUYU_CFG0_WINDOW *window)
{
    return window->Control1 == MuyuExpectedCfg0.Control1 &&
           window->Control2 == MuyuExpectedCfg0.Control2 &&
           window->BaseLow == MuyuExpectedCfg0.BaseLow &&
           window->BaseHigh == MuyuExpectedCfg0.BaseHigh &&
           window->Limit == MuyuExpectedCfg0.Limit &&
           window->TargetLow == MuyuExpectedCfg0.TargetLow &&
           window->TargetHigh == MuyuExpectedCfg0.TargetHigh;
}

int MuyuPlanConfigRead(const MUYU_RC0_SNAPSHOT *snapshot, unsigned segment,
                       unsigned bus, unsigned devfn, unsigned offset, unsigned width,
                       MUYU_CFG_READ *read)
{
    if (!snapshot || !read || segment || bus > 1 || devfn ||
        snapshot->ResourcesReady != 1 || snapshot->AccessAllowed != 1 ||
        snapshot->ConfigLockHeld != 1 || (width != 1 && width != 2 && width != 4) ||
        (offset & (width - 1)) || offset >= 4096)
        return 0;
    unsigned aligned = offset & ~3u;
    uint32_t base = 0x60000000;
    if (bus == 0) {
        if (aligned + 4 > 0xf1d)
            return 0;
    } else {
        if ((snapshot->BusNumbers & 0xffffff) != 0x010100 ||
            !(snapshot->LinkStatus & (1u << 29)) || (snapshot->LinkStatus & (1u << 27)) ||
            !MatchesCfg0(&snapshot->Window))
            return 0;
        base = MuyuExpectedCfg0.BaseLow;
    }
    read->Address = base + aligned;
    read->Shift = (uint8_t)((offset & 3) * 8);
    read->Mask = (UINT32_MAX >> ((4 - width) * 8)) << read->Shift;
    return 1;
}

static uint8_t RidSlot(uint16_t rid)
{
    uint8_t crc = 0;
    for (unsigned bit = 16; bit-- > 0;) {
        unsigned feedback = (crc >> 7) ^ ((rid >> bit) & 1);
        crc = (uint8_t)((crc << 1) ^ (feedback ? 7 : 0));
    }
    return crc;
}

int MuyuPlanRoute(unsigned rid, MUYU_RC0_ROUTE *route)
{
    if (!route || (rid != 0 && rid != 0x100))
        return 0;
    unsigned relative = rid == 0x100 ? 1 : 0;
    route->TableOffset = 0x2000u + 4u * RidSlot((uint16_t)rid);
    route->Entry = (rid << 16) | (relative << 8);
    route->Sid = (uint16_t)(0x1400 + relative);
    route->ItsDeviceId = route->Sid;
    return 1;
}

int MuyuCheckSidSnapshot(const uint32_t *slots, unsigned slotCount)
{
    if (!slots || slotCount != 256)
        return 0;
    MUYU_RC0_ROUTE endpoint;
    MuyuPlanRoute(0x100, &endpoint);
    for (unsigned index = 0; index < slotCount; ++index) {
        uint32_t expected = 0x2000u + index * 4 == endpoint.TableOffset ? endpoint.Entry : 0;
        if (slots[index] != expected)
            return 0;
    }
    return 1;
}

int MuyuCheckMemoryBar(uint32_t bridgeWindow, uint64_t address, uint64_t size)
{
    uint32_t base = (bridgeWindow & 0xfff0u) << 16;
    uint32_t last = (bridgeWindow & 0xfff00000u) | 0xfffffu;
    if ((bridgeWindow & 0x000f000fu) || base < 0x60300000 || last > 0x63ffffff ||
        base > last || address < base || address > last || size < 16 || (size & (size - 1)))
        return 0;
    return !(address & (size - 1)) && size - 1 <= last - address;
}
