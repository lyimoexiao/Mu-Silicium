#pragma once

#include <Uefi.h>

/**
  Discover the RC0 command database and run the documented power, clock,
  interconnect and PHY sequence.  The function is idempotent and returns the
  result of the first attempt.
**/
EFI_STATUS
EFIAPI
MuyuPciCoreInitialize (
  VOID
  );

BOOLEAN
EFIAPI
MuyuPciCoreLinkOnline (
  VOID
  );

/**
  Access one 4 KiB configuration block.  Address uses EFI_PCI_ADDRESS layout
  (segment 0): register bits 0..11, function 12..14, device 15..19, bus 20..27.
  Only bus 0/1, device 0, function 0 are backed by hardware.  When the link is
  down or the target is outside the implemented window the read returns all
  ones and the write is ignored, which lets PciBus treat the device absent.
**/
EFI_STATUS
EFIAPI
MuyuPciCoreConfigRead (
  IN  UINT32 Address,
  IN  UINT8  Width,
  OUT UINT32 *Value
  );

EFI_STATUS
EFIAPI
MuyuPciCoreConfigWrite (
  IN UINT32 Address,
  IN UINT8  Width,
  IN UINT32 Value
  );

VOID
EFIAPI
MuyuPciCoreLog (
  IN CONST CHAR16 *Format,
  ...
  );
