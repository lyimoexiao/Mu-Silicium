#include <PiDxe.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MuBootLog.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/LoadedImage.h>

#include "MuyuRc0.h"

typedef struct {
  CHAR8  Name[9];
  UINT32 Address;
  UINT32 QueryType;
  UINT32 Slave;
} MUYU_CMD_REQUEST;

typedef struct {
  CHAR8  Name[9];
  UINT32 Address;
  UINT32 Priority[2];
  UINT32 Length;
  UINT16 Version;
} MUYU_CMD_RESPONSE;

typedef struct {
  UINT32 Unit;
  UINT16 Width;
  UINT8  Vcd;
  UINT8  Reserved;
} MUYU_BCM_AUX;

typedef struct {
  UINT64 Revision;
  EFI_STATUS (EFIAPI *Query)(
    IN VOID                    *This,
    IN MUYU_CMD_REQUEST        *Request,
    IN OUT MUYU_CMD_RESPONSE   *Response,
    OUT VOID                   *Aux OPTIONAL,
    OUT UINT32                 *Result
    );
} MUYU_CMD_DB;

STATIC_ASSERT (sizeof (MUYU_CMD_REQUEST) == 24, "CmdDb request size");
STATIC_ASSERT (OFFSET_OF (MUYU_CMD_REQUEST, Slave) == 20, "CmdDb slave offset");
STATIC_ASSERT (sizeof (MUYU_CMD_RESPONSE) == 32, "CmdDb response size");
STATIC_ASSERT (OFFSET_OF (MUYU_CMD_RESPONSE, Length) == 24, "CmdDb length offset");
STATIC_ASSERT (sizeof (MUYU_BCM_AUX) == 8, "BCM auxiliary size");

STATIC BOOLEAN mBcmReady;
STATIC MUYU_CMD_DB *mBcmProvider;

BOOLEAN
MuyuRc0BcmReady (
  VOID
  )
{
  return mBcmReady;
}

STATIC
EFI_STATUS
CheckCmdDbImage (
  IN MUYU_CMD_DB *Database
  )
{
  EFI_HANDLE                *Handles = NULL;
  EFI_LOADED_IMAGE_PROTOCOL *Image;
  EFI_STATUS                Status;
  UINTN                     Count = 0;
  UINT8                     *Base;
  UINT32                    Crc;

  if ((gBS->OpenProtocol == NULL) || (gBS->CalculateCrc32 == NULL)) {
    return EFI_UNSUPPORTED;
  }
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiLoadedImageProtocolGuid, NULL, &Count, &Handles);
  if (Status != EFI_SUCCESS) {
    if (!EFI_ERROR (Status) && (Handles != NULL)) {
      FreePool (Handles);
    }
    return Status;
  }
  if (Handles == NULL) {
    return EFI_COMPROMISED_DATA;
  }
  Status = (Count == 0) ? EFI_COMPROMISED_DATA : EFI_NOT_FOUND;
  for (UINTN Index = 0; Index < Count; Index++) {
    Image = NULL;
    if ((gBS->OpenProtocol (
                Handles[Index], &gEfiLoadedImageProtocolGuid, (VOID **)&Image,
                NULL, NULL, EFI_OPEN_PROTOCOL_GET_PROTOCOL
                ) != EFI_SUCCESS) ||
        (Image == NULL) || (Image->ImageSize != 0x8000) || (Image->ImageBase == NULL) ||
        (((UINTN)Image->ImageBase & EFI_PAGE_MASK) != 0) ||
        ((UINTN)Image->ImageBase > MAX_UINTN - 0x8000)) {
      continue;
    }
    Base = Image->ImageBase;
    if ((VOID *)Database != Base + 0x6098) {
      continue;
    }
    Status = EFI_UNSUPPORTED;
    if ((Database->Revision != 0x10000) || ((UINTN)Database->Query != (UINTN)Base + 0x1438) ||
        (gBS->CalculateCrc32 (Base + 0x1438, 0x1698 - 0x1438, &Crc) != EFI_SUCCESS) ||
        (Crc != 0x2BDEA47E) ||
        (gBS->CalculateCrc32 (Base + 0x1EF0, 0x4744 - 0x1EF0, &Crc) != EFI_SUCCESS) ||
        (Crc != 0x8FE4C31A)) {
      break;
    }
    Status = (*(CONST UINT64 *)(Base + 0x61E8) == 0x81C60000) ? EFI_SUCCESS : EFI_NOT_READY;
    break;
  }
  FreePool (Handles);
  return Status;
}

STATIC
EFI_STATUS
QueryBcm (
  IN MUYU_CMD_DB *Database,
  IN CONST CHAR8 *Name,
  OUT UINT32 *Address,
  OUT MUYU_BCM_AUX *Aux
  )
{
  MUYU_CMD_REQUEST  Request = { 0 };
  MUYU_CMD_RESPONSE Response = { 0 };
  UINT8             Data[sizeof (MUYU_BCM_AUX) + 1] = { 0 };
  EFI_STATUS        Status;
  UINT32            Result = MAX_UINT32;
  UINT32            First;

  CopyMem (Request.Name, Name, sizeof (Request.Name));
  Request.Slave = 5;
  Status = Database->Query (Database, &Request, &Response, NULL, &Result);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  if (Result != 0) {
    return (Result == 1) ? EFI_NOT_FOUND : EFI_DEVICE_ERROR;
  }
  First = Response.Address;
  if ((Response.Length != sizeof (*Aux)) || ((First & 0xFFFF0003) != 0x50000) ||
      (CompareMem (Name, Response.Name, sizeof (Request.Name)) != 0)) {
    return EFI_COMPROMISED_DATA;
  }
  ZeroMem (&Response, sizeof (Response));
  Response.Length = sizeof (Data);
  Result = MAX_UINT32;
  Status = Database->Query (Database, &Request, &Response, Data, &Result);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  if ((Result != 0) || (Response.Address != First) || (Response.Length != sizeof (*Aux)) ||
      (CompareMem (Name, Response.Name, sizeof (Request.Name)) != 0)) {
    return EFI_COMPROMISED_DATA;
  }
  CopyMem (Aux, Data, sizeof (*Aux));
  if ((Aux->Unit == 0) || ((Aux->Width == 0) && (CompareMem (Name, "ACV", 4) != 0))) {
    return EFI_COMPROMISED_DATA;
  }
  *Address = First;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
CheckRail (
  MUYU_CMD_DB *Database,
  CONST CHAR8 Name[9],
  UINT32      Expected,
  UINT32      *Address
  )
{
  MUYU_CMD_REQUEST  Request = { 0 };
  MUYU_CMD_RESPONSE Response = { 0 };
  UINT32            Result = MAX_UINT32;
  EFI_STATUS        Status;
  UINT8             Payload[33] = { 0 };

  CopyMem (Request.Name, Name, sizeof (Request.Name));
  Request.Slave = (Expected == 0) ? 4 : 3;
  Status = Database->Query (Database, &Request, &Response, NULL, &Result);
  if (Status != EFI_SUCCESS) {
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }
  if ((Result != 0) || (CompareMem (Response.Name, Name, sizeof (Request.Name)) != 0)) {
    return EFI_NOT_FOUND;
  }
  if (Expected == 0) {
    if (((Response.Address & 0xFFFF0003) != 0x40000) || (Response.Address > 0x4FFF4)) {
      return EFI_COMPROMISED_DATA;
    }
  } else {
    STATIC CONST UINT16 Levels[][16] = {
      { 0, 16, 64, 128, 192, 256, 320, 384, 416 },
      { 0, 16, 64, 128, 192, 224, 256, 320, 384, 416 },
      { 0, 32, 80, 128 }
    };
    UINTN Index = (Expected == 0x30000) ? 0 : ((Expected == 0x30010) ? 1 : 2);
    if ((Response.Address != Expected) || (Response.Length != sizeof (Levels[Index]))) {
      return EFI_COMPROMISED_DATA;
    }
    ZeroMem (&Response, sizeof (Response));
    Response.Length = sizeof (Payload);
    Result = MAX_UINT32;
    Status = Database->Query (Database, &Request, &Response, Payload, &Result);
    if ((Status != EFI_SUCCESS) || (Result != 0) || (Response.Address != Expected) ||
        (CompareMem (Response.Name, Name, sizeof (Request.Name)) != 0) ||
        (Response.Length != sizeof (Levels[Index])) ||
        (CompareMem (Payload, Levels[Index], sizeof (Levels[Index])) != 0)) {
      return EFI_COMPROMISED_DATA;
    }
  }
  *Address = Response.Address;
  return EFI_SUCCESS;
}

EFI_STATUS
MuyuRc0CestaResources (
  OUT UINT32 *Matched,
  OUT UINT32 *L2B,
  OUT UINT32 *L4B
  )
{
  STATIC EFI_GUID Guid = { 0x1c34f691, 0xd33d, 0x4e14, { 0xb8, 0xf8, 0x32, 0xc6, 0xc0, 0x29, 0xe9, 0x5b } };
  STATIC CONST CHAR8 Names[][9] = { "IP0", "cx.lvl", "mx.lvl", "xo.lvl", "ldob2", "ldob4" };
  STATIC CONST UINT32 Expected[] = { 0x50038, 0x30000, 0x30010, 0x300D0, 0, 0 };
  MUYU_BCM_AUX Aux;
  MUYU_CMD_DB  *Database = NULL;
  EFI_HANDLE   *Handles = NULL;
  UINTN        Count = 0;
  EFI_STATUS   Status;
  UINT32       Address = 0;

  if ((Matched == NULL) || (L2B == NULL) || (L4B == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  *Matched = *L2B = *L4B = 0;
  if (!mBcmReady || (mBcmProvider == NULL) || (gBS == NULL) ||
      (gBS->LocateHandleBuffer == NULL) || (gBS->OpenProtocol == NULL)) {
    return EFI_NOT_READY;
  }
  Status = gBS->LocateHandleBuffer (ByProtocol, &Guid, NULL, &Count, &Handles);
  if (Status == EFI_SUCCESS) {
    Status = ((Handles != NULL) && (Count == 1)) ?
             gBS->OpenProtocol (Handles[0], &Guid, (VOID **)&Database, NULL, NULL, EFI_OPEN_PROTOCOL_GET_PROTOCOL) :
             EFI_ACCESS_DENIED;
  }
  if (Handles != NULL) {
    FreePool (Handles);
  }
  if ((Status != EFI_SUCCESS) || (Database != mBcmProvider)) {
    return EFI_ERROR (Status) ? Status : EFI_ACCESS_DENIED;
  }
  Status = CheckCmdDbImage (Database);
  if (Status != EFI_SUCCESS) {
    return EFI_ERROR (Status) ? Status : EFI_UNSUPPORTED;
  }
  if ((QueryBcm (Database, Names[0], &Address, &Aux) == EFI_SUCCESS) &&
      (Address == Expected[0]) && (Aux.Unit == 40) && (Aux.Width == 8) &&
      (Aux.Vcd == 7) && (Aux.Reserved == 0)) {
    *Matched = BIT0;
  }
  for (UINTN Index = 1; Index < ARRAY_SIZE (Names); Index++) {
    if (CheckRail (Database, Names[Index], Expected[Index], &Address) == EFI_SUCCESS) {
      *Matched |= 1U << Index;
      if (Index == 4) {
        *L2B = Address;
      } else if (Index == 5) {
        *L4B = Address;
      }
    }
  }
  if ((*Matched == 0x3F) && ((*L2B + 12 < *L4B) || (*L4B + 12 < *L2B))) {
    return EFI_SUCCESS;
  }
  return EFI_NOT_READY;
}

VOID
MuyuRc0Discover (
  IN EFI_GUID *CmdDbGuid
  )
{
  STATIC CONST struct {
    CHAR8        Name[9];
    UINT32       Address;
    MUYU_BCM_AUX Aux;
  } Route[] = {
    { "SN4", 0x50020, { 530000, 16, 3, 0 } },
    { "SH1", 0x50008, { 4200000, 64, 1, 0 } },
    { "SH0", 0x50004, { 4200000, 64, 1, 0 } },
    { "MC0", 0x50000, { 4200000, 16, 0, 0 } },
    { "ACV", 0x50068, { 1, 0, 12, 0 } }
  };
  MUYU_CMD_DB         *Database = NULL;
  MUYU_BCM_AUX        Aux;
  UINT32              Address;
  UINT32              Valid = 0;
  UINT32              Matched = 0;
  EFI_STATUS          Status;
  CHAR16              Message[144];

  mBcmReady = FALSE;
  mBcmProvider = NULL;
  Status = gBS->LocateProtocol (CmdDbGuid, NULL, (VOID **)&Database);
  if (Status == EFI_SUCCESS) {
    Status = (Database != NULL) ? CheckCmdDbImage (Database) : EFI_COMPROMISED_DATA;
  }
  if (Status == EFI_SUCCESS) {
    for (UINTN Index = 0; Index < ARRAY_SIZE (Route); Index++) {
      Status = QueryBcm (Database, Route[Index].Name, &Address, &Aux);
      if (Status == EFI_SUCCESS) {
        Valid |= 1U << Index;
        if ((Address == Route[Index].Address) && (CompareMem (&Aux, &Route[Index].Aux, sizeof (Aux)) == 0)) {
          Matched |= 1U << Index;
        }
        UnicodeSPrint (
          Message, sizeof (Message), L"PCI RC0 BCM %a Addr=%x Unit=%u Width=%u Vcd=%u",
          Route[Index].Name, Address, Aux.Unit, Aux.Width, Aux.Vcd
          );
      } else {
        UnicodeSPrint (Message, sizeof (Message), L"PCI RC0 BCM %a Error=%r", Route[Index].Name, Status);
      }
      MuBootLogWrite (Message);
    }
    mBcmReady = Matched == (1U << ARRAY_SIZE (Route)) - 1;
    mBcmProvider = mBcmReady ? Database : NULL;
    Status = mBcmReady ? EFI_SUCCESS : EFI_NOT_READY;
  }
  UnicodeSPrint (Message, sizeof (Message), L"PCI RC0 CmdDb=%r BCM=%x", Status, Valid);
  MuBootLogWrite (Message);
}
