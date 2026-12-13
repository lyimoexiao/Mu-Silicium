#include "bridge.h"

#define VERIFY(condition) do { if (!(condition)) return __LINE__; } while (0)

typedef struct {
    uint8_t Config[2][256];
    MUYU_BRIDGE_REGION Regions[3];
    MUYU_BRIDGE_SAMPLE Snapshot;
    unsigned Locked, Leaves, Samples, Reads, Error;
    unsigned Drop, Fail, Change, LoseLink, Retarget, Replace, Enable, Move;
} FIXTURE;

static FIXTURE Device;

static int Enter(void *context)
{
    FIXTURE *device = context;
    if (device->Locked)
        return 0;
    device->Locked = 1;
    return 1;
}

static void Leave(void *context)
{
    FIXTURE *device = context;
    if (!device->Locked)
        device->Error++;
    device->Locked = 0;
    device->Leaves++;
}

static int Sample(void *context, MUYU_BRIDGE_SAMPLE *sample)
{
    FIXTURE *device = context;
    if (!device->Locked)
        device->Error++;
    *sample = device->Snapshot;
    ++device->Samples;
    if (device->Samples == device->Change)
        sample->Generation++;
    if (device->Samples == device->LoseLink)
        sample->State.LinkStatus = 0;
    if (device->Samples == device->Retarget)
        device->Regions[0].Window.TargetLow ^= 0x10000;
    if (device->Samples == device->Move) {
        device->Regions[2] = device->Regions[0];
        device->Regions[0].Window.Control2 = 0;
    }
    return device->Samples != device->Drop;
}

static int Read(void *context, unsigned bus, unsigned offset, uint32_t *value)
{
    FIXTURE *device = context;
    if (!device->Locked || bus > 1 || offset > 252 || (offset & 3) ||
        device->Samples != device->Reads + 1) {
        device->Error++;
        return 0;
    }
    ++device->Reads;
    if (device->Reads == device->Fail)
        return 0;
    *value = 0;
    for (unsigned index = 0; index < 4; ++index)
        *value |= (uint32_t)device->Config[bus][offset + index] << (8 * index);
    if (device->Reads == device->Replace)
        *value ^= 0x10000;
    if (device->Reads == device->Enable)
        *value |= 4;
    return 1;
}

static MUYU_BRIDGE_SOURCE Source = {&Device, Enter, Leave, Sample, Read};

static void Reset(void)
{
    Device = (FIXTURE){0};
    MUYU_BRIDGE_SAMPLE *sample = &Device.Snapshot;
    sample->State.Window = MuyuExpectedCfg0;
    sample->State.LinkStatus = 0x20230000;
    sample->State.BusNumbers = 0x10100;
    sample->State.ResourcesReady = sample->State.AccessAllowed = sample->State.ConfigLockHeld = 1;
    sample->Generation = 1;
    sample->Elbi = 0x400;
    sample->Ltssm = 0x100;
    sample->Outbound = Device.Regions;
    sample->RegionCount = sample->Implemented = 3;
    Device.Regions[0].Window = MuyuExpectedCfg0;
    Device.Regions[1].Window = (MUYU_CFG0_WINDOW){0, 0x80000000, 0x60300000, 0, 0x61ffffff, 0x60300000, 0};
    for (unsigned bus = 0; bus < 2; ++bus) {
        uint8_t *config = Device.Config[bus];
        config[0] = 0xcb;
        config[1] = 0x17;
        config[2] = bus ? 7 : 8;
        config[3] = bus ? 0x11 : 1;
        config[6] = 0x10;
        config[8] = 1;
        config[10] = bus ? 0x80 : 4;
        config[11] = bus ? 2 : 6;
        config[14] = bus ? 0 : 1;
        config[0x34] = 0x40;
        config[0x40] = 0x10;
        config[0x42] = bus ? 2 : 0x42;
        config[0x52] = 0x23;
        config[0x53] = 0x20;
        for (unsigned index = 0x80; index < 256; ++index)
            config[index] = (uint8_t)(index ^ bus);
    }
    Device.Config[0][25] = Device.Config[0][26] = 1;
    Device.Config[1][0x2c] = 1;
    Device.Config[1][0x41] = 0x80;
    Device.Config[1][0x80] = 5;
    Device.Config[1][0x81] = 0;
    Device.Config[1][0x82] = 8;
    Device.Config[1][0x83] = 0;
}

static int Rejected(MUYU_BRIDGE_STATUS expected)
{
    MUYU_BRIDGE_ID result = {.Generation = 9, .EndpointId = 17};
    return MuyuBridgeIdentify(&Source, &result) == expected && !Device.Error &&
           result.Generation == 9 && result.EndpointId == 17 && Device.Leaves == 1 && !Device.Locked;
}

int main(void)
{
    uint8_t output[258] = {0};
    MUYU_BRIDGE_ID result;
    Reset();
    VERIFY(MuyuBridgeIdentify(&Source, &result) == MuyuBridgeOk);
    VERIFY(result.Generation == 1 && result.EndpointId == 0x110717cb && result.RootId == 0x010817cb);
    VERIFY(result.Identity.LinkWidth == 2 && result.Identity.LinkSpeed == 3 && result.Identity.MsiCapacity == 16);
    VERIFY(!Device.Locked && !Device.Error && Device.Leaves == 1 && Device.Reads == 21);
    unsigned reads = Device.Reads;
    for (unsigned index = 1; index <= reads + 1; ++index) {
        Reset();
        Device.Drop = index;
        VERIFY(Rejected(MuyuBridgeUnsafe) && Device.Reads == index - 1);
        Reset();
        Device.LoseLink = index;
        VERIFY(Rejected(MuyuBridgeUnsafe) && Device.Reads == index - 1);
        Reset();
        Device.Retarget = index;
        VERIFY(Rejected(MuyuBridgeUnsafe) && Device.Reads == index - 1);
        if (index > 1) {
            Reset();
            Device.Change = index;
            VERIFY(Rejected(MuyuBridgeChanged) && Device.Reads == index - 1);
        }
        if (index <= reads) {
            Reset();
            Device.Fail = index;
            VERIFY(Rejected(MuyuBridgeReadFailed) && Device.Reads == index);
        }
    }
    Reset();
    Device.Locked = 1;
    VERIFY(MuyuBridgeIdentify(&Source, &result) == MuyuBridgeBusy);
    VERIFY(!MuyuBridgeReadConfig(&Source, 0, 0, output, 0, 4) && !Device.Samples && !Device.Leaves);
    VERIFY(MuyuBridgeIdentify(0, &result) == MuyuBridgeInvalid && MuyuBridgeIdentify(&Source, 0) == MuyuBridgeInvalid);
    Reset();
    Device.Replace = reads - 3;
    VERIFY(Rejected(MuyuBridgeChanged));
    Reset();
    Device.Move = 9;
    VERIFY(Rejected(MuyuBridgeChanged) && Device.Reads == 8);
    Reset();
    Device.Enable = reads;
    VERIFY(Rejected(MuyuBridgeBusMaster));
    for (unsigned fault = 0; fault < 24; ++fault) {
        Reset();
        MUYU_BRIDGE_SAMPLE *sample = &Device.Snapshot;
        switch (fault) {
        case 0: sample->State.AccessAllowed = 0; break;
        case 1: sample->State.ResourcesReady = 0; break;
        case 2: sample->State.ConfigLockHeld = 0; break;
        case 3: sample->State.BusNumbers = 0x20100; break;
        case 4: sample->State.LinkStatus |= 1 << 27; break;
        case 5: sample->State.LinkStatus = 0x20430000; break;
        case 6: sample->State.Window.Control2 ^= 1; break;
        case 7: sample->Generation = 0; break;
        case 8: sample->RegionCount--; break;
        case 9: sample->Outbound = 0; break;
        case 10: Device.Regions[2] = Device.Regions[0]; break;
        case 11: Device.Regions[0].UpperLimit = 1; break;
        case 12: Device.Regions[1].Window.BaseLow = 0x600fffff; break;
        case 13: Device.Regions[1].Window.Limit = 0x602fffff; break;
        case 14: Device.Regions[0].Window.Control2 = 0; break;
        case 15: Device.Regions[0].Window.Control2 |= 1 << 28; break;
        case 16: Device.Regions[1].Window.Control1 = 5; break;
        case 17: sample->RegionCount = sample->Implemented = 33; break;
        case 18: Device.Regions[0].Window.Limit = 0x601fffff; break;
        case 19: sample->Elbi = 0; break;
        case 20: sample->Ltssm = 0; break;
        case 21: sample->Elbi = UINT32_MAX; break;
        case 22: sample->Ltssm = UINT32_MAX; break;
        case 23: Device.Regions[1].Window.Control2 |= 1 << 28; break;
        }
        VERIFY(Rejected(MuyuBridgeUnsafe) && !Device.Reads);
    }
    for (unsigned fault = 0; fault < 12; ++fault) {
        Reset();
        uint8_t *endpoint = Device.Config[1];
        switch (fault) {
        case 0: endpoint[2]++; break;
        case 1: endpoint[0x41] = 0x40; break;
        case 2: endpoint[0x41] = 0x50; break;
        case 3: endpoint[0x41] = 0; break;
        case 4: endpoint[0x52] = 0x11; break;
        case 5: endpoint[14] = 0x80; break;
        case 6: Device.Config[0][26] = 2; break;
        case 7: Device.Config[0][0x53] = 0; break;
        case 8: endpoint[0x34] = 0xfc; endpoint[0xfc] = 0x10; break;
        case 9: endpoint[0x82] = 12; break;
        case 10: endpoint[0x41] = 0x60; break;
        case 11: endpoint[0x42] = 3; break;
        }
        VERIFY(Rejected(MuyuBridgeIdentity));
    }
    for (unsigned bus = 0; bus <= 1; ++bus) {
        Reset();
        Device.Config[bus][4] = 4;
        VERIFY(Rejected(MuyuBridgeBusMaster));
        Reset();
        for (unsigned slot = 1; slot <= 255; ++slot) {
            output[0] = 0;
            VERIFY(MuyuBridgeReadConfig(&Source, bus, slot, output, 0, 4) == 4);
            VERIFY(output[0] == 255 && output[3] == 255);
            VERIFY(!MuyuBridgeDenyWrite(&Source, bus, slot, output, 0, 4));
        }
        VERIFY(!MuyuBridgeDenyWrite(&Source, bus, 0, output, 0, 4));
        VERIFY(!MuyuBridgeReadConfig(&Source, bus, 0, output, 255, 2));
        VERIFY(!MuyuBridgeReadConfig(&Source, bus, 0, output, UINT32_MAX, 8));
        VERIFY(!MuyuBridgeReadConfig(&Source, bus, 0, output, 1, UINT32_MAX));
        VERIFY(!MuyuBridgeReadConfig(&Source, bus, 0, output, 0, 0));
        VERIFY(!MuyuBridgeReadConfig(&Source, bus, 256, output, 0, 1));
        VERIFY(!MuyuBridgeReadConfig(&Source, 2, 0, output, 0, 1));
        VERIFY(!Device.Samples && !Device.Reads && !Device.Leaves);
        for (unsigned offset = 0; offset < 256; ++offset) {
            Reset();
            unsigned length = offset ? (offset % 8) + 1 : 256;
            if (offset + length > 256)
                length = 256 - offset;
            output[0] = output[length + 1] = 0x55;
            VERIFY(MuyuBridgeReadConfig(&Source, bus, 0, output + 1, offset, length) == length);
            VERIFY(output[0] == 0x55 && output[length + 1] == 0x55);
            for (unsigned index = 0; index < length; ++index)
                VERIFY(output[index + 1] == Device.Config[bus][offset + index]);
            VERIFY(!Device.Error && Device.Leaves == 1 && !Device.Locked);
        }
    }
    for (unsigned index = 1; index <= reads + 64; ++index) {
        Reset();
        Device.Drop = index;
        for (unsigned position = 0; position < 256; ++position)
            output[position] = 0x55;
        VERIFY(!MuyuBridgeReadConfig(&Source, 1, 0, output, 0, 256));
        VERIFY(Device.Reads == index - 1 && !Device.Error && Device.Leaves == 1 && !Device.Locked);
        for (unsigned position = 0; position < 256; ++position)
            VERIFY(output[position] == 0x55);
    }
    return 0;
}
