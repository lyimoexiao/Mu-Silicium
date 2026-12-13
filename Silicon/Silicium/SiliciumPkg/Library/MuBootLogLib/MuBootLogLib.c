/**
  Copyright (c) 2026 Project Silicium

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MuBootLog.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include <Protocol/AcpiSystemDescriptionTable.h>
#include <Protocol/SimpleFileSystem.h>

#define MU_BOOT_LOG_PATH  L"\\muyu-boot.log"
#define MU_PE_WIM_PATH    L"\\sources\\boot.wim"
#define MU_PE_MARKER      L"\\muyu-diag.tag"

STATIC CHAR16 mPendingLog[4096];
STATIC UINTN  mPendingLength;

STATIC
EFI_STATUS
OpenPeRoot (
  OUT EFI_FILE_PROTOCOL **Root
  )
{
  EFI_STATUS                        Status;
  EFI_HANDLE                        *Handles;
  UINTN                             HandleCount;
  UINTN                             Index;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL   *FileSystem;
  EFI_FILE_PROTOCOL                 *Volume;
  EFI_FILE_PROTOCOL                 *File;

  *Root  = NULL;
  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiSimpleFileSystemProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_WARN, "[MuLog] LocateHandleBuffer failed: %r\n", Status));
    return Status;
  }

  DEBUG ((DEBUG_VERBOSE, "[MuLog] SimpleFileSystem handles: %u\n", HandleCount));

  for (Index = 0; Index < HandleCount; Index++) {
    Status = gBS->HandleProtocol (
                    Handles[Index],
                    &gEfiSimpleFileSystemProtocolGuid,
                    (VOID **)&FileSystem
                    );
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_WARN, "[MuLog] HandleProtocol[%u] failed: %r\n", Index, Status));
      continue;
    }

    Status = FileSystem->OpenVolume (FileSystem, &Volume);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_WARN, "[MuLog] OpenVolume[%u] failed: %r\n", Index, Status));
      continue;
    }

    if (FixedPcdGetBool (PcdRequirePeLogMarker)) {
      Status = Volume->Open (Volume, &File, MU_PE_MARKER, EFI_FILE_MODE_READ, 0);
      if (EFI_ERROR (Status)) {
        Volume->Close (Volume);
        continue;
      }
      File->Close (File);
    }

    Status = Volume->Open (
                       Volume,
                       &File,
                       MU_PE_WIM_PATH,
                       EFI_FILE_MODE_READ,
                       0
                       );
    if (!EFI_ERROR (Status)) {
      DEBUG ((DEBUG_VERBOSE, "[MuLog] PE volume found at handle %u\n", Index));
      File->Close (File);
      *Root = Volume;
      FreePool (Handles);
      return EFI_SUCCESS;
    }

    if (Status != EFI_NOT_FOUND) {
      DEBUG ((EFI_D_WARN, "[MuLog] Open boot.wim[%u] failed: %r\n", Index, Status));
    }
    Volume->Close (Volume);
  }

  FreePool (Handles);
  return EFI_NOT_FOUND;
}

EFI_STATUS
EFIAPI
MuBootLogTakePdcRequest (
  VOID
  )
{
  EFI_FILE_PROTOCOL *Root;
  EFI_FILE_PROTOCOL *File;
  EFI_STATUS        Status;
  EFI_STATUS        Closed;
  CHAR8             Byte[2];
  UINTN             Size;

  Status = OpenPeRoot (&Root);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  Status = Root->Open (Root, &File, L"\\muyu-pdc.once", EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
  Closed = Root->Close (Root);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  Status = Closed;
  for (UINTN Pass = 0; (Status == EFI_SUCCESS) && (Pass < 2); Pass++) {
    Status = File->SetPosition (File, 0);
    if (Status == EFI_SUCCESS) {
      Size = sizeof (Byte);
      Byte[0] = 0;
      Status = File->Read (File, &Size, Byte);
      if ((Status == EFI_SUCCESS) && ((Size != 1) || (Byte[0] != (Pass == 0 ? '1' : '0')))) {
        Status = EFI_NOT_READY;
      }
    }
    if ((Status != EFI_SUCCESS) || (Pass != 0)) {
      break;
    }
    Status = File->SetPosition (File, 0);
    if (Status == EFI_SUCCESS) {
      Size = 1;
      Byte[0] = '0';
      Status = File->Write (File, &Size, Byte);
      if (Status == EFI_SUCCESS) {
        Status = (Size == 1) ? File->Flush (File) : EFI_DEVICE_ERROR;
      }
    }
  }
  Closed = File->Close (File);
  return (Status == EFI_SUCCESS) ? Closed : Status;
}

EFI_STATUS
EFIAPI
MuBootLogSaveIort (
  VOID
  )
{
  EFI_ACPI_SDT_PROTOCOL  *Sdt;
  EFI_ACPI_SDT_HEADER    *Table;
  EFI_ACPI_TABLE_VERSION Version;
  EFI_FILE_PROTOCOL      *Root;
  EFI_FILE_PROTOCOL      *File;
  EFI_STATUS             Status;
  UINTN                  Key;
  UINTN                  Size;

  Status = gBS->LocateProtocol (&gEfiAcpiSdtProtocolGuid, NULL, (VOID **)&Sdt);
  if (EFI_ERROR (Status)) {
    return EFI_UNSUPPORTED;
  }
  for (UINTN Index = 0; Index < 256; Index++) {
    Status = Sdt->GetAcpiTable (Index, &Table, &Version, &Key);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    if (Table->Signature != SIGNATURE_32 ('I', 'O', 'R', 'T')) {
      continue;
    }
    Size = Table->Length;
    if ((Size < 48) || (Size > SIZE_1MB) || (CalculateCheckSum8 ((UINT8 *)Table, Size) != 0)) {
      return EFI_COMPROMISED_DATA;
    }
    Status = OpenPeRoot (&Root);
    if (EFI_ERROR (Status)) {
      return Status;
    }
    Status = Root->Open (Root, &File, L"\\muyu-efi-iort.bin",
                          EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
    if (!EFI_ERROR (Status)) {
      UINT64 Existing;

      Status = File->SetPosition (File, MAX_UINT64);
      if (!EFI_ERROR (Status)) {
        Status = File->GetPosition (File, &Existing);
      }
      if (!EFI_ERROR (Status)) {
        Status = (Existing > Size) ? EFI_BAD_BUFFER_SIZE : File->SetPosition (File, 0);
      }
      if (!EFI_ERROR (Status)) {
        Status = File->Write (File, &Size, Table);
        if (!EFI_ERROR (Status)) {
          Status = (Size == Table->Length) ? File->Flush (File) : EFI_DEVICE_ERROR;
        }
      }
      File->Close (File);
    }
    Root->Close (Root);
    return Status;
  }
  return EFI_OUT_OF_RESOURCES;
}

EFI_STATUS
EFIAPI
MuBootLogWrite (
  IN CONST CHAR16 *Message
  )
{
  EFI_STATUS         Status;
  EFI_FILE_PROTOCOL  *Root;
  EFI_FILE_PROTOCOL  *File;
  UINTN              Position;
  UINTN              Size;
  CHAR16             Bom;

  DEBUG ((EFI_D_WARN, "[MuLog] %s\n", Message));
  Status = OpenPeRoot (&Root);
  if (EFI_ERROR (Status)) {
    UINTN Length = StrLen (Message);
    if (Length + 2 <= ARRAY_SIZE (mPendingLog) - mPendingLength) {
      for (UINTN Index = 0; Index < Length; Index++) {
        mPendingLog[mPendingLength++] = Message[Index];
      }
      mPendingLog[mPendingLength++] = L'\r';
      mPendingLog[mPendingLength++] = L'\n';
    }
    DEBUG ((EFI_D_WARN, "[MuLog] OpenPeRoot failed: %r\n", Status));
    return Status;
  }

  Status = Root->Open (
                   Root,
                   &File,
                   MU_BOOT_LOG_PATH,
                   EFI_FILE_MODE_READ |
                   EFI_FILE_MODE_WRITE |
                   EFI_FILE_MODE_CREATE,
                   0
                   );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_WARN, "[MuLog] Open log failed: %r\n", Status));
    Root->Close (Root);
    return Status;
  }

  Status = File->SetPosition (File, MAX_UINT64);
  if (!EFI_ERROR (Status)) {
    Status = File->GetPosition (File, &Position);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_WARN, "[MuLog] Seek end failed: %r\n", Status));
  }

  if (!EFI_ERROR (Status) && (Position == 0)) {
    Bom    = 0xFEFF;
    Size   = sizeof (Bom);
    Status = File->Write (File, &Size, &Bom);
  }

  if (!EFI_ERROR (Status) && (mPendingLength != 0)) {
    Size   = mPendingLength * sizeof (CHAR16);
    Status = File->Write (File, &Size, mPendingLog);
    if (!EFI_ERROR (Status) && (Size == mPendingLength * sizeof (CHAR16))) {
      mPendingLength = 0;
    }
  }

  if (!EFI_ERROR (Status)) {
    Size   = StrLen (Message) * sizeof (CHAR16);
    Status = File->Write (File, &Size, (VOID *)Message);
  }

  if (!EFI_ERROR (Status)) {
    Size   = 2 * sizeof (CHAR16);
    Status = File->Write (File, &Size, L"\r\n");
  }

  File->Flush (File);
  File->Close (File);
  Root->Close (Root);

  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_WARN, "[MuLog] Write failed: %r\n", Status));
  }

  return Status;
}
