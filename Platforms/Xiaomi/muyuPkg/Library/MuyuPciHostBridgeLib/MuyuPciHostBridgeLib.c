#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MuBootLog.h>
#include <Library/PciHostBridgeLib.h>
#include <Library/PrintLib.h>
#include "../../Include/Library/MuyuPciCoreLib.h"
#include <Protocol/DevicePath.h>
#include <Protocol/PciHostBridgeResourceAllocation.h>

#define MUYU_PCI_MMIO_BASE   0x60300000U
#define MUYU_PCI_MMIO_LIMIT  0x63FFFFFFU

STATIC
EFI_DEVICE_PATH_PROTOCOL *
RootPath (
  VOID
  )
{
  ACPI_HID_DEVICE_PATH Acpi = {
    { ACPI_DEVICE_PATH, ACPI_DP, { sizeof (ACPI_HID_DEVICE_PATH), 0 } },
    EISA_PNP_ID (0x0A08),
    0
  };
  EFI_DEVICE_PATH_PROTOCOL End = {
    END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 }
  };
  UINT8 Buffer[sizeof (Acpi) + sizeof (End)];

  CopyMem (Buffer, &Acpi, sizeof (Acpi));
  CopyMem (Buffer + sizeof (Acpi), &End, sizeof (End));
  return AllocateCopyPool (sizeof (Buffer), Buffer);
}

PCI_ROOT_BRIDGE *
EFIAPI
PciHostBridgeGetRootBridges (
  UINTN *Count
  )
{
  PCI_ROOT_BRIDGE *Bridge;
  EFI_STATUS      Status;

  if (Count == NULL) {
    return NULL;
  }
  *Count = 0;
  Status = MuyuPciCoreInitialize ();
  if (EFI_ERROR (Status)) {
    CHAR16 Message[128];
    UnicodeSPrint (Message, sizeof (Message), L"PCI RootBridge skipped RC0=%r", Status);
    MuBootLogWrite (Message);
    return NULL;
  }
  Bridge = AllocateZeroPool (sizeof (*Bridge));
  if (Bridge == NULL) {
    MuBootLogWrite (L"PCI RootBridge allocation failed");
    return NULL;
  }
  Bridge->Segment               = 0;
  Bridge->Supports              = 0;
  Bridge->Attributes            = 0;
  Bridge->DmaAbove4G            = FALSE;
  Bridge->NoExtendedConfigSpace = FALSE;
  Bridge->ResourceAssigned      = FALSE;
  Bridge->AllocationAttributes  = EFI_PCI_HOST_BRIDGE_COMBINE_MEM_PMEM;
  Bridge->Bus.Base              = 0;
  Bridge->Bus.Limit             = 1;
  Bridge->Bus.Translation       = 0;
  Bridge->Io.Base               = 1;
  Bridge->Io.Limit              = 0;
  Bridge->Io.Translation        = 0;
  Bridge->Mem.Base              = MUYU_PCI_MMIO_BASE;
  Bridge->Mem.Limit             = MUYU_PCI_MMIO_LIMIT;
  Bridge->Mem.Translation       = 0;
  Bridge->MemAbove4G.Base       = MAX_UINT64;
  Bridge->MemAbove4G.Limit      = 0;
  Bridge->MemAbove4G.Translation = 0;
  Bridge->PMem.Base             = MAX_UINT64;
  Bridge->PMem.Limit            = 0;
  Bridge->PMem.Translation      = 0;
  Bridge->PMemAbove4G.Base      = MAX_UINT64;
  Bridge->PMemAbove4G.Limit     = 0;
  Bridge->PMemAbove4G.Translation = 0;
  Bridge->DevicePath            = RootPath ();
  if (Bridge->DevicePath == NULL) {
    FreePool (Bridge);
    MuBootLogWrite (L"PCI RootBridge path allocation failed");
    return NULL;
  }
  *Count = 1;
  {
    CHAR16 Message[160];
    UnicodeSPrint (
      Message, sizeof (Message),
      L"PCI RootBridge Segment=0 Bus=0-1 MMIO=%x-%x IO=None",
      MUYU_PCI_MMIO_BASE, MUYU_PCI_MMIO_LIMIT
      );
    MuBootLogWrite (Message);
  }
  return Bridge;
}

VOID
EFIAPI
PciHostBridgeFreeRootBridges (
  PCI_ROOT_BRIDGE *Bridges,
  UINTN           Count
  )
{
  if (Bridges == NULL) {
    return;
  }
  for (UINTN Index = 0; Index < Count; Index++) {
    if (Bridges[Index].DevicePath != NULL) {
      FreePool (Bridges[Index].DevicePath);
    }
  }
  FreePool (Bridges);
}

VOID
EFIAPI
PciHostBridgeResourceConflict (
  EFI_HANDLE HostBridgeHandle,
  VOID       *Configuration
  )
{
  (VOID)HostBridgeHandle;
  (VOID)Configuration;
  MuBootLogWrite (L"PCI RootBridge resource conflict");
}
