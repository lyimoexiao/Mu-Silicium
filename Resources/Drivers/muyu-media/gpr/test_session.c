#define MUYU_GPR_TEST
#include "session.h"
#include "uke_adsp_proto.h"
#include <string.h>
#ifdef MUYU_EMULATE
volatile uint32_t FailureLine;
#define puts(message) ((void)0)
#define CHECK(condition) do { if (!(condition)) { FailureLine = __LINE__; __builtin_trap(); } } while (0)
#else
#include <stdio.h>
#include <stdlib.h>
#define CHECK(condition) do { if (!(condition)) { fprintf(stderr, "%d: %s\n", __LINE__, #condition); exit(1); } } while (0)
#endif

#define FILE_READ_DATA 1U
#define FILE_WRITE_DATA 2U

enum {
    Normal, Reject, Timeout, Short, WrongSource, WrongDestination, WrongDomain, WrongToken,
    WrongOpcode, WrongLength, WrongEcho, ZeroHandle, NotReady, PendingStatus
};

static MUYU_GPR session;
static MUYU_GPR_IOCTL transport;
int TestWdf(void);
static _Alignas(4096) uint8_t render[61440], record[16384];
static uint8_t pcm[7680], captured[1920];
static struct {
    UKE_ADSP_STATUS status;
    UKE_ADSP_GLINK_MSG queue[16];
    uint32_t depth, pinned, blocked, muted, reset, valid, audible, released, claims;
    uint32_t control, exchanges, messages, polls, handle[2], previousToken;
    uint32_t opcode[64], graph[64], failAt, fault, sendStatus, receiveStatus;
    uint32_t muteFailure, releaseFailure, doubleHandle, timeoutAt, revokeOnReceive;
    MUYU_GPR_GRANT grant;
    MUYU_GPR_MATCH routes[4];
    uint32_t badMapping, stale;
} mock;

static uint32_t Word(const uint8_t *data)
{
    uint32_t value;
    memcpy(&value, data, sizeof(value));
    return value;
}

static MUYU_GPR_BUFFER Buffer(MUYU_ROUTE route)
{
    int playback = route == MuyuSpeakers || route == MuyuWiredHeadphones;
    return (MUYU_GPR_BUFFER){playback ? render : record, playback ? 0x110000000ULL : 0x110020000ULL,
        route == MuyuSpeakers ? 61440U : (route == MuyuWiredHeadphones || route == MuyuUcmStereo ? 16384U : 8192U),
        playback ? 10U : 20U};
}

static int Owner(void *owner, MUYU_GPR_ACTION operation, const MUYU_GPR_CLAIM *claim, MUYU_GPR_GRANT *grant)
{
    CHECK(owner == &mock && claim->generation);
    CHECK(MuyuGprDetach(&session) == GprBusy);
    CHECK(MuyuGprAbort(&session) == GprBusy);
    CHECK((operation == GprCheck) == (grant != NULL));
    uint32_t key = claim->resources & (GprAppsChannel | GprRenderGraph | GprCaptureGraph);
    CHECK(key == GprAppsChannel || key == GprRenderGraph || key == GprCaptureGraph);
    if (key != GprAppsChannel) {
        CHECK((claim->resources & GprAudioSmmu) && claim->buffer.allocation);
        CHECK(claim->port == (key == GprRenderGraph ? 0x2010U : 0x2020U));
        if (claim->route == MuyuSpeakers)
            CHECK(claim->resources == (GprRenderGraph | GprTdmVa | GprFourAmps | GprAudioSmmu |
                                       GprClockVotes | GprCoherentDma));
        if (claim->route == MuyuWiredHeadphones || claim->route == MuyuHeadsetDec0)
            CHECK(claim->resources & GprAnalogTypeC);
        if (key == GprCaptureGraph)
            CHECK((claim->resources & (GprMicBias | GprCodecTx3)) == (GprMicBias | GprCodecTx3));
    }
    switch (operation) {
    case GprPin:
        if (mock.blocked & claim->resources || (mock.pinned & key))
            return 0;
        mock.pinned |= key;
        ++mock.claims;
        return 1;
    case GprCheck:
        *grant = mock.grant;
        grant->generation = claim->generation - mock.stale;
        grant->mapped = claim->buffer;
        if (mock.badMapping == 1) ++grant->mapped.allocation;
        if (mock.badMapping == 2 && grant->mapped.cpu) ++grant->mapped.cpu;
        if (mock.badMapping == 3) ++grant->mapped.dsp;
        if (mock.badMapping == 4) ++grant->mapped.bytes;
        return (mock.pinned & key) && mock.valid;
    case GprAudible:
        CHECK(key == GprRenderGraph);
        return mock.audible;
    case GprMute:
        CHECK(key == GprRenderGraph);
        ++mock.muted;
        return !mock.muteFailure;
    case GprRelease:
        CHECK(mock.pinned & key);
        if (!mock.reset && key != GprAppsChannel)
            CHECK(!mock.handle[key == GprCaptureGraph]);
        if (mock.releaseFailure)
            return 0;
        mock.pinned &= ~key;
        ++mock.released;
        return 1;
    case GprResetConfirmed:
        return mock.reset;
    }
    return 0;
}

static void Control(const UKE_ADSP_GPR_XCHG_REQ *request, UKE_ADSP_GPR_XCHG_RSP *reply, uint32_t fault)
{
    CHECK(request->DstDomain == UKE_GPR_DOMAIN_ADSP && request->TimeoutMs == 2000 && !request->Reserved);
    CHECK(request->SrcPort == 0x2010 || request->SrcPort == 0x2020);
    CHECK(request->TxPayloadLen <= 488 && request->Token > mock.previousToken);
    mock.previousToken = request->Token;
    uint8_t wire[512];
    UKE_GPR_PACKET header = {.SrcDomain = UKE_GPR_DOMAIN_APPS, .DstDomain = request->DstDomain,
        .SrcPort = request->SrcPort, .DstPort = request->DstPort, .Token = request->Token, .Opcode = request->Opcode};
    uint32_t size = UkeGprEncode(wire, sizeof(wire), &header, request->TxPayload, request->TxPayloadLen);
    CHECK(size == 24 + request->TxPayloadLen && !memcmp(wire, session.packet, size));
    reply->DstPort = request->SrcPort;
    reply->SrcPort = request->DstPort;
    reply->SrcDomain = 2;
    reply->Token = request->Token;
    uint32_t payload[] = {request->Opcode, fault == Reject ? 9U : 0U};
    reply->Opcode = UKE_GPR_OP_BASIC_RESULT;
    reply->RxPayloadLen = sizeof(payload);
    unsigned capture = request->SrcPort == 0x2020;
    if (request->Opcode == UKE_GPR_OP_APM_GET_SPF_STATE) {
        CHECK(request->DstPort == 1 && request->TxPayloadLen == 0);
        if (fault != Reject) {
            reply->Opcode = UKE_GPR_OP_APM_SPF_STATE;
            reply->RxPayloadLen = 4;
            payload[0] = fault == NotReady ? 0 : 1;
        }
    } else {
        CHECK(mock.control < 64);
        mock.opcode[mock.control] = request->Opcode;
        if (request->Opcode == 0x0100100C) {
            CHECK(size == 44 && Word(wire + 24) == 0x10003 && !Word(wire + 28));
            const MUYU_GPR_BUFFER *area = &session.streams[capture].claim.buffer;
            CHECK(Word(wire + 32) == (uint32_t)area->dsp && Word(wire + 36) == 1 && Word(wire + 40) == area->bytes);
            CHECK(!mock.handle[capture]);
            if (fault != Reject) {
                reply->Opcode = 0x02001001;
                reply->RxPayloadLen = 4;
                payload[0] = fault == ZeroHandle ? 0 : (mock.doubleHandle ? 40U : 40U + capture);
                mock.handle[capture] = payload[0];
            }
        } else if (request->Opcode == 0x0100100D) {
            CHECK(size == 28 && Word(wire + 24) == mock.handle[capture]);
            CHECK(mock.control && mock.opcode[mock.control - 1] == 0x01001004);
            if (fault != Reject)
                mock.handle[capture] = 0;
        } else {
            CHECK(request->Opcode == 0x01001006 || (request->Opcode >= 0x01001000 && request->Opcode <= 0x01001004));
            CHECK(request->DstPort == 1 || (!capture && request->DstPort == 0x6011));
            if (request->Opcode == 0x01001000) {
                const MUYU_GPR_PLAN *plan = MuyuGprPlan(session.streams[capture].claim.route);
                unsigned device = session.streams[capture].graph == MuyuGraphClosed;
                CHECK(size >= 224 && Word(wire + 60) == plan->instances[device]);
                CHECK(Word(wire + 124) == plan->instances[device + 2]);
                CHECK(Word(wire + 204) == plan->instances[device] && Word(wire + 208) == plan->instances[device + 2]);
                CHECK(Word(wire + 212) == (device ? 1U : 3U));
                for (unsigned index = 0; index < (device ? 1U : 3U); ++index)
                    CHECK(Word(wire + 220 + index * 8) == plan->instances[(device ? 4 : 5) + index]);
            }
            if (request->Opcode >= 0x01001001 && request->Opcode <= 0x01001004) {
                CHECK(size == 64 && Word(wire + 56) == 1);
                mock.graph[mock.control] = Word(wire + 60);
            }
        }
        ++mock.control;
    }
    if (fault == WrongEcho) payload[0] ^= 1;
    memcpy(reply->RxPayload, payload, sizeof(payload));
    if (fault == WrongToken) ++reply->Token;
    if (fault == WrongDomain) reply->SrcDomain = 3;
    if (fault == WrongSource) ++reply->SrcPort;
    if (fault == WrongDestination) ++reply->DstPort;
    if (fault == WrongOpcode) ++reply->Opcode;
    if (fault == WrongLength) reply->RxPayloadLen = UINT32_MAX;
}

static void Queue(const UKE_ADSP_GLINK_MSG *message)
{
    UKE_GPR_PACKET packet;
    CHECK(message->ChannelIndex == 1 && message->TimeoutMs == 10 && !message->Reserved && mock.depth < 16);
    CHECK(UkeGprDecode(message->Data, message->Length, &packet) == UKE_ADSP_OK);
    CHECK(packet.Size == message->Length && packet.HeaderBytes == 24 && packet.DstDomain == 2 && packet.SrcDomain == 3);
    CHECK(packet.Token > mock.previousToken);
    mock.previousToken = packet.Token;
    unsigned capture = packet.SrcPort == 0x2020;
    CHECK(packet.Opcode == (capture ? 0x0400100BU : 0x0400100AU));
    CHECK(packet.DstPort == (capture ? 0x6204U : 0x6011U));
    const MUYU_GPR_STREAM *stream = &session.streams[capture];
    uint32_t low = Word(packet.Payload), high = Word(packet.Payload + 4), count = Word(packet.Payload + 12);
    CHECK(high == 1 && count == stream->ring.periodBytes && Word(packet.Payload + 8) == mock.handle[capture]);
    uint32_t offset = low - (uint32_t)stream->claim.buffer.dsp;
    CHECK(offset % count == 0 && offset / count < 8);
    CHECK(stream->ring.pending[offset / count] == packet.Token);
    if (capture)
        memset(stream->claim.buffer.cpu + offset, (uint8_t)packet.Token, count);
    uint32_t read[] = {0, low, high, mock.handle[1], count / 2, 0, 0, 0, 1, 0, 0, 0, 0, 0};
    uint32_t written[] = {low, high, mock.handle[0], 0, 0, 0, 0, 0};
    UKE_GPR_PACKET reply = {.SrcDomain = 2, .DstDomain = 3, .SrcPort = packet.DstPort,
        .DstPort = packet.SrcPort, .Token = packet.Token, .Opcode = capture ? 0x05001005U : 0x05001004U};
    UKE_ADSP_GLINK_MSG *out = &mock.queue[mock.depth++];
    out->ChannelIndex = 1;
    out->Length = UkeGprEncode(out->Data, sizeof(out->Data), &reply, capture ? read : written,
                               capture ? sizeof(read) : sizeof(written));
    CHECK(out->Length == (capture ? 80U : 56U));
}

uint32_t MockTransport(void *target, uint32_t code, void *input, uint32_t sent, void *output,
                       uint32_t capacity, uint32_t *received, uint32_t timeout)
{
    CHECK(target == &mock && (mock.pinned & GprAppsChannel) && mock.valid);
    *received = capacity;
    if (code == IOCTL_UKE_ADSP_GET_STATUS) {
        CHECK(!input && !sent && capacity == sizeof(mock.status) && timeout == 250);
        memcpy(output, &mock.status, capacity);
    } else if (code == IOCTL_UKE_ADSP_GPR_XCHG) {
        CHECK(sent == 4128 && capacity == 4120 && timeout == 2250);
        uint32_t fault = ++mock.exchanges == mock.failAt ? mock.fault : Normal;
        Control(input, output, fault);
        if (fault == Timeout || mock.exchanges == mock.timeoutAt) return 0xC00000B5U;
        if (fault == PendingStatus) return 0x103;
        if (fault == Short) --*received;
    } else if (code == IOCTL_UKE_ADSP_GLINK_SEND) {
        CHECK(sent == 4112 && !output && !capacity && timeout == 35);
        ++mock.messages;
        if (mock.sendStatus) return mock.sendStatus;
        Queue(input);
    } else {
        CHECK(code == IOCTL_UKE_ADSP_GLINK_RECV && sent == 4112 && capacity == sent && timeout == 35);
        UKE_ADSP_GLINK_MSG *request = input;
        CHECK(request->ChannelIndex == 1 && !request->Length && !request->Reserved && request->TimeoutMs == 10);
        ++mock.polls;
        if (mock.revokeOnReceive) mock.valid = 0;
        if (mock.receiveStatus) return mock.receiveStatus;
        CHECK(mock.depth);
        memcpy(output, &mock.queue[--mock.depth], capacity);
    }
    return 0;
}

static void Reset(void)
{
    memset(&mock, 0, sizeof(mock));
    memset(&session, 0, sizeof(session));
    mock.valid = 1;
    mock.routes[0] = (MUYU_GPR_MATCH){0x1001, 0x80, 50};
    mock.routes[1] = (MUYU_GPR_MATCH){0x1061, 0, 50};
    mock.grant = (MUYU_GPR_GRANT){.domain = 50, .accessory = 1000, .held = 4095,
        .matches = mock.routes, .count = 2, .protectedAmps = 15, .lockedAmps = 15, .silenceMs = 10};
    mock.status.HandoverDone = mock.status.GlinkVersionAgreed = 1;
    mock.status.ChannelUpMask = mock.status.SlaveKernelVal = 2;
}

static MUYU_GPR_RESULT Attach(void)
{
    return MuyuGprAttach(&session, transport, &mock, Owner, &mock, 1, 100);
}

static MUYU_GPR_RESULT Start(MUYU_ROUTE route)
{
    MUYU_GPR_BUFFER area = Buffer(route);
    return MuyuGprStart(&session, route, &area);
}

static void Recover(void)
{
    CHECK(session.frozen && mock.pinned);
    CHECK(MuyuGprDetach(&session) == GprFrozen);
    CHECK(mock.pinned);
    mock.reset = 1;
    CHECK(MuyuGprDetach(&session) == GprOk);
    CHECK(!mock.pinned && mock.released == mock.claims);
}

static void Routes(void)
{
    const MUYU_ROUTE routes[] = {MuyuSpeakers, MuyuWiredHeadphones, MuyuInternalDec2, MuyuHeadsetDec0, MuyuUcmStereo};
    const uint32_t periods[] = {7680, 1920, 960, 960, 1920};
    for (unsigned index = 0; index < 5; ++index) {
        Reset();
        MUYU_ROUTE route = routes[index];
        MUYU_GPR_BUFFER area = Buffer(route);
        const MUYU_GPR_PLAN *plan = MuyuGprPlan(route);
        CHECK(plan && plan->periodBytes == periods[index] && plan->mappedBytes == area.bytes);
        CHECK(plan->rate == 48000 && plan->rate * plan->channels * plan->bits == plan->periodBytes * 800);
        memset(area.cpu, 0x55, area.bytes);
        CHECK(Attach() == GprOk && Start(route) == GprOk);
        CHECK(mock.control == (index < 2 ? 10U : 9U));
        for (unsigned offset = 0; offset < area.bytes; ++offset)
            CHECK(!area.cpu[offset]);
        uint32_t token = 0, tokens[8];
        MUYU_GPR_PERIOD period;
        CHECK(MuyuGprReceive(&session, &period, NULL, 0) == GprIdle && !mock.polls);
        CHECK(MuyuGprSubmit(&session, route, 8, NULL, 0, &token) == GprInvalid);
        CHECK(MuyuGprSubmit(&session, route, 0, pcm, periods[index], &token) ==
              (index < 2 ? GprUnavailable : GprInvalid));
        for (unsigned slot = 0; slot < 8; ++slot) {
            CHECK(MuyuGprSubmit(&session, route, slot, NULL, 0, &tokens[slot]) == GprOk);
            CHECK(MuyuGprSubmit(&session, route, slot, NULL, 0, &token) == GprBusy);
        }
        if (index >= 2)
            CHECK(MuyuGprReceive(&session, &period, captured, periods[index] - 1) == GprInvalid && !mock.polls);
        for (int slot = 7; slot >= 0; --slot) {
            memset(captured, 0xCC, sizeof(captured));
            CHECK(MuyuGprReceive(&session, &period, captured, sizeof(captured)) == GprOk);
            CHECK(period.route == route && period.slot == (unsigned)slot && period.token == tokens[slot]);
            CHECK(period.bytes == (index < 2 ? periods[index] : periods[index] / 2));
            if (index >= 2) {
                for (unsigned offset = 0; offset < period.bytes; ++offset)
                    CHECK(captured[offset] == (uint8_t)period.token);
                CHECK(captured[period.bytes] == 0xCC);
            }
        }
        if (index < 2) {
            CHECK(MuyuGprSubmit(&session, route, 0, pcm, periods[index], &token) == GprUnavailable);
            mock.audible = 1;
            memset(pcm, 0x5A, sizeof(pcm));
            CHECK(MuyuGprSubmit(&session, route, 0, render, periods[index], &token) == GprInvalid);
            CHECK(MuyuGprSubmit(&session, route, 0, pcm, periods[index], &token) == GprOk);
            CHECK(!memcmp(render, pcm, periods[index]));
            CHECK(MuyuGprStop(&session, route) == GprDraining);
            CHECK(MuyuGprSubmit(&session, route, 1, NULL, 0, &token) == GprDraining);
            CHECK(MuyuGprReceive(&session, &period, NULL, 0) == GprOk && period.token == token);
        }
        CHECK(MuyuGprStop(&session, route) == GprOk && !mock.depth);
        uint32_t graph = index < 2 ? 0x4011U : 0x4021U;
        for (unsigned step = 0; step < 4; ++step) {
            CHECK(mock.graph[mock.control - 5 + step] == graph + step % 2);
            CHECK(mock.opcode[mock.control - 5 + step] == 0x01001003 + step / 2);
        }
        CHECK(MuyuGprDetach(&session) == GprOk && !mock.pinned && mock.claims == mock.released);
        CHECK(Attach() == GprConflict);
    }
    puts("PASS five routes, 40 reversed PCM periods, muted priming, partial capture, drain and ordered cleanup");
}

static void Conflicts(void)
{
    Reset();
    mock.blocked = GprAppsChannel;
    CHECK(Attach() == GprConflict && !mock.exchanges);
    mock.blocked = 0;
    CHECK(Attach() == GprOk && MuyuGprDetach(&session) == GprOk);
    Reset();
    CHECK(Attach() == GprOk);
    CHECK(Start(MuyuInternalDec5) == GprInvalid && Start(MuyuUsbHeadset) == GprInvalid);
    mock.blocked = GprFourAmps | GprAnalogTypeC;
    CHECK(Start(MuyuSpeakers) == GprConflict && Start(MuyuWiredHeadphones) == GprConflict);
    CHECK(Start(MuyuHeadsetDec0) == GprConflict && !mock.control);
    mock.blocked = 0;
    CHECK(Start(MuyuSpeakers) == GprOk && Start(MuyuWiredHeadphones) == GprConflict);
    MUYU_GPR_BUFFER area = Buffer(MuyuInternalDec2);
    const uint64_t invalid[] = {0x10000000, 0x110000001ULL, 0x10FFFF000ULL, 0x11FFFF000ULL, 0x210000000ULL};
    for (unsigned index = 0; index < sizeof(invalid) / sizeof(invalid[0]); ++index) {
        area.dsp = invalid[index];
        CHECK(MuyuGprStart(&session, MuyuInternalDec2, &area) == GprInvalid);
    }
    area.dsp = 0x11000E000ULL;
    CHECK(MuyuGprStart(&session, MuyuInternalDec2, &area) == GprConflict);
    area = Buffer(MuyuInternalDec2);
    area.cpu = render + 4096;
    CHECK(MuyuGprStart(&session, MuyuInternalDec2, &area) == GprConflict);
    area = Buffer(MuyuInternalDec2);
    area.allocation = 10;
    CHECK(MuyuGprStart(&session, MuyuInternalDec2, &area) == GprConflict);
    CHECK(Start(MuyuInternalDec2) == GprOk && Start(MuyuUcmStereo) == GprConflict);
    CHECK(MuyuGprDetach(&session) == GprBusy);
    uint32_t tx, rx;
    MUYU_GPR_PERIOD period;
    CHECK(MuyuGprSubmit(&session, MuyuSpeakers, 3, NULL, 0, &tx) == GprOk);
    CHECK(MuyuGprSubmit(&session, MuyuInternalDec2, 3, NULL, 0, &rx) == GprOk);
    CHECK(MuyuGprReceive(&session, &period, captured, sizeof(captured)) == GprOk && period.token == rx);
    CHECK(MuyuGprStop(&session, MuyuInternalDec2) == GprOk && mock.handle[0]);
    CHECK(MuyuGprReceive(&session, &period, NULL, 0) == GprOk && period.token == tx);
    CHECK(MuyuGprStop(&session, MuyuSpeakers) == GprOk && MuyuGprDetach(&session) == GprOk);
    Reset();
    CHECK(Attach() == GprOk && Start(MuyuSpeakers) == GprOk);
    mock.doubleHandle = 1;
    CHECK(Start(MuyuUcmStereo) == GprConflict);
    Recover();
    puts("PASS exclusive channel, graph, Type-C, amplifier, allocation, CPU and IOVA conflicts, duplex and handle collision");
}

static void Grants(void)
{
    CHECK(!MuyuGprPlan((MUYU_ROUTE)-1) && !MuyuGprPlan(MuyuUsbHeadset) && !MuyuGprPlan(MuyuInternalDec5));
    for (unsigned capture = 0; capture < 2; ++capture) {
        MUYU_ROUTE route = capture ? MuyuInternalDec2 : MuyuSpeakers;
        const MUYU_GPR_PLAN *plan = MuyuGprPlan(route);
        Reset();
        CHECK(Attach() == GprOk);
        mock.grant.foreignCount = 1;
        CHECK(Start(route) == GprConflict);
        for (unsigned index = 0; index < GprInstanceCount; ++index) {
            mock.grant.foreignInstances = &plan->instances[index];
            CHECK(Start(route) == GprConflict && !mock.control && mock.exchanges == 1);
        }
        mock.grant.foreignInstances = MuyuGprPlan(capture ? MuyuSpeakers : MuyuInternalDec2)->instances;
        mock.grant.foreignCount = GprInstanceCount;
        CHECK(Start(route) == GprOk);
        mock.grant.foreignInstances = plan->instances;
        CHECK(MuyuGprStop(&session, route) == GprFrozen);
        Recover();
    }
    puts("PASS both subgraphs, containers and module lists verified against wire, 16 instance collisions rejected");
    for (unsigned test = 0; test < 20; ++test) {
        Reset();
        CHECK(Attach() == GprOk);
        if (test == 0) mock.grant.count = 1;
        if (test == 1) mock.routes[1].domain++;
        if (test == 2) mock.routes[0].mask = 0;
        if (test == 3) mock.routes[1].mask = 2;
        if (test == 4) mock.routes[0].mask = 0xC0;
        if (test == 5) mock.grant.matches = NULL;
        if (test == 6) mock.grant.count = UINT32_MAX;
        if (test == 7) mock.grant.domain = 0;
        if (test == 8) mock.grant.held &= ~GprCoherentDma;
        if (test == 9) mock.grant.held &= ~GprClockVotes;
        if (test == 10) mock.grant.foreign = GprAwDiagnostic;
        if (test == 11) mock.grant.foreign = GprTdmVa;
        if (test >= 12 && test < 16) mock.badMapping = test - 11;
        if (test >= 16) {
            mock.grant.count = 3;
            mock.routes[2] = (MUYU_GPR_MATCH){0x1081, 0, 50};
            if (test == 17) mock.routes[2].domain = 999;
            if (test == 18) mock.routes[2].sid = 0x8000;
            if (test == 19) mock.routes[2] = (MUYU_GPR_MATCH){0x1000, 0xFF, 999};
        }
        memset(render, 0x77, sizeof(render));
        CHECK(Start(MuyuSpeakers) == GprConflict && !mock.control && !mock.muted);
        CHECK(mock.pinned == GprAppsChannel && render[0] == 0x77 && mock.exchanges == 1);
        CHECK(MuyuGprDetach(&session) == GprOk);
    }
    Reset();
    mock.grant.foreign = GprAppsChannel;
    CHECK(Attach() == GprConflict && !mock.pinned && !mock.exchanges);
    Reset();
    mock.grant.count = 4;
    mock.routes[0].mask = 0;
    mock.routes[2] = (MUYU_GPR_MATCH){0x1081, 0, 50};
    mock.routes[3] = (MUYU_GPR_MATCH){0x800, 0x20, 60};
    CHECK(Attach() == GprOk);
    mock.grant.foreign = GprUsbHost;
    CHECK(Start(MuyuWiredHeadphones) == GprConflict && Start(MuyuHeadsetDec0) == GprConflict);
    mock.grant.foreign = GprUsbDevice;
    CHECK(Start(MuyuWiredHeadphones) == GprConflict);
    mock.grant.foreign = GprAwDiagnostic;
    mock.grant.accessory = 0;
    CHECK(Start(MuyuHeadsetDec0) == GprConflict);
    mock.grant.accessory = 10;
    CHECK(Start(MuyuWiredHeadphones) == GprOk && Start(MuyuHeadsetDec0) == GprOk);
    ++mock.grant.accessory;
    CHECK(MuyuGprStop(&session, MuyuWiredHeadphones) == GprFrozen && mock.handle[0] && mock.handle[1]);
    Recover();
    for (unsigned fault = 0; fault < 5; ++fault) {
        Reset();
        CHECK(Attach() == GprOk && Start(MuyuSpeakers) == GprOk);
        uint32_t token;
        MUYU_GPR_PERIOD period;
        mock.audible = 1;
        CHECK(MuyuGprSubmit(&session, MuyuSpeakers, 0, NULL, 0, &token) == GprOk);
        CHECK(MuyuGprReceive(&session, &period, NULL, 0) == GprOk);
        mock.grant.protectedAmps = 7;
        CHECK(MuyuGprSubmit(&session, MuyuSpeakers, 1, pcm, sizeof(pcm), &token) == GprUnavailable);
        mock.grant.protectedAmps = 15;
        mock.grant.lockedAmps = 14;
        CHECK(MuyuGprSubmit(&session, MuyuSpeakers, 1, pcm, sizeof(pcm), &token) == GprUnavailable);
        mock.grant.lockedAmps = 15;
        mock.grant.silenceMs = 9;
        CHECK(MuyuGprSubmit(&session, MuyuSpeakers, 1, pcm, sizeof(pcm), &token) == GprUnavailable);
        mock.grant.silenceMs = 10;
        CHECK(mock.messages == 1 && MuyuGprSubmit(&session, MuyuSpeakers, 1, pcm, sizeof(pcm), &token) == GprOk);
        if (fault == 0) mock.grant.lockedAmps = 0;
        if (fault == 1) mock.grant.foreign = GprAwDiagnostic;
        if (fault == 2) mock.stale = 1;
        if (fault == 3) mock.grant.domain = mock.routes[0].domain = mock.routes[1].domain = 77;
        if (fault == 4) mock.grant.held &= ~GprClockVotes;
        CHECK(MuyuGprReceive(&session, &period, NULL, 0) == GprFrozen && mock.polls == 1 && mock.muted == 2);
        Recover();
    }
    puts("PASS 20 denied grants, split SID matches, foreign ownership, headset duplex and unplug, PLL and protection loss");
}

static void Recovery(void)
{
    uint32_t token;
    MUYU_GPR_PERIOD period;
    for (unsigned fault = 0; fault < 4; ++fault) {
        Reset();
        CHECK(Attach() == GprOk && Start(MuyuSpeakers) == GprOk);
        mock.failAt = mock.exchanges + 1;
        mock.fault = fault == 0 ? NotReady : fault == 1 ? Timeout : WrongDomain;
        if (fault == 3) mock.status.LastError = 1;
        CHECK(Start(MuyuInternalDec2) == (fault == 1 ? GprTimeout : fault == 2 ? GprMalformed : GprUnavailable));
        CHECK(mock.handle[0] && mock.muted == 2 && !mock.released);
        Recover();
    }
    Reset();
    mock.failAt = 1;
    mock.fault = Timeout;
    CHECK(Attach() == GprTimeout && mock.pinned == GprAppsChannel);
    Recover();
    Reset();
    CHECK(MuyuGprAbort(&session) == GprIdle && Attach() == GprOk && Start(MuyuSpeakers) == GprOk);
    CHECK(MuyuGprSubmit(&session, MuyuSpeakers, 0, NULL, 0, &token) == GprOk);
    CHECK(MuyuGprStop(&session, MuyuSpeakers) == GprDraining);
    mock.receiveStatus = 0xC00000B5U;
    for (unsigned count = 0; count < 3; ++count)
        CHECK(MuyuGprReceive(&session, &period, NULL, 0) == GprTimeout);
    CHECK(MuyuGprAbort(&session) == GprFrozen && MuyuGprAbort(&session) == GprFrozen);
    CHECK(MuyuGprStop(&session, MuyuSpeakers) == GprFrozen && mock.handle[0] && !mock.released);
    Recover();
    Reset();
    CHECK(Attach() == GprOk && Start(MuyuInternalDec2) == GprOk);
    CHECK(MuyuGprSubmit(&session, MuyuInternalDec2, 0, NULL, 0, &token) == GprOk);
    mock.revokeOnReceive = 1;
    mock.receiveStatus = 0xC00000B5U;
    CHECK(MuyuGprReceive(&session, &period, captured, sizeof(captured)) == GprFrozen);
    Recover();
    Reset();
    CHECK(Attach() == GprOk);
    mock.muteFailure = 1;
    CHECK(Start(MuyuSpeakers) == GprUnavailable && !mock.control && mock.muted == 1 && session.muteFailed);
    Recover();
    Reset();
    CHECK(Attach() == GprOk && Start(MuyuSpeakers) == GprOk);
    mock.releaseFailure = 1;
    CHECK(MuyuGprStop(&session, MuyuSpeakers) == GprFrozen && !mock.handle[0]);
    mock.reset = 1;
    CHECK(MuyuGprDetach(&session) == GprFrozen && !mock.released);
    mock.releaseFailure = 0;
    CHECK(MuyuGprDetach(&session) == GprOk && mock.released == 2);
    Reset();
    CHECK(Attach() == GprOk);
    mock.fault = Reject;
    mock.failAt = 12;
    mock.timeoutAt = 13;
    CHECK(Start(MuyuSpeakers) == GprTimeout && session.error.dspStatus == 9);
    CHECK(session.cleanupError.transport == 0xC00000B5U && session.cleanupError.token == session.error.token + 1);
    Recover();
    Reset();
    CHECK(MuyuGprAttach(&session, transport, &mock, Owner, &mock, 1, UINT32_MAX - 40) == GprOk);
    CHECK(Start(MuyuSpeakers) == GprOk && Start(MuyuInternalDec2) == GprOk);
    while (session.token < UINT32_MAX - 10) {
        CHECK(MuyuGprSubmit(&session, MuyuSpeakers, 0, NULL, 0, &token) == GprOk);
        CHECK(MuyuGprReceive(&session, &period, NULL, 0) == GprOk);
    }
    CHECK(MuyuGprSubmit(&session, MuyuSpeakers, 0, NULL, 0, &token) == GprUnavailable);
    CHECK(MuyuGprStop(&session, MuyuSpeakers) == GprOk && MuyuGprStop(&session, MuyuInternalDec2) == GprOk);
    CHECK(session.token == UINT32_MAX && MuyuGprDetach(&session) == GprOk);
    puts("PASS readiness loss in duplex, bounded drain abort, mute/release refusal, rollback diagnostics, final ten tokens");
}

static void CaptureFailures(void)
{
    MUYU_GPR_PERIOD period;
    uint32_t token;
    for (unsigned test = 0; test < 18; ++test) {
        Reset();
        CHECK(Attach() == GprOk && Start(MuyuUcmStereo) == GprOk);
        CHECK(MuyuGprSubmit(&session, MuyuUcmStereo, 7, NULL, 0, &token) == GprOk);
        UKE_ADSP_GLINK_MSG *reply = &mock.queue[0];
        if (test == 0) reply->ChannelIndex = 0;
        if (test == 1) reply->TimeoutMs = 1;
        if (test == 2) reply->Reserved = 1;
        if (test == 3) reply->Length = UINT32_MAX;
        if (test == 4) reply->Length = 23;
        if (test == 5) --reply->Length;
        if (test == 6) ++reply->Data[12];
        if (test == 7) ++reply->Data[16];
        if (test == 8) ++reply->Data[20];
        if (test == 9) ++reply->Data[24];
        if (test == 10) ++reply->Data[28];
        if (test == 11) ++reply->Data[32];
        if (test == 12) ++reply->Data[36];
        if (test == 13) ++reply->Data[40];
        if (test == 14) ++reply->Data[42];
        if (test == 15) memset(reply->Data + 40, 0, 4);
        if (test == 16) ++reply->Data[52];
        if (test == 17) ++reply->Data[79];
        memset(captured, 0xE2, sizeof(captured));
        period.token = 0;
        CHECK(MuyuGprReceive(&session, &period, captured, sizeof(captured)) == GprMalformed);
        CHECK(!period.token && session.streams[1].ring.pending[7] == token);
        for (unsigned index = 0; index < sizeof(captured); ++index)
            CHECK(captured[index] == 0xE2);
        Recover();
    }
    Reset();
    CHECK(Attach() == GprOk && Start(MuyuInternalDec2) == GprOk);
    CHECK(MuyuGprSubmit(&session, MuyuInternalDec2, 0, NULL, 0, &token) == GprOk);
    CHECK(MuyuGprReceive(&session, &period, record, 960) == GprInvalid);
    CHECK(MuyuGprReceive(&session, (MUYU_GPR_PERIOD *)captured, captured, sizeof(captured)) == GprInvalid);
    CHECK(!mock.polls);
    mock.queue[1] = mock.queue[0];
    mock.depth = 2;
    memset(mock.queue[1].Data + 44, 0xA5, 8);
    mock.queue[1].Data[55] = 0x80;
    CHECK(MuyuGprReceive(&session, &period, captured, sizeof(captured)) == GprOk);
    CHECK(period.bytes == 480 && captured[0] == (uint8_t)token);
    CHECK(MuyuGprSubmit(&session, MuyuInternalDec2, 0, NULL, 0, &token) == GprOk);
    mock.queue[1] = mock.queue[0];
    CHECK(MuyuGprReceive(&session, &period, captured, sizeof(captured)) == GprMalformed);
    CHECK(session.streams[1].ring.pending[0] == token && period.token != token);
    Recover();
    puts("PASS 18 invalid capture replies, output isolation, timestamp handling and stale completion after slot reuse");
}

static void Faults(void)
{
    for (unsigned test = 0; test < 6; ++test) {
        Reset();
        if (test == 0) mock.status.SlaveKernelVal = 3;
        if (test == 1) mock.status.SlaveKernelVal = 10;
        if (test == 2) mock.status.GlinkVersionAgreed = 0;
        if (test == 3) mock.status.HandoverDone = 0;
        if (test == 4) mock.status.ChannelUpMask = 1;
        if (test == 5) mock.status.LastError = 7;
        CHECK(Attach() == GprUnavailable && !mock.exchanges && !mock.pinned);
    }
    Reset();
    mock.fault = NotReady;
    mock.failAt = 1;
    CHECK(Attach() == GprUnavailable && !mock.pinned);
    for (unsigned step = 0; step < 10; ++step) {
        Reset();
        CHECK(Attach() == GprOk);
        mock.fault = Reject;
        mock.failAt = step + 3;
        CHECK(Start(MuyuSpeakers) == GprRejected && !session.frozen);
        CHECK(session.error.dspStatus == 9 && mock.pinned == GprAppsChannel && !mock.handle[0]);
        unsigned cleanup = (step > 0) + (step > 2) + (step > 5) + (step > 8);
        CHECK(mock.control == step + 1 + cleanup);
        CHECK(MuyuGprDetach(&session) == GprOk);
    }
    for (unsigned step = 0; step < 15; ++step) {
        Reset();
        CHECK(Attach() == GprOk);
        mock.fault = Timeout;
        mock.failAt = step + 3;
        MUYU_GPR_RESULT result = Start(MuyuSpeakers);
        if (result == GprOk)
            result = MuyuGprStop(&session, MuyuSpeakers);
        CHECK(result == GprTimeout && session.error.transport == 0xC00000B5U);
        CHECK(mock.control == step + 1 && mock.released == 0);
        Recover();
    }
    for (unsigned fault = Short; fault <= PendingStatus; ++fault) {
        if (fault == NotReady) continue;
        Reset();
        CHECK(Attach() == GprOk);
        mock.failAt = fault == ZeroHandle ? 8 : 3;
        mock.fault = fault;
        int transportError = fault == PendingStatus || (fault == Short && transport == MuyuGprWdfIoctl);
        CHECK(Start(MuyuSpeakers) == (transportError ? GprTransport : GprMalformed));
        Recover();
    }
    for (unsigned offset = 0; offset < 56; ++offset) {
        Reset();
        CHECK(Attach() == GprOk && Start(MuyuSpeakers) == GprOk);
        uint32_t token;
        MUYU_GPR_PERIOD period;
        CHECK(MuyuGprSubmit(&session, MuyuSpeakers, 0, NULL, 0, &token) == GprOk);
        mock.queue[0].Data[offset] ^= 1;
        CHECK(MuyuGprReceive(&session, &period, NULL, 0) == GprMalformed);
        CHECK(session.streams[0].ring.pending[0] == token && !session.streams[0].primed);
        Recover();
    }
    Reset();
    CHECK(Attach() == GprOk && Start(MuyuSpeakers) == GprOk);
    uint32_t token;
    MUYU_GPR_PERIOD period;
    CHECK(MuyuGprSubmit(&session, MuyuSpeakers, 0, NULL, 0, &token) == GprOk);
    mock.receiveStatus = 0xC00000B5U;
    CHECK(MuyuGprReceive(&session, &period, NULL, 0) == GprTimeout && !session.frozen && mock.depth);
    mock.receiveStatus = 0;
    CHECK(MuyuGprReceive(&session, &period, NULL, 0) == GprOk && period.token == token);
    mock.sendStatus = 0xC0000022U;
    CHECK(MuyuGprSubmit(&session, MuyuSpeakers, 1, NULL, 0, &token) == GprTransport);
    CHECK(session.streams[0].ring.pending[1] && session.error.transport == mock.sendStatus);
    Recover();
    Reset();
    CHECK(Attach() == GprOk && Start(MuyuSpeakers) == GprOk);
    mock.valid = 0;
    CHECK(MuyuGprSubmit(&session, MuyuSpeakers, 0, NULL, 0, &token) == GprFrozen && !mock.messages);
    Recover();
    puts("PASS readiness gates, 10 DSP rejections, 15 control timeouts, malformed replies, 56 corrupt completions and lease loss");
}

#ifdef MUYU_EMULATE
int RunGprTests(void)
#else
int main(void)
#endif
{
    int failure = TestWdf();
    if (failure) {
#ifndef MUYU_EMULATE
        fprintf(stderr, "test_kmdf.c line %d\n", failure);
#endif
        return failure;
    }
    puts("PASS KMDF IRQL, descriptors, IOCTL scope, timeout and returned byte count checks");
    for (unsigned mode = 0; mode < 2; ++mode) {
        transport = mode ? MuyuGprWdfIoctl : MockTransport;
        puts(mode ? "KMDF through simulated WDF target" : "Direct simulated transport");
        Routes();
        Conflicts();
        Grants();
        Recovery();
        CaptureFailures();
        Faults();
    }
    return 0;
}
