#include "muyu_pen_router.h"

_Static_assert(MUYU_PEN_HEADER_OFFSET + 20u + 4u * 0x509u == MUYU_PEN_FRAME_BYTES, "THP size");
_Static_assert(MUYU_PEN_EVENT_BYTES == MUYU_PEN_FRAME_BYTES + 1u, "EventBuffer size");
_Static_assert(MUYU_PEN_PACKET_OFFSET + 60u * 40u * 2u <= MUYU_PEN_HEADER_OFFSET + 20u + 4u * 0x4bfu,
               "touch matrix must fit in either checksum span");

MuyuPenRead MuyuPenRouteFrame(MuyuPenSource source, const uint8_t *bytes, unsigned length,
                              MuyuPenState *pen, uint64_t nowUs)
{
    MuyuPenRead read = {0};
    if (!bytes || (source != MUYU_SOURCE_EVENT && source != MUYU_SOURCE_WIRE)) {
        read.result = MUYU_PEN_ARGUMENT;
        return read;
    }
    unsigned prefix = source == MUYU_SOURCE_WIRE ? MUYU_PEN_PREFIX_BYTES : 0u;
    if (length != prefix + MUYU_PEN_EVENT_BYTES) {
        read.result = MUYU_PEN_LENGTH;
        return read;
    }
    const uint8_t *frame = bytes + prefix;
    uint8_t subtype = frame[MUYU_PEN_SUBTYPE_OFFSET];
    if (subtype == MUYU_SUBTYPE_PEN && pen) {
        read.result = MuyuPenFrame(pen, frame, MUYU_PEN_EVENT_BYTES, nowUs, 0, &read.report);
        if (read.result == MUYU_PEN_TIME || read.result == MUYU_PEN_ARGUMENT) {
            MuyuPenResult checked = MuyuPenCheckFrame(frame, MUYU_PEN_EVENT_BYTES);
            if (checked != MUYU_PEN_OK)
                read.result = checked;
        }
    } else {
        read.result = MuyuPenCheckFrame(frame, MUYU_PEN_EVENT_BYTES);
        if (read.result == MUYU_PEN_OK)
            read.result = MUYU_PEN_NONE;
    }
    if (read.result == MUYU_PEN_HEADER)
        return read;
    if (subtype == MUYU_SUBTYPE_PEN) {
        read.route = MUYU_ROUTE_PEN;
    } else if (subtype != MUYU_SUBTYPE_TOUCH) {
        read.route = MUYU_ROUTE_OTHER;
    } else if (read.result == MUYU_PEN_NONE) {
        read.route = MUYU_ROUTE_TOUCH;
        read.touch = frame;
    }
    return read;
}
