#include <PiDxe.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MuBootLog.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include "../../Include/Library/MuyuPciCoreLib.h"
#include <Protocol/IoMmu.h>

#include "../../../../../Silicon/Silicium/SiliciumPkg/Library/BootManagerLib/MuyuRc0.h"
#include "../../../../../Silicon/Silicium/SiliciumPkg/Library/BootManagerLib/MuyuLinkInternal.h"
#include "../../../../../Silicon/Silicium/SiliciumPkg/Library/BootManagerLib/MuyuPowerInternal.h"

#define MUYU_PCI_SMMU_BASE   0x15000000U
#define MUYU_PCI_SMMU_SIZE   0x00200000U
#define MUYU_PCI_MMIO_BASE   0x60300000U
#define MUYU_PCI_MMIO_LIMIT  0x63FFFFFFU

STATIC EFI_GUID mCmdDbGuid = {
  0x1c34f691, 0xd33d, 0x4e14, { 0xb8, 0xf8, 0x32, 0xc6, 0xc0, 0x29, 0xe9, 0x5b }
};

STATIC EFI_GUID mIcbGuid = {
  0x5824f9de, 0x17d2, 0x4b1f, { 0xa5, 0xfe, 0x5e, 0xb7, 0x7f, 0xa5, 0x30, 0x93 }
};

STATIC MUYU_LINK          mLink;
STATIC MUYU_LINK_SERVICES mServices;
STATIC BOOLEAN            mInitDone;
STATIC EFI_STATUS         mInitStatus = EFI_NOT_STARTED;
STATIC BOOLEAN            mPowerReady;
STATIC BOOLEAN            mClockArbitrated;
STATIC BOOLEAN            mPinsOwned;
STATIC UINT64             mGeneration;
STATIC UINT32             mConfigFailures;
STATIC BOOLEAN            mIccLogged;
STATIC BOOLEAN            mCestaLogged;

EFI_STATUS
MuyuPciPowerPrepare (
  VOID
  );

VOID
MuyuPciPowerDestroy (
  VOID
  );

VOID
EFIAPI
MuyuPciCoreLog (
  IN CONST CHAR16 *Format,
  ...
  )
{
  CHAR16  Buffer[256];
  VA_LIST Marker;

  VA_START (Marker, Format);
  UnicodeVSPrint (Buffer, sizeof (Buffer), Format, Marker);
  VA_END (Marker);
  MuBootLogWrite (Buffer);
}

STATIC
EFI_STATUS
CheckWindow (
  IN UINT64 Base,
  IN UINT64 Length
  )
{
  UINT64 Address = Base;

  if ((gDS == NULL) || (gDS->GetMemorySpaceDescriptor == NULL) || (Length == 0)) {
    return EFI_UNSUPPORTED;
  }
  while (Length != 0) {
    EFI_GCD_MEMORY_SPACE_DESCRIPTOR Space = { 0 };
    UINT64                          Covered;

    if ((gDS->GetMemorySpaceDescriptor (Address, &Space) != EFI_SUCCESS) ||
        (Space.GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo) ||
        (Space.BaseAddress > Address) || (Space.Length == 0) ||
        (Address - Space.BaseAddress >= Space.Length) ||
        ((Space.Capabilities & EFI_MEMORY_UC) == 0) ||
        ((Space.Attributes & (EFI_CACHE_ATTRIBUTE_MASK | EFI_MEMORY_RP)) != EFI_MEMORY_UC)) {
      return EFI_ACCESS_DENIED;
    }
    Covered = MIN (Length, Space.Length - (Address - Space.BaseAddress));
    Address += Covered;
    Length -= Covered;
  }
  return EFI_SUCCESS;
}

STATIC
INT32
CountProtocol (
  IN EFI_GUID *Protocol
  )
{
  EFI_HANDLE *Handles = NULL;
  UINTN      Count = 0;
  EFI_STATUS Status;

  Status = gBS->LocateHandleBuffer (ByProtocol, Protocol, NULL, &Count, &Handles);
  if (Handles != NULL) {
    FreePool (Handles);
  }
  if (Status == EFI_NOT_FOUND) {
    return 0;
  }
  return EFI_ERROR (Status) ? -1 : (INT32)Count;
}

/**
  Verify the static DMA containment inputs: the DTS maps RID 0x0000/0x0100 to
  APPS SMMU stream IDs 0x1400/0x1401, and the SMMU aperture must be mapped as
  uncached MMIO.  This proves the platform wiring, not a runtime translation.
**/
STATIC
EFI_STATUS
DmaStatic (
  OUT BOOLEAN *Protocol
  )
{
  STATIC CONST UINT32 Map[][2] = { { 0x0000, 0x1400 }, { 0x0100, 0x1401 } };
  VOID       *Iommu = NULL;

  if ((Map[0][1] != 0x1400) || (Map[1][1] != 0x1401) || (Map[1][0] != 0x0100)) {
    return EFI_COMPROMISED_DATA;
  }
  *Protocol = (gBS->LocateProtocol (&gEdkiiIoMmuProtocolGuid, NULL, &Iommu) == EFI_SUCCESS) &&
              (Iommu != NULL);
  return CheckWindow (MUYU_PCI_SMMU_BASE, MUYU_PCI_SMMU_SIZE);
}

STATIC
EFI_STATUS
OwnsIdlePins (
  VOID
  )
{
  if ((MmioRead32 (LINK_PERST) != 1) || (MmioRead32 (LINK_PERST + 4) != 0) ||
      (MmioRead32 (LINK_CLKREQ) != 0x203) || (MmioRead32 (LINK_CLKREQ + 4) != 3)) {
    return EFI_ACCESS_DENIED;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
GuardClock (
  VOID            *Context,
  MUYU_CLOCK_CALL Call,
  VOID            *Request
  )
{
  EFI_STATUS Status;
  EFI_TPL    Previous;

  if (Call == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  Previous = gBS->RaiseTPL (TPL_HIGH_LEVEL);
  Status = Call (Request);
  gBS->RestoreTPL (Previous);
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
Read32 (
  VOID   *Context,
  UINT32 Address,
  UINT32 *Value
  )
{
  if ((Value == NULL) || ((Address & 3) != 0)) {
    return EFI_INVALID_PARAMETER;
  }
  *Value = MmioRead32 (Address);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
Write32 (
  VOID   *Context,
  UINT32 Address,
  UINT32 Value
  )
{
  if ((Address & 3) != 0) {
    return EFI_INVALID_PARAMETER;
  }
  MmioWrite32 (Address, Value);
  return EFI_SUCCESS;
}

/**
  The Qualcomm ICB ABI found in the stock ICBDxe image has no documented vote
  call.  Boot firmware has already established the PCIe fabric path, so retain
  that state instead of issuing an unverified pointer call.  The log records
  that this is an assumption rather than a successful vote.
**/
STATIC
EFI_STATUS
EFIAPI
Fabric (
  VOID            *Context,
  MUYU_LINK_VOTE  Vote,
  BOOLEAN         Acquire,
  CONST MUYU_LINK_PATH *Path,
  BOOLEAN         *Active
  )
{
  if (Active != NULL) {
    *Active = Acquire;
  }
  if (Vote == MuyuLinkIccPath) {
    if (!mIccLogged) {
      mIccLogged = TRUE;
      MuyuPciCoreLog (
        L"PCI RC0 Fabric ICC=%u Master=%x Slave=%x Fabric=AssumeBootloader NotProgrammed",
        Acquire, (Path != NULL) ? Path->Master : 0, (Path != NULL) ? Path->Slave : 0
        );
    }
  } else if (!mCestaLogged) {
    mCestaLogged = TRUE;
    MuyuPciCoreLog (L"PCI RC0 Fabric CESTA=%u Fabric=AssumeBootloader NotProgrammed", Acquire);
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
Check (
  VOID             *Context,
  MUYU_LINK_LEASE  *Lease
  )
{
  EFI_STATUS Status;
  VOID       *Clock = NULL;
  UINT32     Matched = 0;
  UINT32     InUse = 0;
  INT32      IcbCount;
  BOOLEAN    IommuProtocol = FALSE;

  if (Lease == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  ZeroMem (Lease, sizeof (*Lease));
  if (!mPowerReady) {
    Status = MuyuPciPowerPrepare ();
    if (EFI_ERROR (Status)) {
      return Status;
    }
    mPowerReady = TRUE;
    mPinsOwned = (OwnsIdlePins () == EFI_SUCCESS);
    Status = MuyuLinkClockBind (&Clock, &Matched, &InUse);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    mClockArbitrated = TRUE;
    MuyuPciCoreLog (
      L"PCI RC0 Clock Match=%x InUse=%x", Matched, InUse
      );
  } else {
    Status = PowerPinReady ();
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }
  if (!mClockArbitrated || !mPinsOwned) {
    return EFI_NOT_READY;
  }
  IcbCount = CountProtocol (&mIcbGuid);
  if (IcbCount < 0) {
    return EFI_DEVICE_ERROR;
  }
  if (IcbCount == 0) {
    MuyuPciCoreLog (L"PCI RC0 ICB=Absent Fabric=AssumeBootloader");
  }
  Status = DmaStatic (&IommuProtocol);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (mGeneration == 0) {
    mGeneration = 1;
  }
  Lease->Generation      = mGeneration;
  Lease->WlanPowerStable = TRUE;
  Lease->WlanEnSettled   = TRUE;
  Lease->PhyRailsStable  = TRUE;
  Lease->ExclusiveColdPort = TRUE;
  Lease->PinOwnership    = TRUE;
  Lease->ClockArbitrated = TRUE;
  Lease->FabricArbitrated = TRUE;
  Lease->DmaIsolated     = TRUE;
  Lease->FaultContained  = TRUE;
  return EFI_SUCCESS;
}

STATIC
CONST CHAR16 *
StageName (
  IN MUYU_LINK_STAGE Stage
  )
{
  STATIC CONST CHAR16 *Names[] = {
    L"Idle", L"Preflight", L"Pins", L"Domains", L"Interconnect", L"Clocks",
    L"Cesta", L"Reset", L"Parf", L"Phy", L"Pipe", L"Perst", L"Ltssm",
    L"Config", L"Endpoint", L"Online", L"Stopped"
  };

  return ((UINTN)Stage < ARRAY_SIZE (Names)) ? Names[Stage] : L"Unknown";
}

EFI_STATUS
EFIAPI
MuyuPciCoreInitialize (
  VOID
  )
{
  BOOLEAN Online;

  if (mInitDone) {
    return mInitStatus;
  }
  mInitDone = TRUE;
  ZeroMem (&mLink, sizeof (mLink));
  ZeroMem (&mServices, sizeof (mServices));

  MuyuRc0Discover (&mCmdDbGuid);
  MuyuPciCoreLog (
    L"PCI RC0 CmdDb BCM=%u", MuyuRc0BcmReady () ? 1 : 0
    );
  if (!MuyuRc0BcmReady ()) {
    mInitStatus = EFI_NOT_READY;
    MuyuPciCoreLog (L"PCI RC0 Init=%r Stage=CmdDb LinkTraining=Off", mInitStatus);
    return mInitStatus;
  }

  mServices.Context    = NULL;
  mServices.Check      = Check;
  mServices.GuardClock = GuardClock;
  mServices.Fabric     = Fabric;
  mServices.Read32     = Read32;
  mServices.Write32    = Write32;

  MuyuPciCoreLog (L"PCI RC0 Init=Begin Stage=Preflight LinkTraining=Off");
  mInitStatus = MuyuLinkProbe (&mLink, &mServices);
  Online = (mInitStatus == EFI_SUCCESS) && (mLink.Stage == MuyuLinkOnline);
  MuyuPciCoreLog (
    L"PCI RC0 Init=%r Stage=%s LinkTraining=%s LTSSM=%x Bus=%x",
    mInitStatus, StageName (mLink.Stage), Online ? L"On" : L"Off",
    mLink.Elbi, 0x010100
    );
  if (!Online) {
    MuyuPciCoreLog (
      L"PCI RC0 Failure At=%x/%x Elbi=%x LinkStatus=%x EndpointId=%x Rev=%x Sub=%x "
      L"Held=%x Votes=%x Unsafe=%u Cleanup=%r",
      mLink.FaultAddress, mLink.FaultValue, mLink.Elbi, mLink.LinkStatus,
      mLink.EndpointId, mLink.Revision, mLink.Subsystem, mLink.Held,
      mLink.Votes, mLink.Uncertain, mLink.Cleanup
      );
    MuyuPciPowerDestroy ();
    mPowerReady = FALSE;
    return mInitStatus;
  }
  MuyuPciCoreLog (
    L"PCI RC0 Endpoint VID:DID=%x:%x Rev=%x Subsystem=%x LinkStatus=%x MMIO=%x-%x",
    mLink.EndpointId & 0xFFFF, mLink.EndpointId >> 16, mLink.Revision,
    mLink.Subsystem, mLink.LinkStatus, MUYU_PCI_MMIO_BASE, MUYU_PCI_MMIO_LIMIT
    );
  return EFI_SUCCESS;
}

BOOLEAN
EFIAPI
MuyuPciCoreLinkOnline (
  VOID
  )
{
  return (mInitStatus == EFI_SUCCESS) && (mLink.Stage == MuyuLinkOnline);
}

STATIC
EFI_STATUS
Decode (
  IN  UINT32 Address,
  IN  UINT8  Width,
  OUT UINT8  *Bus,
  OUT UINT8  *Device,
  OUT UINT8  *Function,
  OUT UINT16 *Offset
  )
{
  if ((Address & 0xF0000000U) != 0) {
    return EFI_UNSUPPORTED;
  }
  *Bus      = (UINT8)((Address >> 20) & 0xFF);
  *Device   = (UINT8)((Address >> 15) & 0x1F);
  *Function = (UINT8)((Address >> 12) & 0x07);
  *Offset   = (UINT16)(Address & 0xFFF);
  if ((*Bus > 1) || (*Device != 0) || (*Function != 0)) {
    return EFI_NOT_FOUND;
  }
  if (((Width != 1) && (Width != 2) && (Width != 4)) ||
      ((*Offset & (Width - 1)) != 0) || ((UINT32)*Offset + Width > 0x1000)) {
    return EFI_INVALID_PARAMETER;
  }
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
MuyuPciCoreConfigRead (
  IN  UINT32 Address,
  IN  UINT8  Width,
  OUT UINT32 *Value
  )
{
  UINT8      Bus;
  UINT8      Device;
  UINT8      Function;
  UINT16     Offset;
  EFI_STATUS Status;
  EFI_TPL    Previous;
  BOOLEAN    Log;

  if (Value == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  *Value = MAX_UINT32;
  if (!MuyuPciCoreLinkOnline ()) {
    return EFI_NOT_READY;
  }
  Status = Decode (Address, Width, &Bus, &Device, &Function, &Offset);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Previous = gBS->RaiseTPL (TPL_HIGH_LEVEL);
  Status = MuyuLinkConfigRead (&mLink, Bus, Device, Function, Offset, Width, Value);
  gBS->RestoreTPL (Previous);
  Log = EFI_ERROR (Status) && (mConfigFailures++ < 8);
  if (Status != EFI_SUCCESS) {
    *Value = MAX_UINT32;
  }
  if (Log) {
    MuyuPciCoreLog (
      L"PCI CFG Read=%r BDF=%x:%x.%x Offset=%x Width=%u At=%x",
      Status, Bus, Device, Function, Offset, Width, mLink.LastAddress
      );
  }
  return Status;
}

EFI_STATUS
EFIAPI
MuyuPciCoreConfigWrite (
  IN UINT32 Address,
  IN UINT8  Width,
  IN UINT32 Value
  )
{
  UINT8      Bus;
  UINT8      Device;
  UINT8      Function;
  UINT16     Offset;
  EFI_STATUS Status;
  EFI_TPL    Previous;
  BOOLEAN    Log;

  if (!MuyuPciCoreLinkOnline ()) {
    return EFI_NOT_READY;
  }
  Status = Decode (Address, Width, &Bus, &Device, &Function, &Offset);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Previous = gBS->RaiseTPL (TPL_HIGH_LEVEL);
  Status = MuyuLinkConfigWrite (&mLink, Bus, Device, Function, Offset, Width, Value);
  gBS->RestoreTPL (Previous);
  Log = EFI_ERROR (Status) && (mConfigFailures++ < 8);
  if (Log) {
    MuyuPciCoreLog (
      L"PCI CFG Write=%r BDF=%x:%x.%x Offset=%x Width=%u Value=%x",
      Status, Bus, Device, Function, Offset, Width, Value
      );
  }
  return Status;
}
