#pragma once

#include <Uefi.h>

typedef EFI_STATUS (EFIAPI *MUYU_POWER_READ32)(IN VOID *Context, IN UINT32 Address, OUT UINT32 *Value);

EFI_STATUS MuyuPowerProbe (IN CONST CHAR16 *Phase);
EFI_STATUS MuyuPowerVerify (IN MUYU_POWER_READ32 ReadProtected32, IN VOID *Context OPTIONAL);
EFI_STATUS MuyuPowerAcquire (IN MUYU_POWER_READ32 ReadProtected32, IN VOID *Context OPTIONAL, IN BOOLEAN WlanPinOwned);
EFI_STATUS MuyuPowerCheck (VOID);
EFI_STATUS MuyuPowerRelease (VOID);
