#include "muyu_pcie.h"
#include <assert.h>
#include <stdio.h>

typedef struct {
    uint32_t Votes;
    uint32_t Calls;
    MUYU_STEP FailOn;
    MUYU_STEP FailOff;
    MUYU_RESULT Failure;
    int Allowed;
} SIMULATION;

static int Preflight(void *context, MUYU_CLIENT client, int acquire)
{
    SIMULATION *mock = context;
    assert(client == MUYU_WLAN || client == MUYU_BT);
    assert(acquire == 0 || acquire == 1);
    return mock->Allowed;
}

static MUYU_RESULT Observe(void *context, MUYU_STEP step, const MUYU_REQUIREMENT *requirement)
{
    SIMULATION *mock = context;
    ++mock->Calls;
    assert(step == MUYU_RF_REFERENCE || step == MUYU_LDOB3 || step == MUYU_LDOB4);
    assert(requirement == MuyuRequirement(step));
    return mock->FailOn == step ? mock->Failure : MUYU_OK;
}

static MUYU_RESULT Change(void *context, MUYU_STEP step, int acquire,
                          const MUYU_REQUIREMENT *requirement)
{
    SIMULATION *mock = context;
    assert(step != MUYU_RF_REFERENCE && step != MUYU_LDOB3 && step != MUYU_LDOB4);
    uint32_t bit = 1u << step;
    ++mock->Calls;
    assert(!!(mock->Votes & bit) != acquire);
    assert(requirement->Name && requirement->MinMv <= requirement->MaxMv);
    if (step == MUYU_SMPB1 || step == MUYU_SMPB2) {
        unsigned expected = step == MUYU_SMPB1 ? 1856 : 1256;
        assert(requirement->MinMv == expected && requirement->MaxMv == expected);
    }
    if (step == MUYU_BT_READY || step == MUYU_WLAN_READY)
        assert(requirement->DelayMs == 100);
    if (step == MUYU_PERST_HELD || step == MUYU_PERST_RELEASED)
        assert(requirement->DelayMs == 1);
    if (step == MUYU_PHY)
        assert(requirement->DelayMs == 10);
    if (acquire && step == MUYU_PERST_HELD)
        assert(mock->Votes & (1u << MUYU_WLAN_READY));
    for (unsigned index = 0; index < MUYU_STEP_COUNT; ++index) {
        if (MuyuObserveOnly((MUYU_STEP)index))
            continue;
        unsigned clients = MuyuRequirement((MUYU_STEP)index)->Clients;
        if (acquire && index < (unsigned)step && (clients & requirement->Clients) == requirement->Clients)
            assert(mock->Votes & (1u << index));
        if (!acquire && index > (unsigned)step && (clients & requirement->Clients) == clients)
            assert(!(mock->Votes & (1u << index)));
    }
    if ((acquire ? mock->FailOn : mock->FailOff) == step)
        return mock->Failure;
    mock->Votes ^= bit;
    return MUYU_OK;
}

static void ExercisePower(void)
{
    unsigned faults = 0;
    MUYU_POWER state = {0};
    SIMULATION mock = {0, 0, MUYU_STEP_COUNT, MUYU_STEP_COUNT, MUYU_RETRY, 1};
    MUYU_BACKEND backend = {&mock, MUYU_UNVERIFIED, 0, 0, 0, 0, 0, Preflight, Observe, Change};
    const uint32_t observed = (1u << MUYU_RF_REFERENCE) | (1u << MUYU_LDOB3) | (1u << MUYU_LDOB4);
    assert(MuyuPowerChange(&state, &backend, MUYU_WLAN, 1) == MUYU_DENIED);
    backend.VerifiedProfile = MUYU_STOCK_VRM;
    assert(MuyuPowerChange(&state, &backend, MUYU_WLAN, 1) == MUYU_DENIED);
    backend.VerifiedSharedVotes = 1;
    assert(MuyuPowerChange(&state, &backend, MUYU_WLAN, 1) == MUYU_DENIED);
    backend.VerifiedWlanPdc = 1;
    assert(MuyuPowerChange(&state, &backend, MUYU_WLAN, 1) == MUYU_DENIED);
    backend.VerifiedPhySupplies = 1;
    assert(MuyuPowerChange(&state, &backend, MUYU_WLAN, 1) == MUYU_DENIED);
    backend.VerifiedCesta = 1;
    assert(MuyuPowerChange(&state, &backend, MUYU_BT, 1) == MUYU_DENIED);
    backend.VerifiedBtSupplyMap = 1;
    backend.VerifiedProfile = (MUYU_SUPPLY_PROFILE)2;
    assert(MuyuPowerChange(&state, &backend, MUYU_WLAN, 1) == MUYU_DENIED);
    backend.VerifiedProfile = MUYU_STOCK_VRM;
    mock.Allowed = 0;
    assert(MuyuPowerChange(&state, &backend, MUYU_WLAN, 1) == MUYU_DENIED);
    assert(!mock.Calls);
    mock.Allowed = 1;
    for (unsigned route = 0; route < 4; ++route) {
        MUYU_CLIENT client = route & 1 ? MUYU_WLAN : MUYU_BT;
        MUYU_CLIENT other = client == MUYU_BT ? MUYU_WLAN : MUYU_BT;
        if (route & 2)
            assert(MuyuPowerChange(&state, &backend, other, 1) == MUYU_OK);
        uint32_t before = state.Held;
        for (unsigned step = 0; step < MUYU_STEP_COUNT; ++step) {
            if (!(MuyuRequirement((MUYU_STEP)step)->Clients & client) || (before & (1u << step)))
                continue;
            mock.FailOn = (MUYU_STEP)step;
            assert(MuyuPowerChange(&state, &backend, client, 1) == MUYU_RETRY);
            assert(mock.Votes == (before & ~observed) && state.Held == before && !state.Pending);
            mock.FailOn = MUYU_STEP_COUNT;
            assert(MuyuPowerChange(&state, &backend, client, 1) == MUYU_OK);
            assert(MuyuPowerChange(&state, &backend, client, 1) == MUYU_BUSY);
            if (!(observed & (1u << step))) {
                mock.FailOff = (MUYU_STEP)step;
                assert(MuyuPowerChange(&state, &backend, client, 0) == MUYU_RETRY);
                assert(state.Pending == client && (state.Held & ~observed) == mock.Votes);
                assert(MuyuPowerChange(&state, &backend, other, 0) == MUYU_BUSY);
                mock.FailOff = MUYU_STEP_COUNT;
                ++faults;
            }
            assert(MuyuPowerChange(&state, &backend, client, 0) == MUYU_OK);
            assert(mock.Votes == (before & ~observed) && state.Held == before && !state.Pending);
            ++faults;
        }
        if (route & 2) {
            assert(MuyuPowerChange(&state, &backend, client, 1) == MUYU_OK);
            assert(MuyuPowerChange(&state, &backend, other, 0) == MUYU_OK);
            assert((state.Held & (1u << MUYU_RF_REFERENCE)) && !(mock.Votes & observed));
            assert(MuyuPowerChange(&state, &backend, client, 0) == MUYU_OK);
        }
        assert(!mock.Votes && !state.Held && !state.Active);
    }
    assert(MuyuPowerChange(&state, &backend, MUYU_BT, 1) == MUYU_OK);
    backend.VerifiedProfile = MUYU_UNVERIFIED;
    assert(MuyuPowerChange(&state, &backend, MUYU_WLAN, 1) == MUYU_DENIED);
    backend.VerifiedProfile = MUYU_STOCK_VRM;
    mock.FailOn = MUYU_LINK;
    mock.FailOff = MUYU_PHY;
    assert(MuyuPowerChange(&state, &backend, MUYU_WLAN, 1) == MUYU_RETRY);
    assert(state.Pending == MUYU_WLAN && state.Active == MUYU_BT);
    assert(MuyuPowerChange(&state, &backend, MUYU_BT, 0) == MUYU_BUSY);
    mock.FailOff = MUYU_STEP_COUNT;
    assert(MuyuPowerChange(&state, &backend, MUYU_WLAN, 0) == MUYU_OK);
    mock.Failure = MUYU_UNKNOWN;
    assert(MuyuPowerChange(&state, &backend, MUYU_WLAN, 1) == MUYU_UNKNOWN);
    uint32_t calls = mock.Calls;
    assert(MuyuPowerChange(&state, &backend, MUYU_BT, 0) == MUYU_UNKNOWN);
    assert(mock.Calls == calls && state.Unknown && state.Failed == MUYU_LINK);
    printf("PASS %u step failures, shared votes, failed unwind, voltage lock, RF/L3B/L4B observation only\n", faults);
}

static void ExerciseConfig(void)
{
    uint8_t bridge[256] = {
        [0] = 0xcb, [1] = 0x17, [6] = 16, [10] = 4, [11] = 6, [14] = 1,
        [25] = 1, [26] = 1, [0x34] = 0x40, [0x40] = 16, [0x42] = 0x42, [0x52] = 0x23
    };
    uint8_t endpoint[256] = {
        [0] = 0xcb, [1] = 0x17, [2] = 7, [3] = 0x11, [6] = 16, [8] = 2,
        [10] = 0x80, [11] = 2, [44] = 0x34, [45] = 0x12, [46] = 0xcd, [47] = 0xab,
        [0x34] = 0x40, [0x40] = 16, [0x41] = 0x80, [0x42] = 2, [0x52] = 0x23,
        [0x80] = 5, [0x82] = 8
    };
    MUYU_ENDPOINT_INFO info;
    assert(MuyuCheckEndpoint(bridge, 256, endpoint, 256, &info));
    assert(info.Subsystem == 0xabcd1234 && info.LinkSpeed == 3 && info.LinkWidth == 2);
    assert(info.Revision == 2 && info.MsiCapacity == 16);
    for (unsigned index = 0; index < 256; ++index) {
        assert(!MuyuCheckEndpoint(bridge, index, endpoint, 256, &info));
        assert(!MuyuCheckEndpoint(bridge, 256, endpoint, index, &info));
        endpoint[0x34] = (uint8_t)index;
        assert(MuyuCheckEndpoint(bridge, 256, endpoint, 256, &info) == (index == 0x40));
        endpoint[0x34] = 0x40;
    }
    uint8_t fields[] = {0, 1, 2, 3, 6, 10, 11, 14, 0x40, 0x41, 0x52, 0x80, 0x81};
    for (unsigned index = 0; index < sizeof(fields); ++index) {
        endpoint[fields[index]] ^= 0x11;
        assert(!MuyuCheckEndpoint(bridge, 256, endpoint, 256, &info));
        endpoint[fields[index]] ^= 0x11;
    }
    endpoint[0x81] = 0x80;
    assert(!MuyuCheckEndpoint(bridge, 256, endpoint, 256, &info));
    endpoint[0x81] = 0;
    endpoint[0x41] = 0xfc;
    endpoint[0xfc] = 5;
    assert(!MuyuCheckEndpoint(bridge, 256, endpoint, 256, &info));
    endpoint[0x41] = 0x80;
    bridge[0x53] = 8;
    assert(!MuyuCheckEndpoint(bridge, 256, endpoint, 256, &info));
    bridge[0x53] = 0;
    bridge[26] = 2;
    assert(!MuyuCheckEndpoint(bridge, 256, endpoint, 256, &info));
    bridge[26] = 1;
    bridge[25] = 2;
    assert(!MuyuCheckEndpoint(bridge, 256, endpoint, 256, &info));
    puts("PASS synthetic PCI snapshots, 512 truncated buffers, 256 capability offsets, wrong IDs/link/MSI");
}

static int ReadSnapshot(const char *path, uint8_t *data)
{
    FILE *file;
    if (fopen_s(&file, path, "rb"))
        return 0;
    size_t length = fread(data, 1, 256, file);
    fclose(file);
    return length == 256;
}

int main(int argc, char **argv)
{
    if (argc != 1) {
        MUYU_ENDPOINT_INFO info;
        uint8_t bridge[256], endpoint[256];
        if (argc != 3 || !ReadSnapshot(argv[1], bridge) || !ReadSnapshot(argv[2], endpoint)) {
            fputs("Usage: check_pcie.exe 00-00-0.bin 01-00-0.bin (at least 256 bytes each)\n", stderr);
            return 2;
        }
        if (!MuyuCheckEndpoint(bridge, sizeof(bridge), endpoint, sizeof(endpoint), &info)) {
            fputs("RC0 topology, link, endpoint or MSI did not match\n", stderr);
            return 1;
        }
        printf("PCI\\VEN_17CB&DEV_1107&SUBSYS_%08X&REV_%02X Gen%u x%u MSI capacity %u\n",
               (unsigned)info.Subsystem, info.Revision, info.LinkSpeed, info.LinkWidth, info.MsiCapacity);
        return 0;
    }
    ExercisePower();
    ExerciseConfig();
    return 0;
}
