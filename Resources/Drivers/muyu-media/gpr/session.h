#pragma once

#include "../muyu_media.h"
#include <uke/adsp_ioctl.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GprOk, GprInvalid, GprBusy, GprUnavailable, GprConflict, GprRejected,
    GprTransport, GprMalformed, GprDraining, GprIdle, GprTimeout, GprFrozen
} MUYU_GPR_RESULT;

typedef enum {
    GprPin, GprCheck, GprAudible, GprMute, GprRelease, GprResetConfirmed
} MUYU_GPR_ACTION;

enum {
    GprAppsChannel = 1, GprRenderGraph = 2, GprCaptureGraph = 4,
    GprTdmVa = 8, GprFourAmps = 16, GprCodecRx0 = 32, GprCodecTx3 = 64,
    GprAnalogTypeC = 128, GprMicBias = 256, GprAudioSmmu = 512,
    GprClockVotes = 1024, GprCoherentDma = 2048, GprAwDiagnostic = 4096,
    GprUsbHost = 8192, GprUsbDevice = 16384
};

typedef struct {
    uint8_t *cpu;
    uint64_t dsp;
    uint32_t bytes;
    uint64_t allocation;
} MUYU_GPR_BUFFER;

typedef struct {
    uint64_t generation;
    uint32_t resources, port;
    MUYU_ROUTE route;
    MUYU_GPR_BUFFER buffer;
} MUYU_GPR_CLAIM;

typedef struct {
    uint32_t sid, mask;
    uint64_t domain;
} MUYU_GPR_MATCH;

enum { GprInstanceCount = 8 };

typedef struct {
    uint32_t resources, port, rate, channels, bits, periodBytes, mappedBytes;
    const uint32_t *instances;
} MUYU_GPR_PLAN;

typedef struct {
    uint64_t generation, domain, accessory;
    uint32_t held, foreign;
    MUYU_GPR_BUFFER mapped;
    const MUYU_GPR_MATCH *matches;
    uint32_t count;
    const uint32_t *foreignInstances;
    uint32_t foreignCount;
    uint32_t protectedAmps, lockedAmps, silenceMs;
} MUYU_GPR_GRANT;

typedef uint32_t (*MUYU_GPR_IOCTL)(void *target, uint32_t code, void *input, uint32_t sent,
                                   void *output, uint32_t capacity, uint32_t *received, uint32_t timeoutMs);
typedef int (*MUYU_GPR_OWNER)(void *owner, MUYU_GPR_ACTION action, const MUYU_GPR_CLAIM *claim,
                              MUYU_GPR_GRANT *grant);

typedef struct {
    MUYU_GPR_CLAIM claim;
    MUYU_AUDIO_RING ring;
    MUYU_GRAPH_STAGE graph;
    uint64_t domain, accessory;
    uint32_t silence, primed, draining, pinned, audible, safe;
} MUYU_GPR_STREAM;

typedef struct {
    MUYU_ROUTE route;
    uint32_t token, slot, bytes;
} MUYU_GPR_PERIOD;

typedef struct {
    uint32_t code, opcode, token, transport, dspStatus;
} MUYU_GPR_ERROR;

typedef struct {
    volatile long busy;
    uint32_t attached, frozen, token, muteFailed;
    MUYU_GPR_OWNER verify;
    MUYU_GPR_IOCTL ioctl;
    void *owner;
    void *target;
    MUYU_GPR_CLAIM link;
    MUYU_GPR_STREAM streams[2];
    MUYU_GPR_ERROR error, cleanupError;
    union {
        UKE_ADSP_GPR_XCHG_REQ request;
        UKE_ADSP_GLINK_MSG tx;
    } input;
    union {
        UKE_ADSP_STATUS status;
        UKE_ADSP_GPR_XCHG_RSP reply;
        UKE_ADSP_GLINK_MSG rx;
    } output;
    uint8_t packet[512], response[512];
} MUYU_GPR;

const MUYU_GPR_PLAN *MuyuGprPlan(MUYU_ROUTE route);
MUYU_GPR_RESULT MuyuGprAttach(MUYU_GPR *session, MUYU_GPR_IOCTL ioctl, void *target,
                              MUYU_GPR_OWNER verify, void *owner, uint64_t generation, uint32_t lastToken);
MUYU_GPR_RESULT MuyuGprStart(MUYU_GPR *session, MUYU_ROUTE route, const MUYU_GPR_BUFFER *buffer);
MUYU_GPR_RESULT MuyuGprSubmit(MUYU_GPR *session, MUYU_ROUTE route, uint32_t slot,
                              const uint8_t *pcm, uint32_t bytes, uint32_t *token);
MUYU_GPR_RESULT MuyuGprReceive(MUYU_GPR *session, MUYU_GPR_PERIOD *period, uint8_t *capture, uint32_t capacity);
MUYU_GPR_RESULT MuyuGprStop(MUYU_GPR *session, MUYU_ROUTE route);
MUYU_GPR_RESULT MuyuGprAbort(MUYU_GPR *session);
MUYU_GPR_RESULT MuyuGprDetach(MUYU_GPR *session);

#if defined(_KERNEL_MODE) || defined(MUYU_GPR_TEST)
uint32_t MuyuGprWdfIoctl(void *target, uint32_t code, void *input, uint32_t sent,
                        void *output, uint32_t capacity, uint32_t *received, uint32_t timeoutMs);
#endif

#ifdef __cplusplus
}
#endif
