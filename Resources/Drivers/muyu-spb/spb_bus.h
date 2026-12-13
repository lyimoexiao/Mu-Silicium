#pragma once

#include "uke_qup_i2c_hw.h"

#define MUYU_BUS_MASK 0x1901U

typedef struct {
    uke_u32 number;
    const char *name;
    uke_u32 engine;
    uke_u32 branch;
    uke_u32 gsi;
    uke_u32 votes;
    uke_u32 speed;
} MUYU_PORT;

typedef enum {
    SpbUnknown,
    SpbLight,
    SpbAmplifier,
    SpbFrontCamera,
    SpbUsbMux,
    SpbNfc,
    SpbCameraEeprom
} MUYU_PART;

typedef enum {
    BusReady,
    BusDenied,
    BusClockOff,
    BusNoXo,
    BusWrongProtocol,
    BusNotFifo,
    BusBusy,
    BusBadFifo,
    BusLinesLow,
    BusNack,
    BusTransferError,
    BusTimeout,
    BusShortRead,
    BusStuck,
    BusClockQueryFailed,
    BusMapFailed
} MUYU_RESULT;

typedef struct {
    void *context;
    uke_u32 (*read)(void *context, uke_u32 offset);
    void (*write)(void *context, uke_u32 offset, uke_u32 value);
    void (*wait)(void *context);
    uke_u32 slot;
    uke_u32 depth;
    uke_u32 irq;
    int stopped;
} MUYU_ENGINE;

const MUYU_PORT *MuyuPort(uke_u64 base);
int MuyuEnabled(const MUYU_PORT *port, uke_u32 mask);
MUYU_PART MuyuPart(const MUYU_PORT *port, uke_u32 address);
int MuyuTarget(const MUYU_PORT *port, const uke_u8 *properties, uke_u32 size, uke_u8 *address);
int MuyuAllowed(const MUYU_PORT *port, uke_u8 address, const uke_u8 *selector,
                uke_u32 tx, uke_u32 rx);
MUYU_RESULT MuyuRead(MUYU_ENGINE *engine, const MUYU_PORT *port, uke_u8 address,
                     const uke_u8 *selector, uke_u32 tx, uke_u8 *output, uke_u32 rx);
