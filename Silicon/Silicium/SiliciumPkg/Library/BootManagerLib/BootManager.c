/**
  Copyright (C) DuoWoA authors. All rights reserved.
  Copyright (C) Microsoft Corporation. All rights reserved.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <PiDxe.h>
#include <Library/PcdLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/AcpiTableUpdateLib.h>
#include <Library/DeviceBootManagerLib.h>
#include <Library/PlatformBootManagerLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/SecureBootHandlerLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MsBootOptionsLib.h>
#include <Library/BootGraphicsLib.h>
#include <Library/BootGraphics.h>
#include <Library/MuBootLog.h>
#include <Library/PrintLib.h>
#include <Library/IoLib.h>

#include <Protocol/SimpleFileSystem.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/Usb2HostController.h>
#include <Protocol/UsbIo.h>

#include <Configuration/BootDevices.h>

#include "BootManager.h"

//
// Global Variables
//
STATIC UINTN XPos = 0;
STATIC UINTN YPos = 0;

//
// BDS Combo Message
//
STATIC CONST CHAR8 *ComboMessage = "[Volume Up] Boot Manager";

typedef struct {
  UINT32 Status[2];
  UINT32 Role;
  UINT32 Sink;
  UINT32 Source;
  UINT32 Orientation;
  UINT32 Reserved[10];
} MU_USB_PORT_STATUS;

typedef struct {
  UINT64     Revision;
  VOID       *GetHardwareInfo;
  EFI_STATUS (EFIAPI *GetVbusDetect)(UINT8 Port, BOOLEAN *Detected);
  EFI_STATUS (EFIAPI *GetVbusSourceOk)(UINT8 Port, BOOLEAN *Ready);
  VOID       *Reserved[2];
  EFI_STATUS (EFIAPI *GetTypeCPortStatus)(UINT8 Port, MU_USB_PORT_STATUS *PortStatus);
} MU_USB_POWER_PROTOCOL;

STATIC EFI_GUID mUsbPowerGuid  = { 0xe07df17e, 0xe79e, 0x4150, { 0x93, 0x78, 0x50, 0x62, 0x3a, 0x14, 0x99, 0x4a } };
STATIC EFI_GUID mUsbConfigGuid = { 0xe722b03f, 0xb250, 0x42ce, { 0x8e, 0xbd, 0x5b, 0xd5, 0x18, 0x12, 0xd0, 0x37 } };
STATIC EFI_GUID mUsbConfigFile = { 0xcd823a4d, 0x7dec, 0x4531, { 0xae, 0x5d, 0x41, 0x34, 0xfa, 0x41, 0x27, 0xb8 } };
STATIC BOOLEAN  mDeferredPeripheralInit;
STATIC UINT32   mInitialRole = MAX_UINT32;
STATIC UINT32   mInitialOrientation;
STATIC UINT32   mUsbSamples[4];

STATIC
UINT32
ReadSpmiByte (
  IN UINTN  Observer,
  IN UINT8  Offset
  )
{
  UINT32 Status;

  MmioWrite32 (Observer, BIT27 | ((UINT32)Offset << 4));
  for (UINTN Attempt = 0; Attempt < 100; Attempt++) {
    Status = MmioRead32 (Observer + 8);
    if ((Status & 0x0F) != 0) {
      return ((Status & 0x0F) == BIT0) ? MmioRead32 (Observer + 0x18) & 0xFF : MAX_UINT32;
    }
    gBS->Stall (1);
  }

  return MAX_UINT32;
}

STATIC
VOID
LogUsbPmic (
  VOID
  )
{
  CONST UINTN  Base = FixedPcdGet32 (PcdUsbSpmiArbiterBase);
  CONST UINT16 Peripheral[] = { 0x72B, 0x727, 0x7FD };
  CONST UINT8  Registers[][4] = {
    { 0x06, 0x08, 0x0B, 0x44 },
    { 0x0B, 0x10, 0x40, 0x53 },
    { 0x08, 0x46, 0xE8, 0xED }
  };
  UINT32 Limit;
  CHAR16 Message[128];

  if ((Base == 0) || ((MmioRead32 (Base) >> 28) != 7)) {
    return;
  }

  Limit = MmioRead32 (Base + 4) & 0x7FF;
  if ((Limit == 0) || (Limit > 896)) {
    MuBootLogWrite (L"USB PMIC invalid APID count");
    return;
  }

  for (UINTN Block = 0; Block < ARRAY_SIZE (Peripheral); Block++) {
    UINT32 Apid;
    UINT32 Values[4];
    UINT32 Owner;
    UINTN  Observer;

    for (Apid = 0; Apid < Limit; Apid++) {
      if (((MmioRead32 (Base + 0x2000 + Apid * 4) >> 8) & 0xFFF) == Peripheral[Block]) {
        break;
      }
    }
    if (Apid == Limit) {
      UnicodeSPrint (Message, sizeof (Message), L"USB PMIC PPID=%x missing", Peripheral[Block]);
    } else {
      Owner    = MmioRead32 (Base + 0x2D000 + Apid * 4) & 7;
      Observer = Base + 0x40000 + Apid * 0x20;
      for (UINTN Index = 0; Index < ARRAY_SIZE (Values); Index++) {
        Values[Index] = ReadSpmiByte (Observer, Registers[Block][Index]);
      }
      UnicodeSPrint (
        Message, sizeof (Message), L"USB PMIC PPID=%x APID=%u Owner=%u Reg=%02x,%02x,%02x,%02x",
        Peripheral[Block], Apid, Owner, Values[0], Values[1], Values[2], Values[3]
        );
    }
    MuBootLogWrite (Message);
  }
}

STATIC
EFI_STATUS
ReadUsbPartner (
  OUT MU_USB_PORT_STATUS *PortStatus
  )
{
  MU_USB_POWER_PROTOCOL *Power;
  EFI_STATUS            Status;

  Status = gBS->LocateProtocol (&mUsbPowerGuid, NULL, (VOID **)&Power);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((Power == NULL) || (Power->Revision != 0x10003) || (Power->GetTypeCPortStatus == NULL)) {
    return EFI_UNSUPPORTED;
  }

  return Power->GetTypeCPortStatus (0, PortStatus);
}

STATIC
BOOLEAN
UsbPortUnpowered (
  IN BOOLEAN AttachedHost
  )
{
  MU_USB_POWER_PROTOCOL *Power;
  MU_USB_PORT_STATUS    Port = { 0 };
  BOOLEAN               Vbus = TRUE;
  BOOLEAN               Source = TRUE;

  return !EFI_ERROR (gBS->LocateProtocol (&mUsbPowerGuid, NULL, (VOID **)&Power)) &&
         (Power != NULL) && (Power->Revision == 0x10003) &&
         (Power->GetTypeCPortStatus != NULL) && (Power->GetVbusDetect != NULL) &&
         (Power->GetVbusSourceOk != NULL) &&
         !EFI_ERROR (Power->GetTypeCPortStatus (0, &Port)) &&
         (Port.Sink == 0) &&
         (AttachedHost ?
          ((Port.Role == 2) && (Port.Orientation == mInitialOrientation) &&
           ((Port.Orientation == 1) || (Port.Orientation == 2))) :
          ((Port.Role == 0) && (Port.Orientation == 0))) &&
         !EFI_ERROR (Power->GetVbusDetect (0, &Vbus)) && !Vbus &&
         !EFI_ERROR (Power->GetVbusSourceOk (0, &Source)) && !Source;
}

BOOLEAN
UsbPortIsIdle (
  VOID
  )
{
  return UsbPortUnpowered (FALSE);
}

BOOLEAN
UsbAdspPowerSafe (
  VOID
  )
{
  return ((mInitialRole == 0) && UsbPortIsIdle ()) ||
         ((mInitialRole == 2) && UsbPortUnpowered (TRUE));
}

STATIC
EFI_STATUS
DispatchUsbConfig (
  VOID
  )
{
  EFI_LOADED_IMAGE_PROTOCOL *Image;
  EFI_STATUS                Status;
  VOID                      *Config;

  Status = gBS->LocateProtocol (&mUsbConfigGuid, NULL, &Config);
  if (Status != EFI_NOT_FOUND) {
    return Status;
  }
  Status = gBS->HandleProtocol (gImageHandle, &gEfiLoadedImageProtocolGuid, (VOID **)&Image);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if ((Image == NULL) || (Image->DeviceHandle == NULL)) {
    return EFI_NOT_FOUND;
  }
  Status = gDS->Schedule (Image->DeviceHandle, &mUsbConfigFile);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  MuBootLogWrite (L"USB dispatch UsbConfigDxe");
  Status = gDS->Dispatch ();
  if (EFI_ERROR (Status)) {
    return Status;
  }
  return gBS->LocateProtocol (&mUsbConfigGuid, NULL, &Config);
}

STATIC
VOID
EFIAPI
SampleUsbPartner (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
  MU_USB_PORT_STATUS Port = { 0 };
  EFI_STATUS         Status;

  Status = ReadUsbPartner (&Port);
  mUsbSamples[(!EFI_ERROR (Status) && (Port.Role <= 2)) ? Port.Role : 3]++;
  if (mDeferredPeripheralInit && !EFI_ERROR (Status) && (Port.Role == 1)) {
    mDeferredPeripheralInit = FALSE;
    EfiEventGroupSignal (&gUsbControllerInitGuid);
  }
}

STATIC
VOID
LogUsbPower (
  IN MU_USB_PORT_STATUS *Port
  )
{
  MU_USB_POWER_PROTOCOL *Power;
  BOOLEAN               Vbus   = 0xFF;
  BOOLEAN               Source = 0xFF;
  CHAR16                Message[128];

  if (!EFI_ERROR (gBS->LocateProtocol (&mUsbPowerGuid, NULL, (VOID **)&Power)) &&
      (Power != NULL) && (Power->Revision == 0x10003)) {
    if ((Power->GetVbusDetect != NULL) && EFI_ERROR (Power->GetVbusDetect (0, &Vbus))) {
      Vbus = 0xFF;
    }
    if ((Power->GetVbusSourceOk != NULL) && EFI_ERROR (Power->GetVbusSourceOk (0, &Source))) {
      Source = 0xFF;
    }
  }
  UnicodeSPrint (
    Message, sizeof (Message), L"TypeC Initial=%x Samples=%u,%u,%u,%u Vbus=%u SourceOK=%u CC=%u Sink=%u Source=%u",
    mInitialRole, mUsbSamples[0], mUsbSamples[1], mUsbSamples[2], mUsbSamples[3],
    Vbus, Source, Port->Orientation, Port->Sink, Port->Source
    );
  MuBootLogWrite (Message);
}

STATIC
VOID
SetBootStage (
  IN CONST CHAR16 *Stage
  )
{
  gRT->SetVariable (
         L"MuBootStage",
         &gSiliciumPkgTokenSpaceGuid,
         EFI_VARIABLE_NON_VOLATILE |
         EFI_VARIABLE_BOOTSERVICE_ACCESS |
         EFI_VARIABLE_RUNTIME_ACCESS,
         StrSize (Stage),
         (VOID *)Stage
         );

  if (EFI_ERROR (MuBootLogWrite (Stage))) {
    Print (L"[Mu] Boot log unavailable\n");
  }
}

STATIC
VOID
PrintLastBootStage (
  VOID
  )
{
  CHAR16     Stage[128];
  UINTN      StageSize;
  EFI_STATUS Status;

  StageSize = sizeof (Stage);
  Status    = gRT->GetVariable (
                     L"MuBootStage",
                     &gSiliciumPkgTokenSpaceGuid,
                     NULL,
                     &StageSize,
                     Stage
                     );
  if (!EFI_ERROR (Status)) {
    Print (L"[Mu] Last boot stage: %s\n", Stage);
    MuBootLogWrite (Stage);
  }
}

STATIC
VOID
EFIAPI
LogUsbDevices (
  IN EFI_EVENT Event,
  IN VOID      *Context
  )
{
  EFI_HANDLE                   *Handles;
  EFI_USB_IO_PROTOCOL          *Usb;
  EFI_USB_INTERFACE_DESCRIPTOR Descriptor;
  EFI_STATUS                   Status;
  UINTN                        Controllers;
  UINTN                        Interfaces;
  UINTN                        Hubs;
  UINTN                        Hid;
  UINTN                        Storage;
  UINTN                        Index;
  CHAR16                       Message[128];

  if (FixedPcdGetBool (PcdUseUsbTypeCPartner)) {
    MU_USB_PORT_STATUS Port = { 0 };
    VOID               *Config;
    EFI_STATUS         ConfigStatus;

    ConfigStatus = gBS->LocateProtocol (&mUsbConfigGuid, NULL, &Config);
    Status       = ReadUsbPartner (&Port);
    UnicodeSPrint (
      Message, sizeof (Message), L"TypeC %s Config=%r Power=%r Role=%u Raw=%x,%x Defer=%u",
      (Event == NULL) ? L"Menu" : L"Ready", ConfigStatus, Status, Port.Role,
      Port.Status[0], Port.Status[1], mDeferredPeripheralInit
      );
    MuBootLogWrite (Message);
    LogUsbPower (&Port);
    LogUsbPmic ();
  }

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiUsb2HcProtocolGuid, NULL, &Controllers, &Handles);
  if (EFI_ERROR (Status)) {
    Controllers = 0;
  } else {
    FreePool (Handles);
  }

  Hubs    = 0;
  Hid     = 0;
  Storage = 0;
  Status  = gBS->LocateHandleBuffer (ByProtocol, &gEfiUsbIoProtocolGuid, NULL, &Interfaces, &Handles);
  if (EFI_ERROR (Status)) {
    Interfaces = 0;
  } else {
    for (Index = 0; Index < Interfaces; Index++) {
      Status = gBS->HandleProtocol (Handles[Index], &gEfiUsbIoProtocolGuid, (VOID **)&Usb);
      if (EFI_ERROR (Status) || EFI_ERROR (Usb->UsbGetInterfaceDescriptor (Usb, &Descriptor))) {
        continue;
      }

      Hubs    += (Descriptor.InterfaceClass == 0x09);
      Hid     += (Descriptor.InterfaceClass == 0x03);
      Storage += (Descriptor.InterfaceClass == 0x08);
    }

    FreePool (Handles);
  }

  UnicodeSPrint (
    Message, sizeof (Message), L"USB %s HC=%u IF=%u Hub=%u HID=%u Storage=%u",
    (Event == NULL) ? L"Menu" : L"Ready", Controllers, Interfaces, Hubs, Hid, Storage
    );
  MuBootLogWrite (Message);
  DEBUG ((DEBUG_INFO, "[Mu] %s\n", Message));
}

STATIC
BOOLEAN
IsUsbDevicePath (
  IN EFI_DEVICE_PATH_PROTOCOL *DevicePath
  )
{
  while (!IsDevicePathEnd (DevicePath)) {
    if ((DevicePathType (DevicePath) == MESSAGING_DEVICE_PATH) &&
        ((DevicePathSubType (DevicePath) == MSG_USB_DP) ||
         (DevicePathSubType (DevicePath) == MSG_USB_CLASS_DP) ||
         (DevicePathSubType (DevicePath) == MSG_USB_WWID_DP))) {
      return TRUE;
    }

    DevicePath = NextDevicePathNode (DevicePath);
  }

  return FALSE;
}

STATIC
EFI_STATUS
RegisterUsbBootOptions (
  VOID
  )
{
  EFI_STATUS                    Status;
  EFI_STATUS                    Result;
  EFI_HANDLE                    *Handles;
  UINTN                         HandleCount;
  EFI_BOOT_MANAGER_LOAD_OPTION  LoadOption;

  Print (L"[Mu] RegisterUsbBootOptions\n");

  Result = EFI_NOT_FOUND;
  EfiBootManagerConnectAll ();
  Print (L"[Mu] ConnectAll done\n");

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status)) {
    Print (L"[Mu] No SimpleFileSystem: %r\n", Status);
    return Status;
  }

  Print (L"[Mu] SimpleFileSystem handles: %u\n", HandleCount);

  for (UINTN Index = 0; Index < HandleCount; Index++) {
    if (!IsUsbDevicePath (DevicePathFromHandle (Handles[Index]))) {
      continue;
    }

    Status = EfiBootManagerInitializeLoadOption (
               &LoadOption,
               LoadOptionNumberUnassigned,
               LoadOptionTypeBoot,
               LOAD_OPTION_ACTIVE,
               L"USB Storage",
               DevicePathFromHandle (Handles[Index]),
               NULL,
               0
               );
    if (EFI_ERROR (Status)) {
      continue;
    }

    Status = EfiBootManagerAddLoadOptionVariable (&LoadOption, (UINTN)-1);
    if (!EFI_ERROR (Status)) {
      Result = EFI_SUCCESS;
    }

    EfiBootManagerFreeLoadOption (&LoadOption);
  }

  FreePool (Handles);
  Print (L"[Mu] RegisterUsbBootOptions done: %r\n", Result);
  return Result;
}

STATIC
EFI_STATUS
BootFromUsbStorage (
  VOID
  )
{
  EFI_STATUS                    Status;
  EFI_HANDLE                    *Handles;
  UINTN                         HandleCount;
  EFI_BOOT_MANAGER_LOAD_OPTION  LoadOption;

  Print (L"[Mu] BootFromUsbStorage\n");

  for (UINTN Attempt = 0; Attempt < 2; Attempt++) {
    EfiBootManagerConnectAll ();
    Print (L"[Mu] USB ConnectAll done: %u\n", Attempt);

    Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &HandleCount, &Handles);
    if (EFI_ERROR (Status)) {
      Print (L"[Mu] USB no SimpleFileSystem: %r\n", Status);
      return Status;
    }

    Print (L"[Mu] USB SimpleFileSystem handles: %u\n", HandleCount);

    for (UINTN Index = 0; Index < HandleCount; Index++) {
      if (!IsUsbDevicePath (DevicePathFromHandle (Handles[Index]))) {
        continue;
      }

      Status = EfiBootManagerInitializeLoadOption (
                 &LoadOption,
                 LoadOptionNumberUnassigned,
                 LoadOptionTypeBoot,
                 LOAD_OPTION_ACTIVE,
                 L"USB Storage",
                 DevicePathFromHandle (Handles[Index]),
                 NULL,
                 0
                 );
      if (EFI_ERROR (Status)) {
        continue;
      }

      EfiBootManagerBoot (&LoadOption);
      Status = LoadOption.Status;
      EfiBootManagerFreeLoadOption (&LoadOption);
      if (!EFI_ERROR (Status)) {
        FreePool (Handles);
        return Status;
      }
    }

    FreePool (Handles);

    if (Attempt == 0) {
      gBS->Stall (2000000);
    }
  }

  Print (L"[Mu] BootFromUsbStorage done\n");
  return EFI_NOT_FOUND;
}

VOID
EFIAPI
PlatformBootManagerBeforeConsole ()
{
  // Signal End Of DXE
  EfiEventGroupSignal (&gEfiEndOfDxeEventGroupGuid);

  // Dispatch Deferred Images
  EfiBootManagerDispatchDeferredImages ();

  // Register Boot Options
  MsBootOptionsLibRegisterDefaultBootOptions ();

  // Register Console Variables
  EfiBootManagerUpdateConsoleVariable (ConIn,  (EFI_DEVICE_PATH_PROTOCOL *)&KeypadDevicePath,  NULL);
  EfiBootManagerUpdateConsoleVariable (ConIn,  (EFI_DEVICE_PATH_PROTOCOL *)&UsbKeyboardDevicePath, NULL);
  EfiBootManagerUpdateConsoleVariable (ConOut, (EFI_DEVICE_PATH_PROTOCOL *)&DisplayDevicePath, NULL);
  EfiBootManagerUpdateConsoleVariable (ErrOut, (EFI_DEVICE_PATH_PROTOCOL *)&DisplayDevicePath, NULL);

  // Execute Secondary Before Console
  DeviceBootManagerBeforeConsole (NULL, NULL);

  if (FixedPcdGetBool (PcdUseUsbTypeCPartner)) {
    MU_USB_PORT_STATUS Port = { 0 };

    for (UINTN Attempt = 0; Attempt < 3; Attempt++) {
      if (Attempt != 0) {
        gBS->Stall (100000);
      }
      if (!EFI_ERROR (ReadUsbPartner (&Port))) {
        mInitialRole = Port.Role;
        mInitialOrientation = Port.Orientation;
        if ((Port.Role == 1) || (Port.Role == 2)) {
          break;
        }
      }
    }
  } else {
    EfiEventGroupSignal (&gUsbControllerInitGuid);
  }
}

STATIC
VOID
StartTypeCController (
  VOID
  )
{
  MU_USB_PORT_STATUS Port = { 0 };
  EFI_STATUS         Status;
  CHAR16             Message[96];

  UnicodeSPrint (Message, sizeof (Message), L"USB before dispatch Initial=%x CC=%u", mInitialRole, mInitialOrientation);
  MuBootLogWrite (Message);
  if (UsbAdspPowerSafe ()) {
    RequestUsbDualRole ();
  } else {
    MuBootLogWrite (L"USB ADSP skipped: power or role check");
  }

  Status = DispatchUsbConfig ();
  UnicodeSPrint (Message, sizeof (Message), L"USB dispatch result=%r", Status);
  MuBootLogWrite (Message);
  if (EFI_ERROR (Status)) {
    return;
  }
  Status = ReadUsbPartner (&Port);
  mDeferredPeripheralInit = EFI_ERROR (Status) || (mInitialRole == 2) ||
                            ((Port.Role != 1) && !((Port.Role == 0) && (mInitialRole == 0) && UsbPortIsIdle ()));
  if (!mDeferredPeripheralInit) {
    MuBootLogWrite (L"USB peripheral init");
    EfiEventGroupSignal (&gUsbControllerInitGuid);
  }
  MuBootLogWrite (L"USB waiting for first poll");
  gBS->Stall (150000);
  MuBootLogWrite (L"USB first poll window passed");
}

VOID
PostGopSetup (OUT EFI_GRAPHICS_OUTPUT_PROTOCOL **GopProtocol)
{
  EFI_STATUS                    Status;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *LocalGopProtocol;

  // Verify Parameters
  if (GopProtocol == NULL) {
    return;
  }

  // Locate GOP Protocol
  Status = gBS->HandleProtocol (gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, (VOID *)&LocalGopProtocol);
  if (EFI_ERROR (Status) && Status != EFI_UNSUPPORTED) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Locate GOP Protocol from Handle! Status = %r\n", __FUNCTION__, Status));
    return;
  }

  // Check Status
  if (Status == EFI_UNSUPPORTED) {
    // Locate GOP Protocol
    Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID *)&LocalGopProtocol);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "%a: Failed to Locate GOP Protocol! Status = %r\n", __FUNCTION__, Status));
      return;
    }

    // Install GOP Protocol
    Status = gBS->InstallProtocolInterface (&gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, EFI_NATIVE_INTERFACE, LocalGopProtocol);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "%a: Failed to Install GOP Protocol onto \"ConsoleOutHandle\"! Status = %r\n", __FUNCTION__, Status));
    }
  }

  // Pass GOP Protocol
  *GopProtocol = LocalGopProtocol;
}

VOID
EFIAPI
PlatformBootManagerAfterConsole ()
{
  EFI_STATUS                    Status      = EFI_SUCCESS;
  EFI_GRAPHICS_OUTPUT_PROTOCOL *GopProtocol = NULL;
  EFI_EVENT                     UsbReadyEvent;

  Print (L"[Mu] AfterConsole entry\n");

  // Post Setup GOP
  PostGopSetup (&GopProtocol);
  Print (L"[Mu] GopProtocol: %p\n", GopProtocol);

  // Make sure the PE volume is connected before the boot log is written.
  EfiBootManagerConnectAll ();
  Print (L"[Mu] ConnectAll (boot log) done\n");
  if (FixedPcdGetBool (PcdLogUsbDevices)) {
    MuBootLogWrite (L"USB THP10 console connected");
  }

  // Display Boot Logo
  Status = DisplayBootGraphic (BG_SYSTEM_LOGO);
  Print (L"[Mu] System logo: %r\n", Status);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Display Boot Logo! Status = %r\n", __FUNCTION__, Status));
  }

  // Print after the logo so the text is not erased by the logo drawing.
  PrintLastBootStage ();
  SetBootStage (L"BootManagerAfterConsole");
  if (FixedPcdGetBool (PcdLogUsbDevices)) {
    CHAR16 Message[64];

    MuBootLogWrite (L"USB THP10");
    UnicodeSPrint (Message, sizeof (Message), L"EFI IORT export=%r", MuBootLogSaveIort ());
    MuBootLogWrite (Message);
  }
  if (FixedPcdGetBool (PcdUseUsbTypeCPartner)) {
    EFI_EVENT SampleEvent;

    StartTypeCController ();
    Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, SampleUsbPartner, NULL, &SampleEvent);
    if (!EFI_ERROR (Status)) {
      Status = gBS->SetTimer (SampleEvent, TimerPeriodic, EFI_TIMER_PERIOD_MILLISECONDS (250));
      if (EFI_ERROR (Status)) {
        gBS->CloseEvent (SampleEvent);
      }
    }
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_WARN, "[Mu] USB role timer failed: %r\n", Status));
    }
  }
  if (FixedPcdGetBool (PcdLogUsbDevices)) {
    LogUsbDevices (NULL, NULL);
    Status = EfiCreateEventReadyToBootEx (TPL_CALLBACK, LogUsbDevices, NULL, &UsbReadyEvent);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_WARN, "[Mu] USB ReadyToBoot event failed: %r\n", Status));
    }
  }

  // Register Key Callback
  Status = RegisterKeyCallback ((EFI_DEVICE_PATH_PROTOCOL *)&KeypadDevicePath);
  Print (L"[Mu] RegisterKeyCallback returned: %r\n", Status);
  if (!EFI_ERROR (Status) && GopProtocol != NULL) {
    // Set Screen Resolution
    UINT32 ScreenWidth  = GopProtocol->Mode->Info->HorizontalResolution;
    UINT32 ScreenHeight = GopProtocol->Mode->Info->VerticalResolution;

    // Set Combo Message Position
    XPos = (ScreenWidth - AsciiStrLen (ComboMessage) * EFI_GLYPH_WIDTH) / 2;
    YPos = ScreenHeight * 48 / 50;
  }

  Print (L"[Mu] Before DeviceAfterConsole\n");

  // Execute Secondary After Console
  DeviceBootManagerAfterConsole ();
  Print (L"[Mu] DeviceAfterConsole returned\n");
  Print (L"[Mu] AfterConsole done\n");
}

VOID
EFIAPI
PlatformBootManagerOnDemandConInConnect ()
{
  // Execute Secondary On Demand
  DeviceBootManagerOnDemandConInConnect ();
}

VOID
EFIAPI
PlatformBootManagerProcessBootCompletion (OUT EFI_BOOT_MANAGER_LOAD_OPTION *BootOption)
{
  return;
}

VOID
EFIAPI
PlatformBootManagerPriorityBoot (IN OUT UINT16 **BootNext)
{
  EFI_STATUS                   Status;
  EFI_BOOT_MANAGER_LOAD_OPTION LoadOption;
  BOOLEAN                      BootManagerFlag;

  Print (L"[Mu] PriorityBoot entry\n");

  // Unregister Key Callback
  UnregisterKeyCallback ();

  // Get Boot Manager Flag
  BootManagerFlag = EnterBootManager ();
  if (FixedPcdGetBool (PcdForceBootManager)) {
    BootManagerFlag = TRUE;
  }
  Print (L"[Mu] PriorityBoot flag: %u\n", BootManagerFlag);
  if (BootManagerFlag == FALSE) {
    return;
  }

  // Get Boot Manager Load Option
  Status = MsBootOptionsLibGetBootManagerMenu (&LoadOption, NULL);
  Print (L"[Mu] GetBootManagerMenu: %r\n", Status);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to get Boot Manager Load Option! Status = %r", __FUNCTION__, Status));
    return;
  }

  // Execute Boot Manager Load Option
  SetBootStage (L"EfiBootManagerBoot");
  EfiBootManagerBoot           (&LoadOption);
  Print (L"[Mu] BootManager menu returned: %r\n", LoadOption.Status);
  EfiBootManagerFreeLoadOption (&LoadOption);
}

VOID
EFIAPI
PlatformBootManagerWaitCallback (IN UINT16 TimeoutRemain)
{
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Color;

  // Verify Combo Message Position
  if (XPos == 0 && YPos == 0) {
    return;
  }

  // Get Timeout Time
  UINT16 Timeout = PcdGet16 (PcdPlatformBootTimeOut);

  // Check Remaining Timeout
  if (TimeoutRemain == Timeout || TimeoutRemain == 0) {
    // Set Draw Color
    UINT8 DrawColor = (TimeoutRemain == Timeout) ? 0xFF : 0x00;

    // Set GOP Draw Color
    Color.Red = Color.Green = Color.Blue = DrawColor;

    // Print Combo Message
    AsciiPrintXY (XPos, YPos, &Color, NULL, ComboMessage);
  }
}

VOID
EFIAPI
PlatformBootManagerUnableToBoot ()
{
  EFI_STATUS                    Status;
  EFI_BOOT_MANAGER_LOAD_OPTION LoadOption;

  Print (L"[Mu] UnableToBoot entry\n");

  // Execute Secondary Unable To Boot
  DeviceBootManagerUnableToBoot ();

  // Display No Boot OS Logo
  Status = DisplayBootGraphic (BG_NO_BOOT_OS);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Display No Boot OS Logo! Status = %r\n", __FUNCTION__, Status));
    Print (L"No Operating System Found! Please make sure that an OS is Installed.\n");
  }

  // Register the menu entries again and include currently attached USB media.
  MsBootOptionsLibRegisterDefaultBootOptions ();
  Print (L"[Mu] Default boot options registered\n");
  RegisterUsbBootOptions ();

  // Open the Boot Manager before trying removable media directly.
  Print (L"Opening Boot Manager...\n");
  Status = EfiBootManagerGetBootManagerMenu (&LoadOption);
  if (!EFI_ERROR (Status)) {
    EfiBootManagerBoot           (&LoadOption);
    Print (L"Boot Manager returned: %r\n", LoadOption.Status);
    EfiBootManagerFreeLoadOption (&LoadOption);
  } else {
    Print (L"Boot Manager unavailable: %r\n", Status);
  }

  // Boot removable media directly if the menu was closed without booting.
  Status = BootFromUsbStorage ();
  if (!EFI_ERROR (Status)) {
    return;
  }

  // Wait 3s
  gBS->Stall (3000000);

  // Shutdown
  gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);

  // Do Cpu Dead Loop
  CpuDeadLoop ();
}

VOID
EFIAPI
PlatformBootManagerBdsEntry ()
{
  EFI_STATUS Status;

  // Setup Secure Boot
  Status = SetupSecureBoot ();
  ASSERT_EFI_ERROR (Status);

  // Update ACPI Tables
  UpdateAcpiTables ();

  // Execute Secondary BDS Entry
  DeviceBootManagerBdsEntry ();
}
