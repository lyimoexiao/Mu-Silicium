#include <PiDxe.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MuBootLog.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/LoadedImage.h>

#include "../../../../../Silicon/Silicium/SiliciumPkg/Library/BootManagerLib/MuyuPowerInternal.h"

#define MUYU_SCM_AVAILABLE  0x02000601U
#define MUYU_SCM_IO_READ    0x02000501U

typedef struct {
  UINT64 Revision;
  UINTN  Reserved[6];
  EFI_STATUS (EFIAPI *SipCall)(
    VOID *This, UINT32 Service, UINT32 ParameterId, UINT64 Parameters[10], UINT64 Results[4]
    );
} MUYU_PCI_SCM;

STATIC_ASSERT (OFFSET_OF (MUYU_PCI_SCM, SipCall) == 0x38, "SCM SIP protocol offset");

typedef struct {
  MUYU_PCI_SCM *Protocol;
  UINT64       Start;
  UINT32       Reads;
  UINT32       Address;
  EFI_STATUS   ReadStatus;
  UINT64       Result0;
  BOOLEAN      Blocked;
} MUYU_PCI_PDC_READER;

STATIC MUYU_PCI_PDC_READER mReader;
STATIC BOOLEAN             mPowerActive;
STATIC BOOLEAN             mAssumeBootloader;

STATIC EFI_GUID mScmGuid = {
  0x77ED108D, 0x8524, 0x4B8B, { 0x9D, 0x2E, 0x34, 0x98, 0x7A, 0xEC, 0xB9, 0xC1 }
};

STATIC
EFI_STATUS
ScmRead (
  IN  MUYU_PCI_SCM *Protocol,
  IN  UINT32       Service,
  IN  UINT32       Argument,
  OUT UINT32       *Result,
  OUT UINT64       *Result0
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
  OUT MUYU_PCI_SCM **Result
  )
{
  EFI_HANDLE *Handles = NULL;
  UINTN      Count = 0;
  MUYU_PCI_SCM *Scm = NULL;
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
  MUYU_PCI_PDC_READER *Reader = Context;

  if ((Reader == NULL) || (Reader->Protocol == NULL) || (Value == NULL) ||
      !PowerPdcAddress (Address)) {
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
MuyuPciPowerPrepare (
  VOID
  )
{
  EFI_STATUS Status;
  EFI_STATUS ScmStatus;
  UINT32     Available = 0;
  CHAR16     Message[192];
  BOOLEAN    PinAssumed = FALSE;
  UINTN      Attempt;

  if (mPowerActive) {
    return EFI_SUCCESS;
  }
  mAssumeBootloader = FALSE;
  ZeroMem (&mReader, sizeof (mReader));
  ScmStatus = MuBootLogTakePdcRequest ();
  Status = ScmStatus;
  if (Status != EFI_SUCCESS) {
    mAssumeBootloader = TRUE;
    goto AssumeBootloader;
  }
  ScmStatus = BindScm (&mReader.Protocol);
  Status = ScmStatus;
  if (Status != EFI_SUCCESS) {
    mAssumeBootloader = TRUE;
    goto AssumeBootloader;
  }
  MuBootLogWrite (L"PCI RC0 PDC single attempt");
  ScmStatus = ScmRead (mReader.Protocol, MUYU_SCM_AVAILABLE, MUYU_SCM_IO_READ, &Available, NULL);
  Status = ScmStatus;
  if ((Status == EFI_SUCCESS) && (Available == 1)) {
    Status = MuyuPowerAcquire (ReadPdc, &mReader, TRUE);
  }
  if (Status != EFI_SUCCESS) {
    mAssumeBootloader = TRUE;
    goto AssumeBootloader;
  }
  if (Available != 1) {
    mAssumeBootloader = TRUE;
    goto AssumeBootloader;
  }
  UnicodeSPrint (
    Message, sizeof (Message),
    L"PCI RC0 Power Acquire=%r SCM=%r Available=%u Reads=%u Read=%r Addr=%x%s",
    Status, ScmStatus, Available, mReader.Reads, mReader.ReadStatus, mReader.Address,
    mReader.Blocked ? L" PdcAccess=Blocked" : L""
    );
  MuBootLogWrite (Message);
  if (Status == EFI_SUCCESS) {
    mPowerActive = TRUE;
  }
  return Status;

AssumeBootloader:
  Status = PowerPinReady ();
  if ((Status != EFI_SUCCESS) && (Status != EFI_NOT_READY)) {
    Status = PowerPinAssert ();
    PinAssumed = (Status == EFI_SUCCESS);
  }
  for (Attempt = 0; (Status == EFI_NOT_READY) && (Attempt < 100); Attempt++) {
    Status = gBS->Stall (1000);
    if (Status == EFI_SUCCESS) {
      Status = PowerPinReady ();
    }
  }
  if (Status == EFI_NOT_READY) {
    Status = EFI_TIMEOUT;
  }
  UnicodeSPrint (
    Message, sizeof (Message),
    L"PCI RC0 Power Acquire=AssumeBootloader SCM=%r Available=%u Reads=%u Read=%r Addr=%x Pin=%s%s",
    ScmStatus, Available, mReader.Reads, mReader.ReadStatus, mReader.Address,
    PinAssumed ? L"Asserted" : L"Ready",
    mReader.Blocked ? L" PdcAccess=Blocked" : L" PdcAccess=Unavailable"
    );
  MuBootLogWrite (Message);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  return EFI_SUCCESS;
}

VOID
MuyuPciPowerDestroy (
  VOID
  )
{
  if (mAssumeBootloader) {
    EFI_STATUS PinStatus = PowerPinRelease ();
    if (PinStatus != EFI_SUCCESS) {
      MuBootLogWrite (L"PCI RC0 Assumed power pin release failed");
    }
    mAssumeBootloader = FALSE;
  }
  if (!mPowerActive) {
    return;
  }
  EFI_STATUS Status = MuyuPowerRelease ();
  CHAR16     Message[96];

  UnicodeSPrint (Message, sizeof (Message), L"PCI RC0 Power Release=%r", Status);
  MuBootLogWrite (Message);
  if (Status == EFI_SUCCESS) {
    mPowerActive = FALSE;
  }
}
