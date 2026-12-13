#pragma once

#include <stdint.h>

typedef struct {
    uint32_t Control1;
    uint32_t Control2;
    uint32_t BaseLow;
    uint32_t BaseHigh;
    uint32_t Limit;
    uint32_t TargetLow;
    uint32_t TargetHigh;
} MUYU_CFG0_WINDOW;

typedef struct {
    MUYU_CFG0_WINDOW Window;
    uint32_t LinkStatus;
    uint32_t BusNumbers;
    uint8_t ResourcesReady;
    uint8_t AccessAllowed;
    uint8_t ConfigLockHeld;
} MUYU_RC0_SNAPSHOT;

typedef struct {
    uint32_t Address;
    uint32_t Mask;
    uint8_t Shift;
} MUYU_CFG_READ;

typedef struct {
    uint32_t TableOffset;
    uint32_t Entry;
    uint16_t Sid;
    uint16_t ItsDeviceId;
} MUYU_RC0_ROUTE;

extern const MUYU_CFG0_WINDOW MuyuExpectedCfg0;

int MuyuPlanConfigRead(const MUYU_RC0_SNAPSHOT *snapshot, unsigned segment,
                       unsigned bus, unsigned devfn, unsigned offset, unsigned width,
                       MUYU_CFG_READ *read);
int MuyuPlanRoute(unsigned rid, MUYU_RC0_ROUTE *route);
int MuyuCheckSidSnapshot(const uint32_t *slots, unsigned slotCount);
int MuyuCheckMemoryBar(uint32_t bridgeWindow, uint64_t address, uint64_t size);
