#ifndef MUYU_PEN_TOUCH_H
#define MUYU_PEN_TOUCH_H

#include "muyu_pen_router.h"

#if !defined(MUYU_THP) || MUYU_FRAME_BYTES != MUYU_PEN_EVENT_BYTES
#error Include after the muyu THP controller definitions
#endif

static inline NTSTATUS MuyuPenFilterRead(const FT5X_CONTROLLER_CONTEXT *controller, NTSTATUS status,
                                         MuyuPenState *pen, uint64_t nowUs, MuyuPenRead *read)
{
    if (!NT_SUCCESS(status)) {
        MuyuPenRead empty = {0};
        *read = empty;
        return status;
    }
    *read = MuyuPenRouteFrame(MUYU_SOURCE_EVENT, controller->EventBuffer, MUYU_FRAME_BYTES, pen, nowUs);
    if (read->route == MUYU_ROUTE_TOUCH)
        return status;
    if (read->route == MUYU_ROUTE_INVALID)
        return STATUS_DEVICE_PROTOCOL_ERROR;
    return STATUS_NO_DATA_DETECTED;
}

static inline NTSTATUS MuyuPenObserveRead(const FT5X_CONTROLLER_CONTEXT *controller, NTSTATUS status,
                                          MuyuPenRead *read)
{
    if (NT_SUCCESS(status) && controller->EventBuffer && !MuyuHasPenPacket(controller->EventBuffer)) {
        MuyuPenRead bypass = {0};
        bypass.route = MUYU_ROUTE_BYPASS;
        *read = bypass;
        return status;
    }
    return MuyuPenFilterRead(controller, status, NULL, 0, read);
}

#endif
