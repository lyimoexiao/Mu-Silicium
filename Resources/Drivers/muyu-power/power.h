#pragma once

#define MUYU_POWER_INTERFACE {0x4dad02cc, 0x180f, 0x478a, {0x92, 0x60, 0x3d, 0x84, 0xd4, 0x0c, 0x27, 0x8d}}
#define IOCTL_MUYU_POWER_QUERY CTL_CODE(FILE_DEVICE_UNKNOWN, 0x942, METHOD_BUFFERED, FILE_READ_ACCESS)

typedef long (*MUYU_READ_BYTES)(void *context, unsigned char sid, unsigned char peripheral,
                                unsigned char offset, unsigned char *buffer, unsigned long length);

typedef struct {
    unsigned long millivolts;
    long milliamps;
    unsigned short rawVoltage;
    unsigned short rawCurrent;
    unsigned char subtype;
    unsigned char reserved[3];
} MUYU_BCL;

typedef struct {
    unsigned char misc;
    unsigned char sink;
    unsigned char source;
    unsigned char attached;
    unsigned char vbusDetected;
    unsigned char sinkRp;
    unsigned char reserved[2];
} MUYU_PORT;

typedef struct {
    unsigned long version;
    unsigned long sequence;
    unsigned long bclValid;
    unsigned long portValid;
    MUYU_BCL bcl;
    MUYU_PORT port;
    unsigned long blockedChannels;
} MUYU_POWER;

int MuyuReadBcl(MUYU_READ_BYTES readBytes, void *context, MUYU_BCL *sample);
int MuyuReadPort(MUYU_READ_BYTES readBytes, void *context, MUYU_PORT *sample);

typedef enum {
    MuyuBatteryStatus,
    MuyuBatteryPresent,
    MuyuCapacityCentiPercent,
    MuyuBatteryMicrovolts,
    MuyuBatteryMicroamps,
    MuyuUsbOnline,
    MuyuUsbMicrovolts,
    MuyuUsbMicroamps,
    MuyuPropertyCount
} MUYU_PROPERTY;

enum { MuyuFrameSize = 24 };

int MuyuBuildGet(MUYU_PROPERTY property, unsigned char request[MuyuFrameSize]);
int MuyuDecodeGet(MUYU_PROPERTY property, const unsigned char *reply, unsigned long length, long *value);
