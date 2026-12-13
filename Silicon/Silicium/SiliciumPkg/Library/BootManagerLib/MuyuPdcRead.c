#include <PiDxe.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MuBootLog.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/LoadedImage.h>

#include "MuyuPowerInternal.h"

#define MUYU_SCM_AVAILABLE  0x02000601U
#define MUYU_SCM_IO_READ    0x02000501U

typedef struct {
  UINT64 Revision;
  UINTN  Reserved[6];
  EFI_STATUS (EFIAPI *SipCall)(
    VOID *This, UINT32 Service, UINT32 ParameterId, UINT64 Parameters[10], UINT64 Results[4]
    );
} MUYU_SCM;

STATIC_ASSERT (OFFSET_OF (MUYU_SCM, SipCall) == 0x38, "SCM SIP protocol offset");

typedef struct {
  MUYU_SCM   *Protocol;
  UINT64     Start;
  UINT32     Reads;
  UINT32     Address;
  EFI_STATUS ReadStatus;
  UINT64     Result0;
  BOOLEAN    Blocked;
} PDC_READER;

STATIC BOOLEAN mPdcAttempted;

STATIC EFI_GUID mScmGuid = {
  0x77ED108D, 0x8524, 0x4B8B, { 0x9D, 0x2E, 0x34, 0x98, 0x7A, 0xEC, 0xB9, 0xC1 }
};

STATIC
EFI_STATUS
ScmRead (
  IN  MUYU_SCM *Protocol,
  IN  UINT32   Service,
  IN  UINT32   Argument,
  OUT UINT32   *Result,
  OUT UINT64   *Result0
  )
{
  UINT64     Parameters[10] = { Argument };
  UINT64     Results[4] = { 0, MAX_UINT64, 0, 0 };
  EFI_STATUS Status = Protocol->SipCall (Protocol, Service, 1, Parameters, Results);

  if (Result0 != NULL) {
    *Result0 = Results[0];
  }
  if (Status != EFI_SUCCESS) {
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }
  if ((Results[0] != 1) || (Results[1] >= MAX_UINT32)) {
    return EFI_COMPROMISED_DATA;
  }
  *Result = (UINT32)Results[1];
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
BindScm (
  OUT MUYU_SCM **Result
  )
{
  EFI_HANDLE *Handles = NULL;
  UINTN      Count = 0;
  MUYU_SCM   *Scm = NULL;
  EFI_STATUS Status;

  Status = gBS->LocateHandleBuffer (ByProtocol, &mScmGuid, NULL, &Count, &Handles);
  if (Status != EFI_SUCCESS) {
    return EFI_NOT_FOUND;
  }
  Status = (Count == 1) ? gBS->HandleProtocol (Handles[0], &mScmGuid, (VOID **)&Scm) : EFI_UNSUPPORTED;
  FreePool (Handles);
  if ((Status != EFI_SUCCESS) || (Scm == NULL)) {
    return EFI_UNSUPPORTED;
  }
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiLoadedImageProtocolGuid, NULL, &Count, &Handles);
  if (Status != EFI_SUCCESS) {
    return EFI_NOT_FOUND;
  }
  Status = EFI_UNSUPPORTED;
  for (UINTN Index = 0; Index < Count; Index++) {
    EFI_LOADED_IMAGE_PROTOCOL *Image = NULL;
    UINT32                    Crc;
    UINT8                     *Base;

    if ((gBS->HandleProtocol (Handles[Index], &gEfiLoadedImageProtocolGuid, (VOID **)&Image) != EFI_SUCCESS) ||
        (Image == NULL) || (Image->ImageBase == NULL) || (Image->ImageSize < 0xB100 + sizeof (*Scm))) {
      continue;
    }
    Base = Image->ImageBase;
    if ((Base + 0xB100 != (UINT8 *)Scm) || (Scm->Revision != 0x50002) ||
        ((UINTN)Scm->SipCall != (UINTN)Base + 0x2410)) {
      continue;
    }
    if ((gBS->CalculateCrc32 (Base + 0x2410, 0xB0, &Crc) == EFI_SUCCESS) && (Crc == 0x5F311202) &&
        (gBS->CalculateCrc32 (Base + 0x2078, 0x1B0, &Crc) == EFI_SUCCESS) && (Crc == 0xA36E09A4) &&
        (gBS->CalculateCrc32 (Base + 0x6FA4, 0x58, &Crc) == EFI_SUCCESS) && (Crc == 0xB0739908)) {
      *Result = Scm;
      Status = EFI_SUCCESS;
    }
    break;
  }
  FreePool (Handles);
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
ReadPdc (
  IN  VOID   *Context,
  IN  UINT32 Address,
  OUT UINT32 *Value
  )
{
  PDC_READER *Reader = Context;

  if ((Reader == NULL) || (Reader->Protocol == NULL) || (Value == NULL) || !PowerPdcAddress (Address)) {
    return EFI_ACCESS_DENIED;
  }
  if (Reader->ReadStatus != EFI_SUCCESS) {
    return Reader->ReadStatus;
  }
  if (Reader->Reads == 0) {
    Reader->Start = GetPerformanceCounter ();
  }
  if ((Reader->Reads >= 256) ||
      (GetTimeInNanoSecond (GetPerformanceCounter () - Reader->Start) > 100000000)) {
    Reader->ReadStatus = EFI_TIMEOUT;
    return Reader->ReadStatus;
  }
  Reader->Reads++;
  Reader->Address = Address;
  Reader->ReadStatus = ScmRead (Reader->Protocol, MUYU_SCM_IO_READ, Address, Value, &Reader->Result0);
  if ((Reader->Reads == 1) &&
      ((Reader->ReadStatus == EFI_DEVICE_ERROR) || (Reader->ReadStatus == EFI_UNSUPPORTED) ||
       (Reader->ReadStatus == EFI_ACCESS_DENIED) || (Reader->ReadStatus == EFI_SECURITY_VIOLATION))) {
    Reader->Blocked = TRUE;
  }
  return Reader->ReadStatus;
}

EFI_STATUS
MuyuPdcInspect (
  VOID
  )
{
  PDC_READER Reader = { 0 };
  CHAR16     Message[160];
  UINT32     Available = 0;
  EFI_STATUS Status;
  EFI_STATUS Power;

  if (mPdcAttempted) {
    return EFI_ALREADY_STARTED;
  }
  mPdcAttempted = TRUE;
  Status = MuBootLogTakePdcRequest ();
  if (Status != EFI_SUCCESS) {
    UnicodeSPrint (Message, sizeof (Message), L"WLAN PDC skipped Request=%r", Status);
    MuBootLogWrite (Message);
    return MuyuPowerProbe (L"Ready");
  }
  Status = BindScm (&Reader.Protocol);
  if (Status == EFI_SUCCESS) {
    Status = MuBootLogWrite (L"WLAN PDC single attempt");
  }
  if (Status == EFI_SUCCESS) {
    Status = ScmRead (Reader.Protocol, MUYU_SCM_AVAILABLE, MUYU_SCM_IO_READ, &Available, NULL);
  }
  Power = ((Status == EFI_SUCCESS) && (Available == 1)) ?
          MuyuPowerVerify (ReadPdc, &Reader) : MuyuPowerProbe (L"Ready");
  if (Reader.Reads != 0) {
    UnicodeSPrint (Message, sizeof (Message),
                   L"WLAN PDC SCM=%r Available=%u Reads=%u Power=%r Read=%r Addr=%x Result0=%lx%s",
                   Status, Available, Reader.Reads, Power, Reader.ReadStatus, Reader.Address,
                   Reader.Result0, Reader.Blocked ? L" PdcAccess=Blocked" : L"");
  } else {
    UnicodeSPrint (Message, sizeof (Message), L"WLAN PDC SCM=%r Available=%u Reads=%u Power=%r Read=%r",
                   Status, Available, Reader.Reads, Power, EFI_NOT_STARTED);
  }
  MuBootLogWrite (Message);
  if (Reader.Blocked) {
    return EFI_UNSUPPORTED;
  }
  return (Reader.ReadStatus == EFI_SUCCESS) ? Power : Reader.ReadStatus;
}
