#include "MuyuLinkInternal.h"
#include "MuyuRc0.h"

#include <Library/DxeServicesTableLib.h>
#include <Library/MuBootLog.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/PciEnumerationComplete.h>
#include <Protocol/PciHostBridgeResourceAllocation.h>
#include <Protocol/PciRootBridgeIo.h>

STATIC MUYU_LINK *mPort;

STATIC
EFI_STATUS
CheckMapping (
  UINT64 Base,
  UINT64 Length
  )
{
  UINT64 Address = Base;

  while (Length != 0) {
    EFI_GCD_MEMORY_SPACE_DESCRIPTOR Space = { 0 };
    UINT64                          Covered;

    LINK_REQUIRE (gDS->GetMemorySpaceDescriptor (Address, &Space));
    if ((Space.Length == 0) || (Space.BaseAddress > Address) ||
        (Space.Length - 1 > MAX_UINT64 - Space.BaseAddress) ||
        (Address - Space.BaseAddress >= Space.Length) ||
        (((Space.BaseAddress | Space.Length) & EFI_PAGE_MASK) != 0) ||
        ((Address != Base) && (Space.BaseAddress != Address))) {
      return EFI_COMPROMISED_DATA;
    }
    if (Space.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
      return EFI_NOT_FOUND;
    }
    if ((Space.GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo) ||
        (Space.ImageHandle != NULL) || (Space.DeviceHandle != NULL) ||
        ((Space.Capabilities & EFI_MEMORY_UC) == 0) ||
        ((Space.Attributes & (EFI_CACHE_ATTRIBUTE_MASK | EFI_MEMORY_RP |
                              EFI_MEMORY_RO | EFI_MEMORY_WP)) != EFI_MEMORY_UC)) {
      return EFI_ACCESS_DENIED;
    }
    Covered = MIN (Length, Space.Length - (Address - Space.BaseAddress));
    Address += Covered;
    Length -= Covered;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
Preflight (
  VOID    **Clock,
  BOOLEAN Report,
  BOOLEAN RequireIdle
  )
{
  STATIC CONST UINT32 Ranges[][2] = {
    { LINK_PARF, 0x8000 }, { LINK_DBI, 0x2000000 }, { 0x01D00000, 0x15000 },
    { 0x00100000, 0x200000 }, { 0x01F00000, 0x100000 },
    { LINK_PERST, 0x1000 }, { LINK_CLKREQ, 0x1000 },
    { 0x62000000, 0x02000000 }
  };
  STATIC EFI_GUID *CONST Protocols[] = {
    &gEfiPciRootBridgeIoProtocolGuid, &gEfiPciHostBridgeResourceAllocationProtocolGuid,
    &gEfiPciEnumerationCompleteProtocolGuid
  };
  CHAR16     Message[144];
  UINT32     Ready = 0;
  UINT32     Busy = 0;
  UINT32     Matched;
  UINT32     InUse;
  UINT32     Resources;
  UINT32     L2B;
  UINT32     L4B;
  UINT32     Cx;
  UINT32     Mx;
  UINTN      Id = 0;
  EFI_STATUS Status = EFI_SUCCESS;
  EFI_STATUS Binding;
  EFI_STATUS Lookup;
  EFI_STATUS Database;
  EFI_STATUS Levels;
  BOOLEAN    Bcm = MuyuRc0BcmReady ();

  if ((gBS == NULL) || (gBS->LocateProtocol == NULL) || (gBS->Stall == NULL) ||
      (gDS == NULL) || (gDS->GetMemorySpaceDescriptor == NULL)) {
    return EFI_UNSUPPORTED;
  }
  if (RequireIdle) {
    for (UINTN Index = 0; Index < ARRAY_SIZE (Protocols); Index++) {
      VOID *Interface = NULL;
      if (gBS->LocateProtocol (Protocols[Index], NULL, &Interface) != EFI_NOT_FOUND) {
        Busy |= 1U << Index;
        Status = EFI_ACCESS_DENIED;
      }
    }
  }
  for (UINTN Index = 0; Index < ARRAY_SIZE (Ranges); Index++) {
    EFI_STATUS Check = CheckMapping (Ranges[Index][0], Ranges[Index][1]);
    if (Check == EFI_SUCCESS) {
      Ready |= 1U << Index;
    } else if (Status == EFI_SUCCESS) {
      Status = Check;
    }
  }
  Binding = MuyuLinkClockBind (Clock, &Matched, &InUse);
  Lookup = (Binding == EFI_SUCCESS) ? MuyuLinkCestaId (*Clock, &Id) : EFI_NOT_READY;
  Database = MuyuRc0CestaResources (&Resources, &L2B, &L4B);
  Levels = MuyuLinkPowerLevels (&Cx, &Mx);
  if (Report) {
    UnicodeSPrint (Message, sizeof (Message),
                   L"RC0 Inspect GCD=%x Busy=%x BCM=%u Clock=%r Table=%x Refs=%x Map=%r",
                   Ready, Busy, Bcm, Binding, Matched, InUse, Status);
    MuBootLogWrite (Message);
    UnicodeSPrint (Message, sizeof (Message),
                   L"RC0 CESTA Lookup=%r ID=%x CmdDb=%r Match=%x L2B=%x L4B=%x Pwr=%r CX/MX=%x/%x",
                   Lookup, (UINT32)Id, Database, Resources, L2B, L4B, Levels, Cx, Mx);
    MuBootLogWrite (Message);
  }
  LINK_REQUIRE (Status);
  LINK_REQUIRE (Binding);
  LINK_REQUIRE (Lookup);
  LINK_REQUIRE (Database);
  LINK_REQUIRE (Levels);
  return Bcm ? EFI_SUCCESS : EFI_NOT_READY;
}

EFI_STATUS
MuyuLinkInspect (
  VOID
  )
{
  VOID *Clock;

  return Preflight (&Clock, TRUE, TRUE);
}

EFI_STATUS
MuyuLinkCheck (
  MUYU_LINK *Link
  )
{
  MUYU_LINK_LEASE Lease = { 0 };
  EFI_STATUS      Status;

  if ((Link != mPort) || !Link->Busy || Link->Uncertain) {
    return EFI_ACCESS_DENIED;
  }
  Status = Link->Services->Check (Link->Services->Context, &Lease);
  if ((Status != EFI_SUCCESS) || !MuyuRc0BcmReady () || (Lease.Generation == 0) ||
      ((Link->Generation != 0) && (Link->Generation != Lease.Generation)) ||
      (Lease.WlanPowerStable != TRUE) || (Lease.WlanEnSettled != TRUE) ||
      (Lease.PhyRailsStable != TRUE) || (Lease.ExclusiveColdPort != TRUE) ||
      (Lease.PinOwnership != TRUE) || (Lease.ClockArbitrated != TRUE) ||
      (Lease.FabricArbitrated != TRUE) || (Lease.DmaIsolated != TRUE) ||
      (Lease.FaultContained != TRUE)) {
    Link->Uncertain = (Link->Held | Link->Votes) != 0;
    return EFI_ERROR (Status) ? Status : EFI_NOT_READY;
  }
  Link->Generation = Lease.Generation;
  return EFI_SUCCESS;
}

EFI_STATUS
MuyuLinkWait (
  MUYU_LINK *Link,
  UINTN     Microseconds
  )
{
  LINK_REQUIRE (MuyuLinkCheck (Link));
  LINK_REQUIRE (gBS->Stall (Microseconds));
  return MuyuLinkCheck (Link);
}

STATIC
BOOLEAN
MayAccess (
  MUYU_LINK *Link,
  UINT32    Address,
  BOOLEAN   Write
  )
{
  if ((Address & 3) != 0) {
    return FALSE;
  }
  if ((Address == LINK_PERST) || (Address == LINK_PERST + 4) || (Address == LINK_CLKREQ) ||
      (!Write && (Address == LINK_CLKREQ + 4))) {
    return Link->Stage >= MuyuLinkPins;
  }
  if ((Link->Stage < MuyuLinkParf) || ((Link->Votes & ((1U << LinkPipe) - 1)) != (1U << LinkPipe) - 1) ||
      ((Link->Held & (HELD_ICC | HELD_CESTA)) != (HELD_ICC | HELD_CESTA))) {
    return FALSE;
  }
  if ((Address >= LINK_PARF) && (Address < LINK_PARF + 0x3000)) {
    return TRUE;
  }
  if ((Address >= LINK_PHY) && (Address < LINK_PHY + 0x2000)) {
    return Link->Stage >= MuyuLinkPhy;
  }
  if ((Link->Stage < MuyuLinkPerst) || ((Link->Votes & (1U << LinkPipe)) == 0) ||
      ((Link->Held & HELD_PHY) == 0)) {
    return FALSE;
  }
  if ((Address >= LINK_DBI) && (Address <= LINK_DBI + 0xF1C)) {
    return TRUE;
  }
  if ((Address == LINK_ELBI) && !Write) {
    return (Link->Held & HELD_LTSSM) != 0;
  }
  if ((Address >= LINK_ATU) && (Address <= LINK_ATU + 24)) {
    return Link->Stage >= MuyuLinkConfig;
  }
  if ((Address >= LINK_CFG) && (Address < LINK_CFG + 0x200000)) {
    return (Link->Stage >= MuyuLinkEndpoint) &&
           ((Link->Held & (HELD_LTSSM | HELD_ATU)) == (HELD_LTSSM | HELD_ATU));
  }
  return FALSE;
}

EFI_STATUS
MuyuLinkConfigAccess (
  MUYU_LINK *Link,
  UINT32    Address,
  UINTN     Width,
  BOOLEAN   Write,
  UINT32    *Value
  )
{
  EFI_STATUS Status;

  if ((Link == NULL) || (Value == NULL) ||
      ((Width != 1) && (Width != 2) && (Width != 4)) ||
      ((Address & (Width - 1)) != 0)) {
    return EFI_INVALID_PARAMETER;
  }
  LINK_REQUIRE (MuyuLinkCheck (Link));
  if (!MayAccess (Link, Address, Write)) {
    return EFI_ACCESS_DENIED;
  }
  Link->LastAddress = Address;
  Link->LastValue = Write ? *Value : MAX_UINT32;
  if (Write) {
    Status = Link->Services->Write32 (Link->Services->Context, Address, *Value);
  } else {
    Status = Link->Services->Read32 (Link->Services->Context, Address, Value);
    Link->LastValue = *Value;
  }
  if (EFI_ERROR (Status)) {
    Link->Uncertain = TRUE;
    return Status;
  }
  return MuyuLinkCheck (Link);
}

EFI_STATUS
MuyuLinkRead (
  MUYU_LINK *Link,
  UINT32    Address,
  UINT32    *Value
  )
{
  LINK_REQUIRE (MuyuLinkCheck (Link));
  if (!MayAccess (Link, Address, FALSE)) {
    return EFI_ACCESS_DENIED;
  }
  Link->LastAddress = Address;
  Link->LastValue = MAX_UINT32;
  LINK_REQUIRE (Link->Services->Read32 (Link->Services->Context, Address, &Link->LastValue));
  LINK_REQUIRE (MuyuLinkCheck (Link));
  *Value = Link->LastValue;
  return (*Value == MAX_UINT32) ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

EFI_STATUS
MuyuLinkWrite (
  MUYU_LINK *Link,
  UINT32    Address,
  UINT32    Value,
  UINT32    Mask
  )
{
  EFI_STATUS Status;
  UINT32     Observed;

  LINK_REQUIRE (MuyuLinkCheck (Link));
  if (!MayAccess (Link, Address, TRUE)) {
    return EFI_ACCESS_DENIED;
  }
  Link->LastAddress = Address;
  Link->LastValue = Value;
  Status = Link->Services->Write32 (Link->Services->Context, Address, Value);
  if (Status == EFI_SUCCESS) {
    Status = MuyuLinkRead (Link, Address, &Observed);
    if ((Status == EFI_SUCCESS) && (((Observed ^ Value) & Mask) == 0)) {
      return EFI_SUCCESS;
    }
  }
  Link->Uncertain = TRUE;
  return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
}

EFI_STATUS
MuyuLinkUpdate (
  MUYU_LINK *Link,
  UINT32    Address,
  UINT32    Mask,
  UINT32    Value
  )
{
  UINT32 Previous;

  LINK_REQUIRE (MuyuLinkRead (Link, Address, &Previous));
  return MuyuLinkWrite (Link, Address, (Previous & ~Mask) | (Value & Mask), Mask);
}

STATIC
EFI_STATUS
FabricVote (
  MUYU_LINK      *Link,
  MUYU_LINK_VOTE Vote,
  BOOLEAN        Acquire
  )
{
  STATIC CONST MUYU_LINK_PATH Path = { 0x138B, 0x1588, 500, 800, 3, 0 };
  UINT32     Bit = (Vote == MuyuLinkIccPath) ? HELD_ICC : HELD_CESTA;
  BOOLEAN    Active = 2;
  EFI_STATUS Status;

  if (((Link->Held & Bit) != 0) == Acquire) {
    return EFI_SUCCESS;
  }
  LINK_REQUIRE (MuyuLinkCheck (Link));
  Status = Link->Services->Fabric (Link->Services->Context, Vote, Acquire, &Path, &Active);
  if (Active == TRUE) {
    Link->Held |= Bit;
  } else if (Active == FALSE) {
    Link->Held &= ~Bit;
  } else {
    Link->Uncertain = TRUE;
  }
  LINK_REQUIRE (Status);
  return (Active == Acquire) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

STATIC
EFI_STATUS
ExpectPin (
  MUYU_LINK *Link,
  UINT32    Pin,
  UINT32    Config,
  UINT32    Levels
  )
{
  UINT32 Actual;

  LINK_REQUIRE (MuyuLinkRead (Link, Pin, &Actual));
  if (Actual != Config) {
    return EFI_ACCESS_DENIED;
  }
  LINK_REQUIRE (MuyuLinkRead (Link, Pin + 4, &Actual));
  return (Actual == Levels) ? EFI_SUCCESS : EFI_ACCESS_DENIED;
}

STATIC
EFI_STATUS
PulseReset (
  MUYU_LINK          *Link,
  MUYU_LINK_CLOCK_ID Index
  )
{
  EFI_STATUS Status;

  LINK_REQUIRE (MuyuLinkClockReset (Link, Index, TRUE));
  Status = MuyuLinkWait (Link, 1000);
  if (Status != EFI_SUCCESS) {
    Link->Uncertain = TRUE;
    return Status;
  }
  LINK_REQUIRE (MuyuLinkClockReset (Link, Index, FALSE));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
Start (
  MUYU_LINK *Link
  )
{
  LINK_REQUIRE (Preflight (&Link->Clock, FALSE, FALSE));
  LINK_REQUIRE (MuyuLinkCheck (Link));
  LINK_REQUIRE (MuyuLinkClockResolve (Link));
  Link->Stage = MuyuLinkPins;
  LINK_REQUIRE (ExpectPin (Link, LINK_PERST, 1, 0));
  LINK_REQUIRE (ExpectPin (Link, LINK_CLKREQ, 0x203, 3));
  LINK_REQUIRE (MuyuLinkWrite (Link, LINK_PERST + 4, 0, BIT1));
  LINK_REQUIRE (MuyuLinkWrite (Link, LINK_PERST, 0x201, MAX_UINT32));
  Link->Held |= HELD_PERST;
  LINK_REQUIRE (MuyuLinkWrite (Link, LINK_CLKREQ, 7, MAX_UINT32));
  Link->Held |= HELD_CLKREQ;
  LINK_REQUIRE (MuyuLinkWait (Link, 1000));
  LINK_REQUIRE (ExpectPin (Link, LINK_PERST, 0x201, 0));
  Link->Stage = MuyuLinkDomains;
  LINK_REQUIRE (MuyuLinkClockVote (Link, LinkCoreDomain, TRUE));
  LINK_REQUIRE (MuyuLinkClockVote (Link, LinkPhyDomain, TRUE));
  Link->Stage = MuyuLinkInterconnect;
  LINK_REQUIRE (FabricVote (Link, MuyuLinkIccPath, TRUE));
  Link->Stage = MuyuLinkClocks;
  for (UINTN Index = LinkCnoc; Index < LinkPipe; Index++) {
    LINK_REQUIRE (MuyuLinkClockVote (Link, (MUYU_LINK_CLOCK_ID)Index, TRUE));
  }
  Link->Stage = MuyuLinkCesta;
  LINK_REQUIRE (FabricVote (Link, MuyuLinkCestaClient, TRUE));
  Link->Stage = MuyuLinkReset;
  LINK_REQUIRE (PulseReset (Link, LinkMaster));
  LINK_REQUIRE (PulseReset (Link, LinkPhyReset));
  LINK_REQUIRE (MuyuLinkTrain (Link));
  LINK_REQUIRE (MuyuLinkReadEndpoint (Link));
  Link->Stage = MuyuLinkOnline;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
Release (
  MUYU_LINK *Link
  )
{
  if (Link->Uncertain) {
    return EFI_ABORTED;
  }
  LINK_REQUIRE (MuyuLinkCheckConfig (Link));
  if ((Link->Held & HELD_RELEASE) != 0) {
    LINK_REQUIRE (ExpectPin (Link, LINK_PERST, 0x201, 3));
    LINK_REQUIRE (MuyuLinkWrite (Link, LINK_PERST + 4, 0, BIT1));
    Link->Held &= ~HELD_RELEASE;
    LINK_REQUIRE (MuyuLinkWait (Link, 1000));
    LINK_REQUIRE (ExpectPin (Link, LINK_PERST, 0x201, 0));
  }
  if ((Link->Held & HELD_LTSSM) != 0) {
    LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_PARF + 0x1B0, BIT8, 0));
    Link->Held &= ~HELD_LTSSM;
  }
  LINK_REQUIRE (MuyuLinkRestoreConfig (Link));
  if ((Link->Held & HELD_RO_WRITE) != 0) {
    LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_DBI + 0x8BC, BIT0, 0));
    Link->Held &= ~HELD_RO_WRITE;
  }
  if ((Link->Held & HELD_PHY) != 0) {
    LINK_REQUIRE (MuyuLinkWrite (Link, LINK_PHY + 0x240, 0, 3));
    Link->Held &= ~HELD_PHY;
  }
  if ((Link->Held & HELD_PARF) != 0) {
    LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_PARF + 0x40, BIT0, BIT0));
    LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_PARF + 0x2C4, BIT0, BIT0));
    Link->Held &= ~HELD_PARF;
  }
  LINK_REQUIRE (MuyuLinkClockVote (Link, LinkPipe, FALSE));
  LINK_REQUIRE (FabricVote (Link, MuyuLinkCestaClient, FALSE));
  for (UINTN Index = LinkPipe; Index > LinkCnoc; Index--) {
    LINK_REQUIRE (MuyuLinkClockVote (Link, (MUYU_LINK_CLOCK_ID)(Index - 1), FALSE));
  }
  LINK_REQUIRE (FabricVote (Link, MuyuLinkIccPath, FALSE));
  LINK_REQUIRE (MuyuLinkClockVote (Link, LinkPhyDomain, FALSE));
  LINK_REQUIRE (MuyuLinkClockVote (Link, LinkCoreDomain, FALSE));
  if ((Link->Held & HELD_CLKREQ) != 0) {
    LINK_REQUIRE (ExpectPin (Link, LINK_CLKREQ, 7, 3));
    LINK_REQUIRE (MuyuLinkWrite (Link, LINK_CLKREQ, 0x203, MAX_UINT32));
    Link->Held &= ~HELD_CLKREQ;
  }
  if ((Link->Held & HELD_PERST) != 0) {
    LINK_REQUIRE (ExpectPin (Link, LINK_PERST, 0x201, 0));
    LINK_REQUIRE (MuyuLinkWrite (Link, LINK_PERST, 1, MAX_UINT32));
    Link->Held &= ~HELD_PERST;
  }
  return EFI_SUCCESS;
}

STATIC
VOID
Finish (
  MUYU_LINK *Link
  )
{
  Link->Cleanup = Release (Link);
  if ((Link->Cleanup == EFI_SUCCESS) && !Link->Uncertain && ((Link->Votes | Link->Held) == 0)) {
    mPort = NULL;
    Link->Services = NULL;
    Link->Clock = NULL;
  }
}

EFI_STATUS
MuyuLinkProbe (
  IN OUT MUYU_LINK                *Link,
  IN     CONST MUYU_LINK_SERVICES *Services
  )
{
  CHAR16 Message[192];

  if ((Link == NULL) || (Services == NULL) || (Services->Check == NULL) ||
      (Services->GuardClock == NULL) || (Services->Fabric == NULL) ||
      (Services->Read32 == NULL) || (Services->Write32 == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  if ((mPort != NULL) || Link->Busy || Link->Uncertain || (Link->Stage != MuyuLinkIdle) ||
      ((Link->Votes | Link->Held) != 0) || (Link->Generation != 0)) {
    return EFI_ALREADY_STARTED;
  }
  mPort = Link;
  Link->Busy = TRUE;
  Link->Services = Services;
  Link->Stage = MuyuLinkPreflight;
  Link->Failure = Start (Link);
  if (Link->Failure != EFI_SUCCESS) {
    Link->FaultAddress = Link->LastAddress;
    Link->FaultValue = Link->LastValue;
    Finish (Link);
  }
  UnicodeSPrint (Message, sizeof (Message),
                 L"RC0 Probe Stage=%u Status=%r At=%x/%x ELBI=%x Link=%x ID=%x Rev=%x Sub=%x Cleanup=%r Held=%x Votes=%x Unsafe=%u",
                 Link->Stage, Link->Failure, Link->FaultAddress, Link->FaultValue, Link->Elbi,
                 Link->LinkStatus, Link->EndpointId, Link->Revision, Link->Subsystem,
                 Link->Cleanup, Link->Held, Link->Votes, Link->Uncertain);
  MuBootLogWrite (Message);
  Link->Busy = FALSE;
  return Link->Failure;
}

EFI_STATUS
MuyuLinkStop (
  IN OUT MUYU_LINK *Link
  )
{
  if (Link == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if ((Link != mPort) || Link->Busy || (Link->Services == NULL)) {
    return EFI_NOT_STARTED;
  }
  Link->Busy = TRUE;
  Finish (Link);
  if ((Link->Cleanup == EFI_SUCCESS) && (Link->Stage == MuyuLinkOnline)) {
    Link->Stage = MuyuLinkStopped;
  }
  Link->Busy = FALSE;
  return Link->Cleanup;
}
