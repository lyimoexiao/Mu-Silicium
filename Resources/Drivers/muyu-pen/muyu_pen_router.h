#ifndef MUYU_PEN_ROUTER_H
#define MUYU_PEN_ROUTER_H

#include "muyu_pen.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MUYU_PEN_PREFIX_BYTES 2u
#define MUYU_PEN_WIRE_BYTES (MUYU_PEN_PREFIX_BYTES + MUYU_PEN_EVENT_BYTES)
#define MUYU_PEN_HEADER_OFFSET 256u
#define MUYU_PEN_SUBTYPE_OFFSET (MUYU_PEN_HEADER_OFFSET + 56u)
#define MUYU_PEN_PACKET_OFFSET (MUYU_PEN_HEADER_OFFSET + 64u)
#define MUYU_SUBTYPE_TOUCH 0x03u
#define MUYU_SUBTYPE_PEN 0x1du

typedef enum {
    MUYU_SOURCE_EVENT = 1,
    MUYU_SOURCE_WIRE = 2
} MuyuPenSource;

typedef enum {
    MUYU_ROUTE_INVALID,
    MUYU_ROUTE_TOUCH,
    MUYU_ROUTE_PEN,
    MUYU_ROUTE_OTHER,
    MUYU_ROUTE_BYPASS
} MuyuPenRoute;

typedef struct {
    MuyuPenRoute route;
    MuyuPenResult result;
    const uint8_t *touch;
    MuyuPenReport report;
} MuyuPenRead;

MuyuPenResult MuyuPenCheckFrame(const uint8_t *frame, unsigned length);
MuyuPenRead MuyuPenRouteFrame(MuyuPenSource source, const uint8_t *bytes, unsigned length,
                              MuyuPenState *pen, uint64_t nowUs);

#ifdef __cplusplus
}
#endif
#endif
