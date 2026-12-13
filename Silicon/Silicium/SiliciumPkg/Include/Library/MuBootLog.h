/**
  Copyright (c) 2026 Project Silicium

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef MU_BOOT_LOG_H_
#define MU_BOOT_LOG_H_

#include <Uefi.h>

EFI_STATUS
EFIAPI
MuBootLogWrite (
  IN CONST CHAR16 *Message
  );

EFI_STATUS
EFIAPI
MuBootLogSaveIort (
  VOID
  );

EFI_STATUS
EFIAPI
MuBootLogTakePdcRequest (
  VOID
  );

#endif
