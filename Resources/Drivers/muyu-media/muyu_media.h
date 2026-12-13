#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MuyuSpeakers,
    MuyuWiredHeadphones,
    MuyuInternalDec2,
    MuyuHeadsetDec0,
    MuyuInternalDec5,
    MuyuUsbHeadset,
    MuyuUcmStereo
} MUYU_ROUTE;

typedef enum {
    MuyuDeviceOpen,
    MuyuDeviceConfig,
    MuyuStreamOpen,
    MuyuStreamConfig,
    MuyuPlaybackBufferConfig,
    MuyuPrepareDevice,
    MuyuPrepareStream,
    MuyuStartDevice,
    MuyuStartStream
} MUYU_COMMAND;

typedef enum {
    MuyuGraphClosed,
    MuyuGraphDeviceOpen,
    MuyuGraphStreamOpen,
    MuyuGraphDeviceStarted,
    MuyuGraphStreamStarted
} MUYU_GRAPH_STAGE;

typedef enum {
    MuyuRingIdle,
    MuyuRingMapping,
    MuyuRingMapped,
    MuyuRingUnmapping
} MUYU_RING_STAGE;

typedef struct {
    uint64_t dspAddress;
    MUYU_ROUTE route;
    MUYU_RING_STAGE stage;
    uint32_t port, lastToken, handle, periodBytes;
    uint32_t pending[8];
} MUYU_AUDIO_RING;

typedef struct {
    uint32_t slot, dataBytes;
} MUYU_AUDIO_COMPLETION;

typedef struct {
    uint8_t channel, address, resetPin, irqPin;
    const uint8_t *registerPairs;
    uint32_t pairCount;
    const uint8_t *monitor;
    uint32_t monitorBytes;
} MUYU_AMP;

typedef struct {
    uint8_t slavePort, slaveTag, slaveMask;
    uint8_t masterTag, masterPort, masterMask;
} MUYU_SWR_CHANNEL;

typedef enum {
    MuyuIC11,
    MuyuI2C8,
    MuyuCci0Master1
} MUYU_MEDIA_BUS;

typedef struct {
    uint8_t selector[2];
    uint8_t selectorBytes;
    uint16_t expectedId;
} MUYU_ID_READ;

typedef enum {
    MuyuS5kjn1,
    MuyuOv32d40
} MUYU_SENSOR;

typedef struct {
    MUYU_SENSOR sensor;
    uint16_t width, height;
} MUYU_MODE;

typedef struct {
    uint16_t address, value, bits, minDelayUs, maxDelayUs;
} MUYU_CCI_ENTRY;

typedef struct {
    const MUYU_CCI_ENTRY *entries;
    uint32_t count;
} MUYU_SEQUENCE;

typedef struct {
    uint16_t frameMin, exposureMin, exposureMargin, exposureDefault;
    uint16_t gainMin, gainMax, gainDefault;
} MUYU_CONTROL_LIMITS;

typedef struct {
    uint16_t address, bits;
} MUYU_CONTROL_REGISTER;

typedef struct {
    MUYU_MODE mode;
    MUYU_MEDIA_BUS bus;
    uint8_t address, phy, mclk, resetPin;
    uint32_t clockHz, linkHz;
    MUYU_SEQUENCE prepare, init, format, streamOn, streamOff;
    MUYU_CONTROL_LIMITS limits;
    MUYU_CONTROL_REGISTER frame, exposure, gain;
} MUYU_CAMERA_PLAN;

typedef struct {
    uint8_t data[5], length;
} MUYU_CCI_TRANSFER;

const MUYU_AMP *MuyuAmplifier(uint8_t address, uint16_t chipId);
const MUYU_SWR_CHANNEL *MuyuWcdChannel(uint32_t idHigh, uint32_t idLow, uint8_t slaveTag);
uint32_t MuyuAudioPacket(MUYU_ROUTE route, MUYU_COMMAND command, uint32_t port, uint32_t token,
                         uint8_t *output, uint32_t capacity);
int MuyuAudioAccepted(const uint8_t *reply, uint32_t length, const uint8_t *request, uint32_t sent);
uint32_t MuyuAudioCleanupPacket(MUYU_ROUTE route, MUYU_GRAPH_STAGE acknowledged, uint32_t step,
                                uint32_t port, uint32_t token, uint8_t *output, uint32_t capacity);
uint32_t MuyuAudioRingMap(MUYU_AUDIO_RING *ring, MUYU_ROUTE route, uint32_t port, uint32_t token,
                          uint64_t dspAddress, uint32_t grantedBytes, uint8_t *output, uint32_t capacity);
uint32_t MuyuAudioRingSubmit(MUYU_AUDIO_RING *ring, MUYU_GRAPH_STAGE graph, uint32_t slot,
                             uint32_t token, uint8_t *output, uint32_t capacity);
uint32_t MuyuAudioRingUnmap(MUYU_AUDIO_RING *ring, MUYU_GRAPH_STAGE graph, uint32_t token,
                            uint8_t *output, uint32_t capacity);
int MuyuAudioRingReply(MUYU_AUDIO_RING *ring, const uint8_t *reply, uint32_t length,
                       MUYU_AUDIO_COMPLETION *completion);
const MUYU_ID_READ *MuyuIdentity(MUYU_MEDIA_BUS bus, uint8_t address);
int MuyuCheckIdentity(MUYU_MEDIA_BUS bus, uint8_t address, const uint8_t *response, size_t bytes);
const MUYU_CAMERA_PLAN *MuyuCameraPlan(MUYU_MEDIA_BUS bus, uint8_t address, uint16_t chipId,
                                       uint32_t clockHz, uint32_t width, uint32_t height);
int MuyuCameraSupplyMatch(MUYU_SENSOR sensor, const uint32_t *ldoMicrovolts, size_t count);
int MuyuCameraControls(const MUYU_CAMERA_PLAN *plan, uint32_t frameLines, uint32_t exposureLines,
                       uint32_t gain, MUYU_CCI_TRANSFER *commands, size_t capacity);
int MuyuPreview(MUYU_SENSOR sensor, uint32_t width, uint32_t height, const uint8_t *raw,
                size_t rawBytes, size_t stride, uint8_t *nv12, size_t capacity);

#if defined(_KERNEL_MODE) && defined(KMDF_VERSION_MAJOR)
#include <ntddk.h>
#include <wdf.h>
NTSTATUS MuyuReadSpbIdentity(WDFIOTARGET target, MUYU_MEDIA_BUS bus, uint8_t address, uint16_t *chipId);
#endif

#ifdef __cplusplus
}
#endif
