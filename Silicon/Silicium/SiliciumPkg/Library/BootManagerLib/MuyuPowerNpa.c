#include <PiDxe.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MuBootLog.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/LoadedImage.h>

#include "MuyuPowerInternal.h"

typedef struct {
  CHAR8 Name[9];
  UINT32 Address;
  UINT32 Query;
  UINT32 Slave;
} CMD_REQUEST;

typedef struct {
  CHAR8 Name[9];
  UINT32 Address;
  UINT32 Priority[2];
  UINT32 Length;
  UINT16 Version;
} CMD_RESPONSE;

typedef struct {
  UINT32 Type;
  UINT32 Reserved;
  UINT64 Data;
} NPA_RESULT;

typedef EFI_STATUS (EFIAPI *CMD_QUERY)(VOID *, CMD_REQUEST *, CMD_RESPONSE *, VOID *, UINT32 *);
typedef EFI_STATUS (EFIAPI *NPA_LINK)(CONST CHAR8 *, VOID **);
typedef EFI_STATUS (EFIAPI *NPA_QUERY)(CONST CHAR8 *, UINT32, NPA_RESULT *, UINT32 *);
typedef EFI_STATUS (EFIAPI *NPA_CREATE)(CONST CHAR8 *, CONST CHAR8 *, UINT32, UINT32, VOID *, VOID **);
typedef EFI_STATUS (EFIAPI *NPA_REQUEST)(VOID *, UINT32);
typedef EFI_STATUS (EFIAPI *NPA_DESTROY)(VOID *);

STATIC_ASSERT (sizeof (CMD_REQUEST) == 24, "CmdDb request");
STATIC_ASSERT (sizeof (CMD_RESPONSE) == 32, "CmdDb response");
STATIC_ASSERT (sizeof (NPA_RESULT) == 16, "NPA result");
STATIC_ASSERT (sizeof (UINTN) == 8, "64-bit firmware");

typedef struct {
  EFI_GUID Guid;
  UINT32 Size;
  UINT32 Table;
  UINT32 Revision;
  UINT32 Digest[2][3];
  UINT32 Slot[5][2];
  UINT8 *Base;
} POWER_PROVIDER;

enum { CmdDb, Npa, Rpmh, Pmic, ProviderCount };

STATIC POWER_PROVIDER mProvider[ProviderCount] = {
  {
    { 0x1C34F691, 0xD33D, 0x4E14, { 0xB8, 0xF8, 0x32, 0xC6, 0xC0, 0x29, 0xE9, 0x5B } },
    0x8000, 0x6098, 0x10000,
    { { 0x1438, 0x1698, 0x2BDEA47E }, { 0x1EF0, 0x4744, 0x8FE4C31A } },
    { { 8, 0x1438 } }, NULL
  },
  {
    { 0x79D6C870, 0x725E, 0x489E, { 0xA0, 0xA1, 0x27, 0xE7, 0xA5, 0xD0, 0xCB, 0x35 } },
    0x13000, 0x110B8, 0x10003,
    { { 0x1400, 0x2300, 0x9498B9CE }, { 0x2420, 0xED00, 0xAC3F9A97 } },
    { { 0x10, 0x1440 }, { 0x28, 0x149C }, { 0x78, 0x15DC }, { 0x98, 0x163C }, { 0xB0, 0x16AC } }, NULL
  },
  {
    { 0xE1D0B573, 0xF29F, 0x495D, { 0x93, 0x52, 0xCA, 0x0D, 0xD4, 0x2A, 0x0A, 0x74 } },
    0xF000, 0xD108, 0x10001,
    { { 0x16E8, 0x1A20, 0xA98C296C }, { 0x2884, 0x6400, 0x26C6470D } },
    { { 0x78, 0x1928 }, { 0xC0, 0x1A18 } }, NULL
  },
  {
    { 0xEC3AAD30, 0x1036, 0x4767, { 0xAC, 0x14, 0xE6, 0xF7, 0xA6, 0x9B, 0xBE, 0x1E } },
    0x3D000, 0x32708, 1,
    { { 0x3600, 0x3630, 0x8FB9DBBD }, { 0x16C50, 0x1ED84, 0x4411A23F } },
    { { 8, 0x34B8 }, { 0x10, 0x3600 } }, NULL
  }
};

typedef struct {
  VOID *Handle;
  VOID *Resource;
  UINT32 Prior;
  UINT32 Target;
  BOOLEAN Submitted;
} POWER_CLIENT;

STATIC CONST CHAR8 *CONST mNames[PowerCount][2] = {
  { "/pm/smpb1/en", "/pm/smpb1/mV" },
  { "/pm/smpb2/en", "/pm/smpb2/mV" },
  { "/pm/smpb3/en", "/pm/smpb3/mV" },
  { "/pm/smpe3/en", "/pm/smpe3/mV" },
  { "/pm/ldoe4/en", "/pm/ldoe4/mV" },
  { "/pm/ldob7/en", "/pm/ldob7/mV" },
  { "/pm/ldob5/en", "/pm/ldob5/mV" },
  { "/pm/ldob3/en", "/pm/ldob3/mV" },
  { "/pm/ldob4/en", "/pm/ldob4/mV" }
};

STATIC POWER_CLIENT mVotes[PowerCount][2];
STATIC UINT32 mAddresses[PowerNames];
STATIC UINT32 mRoutes[PowerNames];
STATIC BOOLEAN mAvailable;
STATIC BOOLEAN mProvidersReady;
STATIC CONST CHAR8 mClientName[] = "muyu-wcn7850";
STATIC CONST CHAR8 mPdcNames[][9] = { "rfclka1", "bobb1", "ldob18", "vrm.wlan" };
STATIC_ASSERT (ARRAY_SIZE (mPdcNames) + PowerCount == PowerNames, "PDC resource count");

UINT32
PowerAddress (UINTN Index)
{
  return (mAvailable && (Index < PowerNames)) ? mAddresses[Index] : 0;
}

STATIC
UINT32
Word (CONST VOID *Base, UINTN Offset)
{
  return *(CONST UINT32 *)((CONST UINT8 *)Base + Offset);
}

STATIC
VOID *
Pointer (CONST VOID *Base, UINTN Offset)
{
  return *(VOID *CONST *)((CONST UINT8 *)Base + Offset);
}

STATIC
BOOLEAN
Readable (CONST VOID *PointerValue, UINTN Length)
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Space;
  UINTN Start = (UINTN)PointerValue;

  return (Start >= EFI_PAGE_SIZE) && (Start <= MAX_UINTN - Length) &&
         (gDS->GetMemorySpaceDescriptor (Start, &Space) == EFI_SUCCESS) &&
         (Space.GcdMemoryType == EfiGcdMemoryTypeSystemMemory) &&
         ((Space.Attributes & EFI_MEMORY_RP) == 0) && (Space.BaseAddress <= Start) &&
         (Space.Length >= Length) && (Start - Space.BaseAddress <= Space.Length - Length);
}

STATIC
BOOLEAN
Object (CONST VOID *Base, UINTN Length)
{
  return (((UINTN)Base & 7) == 0) && Readable (Base, Length);
}

STATIC
VOID *
Method (UINTN Provider, UINTN Offset)
{
  return Pointer (mProvider[Provider].Base + mProvider[Provider].Table, Offset);
}

STATIC
EFI_STATUS
Bind (POWER_PROVIDER *Provider, EFI_HANDLE *Images, UINTN ImageCount)
{
  EFI_HANDLE *Handles = NULL;
  UINTN Count = 0;
  VOID *Interface = NULL;
  EFI_STATUS Status;

  Provider->Base = NULL;
  Status = gBS->LocateHandleBuffer (ByProtocol, &Provider->Guid, NULL, &Count, &Handles);
  if (!EFI_ERROR (Status) && (Handles != NULL)) {
    if ((Status == EFI_SUCCESS) && (Count == 1)) {
      Status = gBS->HandleProtocol (Handles[0], &Provider->Guid, &Interface);
    } else {
      Status = EFI_UNSUPPORTED;
    }
    FreePool (Handles);
  }
  if ((Status != EFI_SUCCESS) || (Interface == NULL)) {
    return EFI_ERROR (Status) ? Status : EFI_COMPROMISED_DATA;
  }
  for (UINTN Index = 0; Index < ImageCount; Index++) {
    EFI_LOADED_IMAGE_PROTOCOL *Image = NULL;
    if ((gBS->HandleProtocol (Images[Index], &gEfiLoadedImageProtocolGuid, (VOID **)&Image) != EFI_SUCCESS) ||
        (Image == NULL) || (Image->ImageBase == NULL) || (Image->ImageSize != Provider->Size) ||
        (((UINTN)Image->ImageBase & EFI_PAGE_MASK) != 0) ||
        ((UINTN)Image->ImageBase > MAX_UINTN - Provider->Size)) {
      continue;
    }
    UINT8 *Base = Image->ImageBase;
    if (Base + Provider->Table != Interface) {
      continue;
    }
    if (*(CONST UINT64 *)Interface != Provider->Revision) {
      return EFI_INCOMPATIBLE_VERSION;
    }
    for (UINTN Slot = 0; Slot < ARRAY_SIZE (Provider->Slot); Slot++) {
      CONST UINT32 *Pair = Provider->Slot[Slot];
      if ((Pair[0] != 0) && (Pointer (Interface, Pair[0]) != Base + Pair[1])) {
        return EFI_COMPROMISED_DATA;
      }
    }
    for (UINTN Part = 0; Part < ARRAY_SIZE (Provider->Digest); Part++) {
      CONST UINT32 *Range = Provider->Digest[Part];
      UINT32 Checksum;
      if ((gBS->CalculateCrc32 (Base + Range[0], Range[1] - Range[0], &Checksum) != EFI_SUCCESS) ||
          (Checksum != Range[2])) {
        return EFI_CRC_ERROR;
      }
    }
    Provider->Base = Base;
    return EFI_SUCCESS;
  }
  return EFI_NOT_FOUND;
}

STATIC
EFI_STATUS
Providers (VOID)
{
  EFI_HANDLE *Images = NULL;
  UINTN Count = 0;
  EFI_STATUS Status;
  EFI_STATUS Result[ProviderCount];
  CHAR16 Message[160];

  if ((gBS == NULL) || (gBS->LocateHandleBuffer == NULL) || (gBS->HandleProtocol == NULL) ||
      (gBS->CalculateCrc32 == NULL) || (gDS == NULL) || (gDS->GetMemorySpaceDescriptor == NULL)) {
    return EFI_UNSUPPORTED;
  }
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiLoadedImageProtocolGuid, NULL, &Count, &Images);
  if (EFI_ERROR (Status) || (Images == NULL)) {
    return EFI_ERROR (Status) ? Status : EFI_COMPROMISED_DATA;
  }
  if (Status != EFI_SUCCESS) {
    FreePool (Images);
    return EFI_DEVICE_ERROR;
  }
  for (UINTN Index = 0; Index < ProviderCount; Index++) {
    Result[Index] = Bind (&mProvider[Index], Images, Count);
    if (Status == EFI_SUCCESS) {
      Status = Result[Index];
    }
  }
  FreePool (Images);
  UnicodeSPrint (Message, sizeof (Message), L"Power CmdDb=%r Npa=%r Rpmh=%r Pmic=%r",
                 Result[CmdDb], Result[Npa], Result[Rpmh], Result[Pmic]);
  MuBootLogWrite (Message);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  UINT8 *Base = mProvider[Pmic].Base;
  BOOLEAN Bound = Object (Pointer (Base, 0x38B50), 8);
  UnicodeSPrint (Message, sizeof (Message), L"Power Pmic Dynamic=%x Alt=%x RPMhHandle=%u",
                 Base[0x37A68], Base[0x38A30], Bound);
  MuBootLogWrite (Message);
  if ((Pointer (mProvider[CmdDb].Base, 0x61E8) != (VOID *)(UINTN)0x81C60000) ||
      (Base[0x38A30] != 0) || !Bound || (Pointer (Base, 0x30F18) != Base + 0x1EC04)) {
    return EFI_NOT_READY;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
Command (UINTN Index, POWER_RESOURCE *Resource)
{
  CMD_REQUEST Request = { 0 };
  CMD_RESPONSE Response = { 0 };
  CMD_QUERY Query = (CMD_QUERY)Method (CmdDb, 8);
  UINT8 Aux[5] = { 0 };
  UINT32 Result = MAX_UINT32;
  EFI_STATUS Status;

  CONST CHAR8 *Name = Index < PowerCount ? mPowerRails[Index].Name : mPdcNames[Index - PowerCount];
  CopyMem (Request.Name, Name, sizeof (Request.Name));
  Request.Slave = 4;
  Response.Length = sizeof (Aux);
  Status = Query (mProvider[CmdDb].Base + mProvider[CmdDb].Table, &Request, &Response, Aux, &Result);
  if ((Status != EFI_SUCCESS) || (Result != 0)) {
    return EFI_ERROR (Status) ? Status : (Result == 1 ? EFI_NOT_FOUND : EFI_DEVICE_ERROR);
  }
  Resource->Address = Response.Address;
  Resource->Version = Response.Version;
  if ((CompareMem (Name, Response.Name, sizeof (Request.Name)) != 0) ||
      ((Response.Address & 0xFFFF0003) != 0x40000) || (Response.Address > 0x4FFF4) ||
      ((Response.Version >> 8) > 1) ||
      (((Response.Version >> 8) == 1) && ((Response.Length == 0) || (Response.Length > 4) ||
                                         ((Aux[0] & 15) > 2)))) {
    return EFI_UNSUPPORTED;
  }
  mRoutes[Index] = ((Response.Version >> 8) == 1) ? (Aux[0] & 15) : 3;
  if ((Index < PowerCount) && (mRoutes[Index] == 0)) {
    return EFI_UNSUPPORTED;
  }
  return EFI_SUCCESS;
}

EFI_STATUS
PowerClockRoute (VOID)
{
  UINT32 Checksum;
  CHAR16 Message[112];
  UINT8 *Base = mProvider[Pmic].Base;
  if (!mProvidersReady || (Base == NULL) || (mAddresses[PowerRfClock] == 0) ||
      (gBS->CalculateCrc32 (Base + 0xAADC, 0xB280 - 0xAADC, &Checksum) != EFI_SUCCESS) ||
      (Checksum != 0xB3D33B9A)) {
    return EFI_NOT_READY;
  }
  UINT8 *Clocks = Pointer (Base, 0x37D18);
  if (!Object (Clocks, 0x70) || (Pointer (Clocks, 0x48) != Base + 0x3289C) ||
      !Object (Pointer (Clocks, 0x40), 4) || (Word (Pointer (Clocks, 0x40), 0) != 0)) {
    return EFI_UNSUPPORTED;
  }
  UINT32 First = Word (Clocks, 0x6C) & 0xFFFF;
  UINT32 Index = Clocks[0x26];
  UINT32 Count = Word (Clocks, 0x68);
  UnicodeSPrint (Message, sizeof (Message), L"Power RF1 ClockBase=%x Index=%x Count=%x Subtype=%x",
                 First, Index, Count, Clocks[4]);
  MuBootLogWrite (Message);
  if ((First != 0x5000) || (Index != 4) || (Count <= Index) || (Count > 18) ||
      (Clocks[Index] != 9) || (Clocks[0x12 + Index] >= 0x83) ||
      ((Word (Base, 0x3289C) & 0xFFFF) != 0x100) || ((Word (Base, 0x328A0) & 0xFFFF) != 8) ||
      ((Word (Base, 0x328A8) & 0xFFFF) != 0x46)) {
    return EFI_UNSUPPORTED;
  }
  return EFI_SUCCESS;
}

STATIC
BOOLEAN
Aggregates (VOID *Resource, VOID *RequiredHandle)
{
  UINT32 Required = 0;
  UINT32 Suppressible = 0;
  BOOLEAN Found = RequiredHandle == NULL;
  VOID *Previous = NULL;
  VOID *Client = Pointer (Resource, 0x18);
  for (UINTN Iteration = 0; (Client != NULL) && (Iteration < 128); Iteration++) {
    if (!Object (Client, 0x98) || (Pointer (Client, 0) != Previous) ||
        (Pointer (Client, 0x20) != Resource) || (Word (Client, 0x68) > 1)) {
      return FALSE;
    }
    UINT32 Value = Word (Client, 0x38 + 24 * Word (Client, 0x68));
    if (Word (Client, 0x30) == 0x40) {
      Required = MAX (Required, Value);
    } else if (Word (Client, 0x30) == 0x800) {
      Suppressible = MAX (Suppressible, Value);
    } else {
      return FALSE;
    }
    if (Client == RequiredHandle) {
      Found = TRUE;
    }
    Previous = Client;
    Client = Pointer (Client, 8);
  }
  return Found && (Client == NULL) && (Required == Word (Resource, 0x40)) &&
         (Suppressible == Word (Resource, 0x44)) && (MAX (Required, Suppressible) == Word (Resource, 0x30));
}

STATIC
EFI_STATUS
Inspect (UINTN Index, BOOLEAN Voltage, UINT32 *Value, VOID **Resource)
{
  VOID *Link = NULL;
  UINT8 *Base = mProvider[Pmic].Base;
  CONST CHAR8 *Path = mNames[Index][Voltage];
  NPA_LINK Lookup = (NPA_LINK)Method (Npa, 0x98);
  NPA_QUERY Query = (NPA_QUERY)Method (Npa, 0xB0);
  NPA_RESULT Result = { MAX_UINT32, 0, MAX_UINT32 };
  UINT32 Inner = MAX_UINT32;
  EFI_STATUS Status = Lookup (Path, &Link);

  if ((Status != EFI_SUCCESS) || (Link == NULL)) {
    return EFI_ERROR (Status) ? Status : (Status == EFI_SUCCESS ? EFI_NOT_FOUND : EFI_DEVICE_ERROR);
  }
  if (!Object (Link, 0x20) || !Object (Pointer (Link, 0x18), 0xA8)) {
    return EFI_COMPROMISED_DATA;
  }
  VOID *Current = Pointer (Link, 0x18);
  VOID *Definition = Pointer (Current, 0);
  VOID *Node = Pointer (Current, 0x10);
  VOID *Plugin = Base + 0x30F18;
  if (!Object (Definition, 0x48) || !Object (Node, 0x40) ||
      (Pointer (Node, 8) != Base + 0x1D52C) || (Pointer (Current, 0x28) != Plugin) ||
      (Pointer (Definition, 0x18) != Plugin) || (Word (Definition, 0x10) != 0xFFFF) ||
      (Word (Definition, 0x20) & ~0x201U) || (Pointer (Definition, 0x30) != NULL) ||
      (Pointer (Definition, 0x38) != NULL) || (Word (Current, 0x68) != 0xFFFF)) {
    return EFI_UNSUPPORTED;
  }
  VOID *Metadata = Pointer (Definition, 0x28);
  if (!Object (Metadata, 0x60) || (Pointer (Metadata, 0) != Pointer (Definition, 0)) ||
      !Readable (Pointer (Definition, 0), sizeof ("/pm/ldoe4/en")) ||
      (CompareMem (Pointer (Definition, 0), Path, sizeof ("/pm/ldoe4/en")) != 0) ||
      !Readable (Pointer (Metadata, 0x18), 6) ||
      (CompareMem (Pointer (Metadata, 0x18), mPowerRails[Index].Name, 6) != 0) ||
      (Word (Metadata, 0x30) != 0) || (Word (Metadata, 0x38) != (Voltage ? 1U : 2U)) ||
      (((UINT8 *)Metadata)[0x3C] != 0) || (Word (Metadata, 0x40) != mAddresses[Index]) ||
      (Word (Metadata, 0x44) != (Voltage ? 0U : 4U)) || (Word (Metadata, 0x5C) != mRoutes[Index]) ||
      (Voltage && (mRoutes[Index] == 2))) {
    return EFI_UNSUPPORTED;
  }
  *Resource = Current;
  if (Value == NULL) {
    return EFI_SUCCESS;
  }
  Status = Query (Path, 0, &Result, &Inner);
  if ((Status != EFI_SUCCESS) || (Inner != 0) || (Result.Type != 0) ||
      ((UINT32)Result.Data > (Voltage ? 0xFFFFU : 1U)) ||
      ((UINT32)Result.Data != Word (Current, 0x34))) {
    return EFI_DEVICE_ERROR;
  }
  *Value = (UINT32)Result.Data;
  return EFI_SUCCESS;
}

EFI_STATUS
PowerDiscover (POWER_RESOURCE Resources[PowerCount])
{
  CHAR16 Message[192];
  EFI_STATUS Status;

  mAvailable = FALSE;
  mProvidersReady = FALSE;
  ZeroMem (mAddresses, sizeof (mAddresses));
  ZeroMem (mRoutes, sizeof (mRoutes));
  ZeroMem (Resources, PowerCount * sizeof (*Resources));
  Status = Providers ();
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  mProvidersReady = TRUE;
  for (UINTN Index = 0; Index < PowerNames; Index++) {
    POWER_RESOURCE Extra = { 0 };
    POWER_RESOURCE *Row = Index < PowerCount ? &Resources[Index] : &Extra;
    VOID *Resource;
    EFI_STATUS Database = Command (Index, Row);
    for (UINTN Prior = 0; Prior < Index; Prior++) {
      UINT32 Other = mAddresses[Prior];
      if ((Other != 0) && ((MAX (Other, Row->Address) - MIN (Other, Row->Address)) < 12)) {
        Database = EFI_COMPROMISED_DATA;
      }
    }
    mAddresses[Index] = (Database == EFI_SUCCESS) ? Row->Address : 0;
    if (Index >= PowerCount) {
      UnicodeSPrint (Message, sizeof (Message), L"Power %a Db=%r Addr=%x Ver=%x",
                     mPdcNames[Index - PowerCount], Database, Row->Address, Row->Version);
      MuBootLogWrite (Message);
      continue;
    }
    Row->EnableStatus = (Database == EFI_SUCCESS) ? Inspect (Index, FALSE, &Row->Enable, &Resource) : Database;
    Row->VoltageStatus = (Database == EFI_SUCCESS) ? Inspect (Index, TRUE, &Row->Millivolts, &Resource) : Database;
    if (Status == EFI_SUCCESS) {
      Status = Database;
    }
    UnicodeSPrint (Message, sizeof (Message), L"Power %a Db=%r Addr=%x Ver=%x Route=%u NpaEn=%u/%r mV=%u/%r",
                   mPowerRails[Index].Name, Database, Row->Address, Row->Version, mRoutes[Index], Row->Enable,
                   Row->EnableStatus, Row->Millivolts, Row->VoltageStatus);
    MuBootLogWrite (Message);
  }
  mAvailable = Status == EFI_SUCCESS;
  return Status;
}

STATIC
BOOLEAN
Owns (POWER_CLIENT *Vote)
{
  VOID *Handle = Vote->Handle;
  return Object (Handle, 0x98) && (Pointer (Handle, 0x10) == mClientName) &&
         (Pointer (Handle, 0x20) == Vote->Resource) && (Word (Handle, 0x30) == 0x40) &&
         (Word (Handle, 0x68) <= 1);
}

EFI_STATUS
PowerCheckVotes (VOID)
{
  for (UINTN Index = 0; Index < PowerCount; Index++) {
    for (UINTN Field = 0; Field < 2; Field++) {
      POWER_CLIENT *Vote = &mVotes[Index][Field];
      UINT32 Value;
      VOID *Resource;
      if (Vote->Handle == NULL) {
        continue;
      }
      if (!Vote->Submitted || !Owns (Vote) ||
          (Inspect (Index, (BOOLEAN)Field, &Value, &Resource) != EFI_SUCCESS) ||
          (Resource != Vote->Resource) || (Value != Vote->Target) ||
          !Aggregates (Resource, Vote->Handle) ||
          (Word (Vote->Handle, 0x38 + 24 * Word (Vote->Handle, 0x68)) != Vote->Target)) {
        return EFI_MEDIA_CHANGED;
      }
    }
  }
  return EFI_SUCCESS;
}

EFI_STATUS
PowerRequest (UINTN Index, BOOLEAN Voltage, UINT32 Expected, VOID **Client)
{
  UINT32 Value;
  VOID *Resource;
  EFI_STATUS Status;
  CHAR16 Message[128];

  if (Client == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  *Client = NULL;
  if (!mAvailable || (Voltage > TRUE) ||
      ((Index != PowerL7B) && (Index != PowerL5B) && (Index != PowerL4E) && (Index != PowerS3E)) ||
      (Voltage && ((Index != PowerL4E) || (Expected >= mPowerRails[Index].Minimum)))) {
    return EFI_ACCESS_DENIED;
  }
  POWER_CLIENT *Vote = &mVotes[Index][Voltage];
  if (Vote->Handle != NULL) {
    return EFI_ALREADY_STARTED;
  }
  Status = Inspect (Index, Voltage, &Value, &Resource);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  if ((Value != Expected) || (Word (Resource, 0x40) != Value) ||
      (Word (Resource, 0x30) != Value) || !Aggregates (Resource, NULL)) {
    return EFI_MEDIA_CHANGED;
  }
  NPA_CREATE Create = (NPA_CREATE)Method (Npa, 0x10);
  NPA_REQUEST Request = (NPA_REQUEST)Method (Npa, 0x28);
  Vote->Resource = Resource;
  Vote->Prior = Value;
  Vote->Target = Voltage ? mPowerRails[Index].Minimum : 1;
  Vote->Submitted = FALSE;
  Status = Create (mNames[Index][Voltage], mClientName, 0x40, 0, NULL, &Vote->Handle);
  if (Vote->Handle == NULL) {
    return EFI_ERROR (Status) ? Status : EFI_OUT_OF_RESOURCES;
  }
  *Client = Vote;
  if ((Status != EFI_SUCCESS) || !Owns (Vote)) {
    return EFI_DEVICE_ERROR;
  }
  Status = Inspect (Index, Voltage, &Value, &Resource);
  if ((Status != EFI_SUCCESS) || (Vote->Resource != Resource) || (Value != Expected) ||
      !Aggregates (Resource, Vote->Handle)) {
    return EFI_MEDIA_CHANGED;
  }
  Status = Request (Vote->Handle, Vote->Target);
  if ((Status != EFI_SUCCESS) || !Owns (Vote)) {
    return EFI_DEVICE_ERROR;
  }
  Status = Inspect (Index, Voltage, &Value, &Resource);
  if ((Status != EFI_SUCCESS) || (Resource != Vote->Resource) || (Value != Vote->Target) ||
      (Word (Vote->Handle, 0x38 + 24 * Word (Vote->Handle, 0x68)) != Vote->Target)) {
    return EFI_DEVICE_ERROR;
  }
  Vote->Submitted = TRUE;
  UnicodeSPrint (Message, sizeof (Message), L"Power Vote %a %u -> %u", mNames[Index][Voltage], Expected, Value);
  MuBootLogWrite (Message);
  return EFI_SUCCESS;
}

EFI_STATUS
PowerDestroy (VOID *Client)
{
  VOID *Resource;
  UINT32 Value = MAX_UINT32;
  CHAR16 Message[120];
  for (UINTN Index = 0; Index < PowerCount; Index++) {
    for (UINTN Field = 0; Field < 2; Field++) {
      POWER_CLIENT *Vote = &mVotes[Index][Field];
      if (Vote != Client) {
        continue;
      }
      if (!Owns (Vote) ||
          (Inspect (Index, (BOOLEAN)Field, NULL, &Resource) != EFI_SUCCESS) ||
          (Resource != Vote->Resource) || !Aggregates (Resource, Vote->Handle)) {
        return EFI_ACCESS_DENIED;
      }
      NPA_DESTROY Destroy = (NPA_DESTROY)Method (Npa, 0x78);
      EFI_STATUS Status = Destroy (Vote->Handle);
      if (Status != EFI_SUCCESS) {
        return EFI_DEVICE_ERROR;
      }
      Vote->Handle = NULL;
      Status = Inspect (Index, (BOOLEAN)Field, &Value, &Resource);
      if ((Status != EFI_SUCCESS) || (Resource != Vote->Resource) || (Value != Vote->Prior) ||
          !Aggregates (Resource, NULL)) {
        Status = EFI_MEDIA_CHANGED;
      }
      UnicodeSPrint (Message, sizeof (Message), L"Power Release %a Submitted=%u Prior=%u Now=%u %r",
                     mNames[Index][Field], Vote->Submitted, Vote->Prior, Value, Status);
      MuBootLogWrite (Message);
      return Status;
    }
  }
  return EFI_INVALID_PARAMETER;
}
