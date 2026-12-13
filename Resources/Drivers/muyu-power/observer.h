#pragma once

#define MUYU_CORE_BASE 0x0C400000UL
#define MUYU_CORE_SIZE 0x3000UL
#define MUYU_OBSERVER_BASE 0x0C440000UL
#define MUYU_OBSERVER_SIZE 0x8000UL

enum { MuyuBclChannel, MuyuTypeCChannel, MuyuPonChannel, MuyuGpioChannel, MuyuRtcChannel, MuyuChannelCount };

typedef struct {
    unsigned long (*core)(void *context, unsigned long offset);
    unsigned long (*observer)(void *context, unsigned long offset);
    void (*readCommand)(void *context, unsigned long offset, unsigned long command);
    void (*delay)(void);
    void *context;
    unsigned long apid[MuyuChannelCount];
    unsigned long blocked;
} MUYU_OBSERVER;

int MuyuScanObserver(MUYU_OBSERVER *bus);
long MuyuReadBytes(void *context, unsigned char sid, unsigned char peripheral,
                   unsigned char offset, unsigned char *buffer, unsigned long length);
