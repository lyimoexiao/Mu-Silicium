#include "muyu_media.h"
#include "muyu_generated.h"
#include "uke_audio_ar_proto.c"

_Static_assert(MUYU_SPEAKER_MODULE == UKE_AR_MOD_TDM_SINK, "TDM module mismatch");
_Static_assert(MUYU_DEC2_MODULE == UKE_AR_MOD_CODEC_DMA_SRC && MUYU_DEC0_MODULE == MUYU_DEC2_MODULE,
               "Microphone module mismatch");
_Static_assert((int)MuyuGraphClosed == (int)UkeGraphClosed &&
               (int)MuyuGraphDeviceOpen == (int)UkeGraphDeviceOpen &&
               (int)MuyuGraphStreamOpen == (int)UkeGraphStreamOpen &&
               (int)MuyuGraphDeviceStarted == (int)UkeGraphDeviceStarted &&
               (int)MuyuGraphStreamStarted == (int)UkeGraphStreamStarted, "AudioReach state mismatch");

static int Subgraphs(MUYU_ROUTE route, uint32_t *device, uint32_t *stream)
{
    if (route == MuyuSpeakers || route == MuyuWiredHeadphones) {
        *device = UKE_AR_SG_SPK_DEVICE;
        *stream = UKE_AR_SG_SPK_STREAM;
        return 1;
    }
    if (route == MuyuInternalDec2 || route == MuyuHeadsetDec0 || route == MuyuUcmStereo) {
        *device = UKE_AR_SG_MIC_DEVICE;
        *stream = UKE_AR_SG_MIC_STREAM;
        return 1;
    }
    return 0;
}

const MUYU_AMP *MuyuAmplifier(uint8_t address, uint16_t chipId)
{
    const MUYU_ID_READ *id = MuyuIdentity(MuyuIC11, address);
    if (!id || chipId != id->expectedId)
        return NULL;
    return &Amps[address - 0x34];
}

const MUYU_SWR_CHANNEL *MuyuWcdChannel(uint32_t idHigh, uint32_t idLow, uint8_t slaveTag)
{
    if (idHigh != 0x0E || (idLow != MUYU_RX_ID && idLow != MUYU_TX_ID))
        return NULL;
    const MUYU_SWR_CHANNEL *channels = idLow == MUYU_RX_ID ? WcdRX : WcdTX;
    size_t count = (idLow == MUYU_RX_ID ? sizeof(WcdRX) : sizeof(WcdTX)) / sizeof(*channels);
    for (size_t index = 0; index < count; ++index)
        if (channels[index].slaveTag == slaveTag)
            return &channels[index];
    return NULL;
}

static uint32_t HeadphoneConfig(uint8_t *output, uint32_t capacity, uint32_t port, uint32_t token)
{
    static const uint32_t dma[] = MUYU_HEADPHONES_CONFIG;
    AR_WR writer;
    BeginGpr(&writer, output, capacity, port, UKE_AR_APM_IID, token, UKE_AR_OP_SET_CFG);
    uint32_t command = CmdStart(&writer);
    uint32_t param = ParamStart(&writer, UKE_AR_IID_SPK_TDM, AR_PARAM_HW_EP_MF);
    Wr32(&writer, 48000);
    Wr16(&writer, 16);
    Wr16(&writer, 2);
    Wr32(&writer, 1);
    ParamEnd(&writer, param);
    param = ParamStart(&writer, UKE_AR_IID_SPK_TDM, AR_PARAM_FS_FACTOR);
    Wr32(&writer, 1);
    ParamEnd(&writer, param);
    param = ParamStart(&writer, UKE_AR_IID_SPK_TDM, AR_PARAM_CODEC_DMA);
    for (size_t index = 0; index < sizeof(dma) / sizeof(dma[0]); ++index)
        Wr32(&writer, dma[index]);
    ParamEnd(&writer, param);
    CmdEnd(&writer, command);
    return EndGpr(&writer);
}

static uint32_t PlaybackFormat(uint8_t *output, uint32_t capacity, uint32_t port, uint32_t token,
                               uint16_t bits, uint16_t channels)
{
    AR_WR writer;
    BeginGpr(&writer, output, capacity, port, UKE_AR_IID_SPK_SHMEM, token, UKE_AR_OP_SET_CFG);
    uint32_t command = CmdStart(&writer);
    uint32_t param = ParamStart(&writer, UKE_AR_IID_SPK_SHMEM, AR_PARAM_MEDIA_FMT);
    Wr32(&writer, 1);
    Wr32(&writer, AR_MEDIA_PCM);
    Wr32(&writer, 16U + channels);
    Wr32(&writer, 48000);
    Wr16(&writer, bits);
    Wr8(&writer, 1);
    Wr8(&writer, 1);
    Wr16(&writer, bits);
    Wr16(&writer, bits - 1U);
    Wr16(&writer, 1);
    Wr16(&writer, channels);
    for (unsigned channel = 1; channel <= channels; ++channel)
        Wr8(&writer, channel);
    ParamEnd(&writer, param);
    CmdEnd(&writer, command);
    return EndGpr(&writer);
}

uint32_t MuyuAudioPacket(MUYU_ROUTE route, MUYU_COMMAND command, uint32_t port, uint32_t token,
                         uint8_t *output, uint32_t capacity)
{
    static const AR_MOD_DEF headphone = {MUYU_HEADPHONES_MODULE, UKE_AR_IID_SPK_TDM, 1, 0};
    static const uint32_t dec2[] = MUYU_DEC2_CONFIG;
    static const uint32_t dec0[] = MUYU_DEC0_CONFIG;
    static const uint32_t stereo[] = MUYU_STEREO_CONFIG;
    uint32_t device, stream;
    if (!output || !port || !token || !capacity || !Subgraphs(route, &device, &stream))
        return 0;
    if (command >= MuyuPrepareDevice && command <= MuyuStartStream) {
        uint32_t opcode = command < MuyuStartDevice ? UKE_AR_OP_GRAPH_PREPARE : UKE_AR_OP_GRAPH_START;
        uint32_t graph = command == MuyuPrepareDevice || command == MuyuStartDevice ? device : stream;
        return UkeArGraphCmd(output, capacity, port, token, opcode, graph);
    }
    if (device == UKE_AR_SG_MIC_DEVICE) {
        uint16_t captureChannels = route == MuyuUcmStereo ? 2 : 1;
        uint32_t mask = route == MuyuUcmStereo ? stereo[2] : route == MuyuInternalDec2 ? dec2[2] : dec0[2];
        switch (command) {
        case MuyuDeviceOpen:
            return UkeArOpenMicDevice(output, capacity, port, token);
        case MuyuDeviceConfig:
            return UkeArConfigMicDevice(output, capacity, port, token, 48000, 16, captureChannels, mask);
        case MuyuStreamOpen:
            return UkeArOpenCaptureStream(output, capacity, port, token);
        case MuyuStreamConfig:
            return UkeArConfigCaptureStream(output, capacity, port, token, 48000, 16, captureChannels);
        default:
            return 0;
        }
    }
    uint16_t bits = route == MuyuSpeakers ? 32 : 16;
    uint16_t channels = route == MuyuSpeakers ? 4 : 2;
    switch (command) {
    case MuyuDeviceOpen:
        if (route == MuyuSpeakers)
            return UkeArOpenSpeakerDevice(output, capacity, port, token);
        return BuildGraphOpen(output, capacity, port, token, UKE_AR_SG_SPK_DEVICE, 2, 1, 1,
                              UKE_AR_CONT_SPK_DEVICE, 4, 8192, &headphone, 1, NULL, 0);
    case MuyuDeviceConfig:
        if (route == MuyuWiredHeadphones)
            return HeadphoneConfig(output, capacity, port, token);
        return UkeArConfigSpeakerDevice(output, capacity, port, token, 48000, bits, channels);
    case MuyuStreamOpen:
        return UkeArOpenPlaybackStream(output, capacity, port, token);
    case MuyuStreamConfig:
        return UkeArConfigPlaybackStream(output, capacity, port, token, 48000, bits, channels);
    case MuyuPlaybackBufferConfig:
        return PlaybackFormat(output, capacity, port, token, bits, channels);
    default:
        return 0;
    }
}

int MuyuAudioAccepted(const uint8_t *reply, uint32_t length, const uint8_t *request, uint32_t sent)
{
    UKE_AR_ANSWER answer;
    if (!request || !reply || length != 32 || sent < 64 || sent > UKE_AR_MAX_PKT ||
        RdLe32(request + 36) != sent - 40 || !RdLe32(request + 8) ||
        RdLe32(request) != ((sent << 8) | 0x60U) || RdLe32(reply) != ((length << 8) | 0x60U) ||
        RdLe32(request + 4) != (GPR_DOMAIN_ADSP | GPR_DOMAIN_APPS << 8) ||
        RdLe32(reply + 4) != (GPR_DOMAIN_APPS | GPR_DOMAIN_ADSP << 8))
        return 0;
    uint32_t opcode = RdLe32(request + 20), destination = RdLe32(request + 12);
    if ((opcode < UKE_AR_OP_GRAPH_OPEN || opcode > UKE_AR_OP_GRAPH_CLOSE) && opcode != UKE_AR_OP_SET_CFG)
        return 0;
    if (destination != UKE_AR_APM_IID &&
        (destination != UKE_AR_IID_SPK_SHMEM || opcode != UKE_AR_OP_SET_CFG))
        return 0;
    return UkeArParseAnswer(reply, length, &answer) == 1 && !answer.Status && answer.Token &&
           answer.Token == RdLe32(request + 16) && UkeArReplyMatches(RdLe32(request + 20), &answer) &&
           answer.SrcPort == RdLe32(request + 12) && RdLe32(reply + 12) == RdLe32(request + 8);
}

uint32_t MuyuAudioCleanupPacket(MUYU_ROUTE route, MUYU_GRAPH_STAGE acknowledged, uint32_t step,
                                uint32_t port, uint32_t token, uint8_t *output, uint32_t capacity)
{
    UKE_AUDIO_GRAPH_CMD plan[UKE_AUDIO_GRAPH_STEPS];
    uint32_t device, stream;
    if (!output || !capacity || !port || !token || (unsigned)acknowledged > MuyuGraphStreamStarted ||
        !Subgraphs(route, &device, &stream))
        return 0;
    uint32_t count = UkeAudioGraphCleanupPlan((UKE_AUDIO_GRAPH_STAGE)acknowledged, device, stream, plan);
    if (step >= count)
        return 0;
    return UkeArGraphCmd(output, capacity, port, token, plan[step].Opcode, plan[step].Subgraph);
}

static uint32_t PeriodBytes(MUYU_ROUTE route)
{
    switch (route) {
    case MuyuSpeakers:
        return 480 * 4 * 4;
    case MuyuWiredHeadphones:
    case MuyuUcmStereo:
        return 480 * 2 * 2;
    case MuyuInternalDec2:
    case MuyuHeadsetDec0:
        return 480 * 2;
    default:
        return 0;
    }
}

_Static_assert(UKE_AUDIO_DMA_RING_CHUNKS == sizeof(((MUYU_AUDIO_RING *)0)->pending) / sizeof(uint32_t),
               "Unexpected AudioReach slot count");

uint32_t MuyuAudioRingMap(MUYU_AUDIO_RING *ring, MUYU_ROUTE route, uint32_t port, uint32_t token,
                          uint64_t dspAddress, uint32_t grantedBytes, uint8_t *output, uint32_t capacity)
{
    uint32_t period = PeriodBytes(route);
    uint32_t extent = (period * UKE_AUDIO_DMA_RING_CHUNKS + 4095U) & ~4095U;
    if (!ring || ring->stage != MuyuRingIdle || !period || !port || token <= ring->lastToken ||
        !dspAddress || (dspAddress & 4095U) || grantedBytes != extent || dspAddress > (UINT64_C(1) << 36) - extent ||
        !output)
        return 0;
    AR_WR writer;
    BeginGpr(&writer, output, capacity, port, UKE_AR_APM_IID, token, UKE_AR_OP_MEM_MAP);
    Wr16(&writer, 3);
    Wr16(&writer, 1);
    Wr32(&writer, 0);
    Wr32(&writer, (uint32_t)dspAddress);
    Wr32(&writer, (uint32_t)(dspAddress >> 32));
    Wr32(&writer, extent);
    uint32_t length = EndGpr(&writer);
    if (length) {
        ring->dspAddress = dspAddress;
        ring->port = port;
        ring->lastToken = token;
        ring->route = route;
        ring->periodBytes = period;
        ring->handle = 0;
        for (unsigned slot = 0; slot < UKE_AUDIO_DMA_RING_CHUNKS; ++slot)
            ring->pending[slot] = 0;
        ring->stage = MuyuRingMapping;
    }
    return length;
}

uint32_t MuyuAudioRingSubmit(MUYU_AUDIO_RING *ring, MUYU_GRAPH_STAGE graph, uint32_t slot,
                             uint32_t token, uint8_t *output, uint32_t capacity)
{
    if (!ring || !output || graph != MuyuGraphStreamStarted || ring->stage != MuyuRingMapped ||
        !ring->handle || slot >= UKE_AUDIO_DMA_RING_CHUNKS || ring->pending[slot] ||
        token <= ring->lastToken || !ring->periodBytes || ring->periodBytes != PeriodBytes(ring->route))
        return 0;
    uint64_t address = ring->dspAddress + ring->periodBytes * slot;
    uint32_t length;
    if (ring->route == MuyuSpeakers || ring->route == MuyuWiredHeadphones)
        length = UkeArWriteBuf(output, capacity, ring->port, token, address, ring->handle, ring->periodBytes);
    else
        length = UkeArReadBuf(output, capacity, ring->port, token, address, ring->handle, ring->periodBytes);
    if (length) {
        ring->pending[slot] = token;
        ring->lastToken = token;
    }
    return length;
}

uint32_t MuyuAudioRingUnmap(MUYU_AUDIO_RING *ring, MUYU_GRAPH_STAGE graph, uint32_t token,
                            uint8_t *output, uint32_t capacity)
{
    if (!ring || !output || graph != MuyuGraphClosed || ring->stage != MuyuRingMapped ||
        !ring->handle || token <= ring->lastToken)
        return 0;
    for (unsigned slot = 0; slot < UKE_AUDIO_DMA_RING_CHUNKS; ++slot)
        if (ring->pending[slot])
            return 0;
    AR_WR writer;
    BeginGpr(&writer, output, capacity, ring->port, UKE_AR_APM_IID, token, UKE_AR_OP_MEM_UNMAP);
    Wr32(&writer, ring->handle);
    uint32_t length = EndGpr(&writer);
    if (length) {
        ring->lastToken = token;
        ring->stage = MuyuRingUnmapping;
    }
    return length;
}

int MuyuAudioRingReply(MUYU_AUDIO_RING *ring, const uint8_t *reply, uint32_t length,
                       MUYU_AUDIO_COMPLETION *completion)
{
    UKE_AR_ANSWER answer;
    if (!ring || !reply || !completion || length < GPR_HDR_BYTES || length > UKE_AR_MAX_PKT ||
        RdLe32(reply) != ((length << 8) | 0x60U) ||
        RdLe32(reply + 4) != (GPR_DOMAIN_APPS | GPR_DOMAIN_ADSP << 8) ||
        RdLe32(reply + 12) != ring->port || UkeArParseAnswer(reply, length, &answer) <= 0 ||
        answer.Status || !answer.Token)
        return 0;
    if (ring->stage == MuyuRingMapping || ring->stage == MuyuRingUnmapping) {
        int mapping = ring->stage == MuyuRingMapping;
        uint32_t opcode = mapping ? UKE_AR_OP_MEM_MAP : UKE_AR_OP_MEM_UNMAP;
        if (answer.Token != ring->lastToken || answer.SrcPort != UKE_AR_APM_IID ||
            length != (mapping ? 28U : 32U) || !UkeArReplyMatches(opcode, &answer))
            return 0;
        ring->handle = mapping ? answer.Handle : 0;
        ring->stage = mapping ? MuyuRingMapped : MuyuRingIdle;
        completion->slot = UINT32_MAX;
        completion->dataBytes = 0;
        return 1;
    }
    if (ring->stage != MuyuRingMapped || !ring->handle || ring->handle != answer.Handle ||
        !ring->periodBytes || ring->periodBytes != PeriodBytes(ring->route) || answer.Address < ring->dspAddress)
        return 0;
    int playback = ring->route == MuyuSpeakers || ring->route == MuyuWiredHeadphones;
    if (playback) {
        if (length != 56 || answer.Opcode != UKE_AR_OP_WRITE_DONE || answer.SrcPort != UKE_AR_IID_SPK_SHMEM)
            return 0;
    } else if (length != 80 || answer.Opcode != UKE_AR_OP_READ_DONE || answer.SrcPort != UKE_AR_IID_MIC_SHMEM ||
               !answer.DataBytes || answer.DataBytes > ring->periodBytes ||
               answer.DataBytes % (ring->periodBytes / 480) || (RdLe32(reply + 52) & 0x7FFFFFFFU)) {
        return 0;
    }
    for (unsigned offsetBytes = playback ? 40 : 60; offsetBytes < length; offsetBytes += 4)
        if (RdLe32(reply + offsetBytes))
            return 0;
    uint64_t offset = answer.Address - ring->dspAddress;
    if (offset >= ring->periodBytes * UKE_AUDIO_DMA_RING_CHUNKS || offset % ring->periodBytes)
        return 0;
    uint32_t slot = (uint32_t)(offset / ring->periodBytes);
    if (ring->pending[slot] != answer.Token)
        return 0;
    ring->pending[slot] = 0;
    completion->slot = slot;
    completion->dataBytes = playback ? ring->periodBytes : answer.DataBytes;
    return 1;
}
