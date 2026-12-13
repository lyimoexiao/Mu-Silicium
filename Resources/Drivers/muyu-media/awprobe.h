#pragma once

#include "muyu_media.h"
#include "awid.h"

typedef struct {
    LARGE_INTEGER id;
    ULONG_PTR size;
    UCHAR properties[40];
} MUYU_AW_CONNECTION;

NTSTATUS MuyuAwConnections(const MUYU_AW_CONNECTION *connections, ULONG count, LARGE_INTEGER *ordered);
void MuyuAwInitReport(MUYU_AW_REPORT *report);
NTSTATUS MuyuAwProbe(WDFIOTARGET *targets, MUYU_AW_REPORT *report);
NTSTATUS MuyuAwStatus(NTSTATUS status);
