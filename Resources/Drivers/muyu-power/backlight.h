#pragma once

#define MUYU_BACKLIGHT_INTERFACE {0x2a40ecce, 0x494d, 0x4130, {0xbf, 0xe4, 0x2c, 0x96, 0x8a, 0x25, 0x40, 0x5a}}
#define IOCTL_MUYU_BACKLIGHT_QUERY CTL_CODE(FILE_DEVICE_UNKNOWN, 0x941, METHOD_BUFFERED, FILE_READ_ACCESS)

typedef struct {
    unsigned short dac;
    unsigned char enabled;
    unsigned char reg08;
} MUYU_LIGHT;

typedef struct {
    unsigned long version;
    MUYU_LIGHT light[2];
} MUYU_BACKLIGHT;

typedef long (*MUYU_READ_REGISTER)(void *target, unsigned char address, unsigned char *value);
int MuyuLightBus(const unsigned char *descriptor, unsigned long length);
int MuyuReadLights(MUYU_READ_REGISTER readRegister, void *first, void *second, MUYU_BACKLIGHT *result);
