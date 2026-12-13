#ifndef MUYU_PEN_H
#define MUYU_PEN_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MUYU_PEN_FRAME_BYTES 5432u
#define MUYU_PEN_EVENT_BYTES 5433u
#define MUYU_PEN_SPI_BYTES MUYU_PEN_EVENT_BYTES
#define MUYU_PEN_BLE_BYTES 15u
#define MUYU_PEN_REPORT_BYTES 12u
#define MUYU_PEN_REPORT_ID 0x0bu
#define MUYU_PEN_IN_RANGE 0x20u
#define MUYU_PEN_TIP 0x01u
#define MUYU_PEN_BARREL 0x02u
#define MUYU_PEN_FIFO 10u
#define MUYU_PEN_PANEL_US 50000u
#define MUYU_PEN_PRESSURE_US 40000u
#define MUYU_PEN_LEAD_US 8000u

typedef enum {
    MUYU_PEN_TIANMA = 1,
    MUYU_PEN_CSOT = 2
} MuyuPenPanel;

typedef enum {
    MUYU_PEN_M80P = 0x4d80,
    MUYU_PEN_P81C = 0x5081
} MuyuPenModel;

typedef enum {
    MUYU_PEN_ARGUMENT = -5,
    MUYU_PEN_TIME = -4,
    MUYU_PEN_CHECKSUM = -3,
    MUYU_PEN_HEADER = -2,
    MUYU_PEN_LENGTH = -1,
    MUYU_PEN_NONE = 0,
    MUYU_PEN_OK = 1
} MuyuPenResult;

typedef struct {
    uint16_t portraitX, portraitY;
    int16_t tiltX, tiltY;
    uint16_t marker, number, dropped;
    uint8_t hover, present, ring, slice;
    int32_t signalX, signalY;
} MuyuPenSample;

typedef struct {
    uint64_t timeUs;
    uint16_t raw;
} MuyuPenPressure;

typedef struct {
    MuyuPenPanel panel;
    MuyuPenModel model;
    MuyuPenSample sample;
    uint64_t frameUs, bleUs, clockUs;
    MuyuPenPressure pending[MUYU_PEN_FIFO], current;
    unsigned head, count;
    uint8_t tip, barrel;
} MuyuPenState;

typedef struct {
    uint8_t bytes[MUYU_PEN_REPORT_BYTES];
} MuyuPenReport;

extern const uint8_t MuyuPenHidDescriptor[];
extern const unsigned MuyuPenHidDescriptorSize;

MuyuPenResult MuyuPenInit(MuyuPenState *state, MuyuPenPanel panel, MuyuPenModel model);
MuyuPenResult MuyuPenDecode(const MuyuPenState *state, const uint8_t *frame,
                           unsigned length, MuyuPenSample *sample);
MuyuPenResult MuyuPenBle(MuyuPenState *state, const uint8_t *report,
                        unsigned length, uint64_t nowUs);
MuyuPenResult MuyuPenFrame(MuyuPenState *state, const uint8_t *frame, unsigned length,
                          uint64_t nowUs, int barrel, MuyuPenReport *out);
MuyuPenResult MuyuPenPoll(MuyuPenState *state, uint64_t nowUs, MuyuPenReport *out);
MuyuPenResult MuyuPenDisconnect(MuyuPenState *state, MuyuPenReport *out);

#ifdef __cplusplus
}
#endif
#endif
