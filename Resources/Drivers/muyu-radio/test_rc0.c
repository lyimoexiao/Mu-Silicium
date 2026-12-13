#include "muyu_rc0.h"

#include <assert.h>
#include <stdio.h>

static void CheckConfig(void)
{
    MUYU_RC0_SNAPSHOT state = {0};
    MUYU_CFG_READ read = {0};
    assert(!MuyuPlanConfigRead(&state, 0, 0, 0, 0, 4, &read));
    state.ResourcesReady = 1;
    state.AccessAllowed = 1;
    state.ConfigLockHeld = 1;
    assert(MuyuPlanConfigRead(&state, 0, 0, 0, 0, 4, &read));
    assert(!MuyuPlanConfigRead(&state, 0, 1, 0, 0, 4, &read));
    state.BusNumbers = 0x10100;
    state.LinkStatus = 0x20230000;
    assert(!MuyuPlanConfigRead(&state, 0, 1, 0, 0, 4, &read));
    state.Window = MuyuExpectedCfg0;
    assert(state.Window.Control1 == 4 && state.Window.Control2 == 0x80000000u);
    assert(state.Window.BaseLow == 0x60100000 && state.Window.Limit == 0x60100fff);
    assert(state.Window.TargetLow == 0x01000000 && !state.Window.BaseHigh && !state.Window.TargetHigh);
    unsigned checks = 0;
    for (unsigned bus = 0; bus < 2; ++bus) {
        unsigned end = bus ? 0x1000 : 0xf1c;
        for (unsigned offset = 0; offset <= 0x1000; ++offset) {
            for (unsigned width = 0; width <= 5; ++width) {
                int valid = (width == 1 || width == 2 || width == 4) &&
                            offset % width == 0 && offset + width <= end;
                assert(MuyuPlanConfigRead(&state, 0, bus, 0, offset, width, &read) == valid);
                ++checks;
                if (!valid)
                    continue;
                assert(read.Address == (bus ? 0x60100000 : 0x60000000) + offset / 4 * 4);
                assert(read.Shift == offset % 4 * 8);
                assert(read.Mask == (uint32_t)(((1ull << (width * 8)) - 1) << read.Shift));
            }
        }
        for (unsigned devfn = 1; devfn <= 256; ++devfn)
            assert(!MuyuPlanConfigRead(&state, 0, bus, devfn, 0, 4, &read));
    }
    assert(!MuyuPlanConfigRead(&state, 1, 0, 0, 0, 4, &read));
    assert(!MuyuPlanConfigRead(&state, 0, 2, 0, 0, 4, &read));
    assert(!MuyuPlanConfigRead(&state, 0, 0, 0, UINT32_MAX, 1, &read));
    assert(!MuyuPlanConfigRead(NULL, 0, 0, 0, 0, 4, &read));
    assert(!MuyuPlanConfigRead(&state, 0, 0, 0, 0, 4, NULL));
    for (unsigned index = 0; index < sizeof(state.Window); ++index) {
        ((uint8_t *)&state.Window)[index] ^= 1;
        assert(!MuyuPlanConfigRead(&state, 0, 1, 0, 0, 4, &read));
        ((uint8_t *)&state.Window)[index] ^= 1;
    }
    uint8_t *gates[] = {&state.ResourcesReady, &state.AccessAllowed, &state.ConfigLockHeld};
    for (unsigned index = 0; index < 3; ++index) {
        *gates[index] = 0;
        assert(!MuyuPlanConfigRead(&state, 0, 0, 0, 0, 4, &read));
        assert(!MuyuPlanConfigRead(&state, 0, 1, 0, 0, 4, &read));
        *gates[index] = 1;
    }
    state.LinkStatus = 0;
    assert(!MuyuPlanConfigRead(&state, 0, 1, 0, 0, 4, &read));
    state.LinkStatus = 0x28000000;
    assert(!MuyuPlanConfigRead(&state, 0, 1, 0, 0, 4, &read));
    state.LinkStatus = 0x20230000;
    state.BusNumbers = 0x20100;
    assert(!MuyuPlanConfigRead(&state, 0, 1, 0, 0, 4, &read));
    printf("PASS %u RC0 DBI/CFG0 reads, 28 iATU mutations, link/lock/ownership gates\n", checks);
}

static void CheckRoutes(void)
{
    MUYU_RC0_ROUTE route;
    for (unsigned rid = 0; rid <= 0xffff; ++rid)
        assert(MuyuPlanRoute(rid, &route) == (!rid || rid == 0x100));
    assert(!MuyuPlanRoute(0x10000, &route) && !MuyuPlanRoute(0, NULL));
    assert(MuyuPlanRoute(0, &route) && route.TableOffset == 0x2000 && !route.Entry);
    assert(route.Sid == 0x1400 && route.ItsDeviceId == 0x1400);
    assert(MuyuPlanRoute(0x100, &route) && route.TableOffset == 0x2054 && route.Entry == 0x01000100);
    assert(route.Sid == 0x1401 && route.ItsDeviceId == 0x1401);
    uint32_t slots[256] = {0};
    assert(!MuyuCheckSidSnapshot(slots, 256));
    slots[0x15] = 0x01000100;
    assert(MuyuCheckSidSnapshot(slots, 256));
    assert(!MuyuCheckSidSnapshot(slots, 255) && !MuyuCheckSidSnapshot(NULL, 256));
    for (unsigned index = 0; index < 256; ++index) {
        slots[index] ^= 1;
        assert(!MuyuCheckSidSnapshot(slots, 256));
        slots[index] ^= 1;
    }
    puts("PASS 65536 RIDs, CRC8 slots 00/15, 256 SID table mutations");
}

int main(void)
{
    CheckConfig();
    CheckRoutes();
    assert(MuyuCheckMemoryBar(0x63f06030, 0x60300000, 0x100000));
    assert(MuyuCheckMemoryBar(0x63f06030, 0x63fff000, 0x1000));
    assert(!MuyuCheckMemoryBar(0x63f06030, 0x60300000, 0x200000));
    assert(!MuyuCheckMemoryBar(0x63f06020, 0x60200000, 0x1000));
    assert(!MuyuCheckMemoryBar(0x64006030, 0x64000000, 0x1000));
    assert(!MuyuCheckMemoryBar(0x63f06030, 0x60300000, 0));
    assert(!MuyuCheckMemoryBar(0x63f06030, 0x60300000, 0x180));
    assert(!MuyuCheckMemoryBar(0x60306030, 0x60400000, 0x1000));
    assert(!MuyuCheckMemoryBar(0x63f06030, UINT64_MAX, 0x1000));
    puts("PASS RC0 non-prefetchable BAR bounds and alignment, no I/O aperture");
    return 0;
}
