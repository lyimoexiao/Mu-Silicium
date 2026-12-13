#include "session.h"
#include <intrin.h>
#include <string.h>

#ifndef _KERNEL_MODE
#define FILE_READ_DATA 1U
#define FILE_WRITE_DATA 2U
#endif

enum {
    PlayPort = 0x2010, CapturePort = 0x2020, Apm = 1, Adsp = 2,
    GetSpf = 0x01001021, SpfState = 0x02001007, Basic = 0x02001005,
    Map = 0x0100100C, Unmap = 0x0100100D, HeaderBytes = 24,
    Shared = GprAudioSmmu | GprClockVotes | GprCoherentDma,
    Capture = Shared | GprCaptureGraph | GprCodecTx3 | GprMicBias
};

_Static_assert(sizeof(UKE_ADSP_GPR_XCHG_REQ) == 4128 && sizeof(UKE_ADSP_GPR_XCHG_RSP) == 4120, "GPR ABI");
_Static_assert(sizeof(UKE_ADSP_GLINK_MSG) == 4112 && UKE_ADSP_CH_ADSP_APPS == 1, "GLINK ABI");

const MUYU_GPR_PLAN *MuyuGprPlan(MUYU_ROUTE route)
{
    static const uint32_t playback[GprInstanceCount] = {0x4011, 0x4012, 0x5011, 0x5012, 0x6111, 0x6011, 0x6012, 0x6013};
    static const uint32_t capture[GprInstanceCount] = {0x4021, 0x4022, 0x5021, 0x5022, 0x6211, 0x6202, 0x6203, 0x6204};
    static const MUYU_GPR_PLAN plans[] = {
        [MuyuSpeakers] = {Shared | GprRenderGraph | GprTdmVa | GprFourAmps, PlayPort, 48000, 4, 32, 7680, 61440, playback},
        [MuyuWiredHeadphones] = {Shared | GprRenderGraph | GprCodecRx0 | GprAnalogTypeC, PlayPort,
                                 48000, 2, 16, 1920, 16384, playback},
        [MuyuInternalDec2] = {Capture, CapturePort, 48000, 1, 16, 960, 8192, capture},
        [MuyuHeadsetDec0] = {Capture | GprAnalogTypeC, CapturePort, 48000, 1, 16, 960, 8192, capture},
        [MuyuUcmStereo] = {Capture, CapturePort, 48000, 2, 16, 1920, 16384, capture}
    };
    return (unsigned)route < sizeof(plans) / sizeof(*plans) && plans[route].resources ? &plans[route] : NULL;
}

static uint32_t Word(const uint8_t *data)
{
    uint32_t value;
    memcpy(&value, data, sizeof(value));
    return value;
}

static int Enter(MUYU_GPR *session)
{
    return session && !_InterlockedCompareExchange(&session->busy, 1, 0);
}

static MUYU_GPR_RESULT Leave(MUYU_GPR *session, MUYU_GPR_RESULT result)
{
    _InterlockedExchange(&session->busy, 0);
    return result;
}

static int Owner(MUYU_GPR *session, MUYU_GPR_ACTION action, MUYU_GPR_CLAIM *claim)
{
    return session->verify(session->owner, action, claim, NULL) == 1;
}

static int SmmuMatches(const MUYU_GPR_GRANT *grant)
{
    static const uint32_t streams[] = {0x1001, 0x1081, 0x1061};
    if (!grant->domain || !grant->matches || !grant->count || grant->count > 32768)
        return 0;
    uint32_t covered = 0;
    for (uint32_t index = 0; index < grant->count; ++index) {
        const MUYU_GPR_MATCH *match = &grant->matches[index];
        if ((match->sid | match->mask) > 0x7FFF)
            return 0;
        for (unsigned bit = 0; bit < 3; ++bit) {
            if ((match->sid ^ streams[bit]) & ~match->mask)
                continue;
            if (match->domain != grant->domain || (covered & (1U << bit)) ||
                (match->mask && (bit == 2 || match->mask != 0x80)))
                return 0;
            covered |= 1U << bit;
        }
    }
    return covered == 7;
}

static int Check(MUYU_GPR *session, MUYU_GPR_STREAM *stream)
{
    const MUYU_GPR_CLAIM *claim = stream ? &stream->claim : &session->link;
    MUYU_GPR_GRANT grant = {0};
    if (session->verify(session->owner, GprCheck, claim, &grant) != 1 ||
        grant.generation != claim->generation || (grant.held & claim->resources) != claim->resources ||
        (grant.foreign & claim->resources))
        return 0;
    if (!stream)
        return 1;
    const MUYU_GPR_PLAN *plan = MuyuGprPlan(claim->route);
    if (!plan || grant.foreignCount > 65536 || (grant.foreignCount && !grant.foreignInstances))
        return 0;
    for (unsigned index = 0; index < grant.foreignCount; ++index)
        for (unsigned slot = 0; slot < GprInstanceCount; ++slot)
            if (plan->instances[slot] == grant.foreignInstances[index])
                return 0;
    const MUYU_GPR_STREAM *other = stream == &session->streams[0] ? &session->streams[1] : &session->streams[0];
    if (grant.mapped.allocation != claim->buffer.allocation || grant.mapped.cpu != claim->buffer.cpu ||
        grant.mapped.bytes != claim->buffer.bytes || grant.mapped.dsp != claim->buffer.dsp ||
        !SmmuMatches(&grant) || (stream->domain && stream->domain != grant.domain) ||
        (other->domain && other->domain != grant.domain))
        return 0;
    if (claim->resources & GprAnalogTypeC) {
        if (!grant.accessory || (grant.foreign & (GprUsbHost | GprUsbDevice)) ||
            (stream->accessory && stream->accessory != grant.accessory) ||
            (other->accessory && other->accessory != grant.accessory))
            return 0;
        stream->accessory = grant.accessory;
    }
    stream->domain = grant.domain;
    stream->safe = 1;
    if (claim->resources & GprFourAmps) {
        if (grant.foreign & GprAwDiagnostic)
            return 0;
        stream->safe = grant.protectedAmps == 15 && grant.lockedAmps == 15 && grant.silenceMs >= 10;
    }
    return !stream->audible || stream->safe;
}

static MUYU_GPR_RESULT Freeze(MUYU_GPR *session, MUYU_GPR_RESULT result)
{
    if (!session->frozen && session->streams[0].pinned && !session->muteFailed)
        session->muteFailed = !Owner(session, GprMute, &session->streams[0].claim);
    session->frozen = 1;
    return result;
}

static int Live(MUYU_GPR *session)
{
    if (!session->attached || session->frozen)
        return 0;
    if (!Check(session, NULL)) {
        Freeze(session, GprFrozen);
        return 0;
    }
    for (unsigned index = 0; index < 2; ++index) {
        MUYU_GPR_STREAM *stream = &session->streams[index];
        if (stream->pinned && !Check(session, stream)) {
            Freeze(session, GprFrozen);
            return 0;
        }
    }
    return 1;
}

static MUYU_GPR_RESULT Call(MUYU_GPR *session, uint32_t code, uint32_t sent, uint32_t capacity,
                            uint32_t timeout, uint32_t opcode, uint32_t token)
{
    if (!Live(session))
        return GprFrozen;
    uint32_t received = 0;
    memset(&session->output, 0, capacity);
    uint32_t status = session->ioctl(session->target, code, sent ? &session->input : NULL, sent,
                                     capacity ? &session->output : NULL, capacity, &received, timeout);
    session->error = (MUYU_GPR_ERROR){code, opcode, token, status, 0};
    if (!Live(session))
        return GprFrozen;
    if (status || received != capacity) {
        if (status == 0xC00000B5U || status == 0x102U)
            return GprTimeout;
        return status ? GprTransport : GprMalformed;
    }
    return GprOk;
}

static MUYU_GPR_RESULT Exchange(MUYU_GPR *session, MUYU_AUDIO_RING *ring, uint32_t length)
{
    const uint8_t *packet = session->packet;
    if (length < HeaderBytes || length > sizeof(session->packet) ||
        Word(packet) != ((length << 8) | 0x60U) || Word(packet + 4) != 0x302U ||
        Word(packet + 16) != session->token || !session->token)
        return GprInvalid;
    UKE_ADSP_GPR_XCHG_REQ *request = &session->input.request;
    UKE_ADSP_GPR_XCHG_RSP *reply = &session->output.reply;
    memset(request, 0, sizeof(*request));
    request->SrcPort = Word(packet + 8);
    request->DstPort = Word(packet + 12);
    request->DstDomain = Adsp;
    request->Token = session->token;
    request->Opcode = Word(packet + 20);
    request->TimeoutMs = 2000;
    request->TxPayloadLen = length - HeaderBytes;
    memcpy(request->TxPayload, packet + HeaderBytes, request->TxPayloadLen);
    uint32_t opcode = request->Opcode;
    MUYU_GPR_RESULT result = Call(session, IOCTL_UKE_ADSP_GPR_XCHG, sizeof(*request), sizeof(*reply),
                                  2250, opcode, session->token);
    if (result != GprOk)
        return result;
    if (reply->SrcDomain != Adsp || reply->SrcPort != Word(packet + 12) ||
        reply->DstPort != Word(packet + 8) || reply->Token != session->token ||
        reply->RxPayloadLen > sizeof(session->response) - HeaderBytes)
        return GprMalformed;
    if (reply->Opcode == Basic && reply->RxPayloadLen == 8 && Word(reply->RxPayload) == opcode &&
        Word(reply->RxPayload + 4) != 0) {
        session->error.dspStatus = Word(reply->RxPayload + 4);
        return GprRejected;
    }
    if (opcode == GetSpf) {
        if (reply->Opcode != SpfState || reply->RxPayloadLen != 4)
            return GprMalformed;
        return Word(reply->RxPayload) == 1 ? GprOk : GprUnavailable;
    }
    uint32_t size = HeaderBytes + reply->RxPayloadLen;
    uint32_t header[] = {(size << 8) | 0x60U, 0x203U, reply->SrcPort, reply->DstPort, reply->Token, reply->Opcode};
    memcpy(session->response, header, HeaderBytes);
    memcpy(session->response + HeaderBytes, reply->RxPayload, reply->RxPayloadLen);
    if (opcode == Map || opcode == Unmap) {
        MUYU_AUDIO_COMPLETION completion;
        return MuyuAudioRingReply(ring, session->response, size, &completion) ? GprOk : GprMalformed;
    }
    return MuyuAudioAccepted(session->response, size, packet, length) ? GprOk : GprMalformed;
}

static MUYU_GPR_RESULT Ready(MUYU_GPR *session, uint32_t port)
{
    UKE_ADSP_STATUS *status = &session->output.status;
    MUYU_GPR_RESULT result = Call(session, IOCTL_UKE_ADSP_GET_STATUS, 0, sizeof(*status), 250, 0, 0);
    if (result != GprOk)
        return result;
    if (status->LastError || status->Reserved || (status->SlaveKernelVal & 0xBU) != 2 || status->HandoverDone != 1 ||
        status->GlinkVersionAgreed != 1 || !(status->ChannelUpMask & (1U << UKE_ADSP_CH_ADSP_APPS)))
        return GprUnavailable;
    uint32_t header[] = {0x1860, 0x302, port, Apm, ++session->token, GetSpf};
    memcpy(session->packet, header, HeaderBytes);
    return Exchange(session, NULL, HeaderBytes);
}

static int Overlap(uint64_t first, uint32_t bytes, uint64_t second, uint32_t count)
{
    return first <= second ? second - first < bytes : first - second < count;
}

static int ValidBuffer(const MUYU_GPR_PLAN *plan, const MUYU_GPR_BUFFER *buffer)
{
    uint32_t bytes = plan->mappedBytes;
    return buffer->cpu && buffer->allocation && buffer->bytes == bytes &&
           !(((uintptr_t)buffer->cpu | buffer->dsp) & 4095U) && (uintptr_t)buffer->cpu <= UINTPTR_MAX - bytes &&
           buffer->dsp >= UINT64_C(0x110000000) && buffer->dsp <= UINT64_C(0x120000000) - bytes;
}

static int Pending(const MUYU_GPR_STREAM *stream)
{
    for (unsigned slot = 0; slot < 8; ++slot)
        if (stream->ring.pending[slot])
            return 1;
    return 0;
}

static MUYU_GPR_RESULT Cleanup(MUYU_GPR *session, MUYU_GPR_STREAM *stream)
{
    MUYU_GPR_CLAIM *claim = &stream->claim;
    stream->draining = 1;
    if ((claim->resources & GprRenderGraph) && !Owner(session, GprMute, claim)) {
        session->muteFailed = 1;
        return Freeze(session, GprUnavailable);
    }
    stream->audible = 0;
    if (Pending(stream))
        return GprDraining;
    while (stream->graph != MuyuGraphClosed) {
        uint32_t size = MuyuAudioCleanupPacket(claim->route, stream->graph, 0, claim->port,
                                              ++session->token, session->packet, sizeof(session->packet));
        MUYU_GPR_RESULT result = Exchange(session, NULL, size);
        if (result != GprOk)
            return Freeze(session, result);
        stream->graph = (MUYU_GRAPH_STAGE)(stream->graph - 1);
    }
    if (stream->ring.stage == MuyuRingMapped) {
        uint32_t size = MuyuAudioRingUnmap(&stream->ring, stream->graph, ++session->token,
                                           session->packet, sizeof(session->packet));
        MUYU_GPR_RESULT result = Exchange(session, &stream->ring, size);
        if (result != GprOk)
            return Freeze(session, result);
    }
    if (stream->ring.stage != MuyuRingIdle || !Owner(session, GprRelease, claim))
        return Freeze(session, GprFrozen);
    memset(stream, 0, sizeof(*stream));
    return GprOk;
}

static MUYU_GPR_RESULT StartGraph(MUYU_GPR *session, MUYU_GPR_STREAM *stream)
{
    MUYU_GPR_CLAIM *claim = &stream->claim;
    for (int step = MuyuDeviceOpen; step <= MuyuStartStream; ++step) {
        if (step == MuyuPlaybackBufferConfig && (claim->resources & GprCaptureGraph))
            continue;
        if (step == MuyuPrepareDevice) {
            MUYU_AUDIO_RING candidate = {0};
            uint32_t size = MuyuAudioRingMap(&candidate, claim->route, claim->port, ++session->token,
                                            claim->buffer.dsp, claim->buffer.bytes,
                                            session->packet, sizeof(session->packet));
            MUYU_GPR_RESULT result = Exchange(session, &candidate, size);
            if (result != GprOk)
                return result;
            stream->ring = candidate;
            if (session->streams[0].ring.handle == session->streams[1].ring.handle)
                return GprConflict;
        }
        uint32_t size = MuyuAudioPacket(claim->route, (MUYU_COMMAND)step, claim->port, ++session->token,
                                        session->packet, sizeof(session->packet));
        MUYU_GPR_RESULT result = Exchange(session, NULL, size);
        if (result != GprOk)
            return result;
        if (step == MuyuDeviceOpen || step == MuyuStreamOpen || step == MuyuStartDevice || step == MuyuStartStream)
            stream->graph = (MUYU_GRAPH_STAGE)(stream->graph + 1);
    }
    return GprOk;
}

MUYU_GPR_RESULT MuyuGprAttach(MUYU_GPR *session, MUYU_GPR_IOCTL ioctl, void *target,
                              MUYU_GPR_OWNER verify, void *owner, uint64_t generation, uint32_t lastToken)
{
    if (!session || !ioctl || !target || !verify || !owner || !generation || lastToken > UINT32_MAX - 32)
        return GprInvalid;
    if (!Enter(session))
        return GprBusy;
    if (session->attached || generation <= session->link.generation || lastToken < session->token)
        return Leave(session, GprConflict);
    MUYU_GPR_CLAIM link = {.generation = generation, .resources = GprAppsChannel};
    if (verify(owner, GprPin, &link, NULL) != 1)
        return Leave(session, GprConflict);
    session->verify = verify;
    session->owner = owner;
    session->ioctl = ioctl;
    session->target = target;
    session->link = link;
    session->token = lastToken;
    session->attached = 1;
    session->frozen = 0;
    session->muteFailed = 0;
    session->error = session->cleanupError = (MUYU_GPR_ERROR){0};
    MUYU_GPR_RESULT result = Check(session, NULL) ? Ready(session, PlayPort) : GprConflict;
    if (result != GprOk) {
        if (session->frozen || result == GprTimeout || result == GprMalformed || result == GprTransport)
            return Leave(session, Freeze(session, result));
        if (!Owner(session, GprRelease, &session->link))
            return Leave(session, Freeze(session, GprFrozen));
        session->attached = 0;
    }
    return Leave(session, result);
}

MUYU_GPR_RESULT MuyuGprStart(MUYU_GPR *session, MUYU_ROUTE route, const MUYU_GPR_BUFFER *buffer)
{
    const MUYU_GPR_PLAN *plan = MuyuGprPlan(route);
    if (!session || !plan || !buffer)
        return GprInvalid;
    MUYU_GPR_BUFFER snapshot = *buffer;
    buffer = &snapshot;
    if (!ValidBuffer(plan, buffer) ||
        Overlap((uintptr_t)session, sizeof(*session), (uintptr_t)buffer->cpu, buffer->bytes))
        return GprInvalid;
    if (!Enter(session))
        return GprBusy;
    if (!Live(session))
        return Leave(session, GprFrozen);
    unsigned direction = (plan->resources & GprCaptureGraph) != 0;
    MUYU_GPR_STREAM *stream = &session->streams[direction];
    MUYU_GPR_STREAM *other = &session->streams[!direction];
    const MUYU_GPR_BUFFER *active = &other->claim.buffer;
    if (stream->pinned || (other->pinned && (other->draining || buffer->allocation == active->allocation ||
        Overlap(buffer->dsp, buffer->bytes, active->dsp, active->bytes) ||
        Overlap((uintptr_t)buffer->cpu, buffer->bytes, (uintptr_t)active->cpu, active->bytes))))
        return Leave(session, GprConflict);
    if (session->token > UINT32_MAX - 24)
        return Leave(session, GprUnavailable);
    stream->claim = (MUYU_GPR_CLAIM){session->link.generation, plan->resources, plan->port, route, *buffer};
    if (!Owner(session, GprPin, &stream->claim)) {
        memset(stream, 0, sizeof(*stream));
        return Leave(session, GprConflict);
    }
    stream->pinned = 1;
    session->cleanupError = (MUYU_GPR_ERROR){0};
    MUYU_GPR_RESULT result = Check(session, stream) ? Ready(session, stream->claim.port) : GprConflict;
    if (result != GprOk) {
        if (session->frozen || result == GprTimeout || result == GprMalformed || result == GprTransport ||
            (other->pinned && result != GprConflict))
            return Leave(session, Freeze(session, result));
        if (!Owner(session, GprRelease, &stream->claim))
            return Leave(session, Freeze(session, GprFrozen));
        memset(stream, 0, sizeof(*stream));
        return Leave(session, result);
    }
    if (!direction && !Owner(session, GprMute, &stream->claim)) {
        session->muteFailed = 1;
        return Leave(session, Freeze(session, GprUnavailable));
    }
    if (!Live(session))
        return Leave(session, GprFrozen);
    memset(stream->claim.buffer.cpu, 0, stream->claim.buffer.bytes);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    result = StartGraph(session, stream);
    if (result == GprRejected) {
        MUYU_GPR_ERROR failure = session->error;
        MUYU_GPR_RESULT cleanup = Cleanup(session, stream);
        if (cleanup != GprOk)
            session->cleanupError = session->error;
        session->error = failure;
        if (cleanup != GprOk)
            return Leave(session, cleanup);
    } else if (result != GprOk) {
        Freeze(session, result);
    }
    return Leave(session, result);
}

static int Separate(MUYU_GPR *session, const void *pointer, uint32_t length)
{
    if (!pointer || (uintptr_t)pointer > UINTPTR_MAX - length ||
        Overlap((uintptr_t)pointer, length, (uintptr_t)session, sizeof(*session)))
        return 0;
    for (unsigned index = 0; index < 2; ++index) {
        MUYU_GPR_STREAM *stream = &session->streams[index];
        const MUYU_GPR_BUFFER *area = &stream->claim.buffer;
        if (stream->pinned && Overlap((uintptr_t)pointer, length, (uintptr_t)area->cpu, area->bytes))
            return 0;
    }
    return 1;
}

MUYU_GPR_RESULT MuyuGprSubmit(MUYU_GPR *session, MUYU_ROUTE route, uint32_t slot,
                              const uint8_t *pcm, uint32_t bytes, uint32_t *token)
{
    const MUYU_GPR_PLAN *plan = MuyuGprPlan(route);
    if (!session || !plan || slot >= 8)
        return GprInvalid;
    if (!Enter(session))
        return GprBusy;
    if (!Live(session))
        return Leave(session, GprFrozen);
    int capture = (plan->resources & GprCaptureGraph) != 0;
    MUYU_GPR_STREAM *stream = &session->streams[capture];
    MUYU_AUDIO_RING *ring = &stream->ring;
    if (!stream->pinned || stream->claim.route != route || stream->graph != MuyuGraphStreamStarted ||
        !Separate(session, token, sizeof(*token)) || (!pcm && bytes) ||
        (pcm && (capture || bytes != ring->periodBytes || !Separate(session, pcm, bytes) ||
                 Overlap((uintptr_t)token, sizeof(*token), (uintptr_t)pcm, bytes))))
        return Leave(session, GprInvalid);
    if (stream->draining)
        return Leave(session, GprDraining);
    if (ring->pending[slot])
        return Leave(session, GprBusy);
    if (session->token >= UINT32_MAX - 10)
        return Leave(session, GprUnavailable);
    if (pcm) {
        if (!stream->primed || !stream->safe || !Owner(session, GprAudible, &stream->claim))
            return Leave(session, stream->audible ? Freeze(session, GprUnavailable) : GprUnavailable);
        stream->audible = 1;
        if (!Live(session))
            return Leave(session, GprFrozen);
    }
    UKE_ADSP_GLINK_MSG *tx = &session->input.tx;
    memset(tx, 0, sizeof(*tx));
    tx->ChannelIndex = UKE_ADSP_CH_ADSP_APPS;
    tx->TimeoutMs = 10;
    tx->Length = MuyuAudioRingSubmit(ring, stream->graph, slot, ++session->token, tx->Data, sizeof(session->packet));
    if (tx->Length != (capture ? 56U : 68U))
        return Leave(session, Freeze(session, GprInvalid));
    uint8_t *area = stream->claim.buffer.cpu + ring->periodBytes * slot;
    if (pcm) {
        memcpy(area, pcm, bytes);
    } else {
        memset(area, 0, ring->periodBytes);
        if (!capture)
            stream->silence |= 1U << slot;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    MUYU_GPR_RESULT result = Call(session, IOCTL_UKE_ADSP_GLINK_SEND, sizeof(*tx), 0,
                                  35, Word(tx->Data + 20), session->token);
    if (result != GprOk)
        return Leave(session, Freeze(session, result));
    *token = session->token;
    return Leave(session, GprOk);
}

MUYU_GPR_RESULT MuyuGprReceive(MUYU_GPR *session, MUYU_GPR_PERIOD *period, uint8_t *capture, uint32_t capacity)
{
    if (!session || !period)
        return GprInvalid;
    if (!Enter(session))
        return GprBusy;
    if (!Live(session))
        return Leave(session, GprFrozen);
    MUYU_GPR_STREAM *reader = &session->streams[1];
    if (!Pending(reader) && !Pending(&session->streams[0]))
        return Leave(session, GprIdle);
    if (!Separate(session, period, sizeof(*period)) || (Pending(reader) &&
        (capacity < reader->ring.periodBytes || !Separate(session, capture, capacity) ||
         Overlap((uintptr_t)period, sizeof(*period), (uintptr_t)capture, capacity))))
        return Leave(session, GprInvalid);
    UKE_ADSP_GLINK_MSG *request = &session->input.tx;
    UKE_ADSP_GLINK_MSG *reply = &session->output.rx;
    memset(request, 0, sizeof(*request));
    request->ChannelIndex = UKE_ADSP_CH_ADSP_APPS;
    request->TimeoutMs = 10;
    MUYU_GPR_RESULT result = Call(session, IOCTL_UKE_ADSP_GLINK_RECV, sizeof(*request), sizeof(*reply), 35, 0, 0);
    if (result == GprTimeout && session->error.transport == 0xC00000B5U)
        return Leave(session, GprTimeout);
    if (result != GprOk)
        return Leave(session, Freeze(session, result));
    if (reply->ChannelIndex != UKE_ADSP_CH_ADSP_APPS || reply->Reserved || reply->TimeoutMs ||
        reply->Length < HeaderBytes || reply->Length > sizeof(session->response))
        return Leave(session, Freeze(session, GprMalformed));
    uint32_t port = Word(reply->Data + 12), token = Word(reply->Data + 16);
    MUYU_GPR_STREAM *stream = port == CapturePort ? reader : &session->streams[0];
    MUYU_AUDIO_COMPLETION completion;
    if (!stream->pinned || port != stream->claim.port || stream->ring.stage != MuyuRingMapped ||
        !MuyuAudioRingReply(&stream->ring, reply->Data, reply->Length, &completion)) {
        session->error = (MUYU_GPR_ERROR){IOCTL_UKE_ADSP_GLINK_RECV, Word(reply->Data + 20), token, 0, 0};
        return Leave(session, Freeze(session, GprMalformed));
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (stream == reader) {
        memcpy(capture, stream->claim.buffer.cpu + stream->ring.periodBytes * completion.slot, completion.dataBytes);
    } else if (stream->silence & (1U << completion.slot)) {
        stream->silence &= ~(1U << completion.slot);
        stream->primed = 1;
    }
    *period = (MUYU_GPR_PERIOD){stream->claim.route, token, completion.slot, completion.dataBytes};
    return Leave(session, GprOk);
}

MUYU_GPR_RESULT MuyuGprStop(MUYU_GPR *session, MUYU_ROUTE route)
{
    const MUYU_GPR_PLAN *plan = MuyuGprPlan(route);
    if (!session || !plan)
        return GprInvalid;
    if (!Enter(session))
        return GprBusy;
    if (!Live(session))
        return Leave(session, GprFrozen);
    MUYU_GPR_STREAM *stream = &session->streams[(plan->resources & GprCaptureGraph) != 0];
    if (!stream->pinned || stream->claim.route != route)
        return Leave(session, GprInvalid);
    return Leave(session, Cleanup(session, stream));
}

MUYU_GPR_RESULT MuyuGprAbort(MUYU_GPR *session)
{
    if (!session)
        return GprInvalid;
    if (!Enter(session))
        return GprBusy;
    return Leave(session, session->attached ? Freeze(session, GprFrozen) : GprIdle);
}

MUYU_GPR_RESULT MuyuGprDetach(MUYU_GPR *session)
{
    if (!session)
        return GprInvalid;
    if (!Enter(session))
        return GprBusy;
    if (!session->attached)
        return Leave(session, GprIdle);
    if (session->frozen) {
        if (!Owner(session, GprResetConfirmed, &session->link))
            return Leave(session, GprFrozen);
        for (unsigned index = 0; index < 2; ++index) {
            MUYU_GPR_STREAM *stream = &session->streams[index];
            if (stream->pinned && !Owner(session, GprRelease, &stream->claim))
                return Leave(session, GprFrozen);
            memset(stream, 0, sizeof(*stream));
        }
    } else if (session->streams[0].pinned || session->streams[1].pinned) {
        return Leave(session, GprBusy);
    }
    if (!Owner(session, GprRelease, &session->link))
        return Leave(session, Freeze(session, GprFrozen));
    session->attached = 0;
    session->frozen = 0;
    session->verify = NULL;
    session->ioctl = NULL;
    session->owner = session->target = NULL;
    return Leave(session, GprOk);
}
