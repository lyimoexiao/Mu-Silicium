#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "power.h"
#include "observer.h"
#include "rails.h"
#include "backlight.h"
#ifdef MUYU_WITH_KEYS
#include "../muyu-keys/sample.h"
#endif

typedef struct {
    unsigned long version, limit, status, base, command, count;
    unsigned long map[896];
    unsigned long data[5][256];
    int bounce;
} MockBus;

static const unsigned short Ppids[] = {0x747, 0x72b, 0x013, 0x18d, 0x061};
static const unsigned Apids[] = {451, 444, 12, 70, 895};
static unsigned Delays;

static unsigned long Core(void *context, unsigned long offset)
{
    MockBus *mock = context;
    if (!offset) return mock->version;
    if (offset == 4) return mock->limit;
    assert(offset >= 0x2000 && offset < MUYU_CORE_SIZE && !(offset % 4));
    return mock->map[(offset - 0x2000) / 4];
}

static unsigned long Observer(void *context, unsigned long offset)
{
    MockBus *mock = context;
    if (offset == mock->base + 8) return mock->status;
    assert(offset == mock->base + 0x18 && mock->status == 1);
    unsigned reg = (mock->command >> 4) & 255;
    for (unsigned index = 0; index < 5; ++index) {
        if (Apids[index] * 32 == mock->base) {
            unsigned long data = mock->data[index][reg];
            if (mock->bounce && index == 1 && reg == 11) mock->data[index][reg] ^= 1;
            return data;
        }
    }
    assert(0);
    return 0;
}

static void Command(void *context, unsigned long offset, unsigned long command)
{
    MockBus *mock = context;
    assert(offset < MUYU_OBSERVER_SIZE && offset % 32 == 0);
    assert((command & ~0xff7UL) == (1UL << 27));
    mock->command = command;
    mock->base = offset;
    ++mock->count;
}

static void Wait(void)
{
    ++Delays;
}

static void TestObserver(void)
{
    MockBus mock = {0};
    MUYU_OBSERVER bus = {Core, Observer, Command, Wait, &mock, {0}, 0};
    unsigned char bytes[8] = {0};
    for (unsigned index = 0; index < 5; ++index) mock.map[Apids[index]] = Ppids[index] << 8;
    mock.map[600] = 0x72b00;
    mock.limit = 896;
    assert(!MuyuScanObserver(&bus));
    mock.version = 0x70000000;
    mock.limit = 897;
    assert(!MuyuScanObserver(&bus));
    mock.limit = 0;
    assert(!MuyuScanObserver(&bus));
    mock.limit = 896;
    mock.status = 1;
    assert(MuyuScanObserver(&bus) && bus.blocked == 0);
    assert(bus.apid[1] == 444);
    for (unsigned index = 0; index < 5; ++index) {
        for (unsigned offset = 0; offset < 256; ++offset) {
            for (unsigned length = 0; length <= 8; ++length) {
                int allowed = MuyuReadBytes(&bus, (unsigned char)(Ppids[index] >> 8),
                    (unsigned char)Ppids[index], (unsigned char)offset, bytes, length) == 0;
                if (allowed) assert(mock.command == ((1UL << 27) | (offset << 4) | (length - 1)));
            }
        }
    }
    assert(mock.count == 13);
    for (unsigned sid = 0; sid <= 255; ++sid)
        for (unsigned peripheral = 0; peripheral <= 255; ++peripheral)
            assert(MuyuReadBytes(&bus, (unsigned char)sid, (unsigned char)peripheral, 0x40, bytes, 1));
    assert(mock.count == 13);
    mock.data[0][1] = 5;
    mock.data[0][3] = 2;
    mock.data[0][14] = 1;
    mock.data[0][0x76] = 20000;
    mock.data[0][0x86] = 65536 - 1000;
    MUYU_BCL bcl;
    assert(MuyuReadBcl(MuyuReadBytes, &bus, &bcl));
    assert(bcl.millivolts == 3892 && bcl.milliamps == -366);
    mock.data[0][3] = 3;
    mock.data[0][0x86] = 1000;
    assert(MuyuReadBcl(MuyuReadBytes, &bus, &bcl) && bcl.milliamps == 61);
    mock.data[0][0x76] = 0x7fff;
    assert(!MuyuReadBcl(MuyuReadBytes, &bus, &bcl) && !bcl.millivolts);
    mock.data[0][0x76] = 20000;
    mock.data[0][1] = 4;
    assert(!MuyuReadBcl(MuyuReadBytes, &bus, &bcl));
    mock.data[0][1] = 5;
    mock.data[0][14] = 0;
    assert(!MuyuReadBcl(MuyuReadBytes, &bus, &bcl));
    MUYU_PORT port;
    mock.data[1][11] = 0xc9;
    mock.data[1][8] = 4;
    assert(MuyuReadPort(MuyuReadBytes, &bus, &port) && port.attached && !port.sinkRp && !port.vbusDetected);
    mock.data[1][11] = 0x29;
    mock.data[1][6] = 8;
    mock.data[1][8] = 0;
    assert(MuyuReadPort(MuyuReadBytes, &bus, &port) && port.sinkRp == 8 && port.vbusDetected);
    mock.bounce = 1;
    assert(!MuyuReadPort(MuyuReadBytes, &bus, &port) && !port.attached);
    mock.bounce = 0;
    mock.status = 0;
    assert(MuyuReadBytes(&bus, 7, 0x47, 1, bytes, 1) && Delays == 100);
    unsigned long previous = mock.count;
    assert(MuyuReadBytes(&bus, 7, 0x47, 1, bytes, 1) && mock.count == previous);
    mock.status = 1;
    assert(MuyuReadPort(MuyuReadBytes, &bus, &port));
    for (unsigned status = 2; status < 16; ++status) {
        mock.status = status;
        assert(MuyuScanObserver(&bus));
        assert(MuyuReadBytes(&bus, 7, 0x47, 1, bytes, 1) && bus.blocked == 1);
    }
    mock.status = 1;
    assert(MuyuScanObserver(&bus));
    mock.map[444] = 0;
    previous = mock.count;
    assert(!MuyuReadPort(MuyuReadBytes, &bus, &port) && mock.count == previous);
    mock.map[444] = 0x72b00;
    assert(MuyuScanObserver(&bus));
#ifdef MUYU_WITH_KEYS
    MUYU_KEY_FILTER filter = {0};
    mock.data[3][0x10] = 1;
    for (unsigned attempt = 0; attempt < 2; ++attempt) assert(!SampleKeys(&filter, MuyuReadBytes, &bus));
    mock.data[2][0x10] = 0xc0;
    mock.data[3][0x10] = 0;
    assert(!SampleKeys(&filter, MuyuReadBytes, &bus));
    assert(SampleKeys(&filter, MuyuReadBytes, &bus) == AllKeys);
    mock.data[2][0x10] = 0;
    mock.data[3][0x10] = 1;
    assert(SampleKeys(&filter, MuyuReadBytes, &bus) == AllKeys);
    assert(!SampleKeys(&filter, MuyuReadBytes, &bus));
    unsigned long seconds;
    mock.data[4][0x46] = 0x80;
    mock.data[4][0x48] = 0x76543210;
    assert(ReadRtc(MuyuReadBytes, &bus, &seconds) && seconds == 0x76543210);
    mock.data[4][0x46] = 0;
    assert(!ReadRtc(MuyuReadBytes, &bus, &seconds) && !seconds);
    puts("PASS keys.c sample helpers through the observer, debounce, release, RTC and disabled RTC");
#endif
    puts("PASS SPMI v7, 13 allowed reads, blocked offsets, duplicate APID, BCL, Type-C and error isolation");
}

static void TestRails(void)
{
    MockBus mock = {0};
    MUYU_OBSERVER bus = {Core, Observer, Command, Wait, &mock, {0}, 0};
    MUYU_RAIL_BUS rails;
    MUYU_RAIL_SAMPLE sample;
    mock.limit = 896;
    mock.version = 0x70000000;
    mock.status = 1;
    mock.map[Apids[0]] = 0x19b00;
    mock.map[Apids[1]] = 0x19e00;
    mock.map[Apids[2]] = 0x01300;
    for (unsigned index = 0; index < 2; ++index) {
        mock.data[index][4] = 0x0a1c;
        mock.data[index][8] = 0x80;
        mock.data[index][0x40] = index ? 1256 : 1856;
        mock.data[index][0x42] = index ? 1316 : 1864;
    }
    assert(MuyuScanObserver(&bus) && MuyuRailsStart(&rails, &bus));
    for (unsigned index = 0; index < 2; ++index) {
        assert(MuyuReadRail(&rails, (MUYU_RAIL_ID)index, &sample) == MuyuRailStable);
        assert(sample.runningValid && sample.running.matchesRfUp && !sample.running.matchesApInit);
        assert(sample.programmed.matchesApInit && !sample.programmed.matchesRfUp);
    }
    mock.map[33] = 0x19b00;
    assert(MuyuRailsStart(&rails, &bus));
    assert(MuyuReadRail(&rails, MuyuSmpb1, &sample) == MuyuRailDuplicate && !sample.runningValid);
    mock.status = 0;
    assert(MuyuReadRail(&rails, MuyuSmpb2, &sample) == MuyuRailTimeout);
    mock.status = 1;
    assert(MuyuReadRail(&rails, MuyuSmpb2, &sample) == MuyuRailTimeout);
    assert(MuyuReadBytes(&bus, 0, 0x13, 0x10, &sample.status1, 1) == 0);
    assert(mock.count == 28);
    puts("PASS AP and RF references, duplicate and timed out rails isolated from PON");
}

static void TestGauge(void)
{
    unsigned char request[24], reply[24];
    const unsigned char properties[] = {0, 2, 4, 7, 9, 0, 1, 3};
    const long values[] = {1, 1, 7875, 3900000, -300000, 1, 5000000, 1234000};
    long decoded;
    assert(!MuyuBuildGet(MuyuPropertyCount, request));
    for (unsigned index = 0; index < MuyuPropertyCount; ++index) {
        MUYU_PROPERTY property = (MUYU_PROPERTY)index;
        assert(MuyuBuildGet(property, request));
        assert(request[0] == 10 && request[1] == 128 && request[4] == 1);
        assert(request[8] == (index < 5 ? 0x30 : 0x32) && request[16] == properties[index]);
        assert(!memcmp(request + 12, "\0\0\0\0", 4) && !memcmp(request + 20, "\0\0\0\0", 4));
        memcpy(reply, request, 24);
        reply[12] = request[16];
        memcpy(reply + 16, &values[index], 4);
        assert(MuyuDecodeGet(property, reply, 24, &decoded) && decoded == values[index]);
        for (unsigned size = 0; size < 26; ++size)
            if (size != 24) assert(!MuyuDecodeGet(property, reply, size, &decoded));
        for (unsigned byteIndex = 0; byteIndex < 24; ++byteIndex) {
            if (byteIndex >= 16 && byteIndex < 20) continue;
            reply[byteIndex] ^= 1;
            assert(!MuyuDecodeGet(property, reply, 24, &decoded));
            reply[byteIndex] ^= 1;
        }
        memset(reply + 16, 0x7f, 4);
        assert(!MuyuDecodeGet(property, reply, 24, &decoded));
    }
    puts("PASS 8 PMIC GLINK GET properties, wrong owner/type/opcode/property/result, range and length rejection");
}

typedef struct {
    unsigned char registers[9];
    int fail, change;
} Light;

static long ReadLight(void *context, unsigned char address, unsigned char *value)
{
    Light *device = context;
    assert(address == 4 || address == 5 || address == 8);
    if (device->fail == address) return -1;
    *value = device->registers[address];
    if (device->change == address) device->registers[address] ^= 1;
    return 0;
}

static void TestLights(void)
{
    unsigned char descriptor[28] = {0x8e, 25, 0, 2, 0, 1, 2, 0, 0, 1, 6, 0, 0x80, 0x1a, 6, 0, 17, 0};
    memcpy(descriptor + 18, "\\_SB.I2C0", 10);
    assert(MuyuLightBus(descriptor, sizeof(descriptor)) == 0);
    memcpy(descriptor + 18, "\\_SB.IC12", 10);
    assert(MuyuLightBus(descriptor, sizeof(descriptor)) == 1);
    for (unsigned length = 0; length < sizeof(descriptor); ++length) assert(MuyuLightBus(descriptor, length) < 0);
    for (unsigned byteIndex = 0; byteIndex < sizeof(descriptor); ++byteIndex) {
        descriptor[byteIndex] ^= 1;
        assert(MuyuLightBus(descriptor, sizeof(descriptor)) < 0);
        descriptor[byteIndex] ^= 1;
    }
    Light first = {0}, second = {0};
    MUYU_BACKLIGHT result;
    for (unsigned level = 0; level < 2048; ++level) {
        first.registers[4] = (unsigned char)(level & 7);
        first.registers[5] = (unsigned char)(level >> 3);
        first.registers[8] = 0x7f;
        second.registers[4] = (unsigned char)(7 - (level & 7));
        second.registers[5] = (unsigned char)(255 - (level >> 3));
        assert(MuyuReadLights(ReadLight, &first, &second, &result));
        assert(result.light[0].dac == level && result.light[1].dac == 2047 - level);
        assert(result.light[0].enabled && !result.light[1].enabled);
    }
    assert(!MuyuReadLights(ReadLight, &first, &first, &result));
    second.fail = 5;
    assert(!MuyuReadLights(ReadLight, &first, &second, &result) && !result.version);
    second.fail = 0;
    first.change = 4;
    assert(!MuyuReadLights(ReadLight, &first, &second, &result) && !result.version);
    puts("PASS dual KTZ8866, 2048 DAC values per bus, malformed SPB resources, partial and torn samples");
}

int main(void)
{
    TestObserver();
    TestRails();
    TestGauge();
    TestLights();
    return 0;
}
