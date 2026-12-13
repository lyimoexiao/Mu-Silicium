#include "muyu_pen.h"

const uint8_t MuyuPenHidDescriptor[] = {
    0x05,0x0d, 0x09,0x02, 0xa1,0x01, 0x85,MUYU_PEN_REPORT_ID, 0x09,0x20, 0xa1,0x00,
    0x15,0x00, 0x25,0x01, 0x35,0x00, 0x45,0x00, 0x55,0x00, 0x65,0x00,
    0x75,0x01, 0x95,0x02, 0x09,0x42, 0x09,0x44, 0x81,0x02,
    0x95,0x03, 0x81,0x03, 0x95,0x01, 0x09,0x32, 0x81,0x02, 0x95,0x02, 0x81,0x03,
    0x05,0x01, 0x75,0x10, 0x95,0x01, 0x55,0x0e, 0x65,0x11,
    0x09,0x30, 0x26,0xff,0x7c, 0x46,0x56,0x09, 0x81,0x02,
    0x09,0x31, 0x26,0x6f,0x53, 0x46,0x5e,0x06, 0x81,0x02,
    0x05,0x0d, 0x55,0x00, 0x65,0x00, 0x45,0x00,
    0x09,0x30, 0x26,0xff,0x3f, 0x81,0x02,
    0x55,0x0e, 0x65,0x14, 0x16,0x90,0xe8, 0x26,0x70,0x17,
    0x36,0x90,0xe8, 0x46,0x70,0x17, 0x95,0x02, 0x09,0x3d, 0x09,0x3e, 0x81,0x02,
    0xc0,0xc0
};

const unsigned MuyuPenHidDescriptorSize = sizeof(MuyuPenHidDescriptor);

static unsigned pressureLimit(MuyuPenModel model)
{
    return model == MUYU_PEN_M80P ? 8191u : model == MUYU_PEN_P81C ? 16383u : 0u;
}

static void clearPressure(MuyuPenState *state)
{
    state->head = 0;
    state->count = 0;
    state->current.raw = 0;
    state->current.timeUs = 0;
}

MuyuPenResult MuyuPenInit(MuyuPenState *state, MuyuPenPanel panel, MuyuPenModel model)
{
    if (!state)
        return MUYU_PEN_ARGUMENT;
    MuyuPenState empty = {0};
    *state = empty;
    if (!pressureLimit(model) || (panel != MUYU_PEN_CSOT && panel != MUYU_PEN_TIANMA))
        return MUYU_PEN_ARGUMENT;
    state->panel = panel;
    state->model = model;
    return MUYU_PEN_OK;
}

MuyuPenResult MuyuPenBle(MuyuPenState *state, const uint8_t *report,
                        unsigned length, uint64_t nowUs)
{
    if (!state || !report || !pressureLimit(state->model))
        return MUYU_PEN_ARGUMENT;
    if (!length)
        return MUYU_PEN_LENGTH;
    if (report[0] != 5)
        return MUYU_PEN_NONE;
    if (length != MUYU_PEN_BLE_BYTES)
        return MUYU_PEN_LENGTH;
    if (nowUs <= state->bleUs || nowUs < state->clockUs)
        return MUYU_PEN_TIME;
    unsigned raw = report[1] | ((unsigned)report[2] << 8);
    if (raw > pressureLimit(state->model))
        return MUYU_PEN_ARGUMENT;
    state->clockUs = state->bleUs = nowUs;
    if (!raw) {
        clearPressure(state);
        return MUYU_PEN_OK;
    }
    if (state->count == MUYU_PEN_FIFO) {
        state->head = (state->head + 1) % MUYU_PEN_FIFO;
        --state->count;
    }
    unsigned slot = (state->head + state->count) % MUYU_PEN_FIFO;
    state->pending[slot].timeUs = nowUs;
    state->pending[slot].raw = (uint16_t)raw;
    ++state->count;
    return MUYU_PEN_OK;
}

static uint16_t takePressure(MuyuPenState *state, uint64_t nowUs)
{
    unsigned expiry = state->tip ? MUYU_PEN_PRESSURE_US : MUYU_PEN_LEAD_US;
    while (state->count) {
        state->current = state->pending[state->head];
        state->head = (state->head + 1) % MUYU_PEN_FIFO;
        --state->count;
        if (nowUs - state->current.timeUs <= expiry)
            break;
    }
    if (!state->current.raw || nowUs - state->current.timeUs > expiry) {
        clearPressure(state);
        return 0;
    }
    unsigned maximum = pressureLimit(state->model);
    return (uint16_t)((state->current.raw * 16383u + maximum / 2) / maximum);
}

static void put16(uint8_t *dest, uint16_t value)
{
    dest[0] = (uint8_t)value;
    dest[1] = (uint8_t)(value >> 8);
}

static void encode(MuyuPenState *state, uint16_t pressure, int inRange, MuyuPenReport *out)
{
    const MuyuPenSample *sample = &state->sample;
    uint8_t *report = out->bytes;
    state->tip = pressure != 0;
    report[0] = MUYU_PEN_REPORT_ID;
    report[1] = inRange ? (uint8_t)(MUYU_PEN_IN_RANGE | (state->barrel ? MUYU_PEN_BARREL : 0) |
                                   (pressure ? MUYU_PEN_TIP : 0)) : 0;
    put16(report + 2, sample->portraitY);
    put16(report + 4, (uint16_t)(21359 - sample->portraitX));
    put16(report + 6, pressure);
    put16(report + 8, inRange ? (uint16_t)sample->tiltY : 0);
    put16(report + 10, inRange ? (uint16_t)-sample->tiltX : 0);
}

static MuyuPenResult leaveRange(MuyuPenState *state, MuyuPenReport *out)
{
    clearPressure(state);
    if (!state->sample.present)
        return MUYU_PEN_NONE;
    encode(state, 0, 0, out);
    state->sample.present = 0;
    state->barrel = 0;
    return MUYU_PEN_OK;
}

MuyuPenResult MuyuPenDisconnect(MuyuPenState *state, MuyuPenReport *out)
{
    if (!state || !out)
        return MUYU_PEN_ARGUMENT;
    MuyuPenResult result = leaveRange(state, out);
    MuyuPenState empty = {0};
    *state = empty;
    return result;
}

MuyuPenResult MuyuPenPoll(MuyuPenState *state, uint64_t nowUs, MuyuPenReport *out)
{
    if (!state || !out || !pressureLimit(state->model))
        return MUYU_PEN_ARGUMENT;
    if (!nowUs || nowUs < state->clockUs)
        return MUYU_PEN_TIME;
    state->clockUs = nowUs;
    if (!state->sample.present)
        return MUYU_PEN_NONE;
    if (nowUs - state->frameUs > MUYU_PEN_PANEL_US)
        return leaveRange(state, out);
    if (state->tip && (!state->current.raw || nowUs - state->current.timeUs > MUYU_PEN_PRESSURE_US)) {
        state->current.raw = 0;
        encode(state, 0, 1, out);
        return MUYU_PEN_OK;
    }
    return MUYU_PEN_NONE;
}

MuyuPenResult MuyuPenFrame(MuyuPenState *state, const uint8_t *frame, unsigned length,
                          uint64_t nowUs, int barrel, MuyuPenReport *out)
{
    if (!state || !out)
        return MUYU_PEN_ARGUMENT;
    if (nowUs <= state->frameUs || nowUs < state->clockUs)
        return MUYU_PEN_TIME;
    MuyuPenSample sample;
    MuyuPenResult result = MuyuPenDecode(state, frame, length, &sample);
    if (result != MUYU_PEN_OK)
        return result;
    int timedOut = state->sample.present && nowUs - state->frameUs > MUYU_PEN_PANEL_US;
    state->clockUs = state->frameUs = nowUs;
    if (!sample.present || timedOut)
        return leaveRange(state, out);
    state->sample = sample;
    state->barrel = barrel != 0;
    uint16_t pressure = 0;
    if (sample.hover)
        clearPressure(state);
    else if (!state->tip || state->current.raw)
        pressure = takePressure(state, nowUs);
    encode(state, pressure, 1, out);
    return MUYU_PEN_OK;
}
