#pragma once

#include "uke_qup_i2c_hw.h"
#include "uke_kbd_proto.h"

#define MUYU_SE3 0x00A8C000ULL
#define MUYU_BRANCH 0x00118284ULL
#define MUYU_SE3_GSI 0x184U
#define MUYU_VOTE_MASK 0x023C0000U
#define MUYU_KBD_ADDRESS 0x4CU
#define MUYU_KBD_HZ 400000U

typedef enum {
    MuyuReady,
    MuyuNoVotes,
    MuyuClockOff,
    MuyuNoXo,
    MuyuWrongProtocol,
    MuyuNotFifo,
    MuyuBusy,
    MuyuBadFifo,
    MuyuLinesLow,
    MuyuNack,
    MuyuTransferError,
    MuyuTimeout,
    MuyuShortRead,
    MuyuStuck,
    MuyuClockQueryFailed,
    MuyuMapFailed
} MUYU_RESULT;

typedef struct {
    void *context;
    uke_u32 (*read)(void *context, uke_u32 offset);
    void (*write)(void *context, uke_u32 offset, uke_u32 value);
    void (*wait)(void *context);
    uke_u32 slot;
    uke_u32 revision;
    uke_u32 interfaces;
    uke_u32 lines;
    uke_u32 depth;
    uke_u32 irq;
    uke_u32 received;
} MUYU_BUS;

int MuyuConnection(const uke_u8 *properties, uke_u32 size);
MUYU_RESULT MuyuInspect(MUYU_BUS *bus);
MUYU_RESULT MuyuReadFrame(MUYU_BUS *bus, uke_u8 *frame);
