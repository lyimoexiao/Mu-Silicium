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
STATIC EFI_GUID mCmdDbGuid = { 0x1c34f691, 0xd33d, 0x4e14, { 0xb8, 0xf8, 0x32, 0xc6, 0xc0, 0x29, 0xe9, 0x5b } };
STATIC EFI_GUID mRpmhGuid  = { 0xe1d0b573, 0xf29f, 0x495d, { 0x93, 0x52, 0xca, 0x0d, 0xd4, 0x2a, 0x0a, 0x74 } };
STATIC EFI_GUID mNpaGuid   = { 0x79d6c870, 0x725e, 0x489e, { 0xa0, 0xa1, 0x27, 0xe7, 0xa5, 0xd0, 0xcb, 0x35 } };
STATIC EFI_GUID mIcbGuid   = { 0x5824f9de, 0x17d2, 0x4b1f, { 0xa5, 0xfe, 0x5e, 0xb7, 0x7f, 0xa5, 0x30, 0x93 } };
STATIC EFI_GUID mHwioGuid  = { 0x9e61de7c, 0x9927, 0x4f28, { 0x9f, 0x3d, 0x32, 0x07, 0x05, 0xd8, 0x18, 0x01 } };
STATIC EFI_GUID mRscGuid   = { 0x3806cdf0, 0xc281, 0x4345, { 0x9b, 0x1e, 0x49, 0xdf, 0xb3, 0x12, 0x69, 0x23 } };

STATIC
INT32
CountProtocol (
  IN EFI_GUID *Protocol,
  OUT EFI_HANDLE **List OPTIONAL
  )
{
  EFI_HANDLE *Handles = NULL;
  EFI_STATUS Status;
  UINTN      Count = 0;

  Status = gBS->LocateHandleBuffer (ByProtocol, Protocol, NULL, &Count, &Handles);
  if (Status != EFI_SUCCESS) {
    return (Status == EFI_NOT_FOUND) ? 0 : -1;
  }
  if (Handles == NULL) {
    return -1;
  }
  if ((Count == 0) || (Count > MAX_INT32)) {
    FreePool (Handles);
    return -1;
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
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  if ((Sdt == NULL) || (Sdt->GetAcpiTable == NULL)) {
    return EFI_UNSUPPORTED;
  }
  for (UINTN Index = 0; Index < 256; Index++) {
    Status = Sdt->GetAcpiTable (Index, &Table, &Version, &Key);
    if (Status != EFI_SUCCESS) {
      return (Status == EFI_NOT_FOUND) ? EFI_SUCCESS : Status;
    }
    if ((Table == NULL) || (Table->Length < sizeof (*Table))) {
      return EFI_COMPROMISED_DATA;
    }
    if (Table->Signature == SIGNATURE_32 ('M', 'C', 'F', 'G')) {
      *Mcfg = Table->Length;
    } else if (Table->Signature == SIGNATURE_32 ('I', 'O', 'R', 'T')) {
      *Iort = Table->Length;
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
        ((Status == EFI_SUCCESS) && (Bridge != NULL)) ? (INT32)Bridge->SegmentNumber : -1,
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
  STATIC CONST struct {
    UINT32 Base;
    UINT32 Length;
  } Ranges[] = {
    { 0x01C00000, 0x3000 }, { 0x01C06000, 0x2000 }, { 0x60000000, 0x1000 },
    { 0x60001000, 0x1000 }, { 0x60100000, 0x100000 }, { 0x01D07000, 0x4000 },
    { 0x01D01000, 0x6000 }, { 0x01D00000, 0x1000 }
  };
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Space;
  CHAR16                          Message[192];
  UINTN                           Used;
  UINT32                          Mapped = 0;
  UINT32                          Uncached = 0;
  UINT32                          Owned = 0;
  UINT32                          Unknown = 0;

  if ((gDS == NULL) || (gDS->GetMemorySpaceDescriptor == NULL)) {
    MuBootLogWrite (L"PCI GCD unavailable");
    return;
  }
  Used = UnicodeSPrint (Message, sizeof (Message), L"PCI GCD Type/Owned");
  for (UINTN Index = 0; Index < ARRAY_SIZE (Ranges); Index++) {
    UINT64 Address = Ranges[Index].Base;
    UINT64 Remaining = Ranges[Index].Length;
    UINT32 Bit = 1U << Index;
    INT32  FirstType = -1;
    INT32  FirstOwned = -1;
    BOOLEAN AllMmio = TRUE;
    BOOLEAN AllUc = TRUE;

    while (Remaining != 0) {
      UINT64  Covered;
      BOOLEAN HasOwner;

      if ((gDS->GetMemorySpaceDescriptor (Address, &Space) != EFI_SUCCESS) ||
          ((UINT32)Space.GcdMemoryType >= EfiGcdMemoryTypeMaximum) ||
          (Space.BaseAddress > Address) || (Space.Length == 0) ||
          (Space.Length - 1 > MAX_UINT64 - Space.BaseAddress) ||
          (Address - Space.BaseAddress >= Space.Length) ||
          (((Space.BaseAddress | Space.Length) & EFI_PAGE_MASK) != 0)) {
        Unknown |= Bit;
        break;
      }
      HasOwner = (Space.ImageHandle != NULL) || (Space.DeviceHandle != NULL);
      if (Address == Ranges[Index].Base) {
        FirstType = (INT32)Space.GcdMemoryType;
        FirstOwned = HasOwner;
      }
      if (HasOwner) {
        Owned |= Bit;
      }
      if (Space.GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo) {
        AllMmio = FALSE;
      }
      if (((Space.Capabilities & EFI_MEMORY_UC) == 0) ||
          ((Space.Attributes & (EFI_CACHE_ATTRIBUTE_MASK | EFI_MEMORY_RP)) != EFI_MEMORY_UC)) {
        AllUc = FALSE;
      }
      Covered = MIN (Remaining, Space.Length - (Address - Space.BaseAddress));
      Address += Covered;
      Remaining -= Covered;
    }
    if ((Remaining == 0) && AllMmio) {
      Mapped |= Bit;
      if (AllUc) {
        Uncached |= Bit;
      }
    }
    Used += UnicodeSPrint (
              Message + Used, sizeof (Message) - Used * sizeof (CHAR16), L" %x=%d/%d",
              Ranges[Index].Base, FirstType, FirstOwned
              );
  }
  MuBootLogWrite (Message);
  UnicodeSPrint (
    Message, sizeof (Message), L"PCI RC0 GCD MMIO=%x UC=%x Owned=%x Unknown=%x",
    Mapped, Uncached, Owned, Unknown
    );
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
  UnicodeSPrint (
    Message, sizeof (Message), L"PCI RC0 %s CmdDb=%d Rpmh=%d Npa=%d Icb=%d Hwio=%d Rsc=%d",
    Phase, CountProtocol (&mCmdDbGuid, NULL), CountProtocol (&mRpmhGuid, NULL),
    CountProtocol (&mNpaGuid, NULL), CountProtocol (&mIcbGuid, NULL),
    CountProtocol (&mHwioGuid, NULL), CountProtocol (&mRscGuid, NULL)
    );
  MuBootLogWrite (Message);
  LogRc0Resources ();
}
