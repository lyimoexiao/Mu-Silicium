#include "MuyuLinkInternal.h"

#include <Library/BaseMemoryLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/LoadedImage.h>

typedef struct {
  UINT64 Revision;
  EFI_STATUS (EFIAPI *GetId)(VOID *This, CONST CHAR8 *Name, UINTN *Id);
  EFI_STATUS (EFIAPI *Enable)(VOID *This, UINTN Id);
  EFI_STATUS (EFIAPI *Disable)(VOID *This, UINTN Id);
  UINTN      IsEnabled;
  EFI_STATUS (EFIAPI *IsOn)(VOID *This, UINTN Id, BOOLEAN *On);
  UINTN      Frequency[4];
  EFI_STATUS (EFIAPI *GetDomain)(VOID *This, CONST CHAR8 *Name, UINTN *Id);
  EFI_STATUS (EFIAPI *EnableDomain)(VOID *This, UINTN Id);
  EFI_STATUS (EFIAPI *DisableDomain)(VOID *This, UINTN Id);
  UINTN      LowPowerAndDivider[3];
  EFI_STATUS (EFIAPI *Reset)(VOID *This, UINTN Id, UINT32 Assert);
} LINK_CLOCK;

STATIC_ASSERT (OFFSET_OF (LINK_CLOCK, GetDomain) == 0x50, "Clock domain ABI");
STATIC_ASSERT (OFFSET_OF (LINK_CLOCK, Reset) == 0x80, "Clock reset ABI");

STATIC EFI_GUID mLinkClockGuid = { 0x241afae6, 0x885f, 0x4f6c, { 0xa7, 0xea, 0xc2, 0x8e, 0xab, 0x79, 0xc3, 0xe5 } };

STATIC CONST struct {
  UINT32 Id;
  UINT32 Label;
  UINT32 Branch;
  UINT32 Reset;
  UINT32 Vote;
  UINT32 Mask;
  CHAR8  Name[32];
} mResources[] = {
  { 0x20017, 0x15A24, 0x16B004, 0,        0x15214C, BIT0,  "gcc_pcie_0_gdsc" },
  { 0x20018, 0x15A34, 0x16C000, 0,        0x15214C, BIT1,  "gcc_pcie_0_phy_gdsc" },
  { 0x100C6, 0x1441C, 0x110058, 0,        0x152008, BIT6,  "gcc_cnoc_pcie_sf_axi_clk" },
  { 0x100EE, 0x147A9, 0x16B03C, 0x16B000, 0x152008, BIT3,  "gcc_pcie_0_aux_clk" },
  { 0x100D2, 0x14526, 0x16B038, 0x16B000, 0x152008, BIT2,  "gcc_pcie_0_cfg_ahb_clk" },
  { 0x100C8, 0x1444F, 0x16B02C, 0x16B000, 0x152008, BIT1,  "gcc_pcie_0_mstr_axi_clk" },
  { 0x100CB, 0x14489, 0x16B020, 0x16B000, 0x152008, BIT0,  "gcc_pcie_0_slv_axi_clk" },
  { 0x100CC, 0x144A0, 0x16B01C, 0x16B000, 0x152008, BIT5,  "gcc_pcie_0_slv_q2a_axi_clk" },
  { 0x100C7, 0x14435, 0x110074, 0,        0x152000, BIT19, "gcc_ddrss_pcie_sf_qtb_clk" },
  { 0x100C5, 0x14401, 0x110064, 0,        0x152000, BIT12, "gcc_aggre_noc_pcie_axi_clk" },
  { 0x100BD, 0x1434B, 0x1FF1100, 0,       0,        0,     "tcsr_pcie_2l_clkref_en" },
  { 0x100EF, 0x147BC, 0x16B054, 0x16B000, 0x152000, BIT22, "gcc_pcie_0_phy_rchng_clk" },
  { 0x100F0, 0x147D5, 0x16B048, 0x16B000, 0x152008, BIT4,  "gcc_pcie_0_pipe_clk" },
  { 0x100AA, 0x14193, 0,        0x16C01C, 0,        0,     "gcc_pcie_0_phy_bcr" }
};

STATIC_ASSERT (ARRAY_SIZE (mResources) == LinkClockCount, "RC0 resources");

STATIC
BOOLEAN
CheckResources (
  UINT8  *Base,
  UINT32 *Matched,
  UINT32 *InUse
  )
{
  for (UINTN Index = 0; Index < ARRAY_SIZE (mResources); Index++) {
    UINTN  Slot = mResources[Index].Id & 0xFFFF;
    BOOLEAN Domain = Index <= LinkPhyDomain;
    UINT8  *Entry = Base + (Domain ? 0x28780 + Slot * 0x70 : 0x1F368 + Slot * 0x68);
    UINT64 *Gate = (UINT64 *)(Entry + (Domain ? 0x10 : 0x18));
    UINT16 *Refs = (UINT16 *)(Entry + 0x48);
    UINTN  Length = 0;

    while ((Length < sizeof (mResources[Index].Name)) && (mResources[Index].Name[Length] != '\0')) {
      Length++;
    }
    if ((Length == sizeof (mResources[Index].Name)) ||
        (*(UINT64 *)Entry != (UINTN)Base + mResources[Index].Label) ||
        (CompareMem (Base + mResources[Index].Label, mResources[Index].Name, Length + 1) != 0) ||
        (Gate[0] != mResources[Index].Branch) || (Gate[1] != mResources[Index].Reset) ||
        (Gate[2] != mResources[Index].Vote) || ((UINT32)Gate[3] != mResources[Index].Mask) ||
        (Gate[4] != (UINTN)Base + (Domain ? 0x32600 : 0x32518)) ||
        (Refs[0] == MAX_UINT16) || (Refs[1] == MAX_UINT16)) {
      continue;
    }
    *Matched |= 1U << Index;
    if ((Refs[0] | Refs[1]) != 0) {
      *InUse |= 1U << Index;
    }
  }
  return *Matched == (1U << LinkClockCount) - 1;
}

typedef enum {
  ResolveId, VoteOn, VoteOff, ReadState, AssertReset, ReleaseReset
} CLOCK_OPERATION;

typedef struct {
  MUYU_LINK          *Link;
  MUYU_LINK_CLOCK_ID Index;
  CLOCK_OPERATION    Operation;
  CONST CHAR8        *Name;
  BOOLEAN            Called;
  EFI_STATUS         Result;
} CLOCK_REQUEST;

STATIC
EFI_STATUS
EFIAPI
CallClock (
  VOID *Request
  )
{
  CLOCK_REQUEST *Call = Request;
  MUYU_LINK     *Link = Call->Link;
  LINK_CLOCK    *Clock = Link->Clock;
  UINTN         *Id = &Link->Id[Call->Index];
  BOOLEAN       Domain = Call->Index <= LinkPhyDomain;
  BOOLEAN       On = FALSE;

  if (Call->Called) {
    Call->Result = EFI_ALREADY_STARTED;
    return Call->Result;
  }
  Call->Called = TRUE;
  switch (Call->Operation) {
    case ResolveId:
      Call->Result = (Domain ? Clock->GetDomain : Clock->GetId)(Clock, Call->Name, Id);
      break;
    case VoteOn:
      Call->Result = (Domain ? Clock->EnableDomain : Clock->Enable)(Clock, *Id);
      break;
    case VoteOff:
      Call->Result = (Domain ? Clock->DisableDomain : Clock->Disable)(Clock, *Id);
      break;
    case ReadState:
      Call->Result = Clock->IsOn (Clock, *Id, &On);
      if ((Call->Result == EFI_SUCCESS) && (On != TRUE)) {
        Call->Result = EFI_NOT_READY;
      }
      break;
    case AssertReset:
    case ReleaseReset:
      Call->Result = Clock->Reset (Clock, *Id, Call->Operation == AssertReset);
      break;
    default:
      Call->Result = EFI_INVALID_PARAMETER;
  }
  return Call->Result;
}

STATIC
EFI_STATUS
GuardedCall (
  MUYU_LINK          *Link,
  MUYU_LINK_CLOCK_ID Index,
  CLOCK_OPERATION    Operation,
  CONST CHAR8        *Name
  )
{
  CLOCK_REQUEST Request = { Link, Index, Operation, Name, FALSE, EFI_ABORTED };
  EFI_STATUS    Status;

  LINK_REQUIRE (MuyuLinkCheck (Link));
  Status = Link->Services->GuardClock (Link->Services->Context, CallClock, &Request);
  if (!Request.Called || (Status != Request.Result)) {
    Link->Uncertain = TRUE;
    return EFI_ERROR (Status) ? Status : EFI_ABORTED;
  }
  return Status;
}

STATIC
BOOLEAN
MatchesClock (
  IN UINT8 *Base
  )
{
  LINK_CLOCK *Clock = (LINK_CLOCK *)(Base + 0x1F108);
  UINT32     Crc;

  return (Clock->Revision == 0x1000A) &&
         ((UINTN)Clock->GetId == (UINTN)Base + 0x14DC) &&
         ((UINTN)Clock->Enable == (UINTN)Base + 0x151C) &&
         ((UINTN)Clock->Disable == (UINTN)Base + 0x1560) &&
         ((UINTN)Clock->IsOn == (UINTN)Base + 0x15E4) &&
         (Clock->GetDomain == Clock->GetId) && (Clock->EnableDomain == Clock->Enable) &&
         (Clock->DisableDomain == Clock->Disable) &&
         ((UINTN)Clock->Reset == (UINTN)Base + 0x17CC) &&
         (*(CONST UINT64 *)(Base + 0x32710) != 0) &&
         (*(CONST UINT64 *)(Base + 0x32800) == (UINTN)Base + 0x29780) &&
         (*(CONST UINT64 *)(Base + 0x297A0) == (UINTN)Base + 0x1F368) &&
         (*(CONST UINT32 *)(Base + 0x297A8) == 332) &&
         (*(CONST UINT64 *)(Base + 0x297E0) == (UINTN)Base + 0x28780) &&
         (*(CONST UINT32 *)(Base + 0x297E8) == 36) && ((Base[0x297ED] & BIT3) == 0) &&
         (gBS->CalculateCrc32 (Base + 0x14DC, 0x180C - 0x14DC, &Crc) == EFI_SUCCESS) &&
         (Crc == 0x37531E24) &&
         (gBS->CalculateCrc32 (Base + 0x4000, 0xE000, &Crc) == EFI_SUCCESS) &&
         (Crc == 0xE181BF1C);
}

STATIC
EFI_STATUS
FindProvider (
  EFI_GUID *Guid,
  UINTN    Size,
  UINTN    Offset,
  UINT8    **Base
  )
{
  EFI_HANDLE                *Handles = NULL;
  EFI_LOADED_IMAGE_PROTOCOL *Image;
  EFI_STATUS                Status;
  UINTN                     Count = 0;
  VOID                      *Interface = NULL;

  *Base = NULL;
  if ((gBS == NULL) || (gBS->LocateHandleBuffer == NULL) ||
      (gBS->OpenProtocol == NULL) || (gBS->CalculateCrc32 == NULL)) {
    return EFI_UNSUPPORTED;
  }
  Status = gBS->LocateHandleBuffer (ByProtocol, Guid, NULL, &Count, &Handles);
  if (Status == EFI_SUCCESS) {
    Status = ((Count == 1) && (Handles != NULL)) ?
             gBS->OpenProtocol (Handles[0], Guid, &Interface, NULL, NULL, EFI_OPEN_PROTOCOL_GET_PROTOCOL) :
             EFI_ACCESS_DENIED;
  }
  if (Handles != NULL) {
    FreePool (Handles);
  }
  if ((Status != EFI_SUCCESS) || (Interface == NULL)) {
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }
  Handles = NULL;
  Count = 0;
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiLoadedImageProtocolGuid, NULL, &Count, &Handles);
  if ((Status == EFI_SUCCESS) && (Handles != NULL)) {
    for (UINTN Index = 0; Index < Count; Index++) {
      Image = NULL;
      if ((gBS->OpenProtocol (Handles[Index], &gEfiLoadedImageProtocolGuid, (VOID **)&Image,
                             NULL, NULL, EFI_OPEN_PROTOCOL_GET_PROTOCOL) != EFI_SUCCESS) ||
          (Image == NULL) || (Image->ImageSize != Size) || (Image->ImageBase == NULL) ||
          (((UINTN)Image->ImageBase & EFI_PAGE_MASK) != 0) ||
          ((UINTN)Image->ImageBase > MAX_UINTN - Size) ||
          ((UINTN)Interface != (UINTN)Image->ImageBase + Offset)) {
        continue;
      }
      *Base = Image->ImageBase;
      break;
    }
  }
  if (Handles != NULL) {
    FreePool (Handles);
  }
  return (*Base != NULL) ? EFI_SUCCESS : (EFI_ERROR (Status) ? Status : EFI_UNSUPPORTED);
}

EFI_STATUS
MuyuLinkClockBind (
  VOID   **Interface,
  UINT32 *Matched,
  UINT32 *InUse
  )
{
  UINT8 *Base;

  *Interface = NULL;
  *Matched = 0;
  *InUse = 0;
  LINK_REQUIRE (FindProvider (&mLinkClockGuid, 0x35000, 0x1F108, &Base));
  if (!MatchesClock (Base) || !CheckResources (Base, Matched, InUse)) {
    return EFI_UNSUPPORTED;
  }
  *Interface = Base + 0x1F108;
  return EFI_SUCCESS;
}

EFI_STATUS
MuyuLinkPowerLevels (
  UINT32 *Cx,
  UINT32 *Mx
  )
{
  typedef EFI_STATUS (EFIAPI *TRANSLATE)(VOID *, CONST CHAR8 *, UINT32, UINT32 *, UINT32 *);
  STATIC EFI_GUID Guid = { 0x3C50E0F7, 0x7D40, 0x4A86, { 0x90, 0x67, 0x11, 0xA2, 0x37, 0x2B, 0xFC, 0x3D } };
  STATIC CONST UINT32 Digests[][3] = {
    { 0x14C0, 0x1514, 0xC6511C2C }, { 0x2398, 0x2510, 0xCC3CEDB6 }, { 0x40FC, 0x4134, 0x1318FF78 }
  };
  STATIC CONST CHAR8 Names[][7] = { "cx.lvl", "mx.lvl" };
  UINT8     *Base;
  TRANSLATE Translate;

  *Cx = *Mx = MAX_UINT32;
  LINK_REQUIRE (FindProvider (&Guid, 0x8000, 0x60A8, &Base));
  if ((*(UINT64 *)(Base + 0x60A8) != 0x10000) ||
      (*(UINT64 *)(Base + 0x60C0) != (UINTN)Base + 0x14C0) ||
      (*(UINT64 *)(Base + 0x6408) != (UINTN)Base + 0x6150) || (Base[0x6410] != 1)) {
    return EFI_UNSUPPORTED;
  }
  for (UINTN Index = 0; Index < ARRAY_SIZE (Digests); Index++) {
    UINT32 Crc;
    LINK_REQUIRE (gBS->CalculateCrc32 (Base + Digests[Index][0], Digests[Index][1] - Digests[Index][0], &Crc));
    if (Crc != Digests[Index][2]) {
      return EFI_UNSUPPORTED;
    }
  }
  for (UINTN Index = 0; Index < ARRAY_SIZE (Names); Index++) {
    EFI_GCD_MEMORY_SPACE_DESCRIPTOR Space = { 0 };
    UINT64 *Entry = (UINT64 *)(Base + 0x6150 + Index * 24);
    UINT8  *Name = Base + 0x4962 + Index * 7;
    UINT64 Data = Entry[1];

    if ((Entry[0] != (UINTN)Name) || (CompareMem (Name, Names[Index], 7) != 0) ||
        (Entry[2] != 9 + Index) || ((Data & 7) != 0) || (Data < EFI_PAGE_SIZE) ||
        (Data > MAX_UINT64 - 32)) {
      return EFI_COMPROMISED_DATA;
    }
    LINK_REQUIRE (gDS->GetMemorySpaceDescriptor (Data, &Space));
    if ((Space.GcdMemoryType != EfiGcdMemoryTypeSystemMemory) || ((Space.Attributes & EFI_MEMORY_RP) != 0) ||
        (Space.Length < 32) || (Space.Length - 1 > MAX_UINT64 - Space.BaseAddress) ||
        (Space.BaseAddress > Data) || (Data - Space.BaseAddress > Space.Length - 32)) {
      return EFI_ACCESS_DENIED;
    }
  }
  Translate = *(TRANSLATE *)(Base + 0x60C0);
  for (UINTN Index = 0; Index < ARRAY_SIZE (Names); Index++) {
    UINT32 Selected = MAX_UINT32;
    UINT32 *Level = (Index == 0) ? Cx : Mx;

    LINK_REQUIRE (Translate (Base + 0x60A8, Names[Index], 0x40, &Selected, Level));
    if ((Selected != 0x40) || (*Level != 2)) {
      return EFI_NOT_READY;
    }
  }
  return EFI_SUCCESS;
}

EFI_STATUS
MuyuLinkCestaId (
  VOID  *Interface,
  UINTN *Id
  )
{
  LINK_CLOCK *Clock = Interface;
  UINT8      *Base = (UINT8 *)Interface - 0x1F108;
  UINT64     *Cesta = (UINT64 *)(Base + 0x315D0);
  UINT32     Crc;

  *Id = 0;
  if ((*(UINT64 *)(Base + 0x12140) != (UINTN)Base + 0x6D68) ||
      (*(UINT64 *)(Base + 0x29828) != (UINTN)Base + 0x29770) ||
      (*(UINT32 *)(Base + 0x29830) != 2) ||
      (*(UINT64 *)(Base + 0x29770) != (UINTN)Base + 0x31548) ||
      (*(UINT64 *)(Base + 0x29778) != (UINTN)Cesta) ||
      (*(UINT64 *)(Base + 0x31548) != (UINTN)Base + 0x15B21) ||
      (CompareMem (Base + 0x15B21, "cam_cesta", sizeof ("cam_cesta")) != 0) ||
      (Cesta[0] != (UINTN)Base + 0x15B4A) ||
      (CompareMem (Base + 0x15B4A, "pcie_cesta", sizeof ("pcie_cesta")) != 0) ||
      (Cesta[1] != 0x1D05000) || (Cesta[2] != 0x1D06A00) || (Cesta[3] != 0x1D06810) ||
      (Cesta[8] != (UINTN)Base + 0x1CED8) || (Cesta[9] != 106) ||
      (Cesta[10] != (UINTN)Base + 0x1D080) || (Cesta[11] != 21) ||
      (Cesta[12] != (UINTN)Base + 0x1D0D8) || (Cesta[13] != 84) ||
      (Cesta[14] != 0) || ((UINT32)Cesta[15] != 0) || ((Cesta[16] & BIT0) != 0) ||
      (gBS->CalculateCrc32 (Base + 0x1CED8, 0x1D0D4 - 0x1CED8, &Crc) != EFI_SUCCESS) ||
      (Crc != 0x0708A7F3)) {
    return EFI_UNSUPPORTED;
  }
  LINK_REQUIRE (Clock->GetDomain (Clock, "pcie_cesta", Id));
  return (*Id == 0x60001) ? EFI_SUCCESS : EFI_COMPROMISED_DATA;
}

EFI_STATUS
MuyuLinkClockResolve (
  MUYU_LINK *Link
  )
{
  for (UINTN Index = 0; Index < ARRAY_SIZE (mResources); Index++) {
    Link->Id[Index] = 0;
    LINK_REQUIRE (GuardedCall (Link, (MUYU_LINK_CLOCK_ID)Index, ResolveId, mResources[Index].Name));
    if (Link->Id[Index] != mResources[Index].Id) {
      return EFI_UNSUPPORTED;
    }
  }
  return EFI_SUCCESS;
}

EFI_STATUS
MuyuLinkClockVote (
  MUYU_LINK          *Link,
  MUYU_LINK_CLOCK_ID Index,
  BOOLEAN            Acquire
  )
{
  EFI_STATUS Status;

  if ((UINTN)Index >= LinkPhyReset) {
    return EFI_INVALID_PARAMETER;
  }
  UINT32 Bit = 1U << Index;
  if (((Link->Votes & Bit) != 0) == Acquire) {
    return EFI_SUCCESS;
  }
  Status = GuardedCall (Link, Index, Acquire ? VoteOn : VoteOff, NULL);
  if (Status != EFI_SUCCESS) {
    Link->Uncertain = TRUE;
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }
  if (!Acquire) {
    Link->Votes &= ~Bit;
    return EFI_SUCCESS;
  }
  Link->Votes |= Bit;
  return GuardedCall (Link, Index, ReadState, NULL);
}

EFI_STATUS
MuyuLinkClockReset (
  MUYU_LINK          *Link,
  MUYU_LINK_CLOCK_ID Index,
  BOOLEAN            Assert
  )
{
  EFI_STATUS Status;

  if ((Index != LinkMaster) && (Index != LinkPhyReset)) {
    return EFI_INVALID_PARAMETER;
  }
  Status = GuardedCall (Link, Index, Assert ? AssertReset : ReleaseReset, NULL);
  if (Status != EFI_SUCCESS) {
    Link->Uncertain = TRUE;
  }
  return Status;
}
