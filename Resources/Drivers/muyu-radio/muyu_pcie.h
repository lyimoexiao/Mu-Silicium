#pragma once

#include <stdint.h>

typedef enum {
    MUYU_BT = 1,
    MUYU_WLAN = 2
} MUYU_CLIENT;

typedef enum {
    MUYU_LDOB7, MUYU_LDOB5, MUYU_LDOE4,
    MUYU_SMPE3, MUYU_SMPB3, MUYU_SMPB1, MUYU_SMPB2,
    MUYU_RF_REFERENCE, MUYU_BT_EN, MUYU_BT_READY,
    MUYU_WLAN_EN, MUYU_WLAN_READY, MUYU_PERST_HELD,
    MUYU_LDOB3, MUYU_LDOB4, MUYU_PCIE_FABRIC,
    MUYU_PHY, MUYU_RC, MUYU_PERST_RELEASED, MUYU_LINK, MUYU_ENDPOINT,
    MUYU_STEP_COUNT
} MUYU_STEP;

typedef struct {
    const char *Name;
    uint16_t MinMv;
    uint16_t MaxMv;
    uint16_t DelayMs;
    uint16_t Gpio;
    uint8_t Clients;
} MUYU_REQUIREMENT;

typedef enum {
    MUYU_OK, MUYU_INVALID, MUYU_BUSY, MUYU_DENIED, MUYU_RETRY, MUYU_UNKNOWN
} MUYU_RESULT;

typedef enum {
    MUYU_UNVERIFIED, MUYU_STOCK_VRM
} MUYU_SUPPLY_PROFILE;

typedef struct {
    uint32_t Held;
    MUYU_SUPPLY_PROFILE Profile;
    uint8_t Active;
    uint8_t Pending;
    uint8_t Busy;
    uint8_t Unknown;
    MUYU_STEP Failed;
} MUYU_POWER;

typedef struct {
    void *Context;
    MUYU_SUPPLY_PROFILE VerifiedProfile;
    uint8_t VerifiedBtSupplyMap;
    uint8_t VerifiedSharedVotes;
    uint8_t VerifiedWlanPdc;
    uint8_t VerifiedPhySupplies;
    uint8_t VerifiedCesta;
    int (*Preflight)(void *context, MUYU_CLIENT client, int acquire);
    MUYU_RESULT (*Observe)(void *context, MUYU_STEP step, const MUYU_REQUIREMENT *requirement);
    MUYU_RESULT (*Change)(void *context, MUYU_STEP step, int acquire,
                          const MUYU_REQUIREMENT *requirement);
} MUYU_BACKEND;

typedef struct {
    uint32_t Subsystem;
    uint8_t Revision;
    uint8_t LinkSpeed;
    uint8_t LinkWidth;
    uint8_t MsiCapacity;
} MUYU_ENDPOINT_INFO;

const MUYU_REQUIREMENT *MuyuRequirement(MUYU_STEP step);
int MuyuObserveOnly(MUYU_STEP step);
MUYU_RESULT MuyuPowerChange(MUYU_POWER *state, const MUYU_BACKEND *backend,
                            MUYU_CLIENT client, int acquire);
int MuyuCheckEndpoint(const uint8_t *bridge, uint32_t bridgeSize,
                      const uint8_t *endpoint, uint32_t endpointSize,
                      MUYU_ENDPOINT_INFO *info);
