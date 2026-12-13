#include <PiDxe.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/MuBootLog.h>
#include <Library/PrintLib.h>

#include "BootManager.h"

STATIC
BOOLEAN
RadioMmioDescriptor (
  IN UINTN Address,
  IN UINTN Length,
  OUT EFI_GCD_MEMORY_SPACE_DESCRIPTOR *Space
  )
{
  if ((Length == 0) || (gDS == NULL) || (gDS->GetMemorySpaceDescriptor == NULL) ||
      (gDS->GetMemorySpaceDescriptor (Address, Space) != EFI_SUCCESS)) {
    return FALSE;
  }
  return (Space->GcdMemoryType == EfiGcdMemoryTypeMemoryMappedIo) &&
         (Space->BaseAddress <= Address) && (Space->Length >= Length) &&
         (Space->Length - 1 <= MAX_UINT64 - Space->BaseAddress) &&
         (Address - Space->BaseAddress <= Space->Length - Length);
}

STATIC
BOOLEAN
RadioUncached (
  IN CONST EFI_GCD_MEMORY_SPACE_DESCRIPTOR *Space
  )
{
  return ((Space->Capabilities & EFI_MEMORY_UC) != 0) &&
         ((Space->Attributes & (EFI_CACHE_ATTRIBUTE_MASK | EFI_MEMORY_RP)) == EFI_MEMORY_UC);
}

STATIC
BOOLEAN
CanReadRadioRegisters (
  IN UINTN Address,
  IN UINTN Length
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Space;

  return RadioMmioDescriptor (Address, Length, &Space) &&
         (Space.ImageHandle == NULL) && (Space.DeviceHandle == NULL) &&
         RadioUncached (&Space);
}

VOID
LogRadioMappings (
  VOID
  )
{
  STATIC CONST UINT32 Pages[] = {
    0x01D01000, 0x01D02000, 0x01D03000, 0x01D04000, 0x01D05000, 0x01D06000,
    0x01D07000, 0x01D08000, 0x01D09000, 0x01D0A000, 0x00152000, 0x0F121000
  };
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Space;
  CHAR16                          Message[128];
  UINT32                          Mapped = 0;
  UINT32                          Uncached = 0;
  UINT32                          Owned = 0;

  for (UINTN Index = 0; Index < ARRAY_SIZE (Pages); Index++) {
    if (!RadioMmioDescriptor (Pages[Index], EFI_PAGE_SIZE, &Space)) {
      continue;
    }
    Mapped |= 1U << Index;
    if (RadioUncached (&Space)) {
      Uncached |= 1U << Index;
    }
    if ((Space.ImageHandle != NULL) || (Space.DeviceHandle != NULL)) {
      Owned |= 1U << Index;
    }
  }
  UnicodeSPrint (
    Message, sizeof (Message), L"Radio Ready GCD MMIO=%x UC=%x Owned=%x",
    Mapped, Uncached, Owned
    );
  MuBootLogWrite (Message);
}

VOID
LogRadioDiagnostics (
  IN CONST CHAR16 *Phase
  )
{
  STATIC CONST UINT8 Pins[] = { 33, 34, 35, 40, 41, 42, 43, 80, 81, 118, 156 };
  STATIC CONST UINT8 Votes[] = { 0, 8, 16, 24 };
  CHAR16             Message[192];
  UINTN              Used;
  UINT32             Value;
  UINT32             Data;
  UINTN              Address;

  Used = UnicodeSPrint (Message, sizeof (Message), L"Radio %s GCC", Phase);
  for (UINTN Index = 0; Index < ARRAY_SIZE (Votes); Index++) {
    Address = 0x00152000 + Votes[Index];
    Value   = CanReadRadioRegisters (Address, sizeof (UINT32)) ? MmioRead32 (Address) : MAX_UINT32;
    Used   += UnicodeSPrint (
                Message + Used, sizeof (Message) - Used * sizeof (CHAR16),
                L" +%x=%08x", Votes[Index], Value
                );
  }
  MuBootLogWrite (Message);

  for (UINTN Index = 0; Index < ARRAY_SIZE (Pins); Index++) {
    if ((Index % 6) == 0) {
      Used = UnicodeSPrint (Message, sizeof (Message), L"Radio %s TLMM", Phase);
    }
    Address = 0x0F100000 + Pins[Index] * EFI_PAGE_SIZE;
    Value   = MAX_UINT32;
    Data    = MAX_UINT32;
    if (CanReadRadioRegisters (Address, 2 * sizeof (UINT32))) {
      Value = MmioRead32 (Address);
      if (Value != MAX_UINT32) {
        Data = MmioRead32 (Address + sizeof (UINT32));
        if (Value != MmioRead32 (Address)) {
          Data = MAX_UINT32;
        }
      }
    }
    Used += UnicodeSPrint (
              Message + Used, sizeof (Message) - Used * sizeof (CHAR16),
              L" %u=%x/%x", Pins[Index], Value, Data
              );
    if (((Index % 6) == 5) || (Index + 1 == ARRAY_SIZE (Pins))) {
      MuBootLogWrite (Message);
    }
  }
}
