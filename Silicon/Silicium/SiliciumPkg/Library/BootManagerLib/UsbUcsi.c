#include <Uefi.h>
#include <Library/DxeServicesLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MuBootLog.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/HardwareInterrupt.h>

#include "BootManager.h"

#define UCSI_GET_CAPABILITY            0x06
#define UCSI_GET_CONNECTOR_CAPABILITY  0x07
#define UCSI_SET_UOM                   0x08
#define UCSI_SET_PDM                   0x0A
#define UCSI_CONNECTOR_ONE             BIT16
#define UCSI_DUAL_ROLE                 BIT25
#define UCSI_ACK_COMMAND               (0x04 | BIT17)
#define UCSI_CCI_UNSUPPORTED           BIT25
#define UCSI_CCI_BUSY                  BIT28
#define UCSI_CCI_ACK                   BIT29
#define UCSI_CCI_ERROR                 BIT30
#define UCSI_CCI_COMPLETE              BIT31

typedef struct {
  UINT16 Version;
  UINT16 Reserved;
  UINT32 Cci;
  UINT64 Control;
  UINT8  MessageIn[16];
  UINT8  MessageOut[16];
} MU_UCSI;

STATIC_ASSERT (sizeof (MU_UCSI) == 48, "Unexpected PMIC GLINK UCSI payload");

typedef struct {
  UINT64     Revision;
  EFI_STATUS (EFIAPI *Read)(MU_UCSI **Data, UINT8 Size);
  EFI_STATUS (EFIAPI *Write)(MU_UCSI *Data, UINT8 Size);
  VOID       *Reserved[5];
  EFI_STATUS (EFIAPI *Connect)(VOID);
  EFI_STATUS (EFIAPI *IsOpen)(BOOLEAN *Open);
} MU_PMIC_GLINK;

STATIC EFI_GUID mGlinkDriver = { 0x7942a7eb, 0xb7d5, 0x4e2e, { 0xb9, 0x08, 0x83, 0x1e, 0x4d, 0xe5, 0x5b, 0x58 } };
STATIC EFI_GUID mGlinkDependency = { 0x52858ad7, 0x8b16, 0x4137, { 0x9c, 0x64, 0xdf, 0xe0, 0x4d, 0x94, 0x2e, 0x80 } };
STATIC EFI_GUID mGlinkProtocol = { 0x3bfcf64d, 0x00cd, 0x41cb, { 0xbe, 0xa5, 0xa7, 0x6c, 0x3a, 0x24, 0x3d, 0xed } };
STATIC EFI_GUID mPmicGlinkProtocol = { 0x7429eb07, 0xf2e3, 0x4a6b, { 0xaa, 0x96, 0xc9, 0x09, 0xcd, 0x95, 0x6e, 0xf7 } };

STATIC EFI_HARDWARE_INTERRUPT_PROTOCOL *mInterrupt;
STATIC HARDWARE_INTERRUPT_SOURCE       mRegisteredIpcc;
STATIC volatile UINT32                 mIpccInterrupts;
STATIC BOOLEAN                         mAdspPilAttempted;
STATIC EFI_STATUS                      mAdspPilStatus = EFI_NOT_READY;

STATIC
VOID
EFIAPI
IpccInterrupt (
  IN HARDWARE_INTERRUPT_SOURCE Source,
  IN EFI_SYSTEM_CONTEXT        Context
  )
{
  mInterrupt->DisableInterruptSource (mInterrupt, Source);
  mIpccInterrupts++;
  mInterrupt->EndOfInterrupt (mInterrupt, Source);
}

STATIC
EFI_STATUS
PrepareIpccPolling (
  VOID
  )
{
  HARDWARE_INTERRUPT_SOURCE       Source = FixedPcdGet32 (PcdUsbGlinkInterrupt);
  EFI_HARDWARE_INTERRUPT_PROTOCOL *Interrupt;
  EFI_STATUS                      Status;
  BOOLEAN                         Enabled = TRUE;

  if (Source < 32) {
    return EFI_UNSUPPORTED;
  }
  Status = gBS->LocateProtocol (&gHardwareInterruptProtocolGuid, NULL, (VOID **)&Interrupt);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (Interrupt == NULL) {
    return EFI_NOT_READY;
  }
  if (mRegisteredIpcc == 0) {
    mInterrupt = Interrupt;
    Status = mInterrupt->RegisterInterruptSource (mInterrupt, Source, IpccInterrupt);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    mRegisteredIpcc = Source;
  } else if ((mInterrupt != Interrupt) || (mRegisteredIpcc != Source)) {
    return EFI_NOT_READY;
  }
  Status = mInterrupt->DisableInterruptSource (mInterrupt, Source);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = mInterrupt->GetInterruptSourceState (mInterrupt, Source, &Enabled);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  return Enabled ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

STATIC
EFI_STATUS
StartGlink (
  VOID
  )
{
  EFI_STATUS Status;
  EFI_HANDLE Image = NULL;
  VOID       *Interface;
  VOID       *Buffer;
  UINTN      Size;

  Status = gBS->LocateProtocol (&mGlinkProtocol, NULL, &Interface);
  if (Status != EFI_NOT_FOUND) {
    return Status;
  }

  Status = gBS->LocateProtocol (&mGlinkDependency, NULL, &Interface);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = GetSectionFromAnyFv (&mGlinkDriver, EFI_SECTION_RAW, 0, &Buffer, &Size);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = gBS->LoadImage (FALSE, gImageHandle, NULL, Buffer, Size, &Image);
  FreePool (Buffer);
  if (EFI_ERROR (Status)) {
    if (Image != NULL) {
      gBS->UnloadImage (Image);
    }
    return Status;
  }
  Status = gBS->StartImage (Image, NULL, NULL);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  return gBS->LocateProtocol (&mGlinkProtocol, NULL, &Interface);
}

STATIC
EFI_STATUS
SendUcsi (
  IN MU_PMIC_GLINK *Link,
  IN UINT64        Command,
  OUT MU_UCSI      *Reply
  )
{
  MU_UCSI    Request = { 0 };
  EFI_STATUS Status;
  UINT32     Complete = (Command == UCSI_ACK_COMMAND) ? UCSI_CCI_ACK : UCSI_CCI_COMPLETE;

  Request.Control = Command;
  Status = Link->Write (&Request, sizeof (Request));
  if (EFI_ERROR (Status)) {
    return Status;
  }
  for (UINTN Attempt = 0; Attempt < 12; Attempt++) {
    Status = Link->Read (&Reply, sizeof (*Reply));
    if (EFI_ERROR (Status)) {
      return Status;
    }
    if (((Reply->Cci & UCSI_CCI_BUSY) == 0) && ((Reply->Cci & Complete) != 0)) {
      return EFI_SUCCESS;
    }
    gBS->Stall (10000);
  }

  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
UcsiCommand (
  IN MU_PMIC_GLINK *Link,
  IN UINT64        Command,
  IN UINTN         MinimumLength,
  OUT MU_UCSI      *Reply
  )
{
  MU_UCSI    Ack = { 0 };
  CHAR16     Message[96];
  EFI_STATUS Status;

  if (!UsbPortIsIdle ()) {
    return EFI_NOT_READY;
  }
  Status = SendUcsi (Link, Command, Reply);
  if (!EFI_ERROR (Status)) {
    Status = SendUcsi (Link, UCSI_ACK_COMMAND, &Ack);
  }
  UnicodeSPrint (Message, sizeof (Message), L"UCSI Cmd=%x CCI=%08x ACK=%08x Status=%r",
                 (UINT32)Command, Reply->Cci, Ack.Cci, Status);
  MuBootLogWrite (Message);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if ((Reply->Cci & UCSI_CCI_UNSUPPORTED) != 0) {
    return EFI_UNSUPPORTED;
  }
  if (((Reply->Cci | Ack.Cci) & UCSI_CCI_ERROR) != 0 ||
      (((Reply->Cci >> 8) & 0xFF) < MinimumLength) ||
      (((Reply->Cci >> 8) & 0xFF) > sizeof (Reply->MessageIn))) {
    return EFI_PROTOCOL_ERROR;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ConfigureUcsi (
  IN MU_PMIC_GLINK *Link
  )
{
  EFI_STATUS Status;
  BOOLEAN    Open = FALSE;
  MU_UCSI    State = { 0 };
  MU_UCSI    *Data = &State;
  CHAR16     Message[96];
  UINT8      Features;
  EFI_STATUS QueryStatus;
  EFI_STATUS IrqStatus;
  BOOLEAN    Enabled = FALSE;
  UINT32     Before;
  UINT32     After;
  UINT64     Start;
  UINT64     Elapsed;

  Status = Link->IsOpen (&Open);
  if (!EFI_ERROR (Status) && !Open) {
    MuBootLogWrite (L"UCSI connecting PMIC_RTR_ADSP_APPS");
    if (!UsbPortIsIdle ()) {
      MuBootLogWrite (L"UCSI port changed before Connect");
      return EFI_NOT_READY;
    }
    Before = mIpccInterrupts;
    Start  = GetPerformanceCounter ();
    Status = Link->Connect ();
    Elapsed = GetTimeInNanoSecond (GetPerformanceCounter () - Start);
    After = mIpccInterrupts;
    QueryStatus = Link->IsOpen (&Open);
    IrqStatus = mInterrupt->GetInterruptSourceState (mInterrupt, FixedPcdGet32 (PcdUsbGlinkInterrupt), &Enabled);
    UnicodeSPrint (Message, sizeof (Message), L"UCSI PMIC Connect=%r", Status);
    MuBootLogWrite (Message);
    UnicodeSPrint (Message, sizeof (Message), L"UCSI PMIC Raw=%016lx Ms=%lu IsOpen=%r Open=%u",
                   (UINT64)Status, Elapsed / 1000000, QueryStatus, (UINT32)Open);
    MuBootLogWrite (Message);
    UnicodeSPrint (Message, sizeof (Message), L"UCSI GIC Query=%r Enabled=%u IsrBefore=%u IsrAfter=%u",
                   IrqStatus, (UINT32)Enabled, Before, After);
    MuBootLogWrite (Message);
    if (!EFI_ERROR (Status)) {
      Status = QueryStatus;
    }
  }
  if (EFI_ERROR (Status) || !Open) {
    return EFI_ERROR (Status) ? Status : EFI_NOT_READY;
  }
  MuBootLogWrite (L"UCSI reading version");
  if (!UsbPortIsIdle ()) {
    MuBootLogWrite (L"UCSI port changed before version read");
    return EFI_NOT_READY;
  }
  Status = Link->Read (&Data, sizeof (State));
  if (EFI_ERROR (Status)) {
    return Status;
  }
  UnicodeSPrint (Message, sizeof (Message), L"UCSI Version=%04x InitialCCI=%08x", State.Version, State.Cci);
  MuBootLogWrite (Message);
  if ((State.Version != 0x100) && (State.Version != 0x110) && (State.Version != 0x120)) {
    return EFI_UNSUPPORTED;
  }
  if ((State.Cci & ~(UCSI_CCI_ACK | BIT27)) != 0) {
    return EFI_NOT_READY;
  }
  Status = UcsiCommand (Link, UCSI_GET_CAPABILITY, 16, &State);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Features = State.MessageIn[5];
  UnicodeSPrint (Message, sizeof (Message), L"UCSI Connectors=%u Features=%02x", State.MessageIn[4], Features);
  MuBootLogWrite (Message);
  if ((State.MessageIn[4] != 1) || ((Features & (BIT0 | BIT1)) == 0)) {
    return EFI_UNSUPPORTED;
  }
  Status = UcsiCommand (Link, UCSI_GET_CONNECTOR_CAPABILITY | UCSI_CONNECTOR_ONE, 2, &State);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  UnicodeSPrint (Message, sizeof (Message), L"UCSI Modes=%02x Roles=%02x", State.MessageIn[0], State.MessageIn[1]);
  MuBootLogWrite (Message);
  if (((State.MessageIn[0] & BIT2) == 0) || ((State.MessageIn[1] & 3) != 3)) {
    return EFI_UNSUPPORTED;
  }
  if ((Features & BIT1) != 0) {
    Status = UcsiCommand (Link, UCSI_SET_PDM | UCSI_CONNECTOR_ONE | UCSI_DUAL_ROLE, 0, &State);
  }
  if (!EFI_ERROR (Status) && ((Features & BIT0) != 0)) {
    Status = UcsiCommand (Link, UCSI_SET_UOM | UCSI_CONNECTOR_ONE | UCSI_DUAL_ROLE, 0, &State);
  }
  return Status;
}

VOID
RequestUsbDualRole (
  VOID
  )
{
  EFI_STATUS    Status;
  MU_PMIC_GLINK *Link;
  CHAR16        Message[96];
  BOOLEAN       Idle = UsbPortIsIdle ();

  Status = gBS->LocateProtocol (&mPmicGlinkProtocol, NULL, (VOID **)&Link);
  if (EFI_ERROR (Status) || (Link == NULL) || (Link->Revision != 0x10009) ||
      (Link->Read == NULL) || (Link->Write == NULL) || (Link->IsOpen == NULL) || (Link->Connect == NULL)) {
    MuBootLogWrite (L"UCSI PMIC GLINK protocol unavailable");
    return;
  }
  Status = PrepareIpccPolling ();
  UnicodeSPrint (Message, sizeof (Message), L"UCSI IPCC IRQ=%x Poll=%r", FixedPcdGet32 (PcdUsbGlinkInterrupt), Status);
  MuBootLogWrite (Message);
  if (EFI_ERROR (Status)) {
    return;
  }
  if (!UsbAdspPowerSafe ()) {
    MuBootLogWrite (L"USB ADSP skipped: port changed");
    return;
  }
  if (FixedPcdGet32 (PcdUsbAdspPilInfo) != 0) {
    if (!mAdspPilAttempted) {
      mAdspPilAttempted = TRUE;
      Status = StartUsbAdsp ();
      mAdspPilStatus = Status;
      UnicodeSPrint (Message, sizeof (Message), L"UCSI ADSP PIL=%r", Status);
      MuBootLogWrite (Message);
    }
    if (EFI_ERROR (mAdspPilStatus)) {
      MuBootLogWrite (L"UCSI skipped: ADSP PIL failed");
      return;
    }
  }
  if (!Idle || !UsbPortIsIdle ()) {
    MuBootLogWrite (L"UCSI skipped: partner present");
    return;
  }
  MuBootLogWrite (L"UCSI loading GLINK");
  Status = StartGlink ();
  UnicodeSPrint (Message, sizeof (Message), L"UCSI GLINK=%r", Status);
  MuBootLogWrite (Message);
  if (!EFI_ERROR (Status) && UsbPortIsIdle ()) {
    Status = ConfigureUcsi (Link);
    UnicodeSPrint (Message, sizeof (Message), L"UCSI DRP=%r IPCC=%u", Status, mIpccInterrupts);
    MuBootLogWrite (Message);
  }
}
