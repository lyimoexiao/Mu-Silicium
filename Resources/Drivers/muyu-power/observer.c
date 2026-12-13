#include "observer.h"

static const unsigned short Channels[MuyuChannelCount] = {0x747, 0x72b, 0x013, 0x18d, 0x061};

static int Allowed(unsigned short ppid, unsigned char offset, unsigned long length)
{
    switch (ppid) {
    case 0x747:
        return (length == 1 && (offset == 1 || offset == 3 || offset == 0x0e)) ||
               (length == 2 && (offset == 0x76 || offset == 0x86));
    case 0x72b:
        return length == 1 && (offset == 6 || offset == 8 || offset == 0x0b);
    case 0x013:
    case 0x18d:
        return length == 1 && offset == 0x10;
    case 0x061:
        return (length == 1 && offset == 0x46) || (offset == 0x48 && (length == 1 || length == 4));
    default:
        return 0;
    }
}

int MuyuScanObserver(MUYU_OBSERVER *bus)
{
    if (!bus) return 0;
    bus->blocked = (1UL << MuyuChannelCount) - 1;
    if (!bus->core || !bus->observer || !bus->readCommand || !bus->delay ||
        bus->core(bus->context, 0) >> 28 != 7) return 0;
    unsigned long limit = bus->core(bus->context, 4) & 0x7ff;
    if (!limit || limit > 896) return 0;
    for (unsigned long apid = 0; apid < limit; ++apid) {
        unsigned long entry = bus->core(bus->context, 0x2000 + apid * 4);
        for (unsigned index = 0; index < MuyuChannelCount; ++index) {
            unsigned long bit = 1UL << index;
            if ((bus->blocked & bit) && ((entry >> 8) & 0xfff) == Channels[index]) {
                bus->apid[index] = apid;
                bus->blocked &= ~bit;
            }
        }
    }
    return bus->blocked != (1UL << MuyuChannelCount) - 1;
}

long MuyuReadBytes(void *context, unsigned char sid, unsigned char peripheral,
                   unsigned char offset, unsigned char *buffer, unsigned long length)
{
    MUYU_OBSERVER *bus = context;
    unsigned short ppid = (unsigned short)((sid << 8) | peripheral);
    if (!bus || !buffer || !Allowed(ppid, offset, length)) return (long)0xc0000022UL;
    unsigned index = 0;
    while (index < MuyuChannelCount && Channels[index] != ppid) ++index;
    if (index == MuyuChannelCount || (bus->blocked & (1UL << index)) ||
        bus->apid[index] >= 896 || !bus->core || !bus->observer || !bus->readCommand || !bus->delay)
        return (long)0xc00000a3UL;
    unsigned long apid = bus->apid[index];
    unsigned long base = apid * 0x20;
    if (((bus->core(bus->context, 0x2000 + apid * 4) >> 8) & 0xfff) != ppid) {
        bus->blocked |= 1UL << index;
        return (long)0xc00000a3UL;
    }
    bus->readCommand(bus->context, base, (1UL << 27) | ((unsigned long)offset << 4) | (length - 1));
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        unsigned long status = bus->observer(bus->context, base + 8) & 15;
        if (status == 1) {
            unsigned long data = bus->observer(bus->context, base + 0x18);
            for (unsigned long byteIndex = 0; byteIndex < length; ++byteIndex)
                buffer[byteIndex] = (unsigned char)(data >> (8 * byteIndex));
            return 0;
        }
        if (status) {
            bus->blocked |= 1UL << index;
            return (long)0xc0000185UL;
        }
        bus->delay();
    }
    bus->blocked |= 1UL << index;
    return (long)0xc00000b5UL;
}
