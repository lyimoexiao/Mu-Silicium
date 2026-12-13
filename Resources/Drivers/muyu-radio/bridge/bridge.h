#pragma once

#include "../muyu_pcie.h"
#include "../muyu_rc0.h"

typedef struct {
    MUYU_CFG0_WINDOW Window;
    uint32_t UpperLimit;
} MUYU_BRIDGE_REGION;

typedef struct {
    MUYU_RC0_SNAPSHOT State;
    uint64_t Generation;
    uint32_t Elbi;
    uint32_t Ltssm;
    const MUYU_BRIDGE_REGION *Outbound;
    unsigned RegionCount;
    unsigned Implemented;
} MUYU_BRIDGE_SAMPLE;

typedef struct {
    void *Context;
    int (*TryEnter)(void *context);
    void (*Leave)(void *context);
    int (*Sample)(void *context, MUYU_BRIDGE_SAMPLE *sample);
    int (*ReadProtected)(void *context, unsigned bus, unsigned offset, uint32_t *value);
} MUYU_BRIDGE_SOURCE;

typedef struct {
    uint64_t Generation;
    uint32_t RootId;
    uint32_t EndpointId;
    MUYU_ENDPOINT_INFO Identity;
} MUYU_BRIDGE_ID;

typedef enum {
    MuyuBridgeOk, MuyuBridgeInvalid, MuyuBridgeBusy, MuyuBridgeUnsafe,
    MuyuBridgeChanged, MuyuBridgeReadFailed, MuyuBridgeIdentity, MuyuBridgeBusMaster
} MUYU_BRIDGE_STATUS;

MUYU_BRIDGE_STATUS MuyuBridgeIdentify(const MUYU_BRIDGE_SOURCE *source, MUYU_BRIDGE_ID *identity);

unsigned long MuyuBridgeReadConfig(void *context, unsigned long busOffset, unsigned long slot,
                                   void *buffer, unsigned long offset, unsigned long length);
unsigned long MuyuBridgeDenyWrite(void *context, unsigned long busOffset, unsigned long slot,
                                  void *buffer, unsigned long offset, unsigned long length);
