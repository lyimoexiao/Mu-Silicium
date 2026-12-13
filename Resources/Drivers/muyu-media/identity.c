#include "muyu_media.h"

const MUYU_ID_READ *MuyuIdentity(MUYU_MEDIA_BUS bus, uint8_t address)
{
    static const MUYU_ID_READ amplifier = {{0, 0}, 1, 0x2113};
    static const MUYU_ID_READ front = {{0x30, 0x0A}, 2, 0x5632};
    static const MUYU_ID_READ rear = {{0, 0}, 2, 0x38E1};
    if (bus == MuyuIC11 && address >= 0x34 && address <= 0x37)
        return &amplifier;
    if (bus == MuyuI2C8 && address == 0x10)
        return &front;
    if (bus == MuyuCci0Master1 && address == 0x10)
        return &rear;
    return NULL;
}

int MuyuCheckIdentity(MUYU_MEDIA_BUS bus, uint8_t address, const uint8_t *response, size_t bytes)
{
    const MUYU_ID_READ *request = MuyuIdentity(bus, address);
    return request && response && bytes == 2 &&
           request->expectedId == ((uint16_t)response[0] << 8 | response[1]);
}
