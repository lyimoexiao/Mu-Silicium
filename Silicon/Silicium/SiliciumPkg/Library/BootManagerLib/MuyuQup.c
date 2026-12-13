#include "MuyuQup.h"
#include "MuyuLinkInternal.h"

#include <Library/BaseMemoryLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/MuBootLog.h>
#include <Library/PrintLib.h>

typedef struct {
  UINT64 Revision;
  EFI_STATUS (EFIAPI *GetId)(VOID *This, CONST CHAR8 *Name, UINTN *Id);
  EFI_STATUS (EFIAPI *Enable)(VOID *This, UINTN Id);
  EFI_STATUS (EFIAPI *Disable)(VOID *This, UINTN Id);
  UINTN IsEnabled;
  EFI_STATUS (EFIAPI *IsOn)(VOID *This, UINTN Id, BOOLEAN *On);
} QUP_CLOCK;

STATIC_ASSERT (OFFSET_OF (QUP_CLOCK, IsOn) == 0x28, "ClockDxe IsOn ABI");

typedef struct {
  UINT32 Bus;
  UINT32 Id;
  UINT32 Label;
  UINT32 Domain;
  UINT32 Branch;
  UINT32 Bit;
  CHAR8  Name[24];
} QUP_PORT;

STATIC CONST QUP_PORT mPorts[] = {
  {  0, 0x100FA, 0x148B7, 0x2C510, 0x118004, BIT22, "gcc_qupv3_wrap0_s0_clk" },
  {  3, 0x100FC, 0x148E5, 0x2C5E0, 0x118284, BIT25, "gcc_qupv3_wrap0_s3_clk" },
  {  8, 0x10105, 0x149CB, 0x2C8B8, 0x11E004, BIT4,  "gcc_qupv3_wrap1_s0_clk" },
  { 11, 0x10108, 0x14A10, 0x2C9F0, 0x11E3AC, BIT7,  "gcc_qupv3_wrap1_s3_clk" },
  { 12, 0x10109, 0x14A27, 0x2CA58, 0x11E4E4, BIT8,  "gcc_qupv3_wrap1_s4_clk" }
};

STATIC CONST UINT32 mOffsets[] = { 0, 4, 8, 0x18 };

STATIC CONST struct {
  UINT32 Branch;
  UINT32 Vote;
  UINT32 Reset;
  UINT32 Mask;
  UINT32 Slot[4];
  UINT32 Bit[4];
} mShared[] = {
  { 0x123000, 0x152008, 0x118000, 0x003C0000, { 0xC3, 0xDD, 0xF7, 0xF6 }, { BIT20, BIT21, BIT19, BIT18 } },
  { 0x123150, 0x152010, 0x11E000, 0x0000000F, { 0xC4, 0xE0, 0x102, 0x101 }, { BIT2, BIT1, BIT0, BIT3 } }
};

typedef struct {
  UINT32 Votes;
  UINT32 Branch;
  UINT32 Xo;
  UINT32 Halted;
} QUP_SAMPLE;

STATIC QUP_CLOCK *mHeld[ARRAY_SIZE (mPorts)];
STATIC BOOLEAN   mBusy;
STATIC BOOLEAN   mUncertain;

STATIC BOOLEAN
BranchOn (UINT32 Cbcr)
{
  UINT32 State = Cbcr >> 28;
  return (State == 0) || (State == 2);
}

STATIC BOOLEAN
Mapped (UINT32 Page)
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Space = { 0 };
  return (gDS != NULL) && (gDS->GetMemorySpaceDescriptor != NULL) &&
         (gDS->GetMemorySpaceDescriptor (Page, &Space) == EFI_SUCCESS) &&
         (Space.GcdMemoryType == EfiGcdMemoryTypeMemoryMappedIo) &&
         (Space.BaseAddress <= Page) && (Space.Length >= EFI_PAGE_SIZE) &&
         (Space.Length - 1 <= MAX_UINT64 - Space.BaseAddress) &&
         (Page - Space.BaseAddress <= Space.Length - EFI_PAGE_SIZE) &&
         (Space.ImageHandle == NULL) && (Space.DeviceHandle == NULL) &&
         ((Space.Capabilities & EFI_MEMORY_UC) != 0) &&
         ((Space.Attributes & (EFI_CACHE_ATTRIBUTE_MASK | EFI_MEMORY_RP | EFI_MEMORY_RO |
                               EFI_MEMORY_WP)) == EFI_MEMORY_UC);
}

STATIC EFI_STATUS
Sample (CONST QUP_PORT *Port, QUP_SAMPLE *State)
{
  UINT32 Wrap = Port->Bus / 8;
  UINT32 Dfs;

  ZeroMem (State, sizeof (*State));
  State->Branch = MAX_UINT32;
  State->Votes = MAX_UINT32;
  if (!Mapped (0x152000) || !Mapped (0x123000) || !Mapped (Port->Branch & ~0xFFFU)) {
    return EFI_ACCESS_DENIED;
  }
  State->Votes = MmioRead32 (mShared[Wrap].Vote);
  if (State->Votes == MAX_UINT32) {
    return EFI_DEVICE_ERROR;
  }
  for (UINTN Index = 0; Index < ARRAY_SIZE (mOffsets); Index++) {
    if (!BranchOn (MmioRead32 (mShared[Wrap].Branch + mOffsets[Index]))) {
      State->Halted |= 1U << Index;
    }
  }
  if ((State->Halted != 0) || ((State->Votes & mShared[Wrap].Mask) != mShared[Wrap].Mask)) {
    return EFI_NOT_READY;
  }
  State->Branch = MmioRead32 (Port->Branch);
  Dfs = MmioRead32 (Port->Branch + 0x20);
  if ((State->Branch == MAX_UINT32) || (Dfs == MAX_UINT32)) {
    return EFI_DEVICE_ERROR;
  }
  for (UINT32 Slot = 0; Slot < ((Dfs & BIT0) ? 8U : 1U); Slot++) {
    UINT32 Offset = (Dfs & BIT0) ? 0x28 + Slot * 4 : 0x10;
    UINT32 Config = MmioRead32 (Port->Branch + Offset);
    if (Config == MAX_UINT32) {
      return EFI_DEVICE_ERROR;
    }
    if ((Config & 0x371F) == 1) {
      State->Xo |= 1U << Slot;
    }
  }
  return EFI_SUCCESS;
}

STATIC UINT8 *
Record (QUP_CLOCK *Clock, CONST QUP_PORT *Port)
{
  UINT8 *Base = (UINT8 *)Clock - 0x1F108;
  return Base + 0x1F368 + (Port->Id & 0xFFFF) * 0x68;
}

STATIC EFI_STATUS
Bind (QUP_CLOCK **Clock)
{
  UINT32     Matched;
  UINT32     InUse;
  VOID       *Interface;
  EFI_STATUS Status = MuyuLinkClockBind (&Interface, &Matched, &InUse);
  if (Status != EFI_SUCCESS) {
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }
  UINT8 *Base = (UINT8 *)Interface - 0x1F108;
  for (UINTN Wrap = 0; Wrap < ARRAY_SIZE (mShared); Wrap++) {
    for (UINTN Index = 0; Index < ARRAY_SIZE (mOffsets); Index++) {
      UINT64 *Entry = (UINT64 *)(Base + 0x1F368 + mShared[Wrap].Slot[Index] * 0x68);
      if ((Entry[3] != mShared[Wrap].Branch + mOffsets[Index]) ||
          (Entry[4] != mShared[Wrap].Reset) || (Entry[5] != mShared[Wrap].Vote) ||
          (Entry[6] != mShared[Wrap].Bit[Index]) || (Entry[7] != (UINTN)Base + 0x32518)) {
        return EFI_UNSUPPORTED;
      }
    }
  }
  for (UINTN Index = 0; Index < ARRAY_SIZE (mPorts); Index++) {
    CONST QUP_PORT *Port = &mPorts[Index];
    UINT64         *Entry = (UINT64 *)Record (Interface, Port);
    if ((Entry[0] != (UINTN)Base + Port->Label) ||
        (CompareMem (Base + Port->Label, Port->Name, sizeof ("gcc_qupv3_wrap0_s0_clk")) != 0) ||
        (Entry[1] != (UINTN)Base + Port->Domain) ||
        (*(UINT64 *)(Base + Port->Domain + 0x20) != Port->Branch + 12) ||
        (Entry[3] != Port->Branch) || (Entry[4] != mShared[Port->Bus / 8].Reset) ||
        (Entry[5] != mShared[Port->Bus / 8].Vote) || (Entry[6] != Port->Bit) ||
        (Entry[7] != (UINTN)Base + 0x32518)) {
      return EFI_UNSUPPORTED;
    }
  }
  if ((*(UINT64 *)(Base + 0x32518) != (UINTN)Base + 0xF810) ||
      (*(UINT64 *)(Base + 0x32520) != (UINTN)Base + 0xF83C) ||
      (*(UINT64 *)(Base + 0x32530) != (UINTN)Base + 0xF8A4)) {
    return EFI_UNSUPPORTED;
  }
  *Clock = Interface;
  return EFI_SUCCESS;
}

STATIC BOOLEAN
DomainReady (QUP_CLOCK *Clock, CONST QUP_PORT *Port, BOOLEAN Held)
{
  UINT8  *Entry = Record (Clock, Port);
  UINT8  *Domain = (UINT8 *)Clock - 0x1F108 + Port->Domain;
  UINT16 Refs = *(UINT16 *)(Domain + 0x40);
  return (*(UINT64 *)((UINT8 *)Clock - 0x1F108 + 0x32890) != 0) &&
         (*(UINT32 *)(Entry + 0x10) == 0) &&
         (*(UINT32 *)(Entry + 0x48) == (Held ? 1U : 0U)) &&
         (*(UINT64 *)(Domain + 0x38) != 0) && ((*(UINT32 *)(Domain + 0x18) & BIT9) == 0) &&
         (Refs > (Held ? 1U : 0U)) && (Held || (Refs < MAX_UINT16));
}

EFI_STATUS
MuyuQupInspect (VOID)
{
  QUP_CLOCK  *Clock = NULL;
  CHAR16     Message[160];
  EFI_STATUS Status;

  if (mBusy) {
    return EFI_ALREADY_STARTED;
  }
  mBusy = TRUE;
  Status = Bind (&Clock);
  for (UINTN Index = 0; Index < ARRAY_SIZE (mPorts); Index++) {
    CONST QUP_PORT *Port = &mPorts[Index];
    QUP_SAMPLE     State;
    EFI_STATUS     Check = Sample (Port, &State);
    if ((Check == EFI_SUCCESS) && ((State.Xo == 0) || !BranchOn (State.Branch) ||
                                   ((State.Votes & Port->Bit) == 0))) {
      Check = EFI_NOT_READY;
    }
    UnicodeSPrint (Message, sizeof (Message),
                   L"QUP I2C%u Bind=%r Read=%r Votes=%08x Need=%08x Halt=%x CBCR=%08x XO=%x Parent=%u",
                   Port->Bus, Status, Check, State.Votes, mShared[Port->Bus / 8].Mask | Port->Bit, State.Halted,
                   State.Branch, State.Xo, Clock != NULL && DomainReady (Clock, Port, mHeld[Index] != NULL));
    MuBootLogWrite (Message);
  }
  mBusy = FALSE;
  return Status;
}

STATIC EFI_STATUS
Change (UINTN Index, BOOLEAN Acquire)
{
  CONST QUP_PORT *Port = &mPorts[Index];
  QUP_CLOCK      *Clock = NULL;
  QUP_SAMPLE     Before;
  QUP_SAMPLE     After;
  BOOLEAN        On = FALSE;
  UINTN          Id = 0;
  UINT16         *ParentRefs;
  UINT16         InitialRefs;
  EFI_STATUS     Status;

  if ((mHeld[Index] != NULL) == Acquire) {
    return Acquire ? EFI_ALREADY_STARTED : EFI_NOT_STARTED;
  }
  Status = Bind (&Clock);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  if ((!Acquire && (mHeld[Index] != Clock)) || !DomainReady (Clock, Port, !Acquire)) {
    return EFI_ACCESS_DENIED;
  }
  ParentRefs = (UINT16 *)((UINT8 *)Clock - 0x1F108 + Port->Domain + 0x40);
  InitialRefs = *ParentRefs;
  Status = Sample (Port, &Before);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  if ((((Before.Votes & Port->Bit) != 0) == Acquire) ||
      (Acquire && (((Before.Branch >> 28) != 8) || (Before.Xo == 0)))) {
    return EFI_ACCESS_DENIED;
  }
  if ((Clock->GetId (Clock, Port->Name, &Id) != EFI_SUCCESS) || (Id != Port->Id) ||
      !DomainReady (Clock, Port, !Acquire) || (*ParentRefs != InitialRefs) ||
      (Sample (Port, &After) != EFI_SUCCESS) || (After.Votes != Before.Votes) ||
      (After.Branch != Before.Branch) || (After.Xo != Before.Xo)) {
    return EFI_DEVICE_ERROR;
  }
  Status = (Acquire ? Clock->Enable : Clock->Disable)(Clock, Id);
  if (Status != EFI_SUCCESS) {
    mUncertain = TRUE;
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }
  mHeld[Index] = Acquire ? Clock : NULL;
  if (!DomainReady (Clock, Port, Acquire) || (*ParentRefs != InitialRefs + (Acquire ? 1 : -1)) ||
      (Sample (Port, &After) != EFI_SUCCESS) || (After.Votes != (Before.Votes ^ Port->Bit))) {
    mUncertain = TRUE;
    return EFI_DEVICE_ERROR;
  }
  if (!Acquire) {
    return EFI_SUCCESS;
  }
  if (!BranchOn (After.Branch) || ((Before.Xo & After.Xo) == 0) ||
      (Clock->IsOn (Clock, Id, &On) != EFI_SUCCESS) || (On != TRUE)) {
    return EFI_NOT_READY;
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
Request (UINT32 Bus, BOOLEAN Acquire, BOOLEAN Serialized)
{
  if (mBusy || mUncertain || (Serialized != TRUE)) {
    return EFI_ACCESS_DENIED;
  }
  for (UINTN Index = 0; Index < ARRAY_SIZE (mPorts); Index++) {
    if (mPorts[Index].Bus == Bus) {
      if ((Bus == 0) || (Bus == 12)) {
        return EFI_ACCESS_DENIED;
      }
      mBusy = TRUE;
      EFI_STATUS Status = Change (Index, Acquire);
      if (Acquire && (Status == EFI_NOT_READY) && (mHeld[Index] != NULL)) {
        if (Change (Index, FALSE) != EFI_SUCCESS) {
          mUncertain = TRUE;
          Status = EFI_DEVICE_ERROR;
        }
      }
      mBusy = FALSE;
      return Status;
    }
  }
  return EFI_INVALID_PARAMETER;
}

EFI_STATUS
MuyuQupAcquire (IN UINT32 Bus, IN BOOLEAN ExclusiveEngine, IN BOOLEAN ClockSerialized)
{
  return ExclusiveEngine == TRUE ? Request (Bus, TRUE, ClockSerialized) : EFI_ACCESS_DENIED;
}

EFI_STATUS
MuyuQupRelease (IN UINT32 Bus, IN BOOLEAN ClockSerialized)
{
  return Request (Bus, FALSE, ClockSerialized);
}
