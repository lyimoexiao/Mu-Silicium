#include <PiDxe.h>
#include <Library/DevicePathLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MuBootLog.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/AcpiSystemDescriptionTable.h>
#include <Protocol/PciEnumerationComplete.h>
#include <Protocol/PciHostBridgeResourceAllocation.h>
#include <Protocol/PciIo.h>
#include <Protocol/Usb2HostController.h>

#include "BootManager.h"

STATIC EFI_GUID mClockGuid = { 0x241afae6, 0x885f, 0x4f6c, { 0xa7, 0xea, 0xc2, 0x8e, 0xab, 0x79, 0xc3, 0xe5 } };

STATIC
INT32
CountProtocol (
  IN EFI_GUID *Protocol,
  OUT EFI_HANDLE **List OPTIONAL
  )
{
  EFI_HANDLE *Handles;
  EFI_STATUS Status;
  UINTN      Count;

  Status = gBS->LocateHandleBuffer (ByProtocol, Protocol, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return (Status == EFI_NOT_FOUND) ? 0 : -1;
  }
  if (List != NULL) {
    *List = Handles;
  } else {
    FreePool (Handles);
  }
  return (INT32)Count;
}

STATIC
EFI_STATUS
ReadTableLengths (
  OUT UINT32 *Mcfg,
  OUT UINT32 *Iort
  )
{
  EFI_ACPI_SDT_PROTOCOL  *Sdt;
  EFI_ACPI_SDT_HEADER    *Table;
  EFI_ACPI_TABLE_VERSION Version;
  EFI_STATUS             Status;
  UINTN                  Key;

  *Mcfg = *Iort = 0;
  Status = gBS->LocateProtocol (&gEfiAcpiSdtProtocolGuid, NULL, (VOID **)&Sdt);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if ((Sdt == NULL) || (Sdt->GetAcpiTable == NULL)) {
    return EFI_UNSUPPORTED;
  }
  for (UINTN Index = 0; Index < 256; Index++) {
    Status = Sdt->GetAcpiTable (Index, &Table, &Version, &Key);
    if (EFI_ERROR (Status)) {
      return (Status == EFI_NOT_FOUND) ? EFI_SUCCESS : Status;
    }
    if (Table == NULL) {
      return EFI_COMPROMISED_DATA;
    }
    if (Table->Signature == SIGNATURE_32 ('M', 'C', 'F', 'G')) {
      *Mcfg = Table->Length;
    } else if (Table->Signature == SIGNATURE_32 ('I', 'O', 'R', 'T')) {
      *Iort = Table->Length;
    } else {
      continue;
    }
    if (Table->Length < sizeof (*Table)) {
      return EFI_COMPROMISED_DATA;
    }
  }
  return EFI_BUFFER_TOO_SMALL;
}

STATIC
VOID
LogPciPaths (
  IN EFI_HANDLE *Handles,
  IN INT32      Count,
  IN BOOLEAN    Roots
  )
{
  EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL *Bridge;
  EFI_DEVICE_PATH_PROTOCOL        *Path;
  EFI_STATUS                      Status;
  VOID                            *Host;
  CHAR16                          *Text;
  CHAR16                          Message[144];

  if (Handles == NULL) {
    return;
  }
  for (INT32 Index = 0; (Index < Count) && (Index < 4); Index++) {
    Path = DevicePathFromHandle (Handles[Index]);
    Text = IsDevicePathValid (Path, 512) ? ConvertDevicePathToText (Path, FALSE, FALSE) : NULL;
    if (Roots) {
      Status = gBS->HandleProtocol (Handles[Index], &gEfiPciRootBridgeIoProtocolGuid, (VOID **)&Bridge);
      UnicodeSPrint (
        Message, sizeof (Message), L"PCI Root%d Segment=%d Path=%s", Index,
        (!EFI_ERROR (Status) && (Bridge != NULL)) ? (INT32)Bridge->SegmentNumber : -1,
        (Text != NULL) ? Text : L"-"
        );
    } else {
      Status = gBS->HandleProtocol (Handles[Index], &gEfiUsb2HcProtocolGuid, &Host);
      UnicodeSPrint (
        Message, sizeof (Message), L"PCI Io%d UsbHc=%r Path=%s", Index, Status,
        (Text != NULL) ? Text : L"-"
        );
    }
    if (Text != NULL) {
      FreePool (Text);
    }
    MuBootLogWrite (Message);
  }
  FreePool (Handles);
}

STATIC
VOID
LogRc0Resources (
  VOID
  )
{
  STATIC CONST UINT32 Bases[] = { 0x01C00000, 0x01C06000, 0x60000000, 0x60001000, 0x60100000, 0x01D07000 };
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Space;
  CHAR16                          Message[192];
  UINTN                           Used;

  if ((gDS == NULL) || (gDS->GetMemorySpaceDescriptor == NULL)) {
    MuBootLogWrite (L"PCI GCD unavailable");
    return;
  }
  Used = UnicodeSPrint (Message, sizeof (Message), L"PCI GCD Type/Owned");
  for (UINTN Index = 0; Index < ARRAY_SIZE (Bases); Index++) {
    EFI_STATUS Status = gDS->GetMemorySpaceDescriptor (Bases[Index], &Space);
    Used += UnicodeSPrint (
              Message + Used, sizeof (Message) - Used * sizeof (CHAR16), L" %x=%d/%d",
              Bases[Index], EFI_ERROR (Status) ? -1 : (INT32)Space.GcdMemoryType,
              EFI_ERROR (Status) ? -1 : (Space.ImageHandle != NULL)
              );
  }
  MuBootLogWrite (Message);
}

VOID
LogPciDiagnostics (
  IN CONST CHAR16 *Phase
  )
{
  EFI_HANDLE *Roots = NULL;
  EFI_HANDLE *Devices = NULL;
  INT32      RootCount;
  INT32      DeviceCount;
  UINT32     Mcfg;
  UINT32     Iort;
  EFI_STATUS Status;
  CHAR16     Message[192];

  RootCount = CountProtocol (&gEfiPciRootBridgeIoProtocolGuid, &Roots);
  DeviceCount = CountProtocol (&gEfiPciIoProtocolGuid, &Devices);
  Status = ReadTableLengths (&Mcfg, &Iort);
  UnicodeSPrint (
    Message, sizeof (Message), L"PCI %s Root=%d Host=%d Enum=%d Io=%d Clock=%d ACPI=%r MCFG=%u IORT=%u",
    Phase, RootCount, CountProtocol (&gEfiPciHostBridgeResourceAllocationProtocolGuid, NULL),
    CountProtocol (&gEfiPciEnumerationCompleteProtocolGuid, NULL), DeviceCount,
    CountProtocol (&mClockGuid, NULL), Status, Mcfg, Iort
    );
  MuBootLogWrite (Message);
  LogPciPaths (Roots, RootCount, TRUE);
  LogPciPaths (Devices, DeviceCount, FALSE);
  LogRc0Resources ();
}
