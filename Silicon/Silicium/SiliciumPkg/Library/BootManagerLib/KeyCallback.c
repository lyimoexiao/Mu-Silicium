/**
  Copyright (C) Microsoft Corporation. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/DebugLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/DevicePathLib.h>

#include <Protocol/SimpleTextInEx.h>

#include "BootManager.h"

//
// Global Variables
//
STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL *mSimpleInExProtocol  = NULL;
STATIC VOID                              *mNotifyHandle        = NULL;
STATIC BOOLEAN                            mEnterBootManager    = FALSE;

EFI_STATUS
EFIAPI
KeyNotify (IN EFI_KEY_DATA *KeyData)
{
  // Toggle Boot Manager Flag
  mEnterBootManager = TRUE;

  return EFI_SUCCESS;
}

EFI_STATUS
SetupKeypad (IN EFI_DEVICE_PATH_PROTOCOL *DevicePath)
{
  EFI_STATUS  Status;
  EFI_HANDLE  StiHandle;
  EFI_HANDLE *KeypadBuffer;
  UINTN       KeypadCount;

  Print (L"[Mu] SetupKeypad entry\n");

  // Locate Keypad Controller Protocols
  Status = gBS->LocateHandleBuffer (ByProtocol, &gKeypadDeviceProtocolGuid, NULL, &KeypadCount, &KeypadBuffer);
  Print (L"[Mu] LocateKeypad: %r count=%u\n", Status, KeypadCount);
  if (!EFI_ERROR (Status)) {
    // Start all Keypad Controllers
    for (UINTN i = 0; i < KeypadCount; i++) {
      Print (L"[Mu] ConnectKeypad: %u\n", i);
      gBS->ConnectController (KeypadBuffer[i], NULL, NULL, TRUE);
      Print (L"[Mu] ConnectKeypad done: %u\n", i);
    }

    // Free Buffer
    FreePool (KeypadBuffer);
  }

  // Locate STI Protocol Handle
  Status = gBS->LocateDevicePath (&gEfiSimpleTextInputExProtocolGuid, &DevicePath, &StiHandle);
  Print (L"[Mu] LocateKeypad STI: %r\n", Status);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Locate STI Device Path! Status = %r\n", __FUNCTION__, Status));
    return Status;
  }

  // Get STI Protocol from Handle
  Status = gBS->HandleProtocol (StiHandle, &gEfiSimpleTextInputExProtocolGuid, (VOID *)&mSimpleInExProtocol);
  Print (L"[Mu] GetKeypad STI: %r\n", Status);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to get STI Protocol from Handle! Status = %r\n", __FUNCTION__, Status));
    return Status;
  }

  // Reset STI Device
  Print (L"[Mu] ResetKeypad entry\n");
  Status = mSimpleInExProtocol->Reset (mSimpleInExProtocol, TRUE);
  Print (L"[Mu] ResetKeypad: %r\n", Status);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Reset STI Device! Status = %r\n", __FUNCTION__, Status));
  }

  return EFI_SUCCESS;
}

EFI_STATUS
RegisterKeyNotify ()
{
  EFI_STATUS   Status;
  EFI_KEY_DATA KeyData;

  Print (L"[Mu] RegisterKeyNotify entry\n");

  // Set Key Data
  KeyData.KeyState.KeyToggleState = 0;
  KeyData.KeyState.KeyShiftState  = 0;
  KeyData.Key.UnicodeChar         = CHAR_NULL;
  KeyData.Key.ScanCode            = SCAN_UP;

  // Register Volume Up Key Notify
  Status = mSimpleInExProtocol->RegisterKeyNotify (mSimpleInExProtocol, &KeyData, &KeyNotify, &mNotifyHandle);
  Print (L"[Mu] RegisterKeyNotify: %r\n", Status);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Register Volume Up Key Notify! Status = %r\n", __FUNCTION__, Status));
    return Status;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
RegisterKeyCallback (IN EFI_DEVICE_PATH_PROTOCOL *DevicePath)
{
  EFI_STATUS Status;

  Print (L"[Mu] RegisterKeyCallback entry\n");

  // Setup Keypad
  Status = SetupKeypad (DevicePath);
  Print (L"[Mu] SetupKeypad done: %r\n", Status);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  // Register Key Notify
  Status = RegisterKeyNotify ();
  Print (L"[Mu] RegisterKeyNotify done: %r\n", Status);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return EFI_SUCCESS;
}

VOID
UnregisterKeyCallback ()
{
  EFI_STATUS Status;

  // Verify STI Protocol Presense & Key Notify
  if (mSimpleInExProtocol == NULL || mNotifyHandle == NULL) {
    return;
  }

  // Unregister Volume Up Key Notify
  Status = mSimpleInExProtocol->UnregisterKeyNotify (mSimpleInExProtocol, mNotifyHandle);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Unregister Volume Up Key Notify! Status = %r\n", __FUNCTION__, Status));
  }
}

BOOLEAN
EnterBootManager ()
{
  // Pass Boot Manager Flag
  return mEnterBootManager;
}
