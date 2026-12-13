#include "muyu_pcie.h"

#define SHARED (MUYU_BT | MUYU_WLAN)

static const MUYU_REQUIREMENT Requirements[] = {
    [MUYU_LDOB7] = {"ldob7", 1800, 1800, 0, 0, SHARED},
    [MUYU_LDOB5] = {"ldob5", 1200, 1200, 0, 0, SHARED},
    [MUYU_LDOE4] = {"ldoe4", 1800, 2000, 0, 0, MUYU_WLAN},
    [MUYU_SMPE3] = {"smpe3", 940, 1003, 0, 0, SHARED},
    [MUYU_SMPB3] = {"smpb3", 968, 1040, 0, 0, SHARED},
    [MUYU_SMPB1] = {"smpb1", 1856, 1856, 0, 0, SHARED},
    [MUYU_SMPB2] = {"smpb2", 1256, 1256, 0, 0, SHARED},
    [MUYU_RF_REFERENCE] = {"RF_REFERENCE_READY", 0, 0, 0, 0, SHARED},
    [MUYU_BT_EN] = {"BT_EN", 0, 0, 0, 156, MUYU_BT},
    [MUYU_BT_READY] = {"BT_READY", 0, 0, 100, 80, MUYU_BT},
    [MUYU_WLAN_EN] = {"WLAN_EN", 0, 0, 0, 35, MUYU_WLAN},
    [MUYU_WLAN_READY] = {"WLAN_READY", 0, 0, 100, 34, MUYU_WLAN},
    [MUYU_PERST_HELD] = {"PERST_HELD", 0, 0, 1, 33, MUYU_WLAN},
    [MUYU_LDOB3] = {"ldob3", 880, 920, 0, 0, MUYU_WLAN},
    [MUYU_LDOB4] = {"ldob4", 1200, 1200, 0, 0, MUYU_WLAN},
    [MUYU_PCIE_FABRIC] = {"PCIE_FABRIC", 0, 0, 0, 118, MUYU_WLAN},
    [MUYU_PHY] = {"PHY", 0, 0, 10, 0, MUYU_WLAN},
    [MUYU_RC] = {"RC", 0, 0, 0, 0, MUYU_WLAN},
    [MUYU_PERST_RELEASED] = {"PERST_RELEASED", 0, 0, 1, 33, MUYU_WLAN},
    [MUYU_LINK] = {"LINK", 0, 0, 0, 0, MUYU_WLAN},
    [MUYU_ENDPOINT] = {"ENDPOINT", 0, 0, 0, 0, MUYU_WLAN}
};

_Static_assert(MUYU_STEP_COUNT <= 32, "Held mask too small");
_Static_assert(sizeof(Requirements) / sizeof(Requirements[0]) == MUYU_STEP_COUNT,
               "Incomplete power requirements");

const MUYU_REQUIREMENT *MuyuRequirement(MUYU_STEP step)
{
    return (unsigned)step < MUYU_STEP_COUNT ? &Requirements[step] : 0;
}

int MuyuObserveOnly(MUYU_STEP step)
{
    return step == MUYU_RF_REFERENCE || step == MUYU_LDOB3 || step == MUYU_LDOB4;
}

static uint32_t Required(uint8_t clients)
{
    uint32_t mask = 0;
    for (unsigned step = 0; step < MUYU_STEP_COUNT; ++step) {
        if (Requirements[step].Clients & clients)
            mask |= 1u << step;
    }
    return mask;
}

static MUYU_RESULT ChangeStep(MUYU_POWER *state, const MUYU_BACKEND *backend,
                              MUYU_STEP step, int acquire)
{
    MUYU_RESULT result;
    if (MuyuObserveOnly(step))
        result = acquire ? backend->Observe(backend->Context, step, &Requirements[step]) : MUYU_OK;
    else
        result = backend->Change(backend->Context, step, acquire, &Requirements[step]);
    if (result == MUYU_OK) {
        if (acquire)
            state->Held |= 1u << step;
        else
            state->Held &= ~(1u << step);
        return MUYU_OK;
    }
    state->Failed = step;
    if (result == MUYU_RETRY)
        return MUYU_RETRY;
    state->Unknown = 1;
    return MUYU_UNKNOWN;
}

static MUYU_RESULT ReleaseUnused(MUYU_POWER *state, const MUYU_BACKEND *backend,
                                 uint32_t keep)
{
    for (unsigned step = MUYU_STEP_COUNT; step-- > 0;) {
        if ((state->Held & ~keep) & (1u << step)) {
            MUYU_RESULT result = ChangeStep(state, backend, (MUYU_STEP)step, 0);
            if (result != MUYU_OK)
                return result;
        }
    }
    return MUYU_OK;
}

MUYU_RESULT MuyuPowerChange(MUYU_POWER *state, const MUYU_BACKEND *backend,
                            MUYU_CLIENT client, int acquire)
{
    if (!state || !backend || !backend->Preflight || !backend->Change || !backend->Observe ||
        (client != MUYU_BT && client != MUYU_WLAN) || (acquire != 0 && acquire != 1))
        return MUYU_INVALID;
    if (state->Unknown)
        return MUYU_UNKNOWN;
    if (state->Busy || (state->Pending && (acquire || state->Pending != client)))
        return MUYU_BUSY;
    if (backend->VerifiedProfile != MUYU_STOCK_VRM || backend->VerifiedSharedVotes != 1)
        return MUYU_DENIED;
    if (client == MUYU_WLAN && (backend->VerifiedWlanPdc != 1 || backend->VerifiedPhySupplies != 1 ||
                               backend->VerifiedCesta != 1))
        return MUYU_DENIED;
    if (state->Held && state->Profile != backend->VerifiedProfile)
        return MUYU_DENIED;
    if (client == MUYU_BT && backend->VerifiedBtSupplyMap != 1)
        return MUYU_DENIED;
    uint32_t previous = Required(state->Active);
    uint32_t own = Required((uint8_t)client);
    if (acquire && ((state->Active & client) || state->Held != previous))
        return MUYU_BUSY;
    if (!acquire && !(state->Active & client) && !(state->Held & ~previous & own))
        return MUYU_INVALID;
    state->Busy = 1;
    MUYU_RESULT result = MUYU_DENIED;
    if (backend->Preflight(backend->Context, client, acquire) == 1) {
        state->Profile = backend->VerifiedProfile;
        result = MUYU_OK;
        if (acquire) {
            for (unsigned step = 0; step < MUYU_STEP_COUNT; ++step) {
                if (!(own & ~state->Held & (1u << step)))
                    continue;
                result = ChangeStep(state, backend, (MUYU_STEP)step, 1);
                if (result != MUYU_OK)
                    break;
            }
            if (result == MUYU_OK)
                state->Active |= (uint8_t)client;
            else if (result == MUYU_RETRY)
                ReleaseUnused(state, backend, previous);
        } else {
            state->Active &= (uint8_t)~client;
            result = ReleaseUnused(state, backend, Required(state->Active));
        }
        state->Pending = state->Held == Required(state->Active) ? 0 : (uint8_t)client;
    }
    state->Busy = 0;
    return state->Unknown ? MUYU_UNKNOWN : result;
}

static uint16_t Read16(const uint8_t *bytes)
{
    return (uint16_t)(bytes[0] | (uint16_t)bytes[1] << 8);
}

static int Capabilities(const uint8_t *config, unsigned portType, MUYU_ENDPOINT_INFO *info)
{
    if (!(config[6] & 0x10))
        return 0;
    uint8_t next = config[0x34];
    unsigned found = 0;
    for (unsigned count = 0; next; ++count) {
        if (count >= 48 || next < 0x40 || (next & 3))
            return 0;
        const uint8_t *cap = config + next;
        if (cap[0] == 0x10) {
            if (next > 0xec || found || (cap[2] >> 4) != portType || !(cap[2] & 15))
                return 0;
            uint16_t link = Read16(cap + 0x12);
            uint8_t speed = link & 15;
            uint8_t width = (link >> 4) & 63;
            if ((link & 0x800) || !speed || speed > 3 || !width || width > 2)
                return 0;
            if (!portType && (info->LinkSpeed != speed || info->LinkWidth != width))
                return 0;
            info->LinkSpeed = speed;
            info->LinkWidth = width;
            found = 1;
        } else if (cap[0] == 5 && !portType) {
            unsigned length = 10 + ((cap[2] & 0x80) ? 4 : 0) + ((cap[3] & 1) ? 10 : 0);
            unsigned exponent = (cap[2] >> 1) & 7;
            if (next + length > 256 || exponent > 5 || info->MsiCapacity)
                return 0;
            info->MsiCapacity = (uint8_t)(1u << exponent);
        }
        next = cap[1];
    }
    return found != 0;
}

int MuyuCheckEndpoint(const uint8_t *bridge, uint32_t bridgeSize,
                      const uint8_t *endpoint, uint32_t endpointSize,
                      MUYU_ENDPOINT_INFO *info)
{
    if (!info || !bridge || !endpoint || bridgeSize < 256 || endpointSize < 256)
        return 0;
    MUYU_ENDPOINT_INFO candidate = {0};
    if (!Read16(bridge) || Read16(bridge) == 0xffff || (bridge[14] & 127) != 1 ||
        Read16(bridge + 10) != 0x0604 || bridge[24] || bridge[25] != 1 || bridge[26] != 1 ||
        Read16(endpoint) != 0x17cb || Read16(endpoint + 2) != 0x1107 ||
        (endpoint[14] & 127) || Read16(endpoint + 10) != 0x0280 ||
        !Capabilities(bridge, 4, &candidate) || !Capabilities(endpoint, 0, &candidate) ||
        !candidate.MsiCapacity)
        return 0;
    candidate.Revision = endpoint[8];
    candidate.Subsystem = Read16(endpoint + 44) | ((uint32_t)Read16(endpoint + 46) << 16);
    *info = candidate;
    return 1;
}
