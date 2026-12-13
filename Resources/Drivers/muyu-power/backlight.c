#include "backlight.h"

int MuyuLightBus(const unsigned char *descriptor, unsigned long length)
{
    static const char *const paths[] = {"\\_SB.I2C0", "\\_SB.IC12", "\\_SB_.I2C0", "\\_SB_.IC12"};
    if (!descriptor || length < 19 || descriptor[0] != 0x8e ||
        3UL + descriptor[1] + 256UL * descriptor[2] != length ||
        descriptor[3] != 2 || descriptor[4] || descriptor[5] != 1 || descriptor[6] != 2 ||
        descriptor[7] || descriptor[8] || descriptor[9] != 1 ||
        descriptor[10] != 6 || descriptor[11] ||
        descriptor[12] != 0x80 || descriptor[13] != 0x1a || descriptor[14] != 6 || descriptor[15] ||
        descriptor[16] != 0x11 || descriptor[17])
        return -1;
    for (int path = 0; path < 4; ++path) {
        for (unsigned long index = 18; index < length; ++index) {
            if (descriptor[index] != paths[path][index - 18]) break;
            if (!descriptor[index]) {
                if (index + 1 == length) return path % 2;
                break;
            }
        }
    }
    return -1;
}

static int ReadLight(MUYU_READ_REGISTER readRegister, void *target, MUYU_LIGHT *light)
{
    unsigned char lsb, msb, enable;
    if (readRegister(target, 0x04, &lsb) != 0 ||
        readRegister(target, 0x05, &msb) != 0 ||
        readRegister(target, 0x08, &enable) != 0 || enable == 0xff)
        return 0;
    light->dac = (unsigned short)((msb << 3) | (lsb & 7));
    light->reg08 = enable;
    light->enabled = (enable >> 6) & 1;
    return 1;
}

int MuyuReadLights(MUYU_READ_REGISTER readRegister, void *first, void *second, MUYU_BACKLIGHT *result)
{
    MUYU_BACKLIGHT snapshot = {0};
    if (!result) return 0;
    *result = snapshot;
    if (!readRegister || !first || !second || first == second) return 0;
    for (int bus = 0; bus < 2; ++bus) {
        MUYU_LIGHT check;
        void *target = bus ? second : first;
        if (!ReadLight(readRegister, target, &snapshot.light[bus]) ||
            !ReadLight(readRegister, target, &check) ||
            check.dac != snapshot.light[bus].dac || check.reg08 != snapshot.light[bus].reg08)
            return 0;
    }
    snapshot.version = 1;
    *result = snapshot;
    return 1;
}
