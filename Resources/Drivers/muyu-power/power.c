#include "power.h"

static unsigned short Load16(const unsigned char *bytes)
{
    return (unsigned short)(bytes[0] | ((unsigned)bytes[1] << 8));
}

int MuyuReadBcl(MUYU_READ_BYTES readBytes, void *context, MUYU_BCL *sample)
{
    unsigned char major, subtype, capabilities, voltage[2], current[2];
    MUYU_BCL result = {0};
    if (!sample) return 0;
    *sample = result;
    if (!readBytes ||
        readBytes(context, 7, 0x47, 0x01, &major, 1) != 0 || major != 5 ||
        readBytes(context, 7, 0x47, 0x03, &subtype, 1) != 0 || subtype == 0xff ||
        readBytes(context, 7, 0x47, 0x0e, &capabilities, 1) != 0 ||
        capabilities == 0xff || !(capabilities & 1) ||
        readBytes(context, 7, 0x47, 0x76, voltage, 2) != 0 ||
        readBytes(context, 7, 0x47, 0x86, current, 2) != 0)
        return 0;

    result.subtype = subtype;
    result.rawVoltage = Load16(voltage);
    result.rawCurrent = Load16(current);
    if (result.rawVoltage >= 0x7fff || result.rawCurrent == 0x7fff || result.rawCurrent == 0x8000)
        return 0;
    result.millivolts = (unsigned long)((result.rawVoltage * 194637ULL) / 1000000);
    if (result.millivolts < 2500 || result.millivolts > 5500) return 0;
    long signedCode = (long)result.rawCurrent - ((result.rawCurrent & 0x8000) ? 65536L : 0L);
    result.milliamps = (long)((signedCode * (subtype >= 3 ? 61037LL : 366220LL)) / 1000000);
    *sample = result;
    return 1;
}

int MuyuReadPort(MUYU_READ_BYTES readBytes, void *context, MUYU_PORT *sample)
{
    MUYU_PORT result = {0};
    unsigned char after;
    if (!sample) return 0;
    *sample = result;
    if (!readBytes ||
        readBytes(context, 7, 0x2b, 0x0b, &result.misc, 1) != 0 || result.misc == 0xff ||
        readBytes(context, 7, 0x2b, 0x06, &result.sink, 1) != 0 || result.sink == 0xff ||
        readBytes(context, 7, 0x2b, 0x08, &result.source, 1) != 0 || result.source == 0xff ||
        readBytes(context, 7, 0x2b, 0x0b, &after, 1) != 0 || after != result.misc)
        return 0;
    result.attached = result.misc & 1;
    result.vbusDetected = (result.misc >> 5) & 1;
    if ((result.misc & 0x59) == 0x09 && (result.sink == 2 || result.sink == 4 || result.sink == 8))
        result.sinkRp = result.sink;
    *sample = result;
    return 1;
}

static const struct {
    unsigned char opcode;
    unsigned char property;
    long minimum;
    long maximum;
} Properties[MuyuPropertyCount] = {
    {0x30, 0, 0, 4},
    {0x30, 2, 0, 1},
    {0x30, 4, 0, 10000},
    {0x30, 7, 2500000, 5500000},
    {0x30, 9, -20000000, 20000000},
    {0x32, 0, 0, 1},
    {0x32, 1, 0, 50000000},
    {0x32, 3, -10000000, 10000000}
};

static unsigned long Load32(const unsigned char *bytes)
{
    return Load16(bytes) | ((unsigned long)Load16(bytes + 2) << 16);
}

int MuyuBuildGet(MUYU_PROPERTY property, unsigned char request[MuyuFrameSize])
{
    if (!request) return 0;
    for (unsigned index = 0; index < MuyuFrameSize; ++index) request[index] = 0;
    if ((unsigned)property >= MuyuPropertyCount) return 0;
    request[0] = 0x0a;
    request[1] = 0x80;
    request[4] = 1;
    request[8] = Properties[property].opcode;
    request[16] = Properties[property].property;
    return 1;
}

int MuyuDecodeGet(MUYU_PROPERTY property, const unsigned char *reply, unsigned long length, long *value)
{
    if (!value) return 0;
    *value = 0;
    if (!reply || length != MuyuFrameSize || (unsigned)property >= MuyuPropertyCount ||
        Load32(reply) != 32778 || Load32(reply + 4) != 1 ||
        Load32(reply + 8) != Properties[property].opcode ||
        Load32(reply + 12) != Properties[property].property || Load32(reply + 20) != 0)
        return 0;
    long decoded = (long)Load32(reply + 16);
    if (decoded < Properties[property].minimum || decoded > Properties[property].maximum) return 0;
    *value = decoded;
    return 1;
}
