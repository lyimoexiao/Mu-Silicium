/**
  Copyright (c) 2026 Project Silicium

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MuBootLog.h>
#include <Library/UefiBootServicesTableLib.h>

#include <Protocol/SimpleFileSystem.h>

#define MU_BOOT_LOG_PATH  L"\\muyu-boot.log"
#define MU_PE_WIM_PATH    L"\\sources\\boot.wim"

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
