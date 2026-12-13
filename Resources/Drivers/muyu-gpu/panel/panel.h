#pragma once
#define DXGKDDI_INTERFACE_VERSION DXGKDDI_INTERFACE_VERSION_WIN8
#include <ntifs.h>
#include <dispmprt.h>
#include <d3dkmddi.h>

enum { WidthPx = 3200, HeightPx = 2136, PitchBytes = 12800, FrameBytes = PitchBytes * HeightPx };
_Static_assert(FrameBytes == 0x1a13000 && WidthPx * 4 == PitchBytes, "unexpected GOP layout");

typedef struct {
    DXGKRNL_INTERFACE dx;
    DXGK_DISPLAY_INFORMATION post;
    PUCHAR frame;
    HANDLE key;
    UCHAR evidence[76];
    BOOLEAN postFromFirmware;
    EX_RUNDOWN_REF access;
    volatile LONG committed;
    volatile LONG visible;
    volatile LONG powered;
    volatile LONG first;
    volatile LONG system;
    volatile LONG presents;
} PANEL;

void Report(PANEL *panel, PCWSTR name, ULONG value);
DXGKDDI_ISSUPPORTEDVIDPN Supported;
DXGKDDI_ENUMVIDPNCOFUNCMODALITY Enumerate;
DXGKDDI_COMMITVIDPN Commit;
DXGKDDI_UPDATEACTIVEVIDPNPRESENTPATH Update;
DXGKDDI_RECOMMENDMONITORMODES PanelMonitor;
