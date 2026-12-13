#pragma once

#include <PiDxe.h>

EFI_STATUS MuyuQupInspect (VOID);
EFI_STATUS MuyuQupAcquire (IN UINT32 Bus, IN BOOLEAN ExclusiveEngine, IN BOOLEAN ClockSerialized);
EFI_STATUS MuyuQupRelease (IN UINT32 Bus, IN BOOLEAN ClockSerialized);
