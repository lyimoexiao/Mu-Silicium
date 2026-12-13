#include <Uefi.h>
#include <Library/PciLib.h>
#include "../../Include/Library/MuyuPciCoreLib.h"

STATIC
UINT32
Read (
  IN UINTN Address,
  IN UINT8 Width
  )
{
  UINT32 Value = MAX_UINT32;

  if (Address > 0x0FFFFFFF) {
    return MAX_UINT32;
  }
  if (EFI_ERROR (MuyuPciCoreConfigRead ((UINT32)Address, Width, &Value))) {
    return MAX_UINT32;
  }
  return Value;
}

STATIC
UINT32
Write (
  IN UINTN  Address,
  IN UINT8  Width,
  IN UINT32 Value
  )
{
  if (Address <= 0x0FFFFFFF) {
    MuyuPciCoreConfigWrite ((UINT32)Address, Width, Value);
  }
  return Value;
}

RETURN_STATUS
EFIAPI
PciRegisterForRuntimeAccess (
  IN UINTN Address
  )
{
  return RETURN_UNSUPPORTED;
}

UINT8
EFIAPI
PciRead8 (
  IN UINTN Address
  )
{
  return (UINT8)Read (Address, 1);
}

UINT8
EFIAPI
PciWrite8 (
  IN UINTN Address,
  IN UINT8 Value
  )
{
  return (UINT8)Write (Address, 1, Value);
}

UINT16
EFIAPI
PciRead16 (
  IN UINTN Address
  )
{
  return (UINT16)Read (Address, 2);
}

UINT16
EFIAPI
PciWrite16 (
  IN UINTN  Address,
  IN UINT16 Value
  )
{
  return (UINT16)Write (Address, 2, Value);
}

UINT32
EFIAPI
PciRead32 (
  IN UINTN Address
  )
{
  return Read (Address, 4);
}

UINT32
EFIAPI
PciWrite32 (
  IN UINTN  Address,
  IN UINT32 Value
  )
{
  return Write (Address, 4, Value);
}
