#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MuBootLog.h>
#include <Library/PrintLib.h>

#include "MuyuPowerInternal.h"

CONST POWER_RAIL mPowerRails[PowerCount] = {
  { "smpb1", 0x19B, 0x111C, 1856, 2040 },
  { "smpb2", 0x19E, 0x111C, 1256, 1408 },
  { "smpb3", 0x1A1, 0x111C,  968, 1040 },
  { "smpe3", 0x4A1, 0x0A03,  940, 1003 },
  { "ldoe4", 0x4C4, 0x8904, 1800, 2000 },
  { "ldob7", 0x1C7, 0xAE04, 1800, 1800 },
  { "ldob5", 0x1C5, 0xAD04, 1200, 1200 },
  { "ldob3", 0x1C3, 0xAD04,  880,  920 },
  { "ldob4", 0x1C4, 0xAD04, 1200, 1200 }
};

STATIC CONST UINTN mVoteOrder[] = { PowerL7B, PowerL5B, PowerL4E, PowerS3E };
typedef struct {
  VOID *Client;
  UINTN Index;
  BOOLEAN Voltage;
} POWER_HELD;

STATIC POWER_HELD mClients[ARRAY_SIZE (mVoteOrder) + 1];
STATIC UINTN mClientCount;
STATIC BOOLEAN mPinOwned;
STATIC BOOLEAN mBusy;
STATIC BOOLEAN mActive;
STATIC BOOLEAN mUncertain;
STATIC POWER_READING mOriginal[PowerCount];
STATIC MUYU_POWER_READ32 mProtectedRead;
STATIC VOID *mReadContext;

STATIC
BOOLEAN
InRange (UINTN Index, UINT16 Value)
{
  return (Value >= mPowerRails[Index].Minimum) && (Value <= mPowerRails[Index].Maximum);
}

STATIC
EFI_STATUS
Samples (UINTN Index, POWER_READING *Last)
{
  POWER_READING Previous;
  EFI_STATUS Status;

  for (UINTN Attempt = 0; Attempt < 4; Attempt++) {
    Status = PowerRead (Index, Last);
    if (Status != EFI_SUCCESS) {
      return Status;
    }
    if (Last->Identity != mPowerRails[Index].Identity) {
      return EFI_UNSUPPORTED;
    }
    if ((Attempt != 0) && (Last->Before == Last->After) &&
        (CompareMem (&Previous, Last, sizeof (Previous)) == 0)) {
      return EFI_SUCCESS;
    }
    CopyMem (&Previous, Last, sizeof (Previous));
  }
  return EFI_MEDIA_CHANGED;
}

STATIC
EFI_STATUS
CheckSelectors (BOOLEAN Log)
{
  UINT16 S3E = MAX_UINT16;
  UINT16 S1B = MAX_UINT16;
  UINT16 Again3 = MAX_UINT16;
  UINT16 Again1 = MAX_UINT16;
  CHAR16 Message[136];
  EFI_STATUS Status = PowerSelectors (&S3E, &S1B);

  if (Status == EFI_SUCCESS) {
    Status = PowerSelectors (&Again3, &Again1);
  }
  if ((Status == EFI_SUCCESS) && ((Again3 != S3E) || (Again1 != S1B))) {
    Status = EFI_MEDIA_CHANGED;
  }
  if ((Status == EFI_SUCCESS) && ((S3E != 1) || (S1B != 0))) {
    Status = EFI_UNSUPPORTED;
  }
  if (Log || (Status != EFI_SUCCESS)) {
    UnicodeSPrint (Message, sizeof (Message), L"Power SDAM 70AC=%x/%x 70AE=%x/%x %r",
                   S3E, Again3, S1B, Again1, Status);
    MuBootLogWrite (Message);
  }
  return Status;
}

STATIC
BOOLEAN
NeedsVoltage (VOID)
{
  return mOriginal[PowerL4E].Programmed == 1620;
}

STATIC
EFI_STATUS
Snapshot (BOOLEAN Initial, BOOLEAN Log)
{
  EFI_STATUS Overall = CheckSelectors (Log);
  UINT32 Ready = 0;
  CHAR16 Message[192];

  for (UINTN Index = 0; Index < PowerCount; Index++) {
    POWER_READING Reading = { 0 };
    EFI_STATUS Status = Samples (Index, &Reading);
    if (Status == EFI_SUCCESS) {
      if ((Reading.Before & BIT7) != 0) {
        if (!InRange (Index, Reading.Running) || !InRange (Index, Reading.Programmed)) {
          Status = EFI_DEVICE_ERROR;
        } else if (!Initial && (Reading.Programmed != ((Index == PowerL4E) && NeedsVoltage () ?
                   mPowerRails[Index].Minimum : mOriginal[Index].Programmed))) {
          Status = EFI_MEDIA_CHANGED;
        } else {
          Ready |= 1U << Index;
        }
      } else if (!Initial || ((Index != PowerS3E) && (Index != PowerL4E)) ||
                 ((Reading.Enable & BIT7) != 0)) {
        Status = EFI_NOT_READY;
      } else if (!InRange (Index, Reading.Programmed) &&
                 ((Index != PowerL4E) || (Reading.Programmed != 1620))) {
        Status = EFI_UNSUPPORTED;
      }
      if (Initial) {
        CopyMem (&mOriginal[Index], &Reading, sizeof (Reading));
      }
    }
    if (Log || (Status != EFI_SUCCESS)) {
      UnicodeSPrint (Message, sizeof (Message),
                     L"Power %a Id=%x Rev=%x S=%x/%x Set=%x Run=%x Mode=%x En=%x %r",
                     mPowerRails[Index].Name, Reading.Identity, Reading.Revision, Reading.Before, Reading.After,
                     Reading.Programmed, Reading.Running, Reading.Mode, Reading.Enable, Status);
      MuBootLogWrite (Message);
    }
    if ((Overall == EFI_SUCCESS) && (Status != EFI_SUCCESS)) {
      Overall = Status;
    }
  }
  if (!Initial && (Overall == EFI_SUCCESS) && (Ready != (1U << PowerCount) - 1)) {
    Overall = EFI_NOT_READY;
  }
  UnicodeSPrint (Message, sizeof (Message), L"Power Ready=%x Initial=%u %r", Ready, Initial, Overall);
  MuBootLogWrite (Message);
  return Overall;
}

STATIC
EFI_STATUS
Prerequisites (MUYU_POWER_READ32 ReadProtected32, VOID *Context, BOOLEAN Log)
{
  EFI_STATUS Pdc = PowerPdc (ReadProtected32, Context, Log);
  if ((ReadProtected32 != NULL) && (Pdc != EFI_SUCCESS)) {
    return Pdc;
  }
  EFI_STATUS Reference = PowerReference (Log);
  if (Reference != EFI_SUCCESS) {
    return Reference;
  }
  if (ReadProtected32 == NULL) {
    return EFI_NOT_READY;
  }
  return (mClientCount == 0) ? EFI_SUCCESS : PowerCheckVotes ();
}

STATIC
EFI_STATUS
Prepare (POWER_RESOURCE *Resources, MUYU_POWER_READ32 ReadProtected32, VOID *Context)
{
  EFI_STATUS Status = PowerOpen ();
  EFI_STATUS Discovery;
  EFI_STATUS Ready;

  if (Status != EFI_SUCCESS) {
    return Status;
  }
  Status = Snapshot (TRUE, TRUE);
  Discovery = PowerDiscover (Resources);
  Ready = Prerequisites (ReadProtected32, Context, TRUE);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  if (Discovery != EFI_SUCCESS) {
    return Discovery;
  }
  for (UINTN Vote = 0; Vote < ARRAY_SIZE (mVoteOrder); Vote++) {
    UINTN Index = mVoteOrder[Vote];
    POWER_RESOURCE *Resource = &Resources[Index];
    if ((Resource->EnableStatus != EFI_SUCCESS) || (Resource->Enable > 1)) {
      return EFI_UNSUPPORTED;
    }
    if (((mOriginal[Index].Before & BIT7) != 0) != (Resource->Enable == 1)) {
      return EFI_NOT_READY;
    }
    if ((Index == PowerL4E) && NeedsVoltage () &&
        ((Resource->VoltageStatus != EFI_SUCCESS) || (Resource->Enable != 0) ||
         ((Resource->Millivolts != 0) && (Resource->Millivolts != 1620)))) {
      return EFI_UNSUPPORTED;
    }
  }
  return (Ready == EFI_SUCCESS) ? PowerPinIdle () : Ready;
}

STATIC
EFI_STATUS
Probe (CONST CHAR16 *Phase, MUYU_POWER_READ32 ReadProtected32, VOID *Context)
{
  POWER_RESOURCE Resources[PowerCount];
  EFI_STATUS Status;
  CHAR16 Message[100];

  if (Phase == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (mBusy || mActive || mUncertain) {
    return EFI_ACCESS_DENIED;
  }
  mBusy = TRUE;
  Status = Prepare (Resources, ReadProtected32, Context);
  UnicodeSPrint (Message, sizeof (Message), L"Power %s Preflight=%r", Phase, Status);
  MuBootLogWrite (Message);
  mBusy = FALSE;
  return Status;
}

EFI_STATUS
MuyuPowerProbe (CONST CHAR16 *Phase)
{
  return Probe (Phase, NULL, NULL);
}

EFI_STATUS
MuyuPowerVerify (MUYU_POWER_READ32 ReadProtected32, VOID *Context)
{
  if (ReadProtected32 == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  return Probe (L"Verify", ReadProtected32, Context);
}

STATIC
EFI_STATUS
WaitL4E (UINT16 Programmed)
{
  for (UINTN Attempt = 0; Attempt < 100; Attempt++) {
    POWER_READING Reading;
    EFI_STATUS Status = Samples (PowerL4E, &Reading);
    if ((Status == EFI_SUCCESS) && (((Reading.Before | Reading.Enable) & BIT7) == 0) &&
        ((Programmed == 0) || (Reading.Programmed == Programmed))) {
      return EFI_SUCCESS;
    }
    if ((Status != EFI_SUCCESS) && (Status != EFI_MEDIA_CHANGED)) {
      return Status;
    }
    Status = PowerPause (100);
    if (Status != EFI_SUCCESS) {
      return Status;
    }
  }
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
DropVotes (VOID)
{
  EFI_STATUS Status = EFI_SUCCESS;
  BOOLEAN PreserveVoltage = FALSE;
  mActive = FALSE;
  mProtectedRead = NULL;
  mReadContext = NULL;
  if (mPinOwned) {
    Status = PowerPinRelease ();
    if (Status != EFI_SUCCESS) {
      mUncertain = TRUE;
      MuBootLogWrite (L"Power WLAN_EN release unconfirmed, keeping votes");
      return Status;
    }
    mPinOwned = FALSE;
  }
  while (mClientCount != 0) {
    POWER_HELD *Held = &mClients[--mClientCount];
    if (Held->Voltage && (PreserveVoltage || (WaitL4E (0) != EFI_SUCCESS))) {
      MuBootLogWrite (L"Power L4E disable unconfirmed, keeping mV vote");
      mUncertain = TRUE;
      continue;
    }
    if (PowerDestroy (Held->Client) != EFI_SUCCESS) {
      if (Held->Index == PowerL4E) {
        PreserveVoltage = TRUE;
      }
      mUncertain = TRUE;
    } else {
      Held->Client = NULL;
    }
  }
  if (mUncertain) {
    MuBootLogWrite (L"Power release uncertain, further requests blocked");
    return EFI_DEVICE_ERROR;
  }
  return Status;
}

STATIC
EFI_STATUS
Vote (UINTN Index, BOOLEAN Voltage, UINT32 Expected)
{
  VOID *Client = NULL;
  EFI_STATUS Status;

  if (mClientCount >= ARRAY_SIZE (mClients)) {
    return EFI_OUT_OF_RESOURCES;
  }
  Status = PowerRequest (Index, Voltage, Expected, &Client);
  if (Client != NULL) {
    POWER_HELD *Held = &mClients[mClientCount++];
    Held->Client = Client;
    Held->Index = Index;
    Held->Voltage = Voltage;
  } else if (Status == EFI_SUCCESS) {
    return EFI_DEVICE_ERROR;
  }
  return Status;
}

STATIC
EFI_STATUS
WaitRail (UINTN Index)
{
  for (UINTN Attempt = 0; Attempt < 100; Attempt++) {
    POWER_READING Reading;
    EFI_STATUS Status = Samples (Index, &Reading);
    if ((Status == EFI_SUCCESS) && ((Reading.Before & BIT7) != 0)) {
      return InRange (Index, Reading.Running) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
    }
    if ((Status != EFI_SUCCESS) && (Status != EFI_MEDIA_CHANGED)) {
      return Status;
    }
    Status = PowerPause (100);
    if (Status != EFI_SUCCESS) {
      return Status;
    }
  }
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
Start (VOID)
{
  POWER_RESOURCE Resources[PowerCount];
  EFI_STATUS Status = Prepare (Resources, mProtectedRead, mReadContext);

  if (Status != EFI_SUCCESS) {
    return Status;
  }
  for (UINTN Step = 0; Step < ARRAY_SIZE (mVoteOrder); Step++) {
    UINTN Index = mVoteOrder[Step];
    POWER_READING Current;
    Status = Samples (Index, &Current);
    if ((Status != EFI_SUCCESS) || (CompareMem (&Current, &mOriginal[Index], sizeof (Current)) != 0)) {
      return EFI_MEDIA_CHANGED;
    }
    if ((Index == PowerL4E) && NeedsVoltage ()) {
      Status = Vote (Index, TRUE, Resources[Index].Millivolts);
      if (Status != EFI_SUCCESS) {
        return Status;
      }
      Status = WaitL4E (mPowerRails[Index].Minimum);
      if (Status != EFI_SUCCESS) {
        return Status;
      }
    }
    Status = Vote (Index, FALSE, Resources[Index].Enable);
    if (Status != EFI_SUCCESS) {
      return Status;
    }
    Status = WaitRail (Index);
    if (Status != EFI_SUCCESS) {
      return Status;
    }
  }
  Status = Snapshot (FALSE, FALSE);
  if (Status == EFI_SUCCESS) {
    Status = Prerequisites (mProtectedRead, mReadContext, FALSE);
  }
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  mPinOwned = TRUE;
  Status = PowerPinAssert ();
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  for (UINTN Attempt = 0; Attempt < 100; Attempt++) {
    Status = PowerPause (1000);
    if (Status != EFI_SUCCESS) {
      return Status;
    }
    Status = PowerPinReady ();
    if (Status == EFI_SUCCESS) {
      Status = Snapshot (FALSE, FALSE);
      return (Status == EFI_SUCCESS) ? Prerequisites (mProtectedRead, mReadContext, FALSE) : Status;
    }
    if (Status != EFI_NOT_READY) {
      return Status;
    }
  }
  return EFI_TIMEOUT;
}

EFI_STATUS
MuyuPowerAcquire (MUYU_POWER_READ32 ReadProtected32, VOID *Context, BOOLEAN WlanPinOwned)
{
  EFI_STATUS Status;
  CHAR16 Message[96];
  if ((ReadProtected32 == NULL) || (WlanPinOwned != TRUE)) {
    return EFI_NOT_READY;
  }
  if (mBusy || mUncertain || mActive || (mClientCount != 0)) {
    return EFI_ACCESS_DENIED;
  }
  mBusy = TRUE;
  mProtectedRead = ReadProtected32;
  mReadContext = Context;
  Status = Start ();
  if (Status == EFI_SUCCESS) {
    mActive = TRUE;
  } else if (DropVotes () != EFI_SUCCESS) {
    Status = EFI_DEVICE_ERROR;
  }
  UnicodeSPrint (Message, sizeof (Message), L"Power Acquire=%r Clients=%u", Status, (UINT32)mClientCount);
  MuBootLogWrite (Message);
  mBusy = FALSE;
  return Status;
}

EFI_STATUS
MuyuPowerCheck (VOID)
{
  EFI_STATUS Status;
  if (!mActive || mBusy || mUncertain) {
    return EFI_NOT_READY;
  }
  mBusy = TRUE;
  Status = PowerPinReady ();
  if (Status == EFI_SUCCESS) {
    Status = Snapshot (FALSE, FALSE);
  }
  if (Status == EFI_SUCCESS) {
    Status = Prerequisites (mProtectedRead, mReadContext, FALSE);
  }
  mBusy = FALSE;
  return Status;
}

EFI_STATUS
MuyuPowerRelease (VOID)
{
  EFI_STATUS Status;
  if (mBusy || mUncertain) {
    return EFI_ACCESS_DENIED;
  }
  mBusy = TRUE;
  Status = DropVotes ();
  mBusy = FALSE;
  return Status;
}
