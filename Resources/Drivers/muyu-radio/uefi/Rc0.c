#include "Rc0.h"

static CONST UINT32 Ranges[RcRegionCount][2] = {
  {0x01c00000, 0x3000}, {0x01c06000, 0x2000}, {0x60000000, 0x1000},
  {0x60001000, 0x1000}, {0x60100000, 0x100000}, {0x01d07000, 0x4000},
  {0x01d01000, 0x6000}
};

static EFI_STATUS CheckRange (EFI_GET_MEMORY_SPACE_DESCRIPTOR Query, CONST RC0_OWNER *Owner,
                              RC0_REGION *Region)
{
  while (Region->Checked < Region->Length) {
    UINT64 Address = Region->Address + Region->Checked;
    EFI_GCD_MEMORY_SPACE_DESCRIPTOR Space = {0};
    EFI_STATUS Status = Query (Address, &Space);
    if (Status != EFI_SUCCESS) return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
    if (Space.BaseAddress > Address || Space.Length == 0 ||
        Space.Length - 1 > MAX_UINT64 - Space.BaseAddress ||
        Address - Space.BaseAddress >= Space.Length ||
        ((Space.BaseAddress | Space.Length) & 0xfff)) return EFI_COMPROMISED_DATA;
    if (Space.GcdMemoryType == EfiGcdMemoryTypeNonExistent) return EFI_NOT_FOUND;
    if (Space.GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo) return EFI_ACCESS_DENIED;
    if (!Space.ImageHandle || !Owner->Image) return EFI_NOT_READY;
    if (Space.ImageHandle != Owner->Image || Space.DeviceHandle != Owner->Device)
      return EFI_ACCESS_DENIED;
    if (!(Space.Capabilities & EFI_MEMORY_UC) ||
        (Space.Attributes & (EFI_CACHE_ATTRIBUTE_MASK | EFI_MEMORY_RP)) != EFI_MEMORY_UC)
      return EFI_ACCESS_DENIED;
    UINT64 Available = Space.Length - (Address - Space.BaseAddress);
    Region->Checked += MIN (Region->Length - Region->Checked, Available);
  }
  return EFI_SUCCESS;
}

EFI_STATUS Rc0CheckRanges (CONST RC0_MAP *Map, RC0_REGION Regions[RcRegionCount])
{
  if (!Map || !Map->Query || !Regions) return EFI_INVALID_PARAMETER;
  EFI_STATUS First = EFI_SUCCESS;
  for (UINTN Index = 0; Index < RcRegionCount; Index++) {
    RC0_REGION *Region = &Regions[Index];
    Region->Address = Ranges[Index][0];
    Region->Length = Ranges[Index][1];
    Region->Checked = 0;
    CONST RC0_OWNER *Owner = Index >= RcSm ? &Map->Sequencer : &Map->Controller;
    Region->Status = CheckRange (Map->Query, Owner, Region);
    if (First == EFI_SUCCESS) First = Region->Status;
  }
  return First;
}

static EFI_STATUS CheckBinding (CONST RC0_ROOT_BINDING *Root)
{
  if (!Root->Bridge || !Root->ExpectedParent || !Root->ExpectedRead ||
      Root->Bridge->SegmentNumber || Root->Bridge->ParentHandle != Root->ExpectedParent ||
      Root->Bridge->Pci.Read != Root->ExpectedRead) return EFI_ACCESS_DENIED;
  return EFI_SUCCESS;
}

typedef struct {
  CONST RC0_SESSION *Session;
  UINT64 Generation;
  UINT32 Link;
} RC0_TRANSACTION;

static EFI_STATUS CheckSession (CONST RC0_SESSION *Session)
{
  if (!Session || !Session->Sample || (Session->Root && Session->Load))
    return EFI_INVALID_PARAMETER;
  if (!Session->Root && !Session->Load) return EFI_NOT_FOUND;
  if (Session->Root && CheckBinding (Session->Root) != EFI_SUCCESS) return EFI_ACCESS_DENIED;
  CONST MUYU_BACKEND *Power = Session->Power;
  if (!Power || Power->VerifiedProfile != MUYU_STOCK_VRM || Power->VerifiedSharedVotes != 1 ||
      Power->VerifiedWlanPdc != 1 || Power->VerifiedPhySupplies != 1 || Power->VerifiedCesta != 1)
    return EFI_ACCESS_DENIED;
  RC0_REGION Regions[RcRegionCount];
  return Rc0CheckRanges (&Session->Map, Regions);
}

static EFI_STATUS CheckLink (RC0_TRANSACTION *Transaction, UINT32 Bus, UINT32 Offset,
                             MUYU_CFG_READ *Read)
{
  CONST RC0_SESSION *Session = Transaction->Session;
  MUYU_RC0_SNAPSHOT State = {0};
  UINT64 Generation = 0;
  EFI_STATUS Status = Session->Sample (Session->SampleContext, &State, &Generation);
  if (Status != EFI_SUCCESS) return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  if (Session->Root && CheckBinding (Session->Root) != EFI_SUCCESS) return EFI_ACCESS_DENIED;
  if (!Generation || !MuyuPlanConfigRead (&State, 0, 1, 0, 0, 4, Read))
    return EFI_NOT_READY;
  UINT32 Link = (State.LinkStatus >> 16) & 0x3ff;
  UINT32 Speed = Link & 15;
  UINT32 Width = Link >> 4;
  if (!Speed || Speed > 3 || !Width || Width > 2) return EFI_NOT_READY;
  if (Transaction->Generation &&
      (Generation != Transaction->Generation || Transaction->Link != Link)) return EFI_MEDIA_CHANGED;
  Transaction->Generation = Generation;
  Transaction->Link = Link;
  if (Offset > 252 || !MuyuPlanConfigRead (&State, 0, Bus, 0, Offset, 4, Read))
    return EFI_ACCESS_DENIED;
  return EFI_SUCCESS;
}

static EFI_STATUS ReadDword (RC0_TRANSACTION *Transaction, UINT32 Bus, UINT32 Offset, UINT32 *Value)
{
  MUYU_CFG_READ Read;
  EFI_STATUS Status = CheckLink (Transaction, Bus, Offset, &Read);
  if (Status != EFI_SUCCESS) return Status;
  CONST RC0_SESSION *Session = Transaction->Session;
  *Value = MAX_UINT32;
  if (Session->Root) {
    UINT64 Address = ((UINT64)Bus << 24) | Offset;
    Status = Session->Root->ExpectedRead (Session->Root->Bridge, EfiPciWidthUint32, Address, 1, Value);
  } else {
    Status = Session->Load (Session->LoadContext, Read.Address, Value);
  }
  if (Status != EFI_SUCCESS) return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  if (Offset == 0) {
    if ((UINT16)*Value == 1) return EFI_NOT_READY;
    if ((UINT16)*Value == 0xffff || !(UINT16)*Value) return EFI_NOT_FOUND;
    if (Bus == 1 && *Value != 0x110717cb) return EFI_UNSUPPORTED;
  }
  if (*Value == MAX_UINT32) return EFI_DEVICE_ERROR;
  return EFI_SUCCESS;
}

EFI_STATUS Rc0ReadConfig (CONST RC0_SESSION *Session, UINT32 Segment, UINT64 PciAddress,
                          EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL_WIDTH Width, UINTN Count, VOID *Buffer)
{
  if (!Buffer || !Count) return EFI_INVALID_PARAMETER;
  if (Segment || (PciAddress & ~0x010000ffULL) || (UINT32)Width > EfiPciWidthUint32)
    return EFI_UNSUPPORTED;
  UINT32 Bus = (UINT32)(PciAddress >> 24);
  UINT32 Offset = (UINT8)PciAddress;
  UINT32 Size = 1U << Width;
  if ((Offset & (Size - 1)) || Count > (256 - Offset) / Size) return EFI_INVALID_PARAMETER;
  EFI_STATUS Status = CheckSession (Session);
  if (Status != EFI_SUCCESS) return Status;
  RC0_TRANSACTION Transaction = { Session, 0, 0 };
  UINT8 Pending[256];
  UINT32 Length = (UINT32)Count * Size;
  UINT32 Value = 0;
  for (UINT32 Index = 0; Index < Length; Index++) {
    UINT32 Byte = Offset + Index;
    if (!Index || !(Byte & 3)) {
      Status = ReadDword (&Transaction, Bus, Byte & ~3U, &Value);
      if (Status != EFI_SUCCESS) return Status;
    }
    Pending[Index] = (UINT8)(Value >> (8 * (Byte & 3)));
  }
  MUYU_CFG_READ Read;
  Status = CheckLink (&Transaction, Bus, Offset & ~3U, &Read);
  if (Status != EFI_SUCCESS) return Status;
  for (UINT32 Index = 0; Index < Length; Index++) ((UINT8 *)Buffer)[Index] = Pending[Index];
  return EFI_SUCCESS;
}

static EFI_STATUS ReadField (RC0_TRANSACTION *Transaction, UINT32 Bus, UINT32 Offset, UINT8 *Header)
{
  UINT32 Value;
  EFI_STATUS Status = ReadDword (Transaction, Bus, Offset, &Value);
  if (Status != EFI_SUCCESS) return Status;
  for (UINT32 Index = 0; Index < 4; Index++) Header[Offset + Index] = (UINT8)(Value >> (8 * Index));
  return EFI_SUCCESS;
}

static EFI_STATUS ReadPort (RC0_TRANSACTION *Transaction, UINT32 Bus, UINT8 *Header)
{
  CONST UINT32 Fields[] = {0, 8, 12, Bus ? 0x2cU : 0x18U, 4, 0x34};
  for (UINTN Index = 0; Index < ARRAY_SIZE (Fields); Index++) {
    EFI_STATUS Status = ReadField (Transaction, Bus, Fields[Index], Header);
    if (Status != EFI_SUCCESS) return Status;
    switch (Fields[Index]) {
      case 8:
        if (Header[10] != (Bus ? 0x80 : 4) || Header[11] != (Bus ? 2 : 6)) return EFI_UNSUPPORTED;
        break;
      case 12:
        if (Header[14] != (Bus ? 0 : 1)) return EFI_UNSUPPORTED;
        break;
      case 0x18:
        if (Header[24] || Header[25] != 1 || Header[26] != 1) return EFI_UNSUPPORTED;
        break;
      case 4:
        if (!(Header[6] & 0x10)) return EFI_UNSUPPORTED;
        break;
    }
  }

  UINT64 Occupied = 0;
  UINT32 Express = 0;
  UINT32 Msi = 0;
  for (UINT32 Cap = Header[0x34]; Cap; Cap = Header[Cap + 1]) {
    if (Cap < 0x40 || (Cap & 3) || (Occupied & (1ULL << (Cap / 4)))) return EFI_COMPROMISED_DATA;
    EFI_STATUS Status = ReadField (Transaction, Bus, Cap, Header);
    if (Status != EFI_SUCCESS) return Status;
    UINT32 Bytes = 4;
    if (Header[Cap] == 0x10) {
      if (Express || Cap > 0xec || (Header[Cap + 2] >> 4) != (Bus ? 0 : 4) ||
          !(Header[Cap + 2] & 15)) return EFI_COMPROMISED_DATA;
      Express = Cap;
      Bytes = 0x14;
    } else if (Header[Cap] == 5) {
      if (Msi || ((Header[Cap + 2] >> 1) & 7) > 5) return EFI_COMPROMISED_DATA;
      Msi = Cap;
      Bytes = 10 + ((Header[Cap + 2] & 0x80) ? 4 : 0) + ((Header[Cap + 3] & 1) ? 10 : 0);
    }
    if (Cap + Bytes > 256) return EFI_COMPROMISED_DATA;
    UINT64 Mask = ((1ULL << ((Bytes + 3) / 4)) - 1) << (Cap / 4);
    if (Occupied & Mask) return EFI_COMPROMISED_DATA;
    Occupied |= Mask;
  }
  if (!Express || (Bus && !Msi)) return EFI_UNSUPPORTED;
  EFI_STATUS Status = ReadField (Transaction, Bus, Express + 0x10, Header);
  if (Status != EFI_SUCCESS) return Status;
  UINT32 Link = Header[Express + 0x12] | ((UINT32)Header[Express + 0x13] << 8);
  if ((Link & 0x800) || (Link & 0x3ff) != Transaction->Link) return EFI_NOT_READY;
  return EFI_SUCCESS;
}

EFI_STATUS Rc0Identify (CONST RC0_SESSION *Session, MUYU_ENDPOINT_INFO *Info)
{
  if (!Info) return EFI_INVALID_PARAMETER;
  EFI_STATUS Status = CheckSession (Session);
  if (Status != EFI_SUCCESS) return Status;
  RC0_TRANSACTION Transaction = { Session, 0, 0 };
  UINT8 Root[256] = {0};
  UINT8 Endpoint[256] = {0};
  Status = ReadPort (&Transaction, 0, Root);
  if (Status != EFI_SUCCESS) return Status;
  Status = ReadPort (&Transaction, 1, Endpoint);
  if (Status != EFI_SUCCESS) return Status;
  MUYU_CFG_READ Read;
  Status = CheckLink (&Transaction, 1, 0, &Read);
  if (Status != EFI_SUCCESS) return Status;
  if (!MuyuCheckEndpoint (Root, sizeof (Root), Endpoint, sizeof (Endpoint), Info))
    return EFI_COMPROMISED_DATA;
  return EFI_SUCCESS;
}
