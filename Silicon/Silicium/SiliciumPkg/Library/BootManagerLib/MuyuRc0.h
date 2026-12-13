#pragma once

#include <Uefi.h>

BOOLEAN
MuyuRc0BcmReady (
  VOID
  );

EFI_STATUS
MuyuRc0CestaResources (
  OUT UINT32 *Matched,
  OUT UINT32 *L2B,
  OUT UINT32 *L4B
  );

VOID
MuyuRc0Discover (
  IN EFI_GUID *CmdDbGuid
  );
