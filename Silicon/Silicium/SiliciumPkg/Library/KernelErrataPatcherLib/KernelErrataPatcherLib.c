/**
  Based on https://github.com/SamuelTulach/rainbow

  Copyright (c) 2021 Samuel Tulach
  Copyright (c) 2022-2023 DuoWoA authors
  Copyright (c) 2026 Project Silicium

  SPDX-License-Identifier: MIT
**/

#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/ErrataPatchesLib.h>
#include <Library/MuBootLog.h>
#include <Library/PerformanceLib.h>
#include <Library/PrintLib.h>

#include <Protocol/LoadedImage.h>

#include "KernelErrataPatcherLib.h"

//
// gBS Function Backups
//
STATIC EFI_ALLOCATE_PAGES     mOrigAllocatePages    = NULL;
STATIC EFI_FREE_PAGES         mOrigFreePages        = NULL;
STATIC EFI_IMAGE_START        mOrigStartImage       = NULL;
STATIC EFI_EXIT_BOOT_SERVICES mOrigExitBootServices = NULL;
STATIC EFI_RESET_SYSTEM       mOrigResetSystem      = NULL;
STATIC EFI_PHYSICAL_ADDRESS   mLastAllocateAddress  = 0;
STATIC EFI_PHYSICAL_ADDRESS   mLastFailureAddress   = 0;
STATIC UINTN                  mSameAllocateCount    = 0;
STATIC UINTN                  mSameFailureCount     = 0;
STATIC UINTN                  mAllocateAddressCount = 0;
STATIC UINTN                  mAllocateFailureCount = 0;
STATIC UINTN                  mAllocateAddressLogs  = 0;
STATIC UINTN                  mAllocateFailureLogs  = 0;
STATIC UINTN                  mFreePagesCount       = 0;
STATIC BOOLEAN                mKepCanLogFile        = FALSE;

STATIC
VOID
KepSetBootStage (
  IN CONST CHAR16 *Stage
  )
{
  EFI_STATUS Status;

  Status = gRT->SetVariable (
                  L"MuBootStage",
                  &gSiliciumPkgTokenSpaceGuid,
                  EFI_VARIABLE_NON_VOLATILE |
                  EFI_VARIABLE_BOOTSERVICE_ACCESS |
                  EFI_VARIABLE_RUNTIME_ACCESS,
                  StrSize (Stage),
                  (VOID *)Stage
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_WARN, "[KEP] Failed to save boot stage %s: %r\n", Stage, Status));
  }

  if (mKepCanLogFile) {
    MuBootLogWrite (Stage);
  }
}

STATIC
BOOLEAN
KepShouldLogAllocateAddress (
  IN EFI_PHYSICAL_ADDRESS Address
  )
{
  if (mAllocateAddressLogs >= 24) {
    return FALSE;
  }

  if (Address != mLastAllocateAddress) {
    mLastAllocateAddress = Address;
    mSameAllocateCount   = 0;
  } else {
    mSameAllocateCount++;
  }

  if (mSameAllocateCount < 2) {
    mAllocateAddressLogs++;
    return TRUE;
  }

  return FALSE;
}

STATIC
BOOLEAN
KepShouldLogAllocateFailure (
  IN EFI_PHYSICAL_ADDRESS Address
  )
{
  if (mAllocateFailureLogs >= 24) {
    return FALSE;
  }

  if (Address != mLastFailureAddress) {
    mLastFailureAddress = Address;
    mSameFailureCount   = 0;
  } else {
    mSameFailureCount++;
  }

  if (mSameFailureCount < 2) {
    mAllocateFailureLogs++;
    return TRUE;
  }

  return FALSE;
}

STATIC
VOID
KepPrintAllocationSummary (
  VOID
  )
{
  Print (
    L"[KEP] Allocations: fixed=0x%lx failed=0x%lx free=0x%lx last=0x%lx\n",
    mAllocateAddressCount,
    mAllocateFailureCount,
    mFreePagesCount,
    mLastAllocateAddress
    );
}

STATIC
EFI_STATUS
KepRefreshMapKey (
  OUT UINTN *MapKey
  )
{
  EFI_STATUS             Status;
  UINTN                  Size;
  UINTN                  DescriptorSize;
  UINT32                 DescriptorVersion;
  EFI_MEMORY_DESCRIPTOR *Buffer;
  EFI_MEMORY_DESCRIPTOR *NewBuffer;

  Size              = 0;
  DescriptorSize    = 0;
  DescriptorVersion = 0;
  Buffer            = NULL;

  for (UINTN Attempt = 0; Attempt < 3; Attempt++) {
    Status = gBS->GetMemoryMap (
                    &Size,
                    Buffer,
                    MapKey,
                    &DescriptorSize,
                    &DescriptorVersion
                    );
    if (Status != EFI_BUFFER_TOO_SMALL) {
      return Status;
    }

    Size += 0x2000;
    NewBuffer = AllocatePool (Size);
    if (NewBuffer == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    Buffer = NewBuffer;
  }

  return EFI_BUFFER_TOO_SMALL;
}

STATIC
BOOLEAN
KepFindWinload (
  VOID
  )
{
  EFI_STATUS             Status;
  UINTN                  Size;
  UINTN                  DescriptorSize;
  UINTN                  MapKey;
  UINT32                 DescriptorVersion;
  EFI_MEMORY_DESCRIPTOR *Buffer;
  UINT8                 *Entry;
  BOOLEAN                Found;

  Size              = 0;
  DescriptorSize    = 0;
  DescriptorVersion = 0;
  Buffer            = NULL;

  Status = gBS->GetMemoryMap (
                  &Size,
                  Buffer,
                  &MapKey,
                  &DescriptorSize,
                  &DescriptorVersion
                  );
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return FALSE;
  }

  Size += 0x2000;
  Buffer = AllocatePool (Size);
  if (Buffer == NULL) {
    return FALSE;
  }

  Status = gBS->GetMemoryMap (
                  &Size,
                  Buffer,
                  &MapKey,
                  &DescriptorSize,
                  &DescriptorVersion
                  );
  if (EFI_ERROR (Status) || DescriptorSize < sizeof (EFI_MEMORY_DESCRIPTOR)) {
    FreePool (Buffer);
    return FALSE;
  }

  Found = FALSE;
  for (Entry = (UINT8 *)Buffer;
       !Found && Entry < (UINT8 *)Buffer + Size;
       Entry += DescriptorSize) {
    EFI_MEMORY_DESCRIPTOR *Descriptor = (EFI_MEMORY_DESCRIPTOR *)Entry;
    EFI_PHYSICAL_ADDRESS   Start;
    EFI_PHYSICAL_ADDRESS   End;

    if ((Descriptor->Type != EfiLoaderCode) &&
        (Descriptor->Type != EfiBootServicesCode)) {
      continue;
    }

    Start = Descriptor->PhysicalStart;
    End   = Start + EFI_PAGES_TO_SIZE (Descriptor->NumberOfPages);
    if (Start < FixedPcdGet64 (PcdSystemMemoryBase)) {
      continue;
    }

    for (EFI_PHYSICAL_ADDRESS Candidate = Start; Candidate < End; Candidate += EFI_PAGE_SIZE) {
      if (IsWinloadMemory (Candidate, End)) {
        Found = TRUE;
        break;
      }
    }
  }

  FreePool (Buffer);
  return Found;
}

//
// Winload Memory
//
extern EFI_PHYSICAL_ADDRESS mWinloadBase;
extern EFI_PHYSICAL_ADDRESS mWinloadEnd;

STATIC
BOOLEAN
KepParseAllocatedMemory (
  IN EFI_PHYSICAL_ADDRESS Base,
  IN UINTN                Pages,
  IN EFI_MEMORY_TYPE      MemoryType)
{
  // Set Default Loader Range Details
  STATIC EFI_PHYSICAL_ADDRESS LoaderBase[MAX_LOADER_RANGES] = {0};
  STATIC EFI_PHYSICAL_ADDRESS LoaderEnd[MAX_LOADER_RANGES]  = {0};
  STATIC UINT8                LoaderCount                   = 0;

  // Ignore allocations outside the platform DRAM range
  if (Base < FixedPcdGet64 (PcdSystemMemoryBase)) {
    DEBUG ((
      EFI_D_WARN,
      "[KEP] Ignoring loader allocation outside DRAM: Base = 0x%lx Pages = 0x%lx\n",
      Base,
      Pages
      ));
    return FALSE;
  }

  // Save Memory Allocation
  if (MemoryType == EfiLoaderCode && LoaderCount < MAX_LOADER_RANGES) {
    LoaderBase[LoaderCount] = Base;
    LoaderEnd[LoaderCount]  = Base + EFI_PAGES_TO_SIZE (Pages);
    LoaderCount++;
  }

  // Go thru Saved Memory Allocations
  for (UINT8 i = 0; i < LoaderCount; i++) {
    // Check for Winload Memory
    if (IsWinloadMemory (LoaderBase[i], LoaderEnd[i])) {
      return TRUE;
    }
  }

  return FALSE;
}

EFI_STATUS
EFIAPI
KepAllocatePagesHook (
  IN     EFI_ALLOCATE_TYPE     Type,
  IN     EFI_MEMORY_TYPE       MemoryType,
  IN     UINTN                 Pages,
  IN OUT EFI_PHYSICAL_ADDRESS *Memory)
{
  EFI_STATUS Status;

  if (Type == AllocateAddress) {
    mAllocateAddressCount++;
    if (KepShouldLogAllocateAddress (*Memory)) {
      DEBUG ((
        EFI_D_WARN,
        "[KEP] AllocateAddress: MemoryType = %d Pages = 0x%lx Address = 0x%lx\n",
        MemoryType,
        Pages,
        *Memory
        ));
    }
  }

  // Allocate Specified Pages
  Status = mOrigAllocatePages (Type, MemoryType, Pages, Memory);
  if (EFI_ERROR (Status)) {
    if (Type == AllocateAddress) {
      mAllocateFailureCount++;
      if (KepShouldLogAllocateFailure (*Memory)) {
        DEBUG ((
          EFI_D_ERROR,
          "[KEP] AllocateAddress failed: Address = 0x%lx Status = %r\n",
          *Memory,
          Status
          ));
      }
    }

    return Status;
  }

  // Parse Allocated Memory
  if (!KepParseAllocatedMemory ((EFI_PHYSICAL_ADDRESS)(*Memory), Pages, MemoryType)) {
    return EFI_SUCCESS;
  }

  KepSetBootStage (L"WinloadLoaded");

  // Restore Original AllocatePages
  gBS->AllocatePages = mOrigAllocatePages;
  gBS->FreePages     = mOrigFreePages;

  // Calculate new CRC32
  gBS->Hdr.CRC32 = 0;
  gBS->CalculateCrc32 (gBS, sizeof (EFI_BOOT_SERVICES), &gBS->Hdr.CRC32);

  // Show Winload .text Memory Range
  DEBUG ((EFI_D_WARN, "[KEP] Winload .text Memory Range = 0x%p - 0x%p\n", mWinloadBase, mWinloadEnd));

  // Unprotect Winload .text Section
  Status = SetWinloadProtection (FALSE);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "[KEP] Failed to Unprotect Winload .text Section! Status = %r\n", Status));
    return EFI_SUCCESS;
  }

  // Apply Platform Specific Patches
  ApplyPlatformErrataPatches (mWinloadBase, mWinloadEnd);

  // Reprotect Winload .text Section
  Status = SetWinloadProtection (TRUE);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "[KEP] Failed to Reprotect Winload .text Section! Status = %r\n", Status));
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
KepFreePagesHook (
  IN EFI_PHYSICAL_ADDRESS Memory,
  IN UINTN                Pages)
{
  mFreePagesCount++;

  if (Memory < FixedPcdGet64 (PcdSystemMemoryBase)) {
    DEBUG ((
      EFI_D_WARN,
      "[KEP] FreePages: Address = 0x%lx Pages = 0x%lx\n",
      Memory,
      Pages
      ));
  }

  return mOrigFreePages (Memory, Pages);
}

EFI_STATUS
EFIAPI
KepStartImageHook (
  IN  EFI_HANDLE ImageHandle,
  OUT UINTN      *ExitDataSize,
  OUT CHAR16     **ExitData OPTIONAL
  )
{
  EFI_STATUS                 Status;
  EFI_LOADED_IMAGE_PROTOCOL *LoadedImage;
  CHAR16                     Stage[64];

  LoadedImage = NULL;
  gBS->HandleProtocol (
         ImageHandle,
         &gEfiLoadedImageProtocolGuid,
         (VOID **)&LoadedImage
         );

  if (LoadedImage != NULL) {
    Print (
      L"[KEP] StartImage entry: base=0x%lx size=0x%lx\n",
      (UINTN)LoadedImage->ImageBase,
      LoadedImage->ImageSize
      );

    // LoadImage allocates the image through the DXE core directly, so the
    // AllocatePages hook may never see winload. Detect it here instead.
    if ((mWinloadBase == 0) &&
        IsWinloadMemory (
          (EFI_PHYSICAL_ADDRESS)(UINTN)LoadedImage->ImageBase,
          (EFI_PHYSICAL_ADDRESS)(UINTN)LoadedImage->ImageBase + LoadedImage->ImageSize
          )) {
      KepSetBootStage (L"WinloadDetected");

      // Apply platform errata patches before winload executes.
      Status = SetWinloadProtection (FALSE);
      if (!EFI_ERROR (Status)) {
        ApplyPlatformErrataPatches (mWinloadBase, mWinloadEnd);
        SetWinloadProtection (TRUE);
        KepSetBootStage (L"WinloadPatched");
      } else {
        KepSetBootStage (L"WinloadUnprotectFailed");
      }
    }
  } else {
    Print (L"[KEP] StartImage entry: image=0x%lx\n", (UINTN)ImageHandle);
  }

  Status = mOrigStartImage (ImageHandle, ExitDataSize, ExitData);
  Print (L"[KEP] StartImage returned: %r\n", Status);

  UnicodeSPrint (Stage, sizeof (Stage), L"StartImageFailed:%r", Status);
  KepSetBootStage (EFI_ERROR (Status) ? Stage : L"StartImageReturned");

  return Status;
}

EFI_STATUS
EFIAPI
KepExitBootServicesHook (
  IN EFI_HANDLE ImageHandle,
  IN UINTN      MapKey)
{
  EFI_STATUS  Status;
  UINT8      *ShellCode;
  UINTN       ShellCodeSize;
  UINTN       NewMapKey;
  CHAR16      Stage[64];

  KepSetBootStage (L"ExitBootServices");
  Print (L"[KEP] ExitBootServices entry: map_key=0x%lx\n", MapKey);
  KepPrintAllocationSummary ();

  // Restore Original EBS
  gBS->ExitBootServices = mOrigExitBootServices;
  gBS->AllocatePages    = mOrigAllocatePages;
  gBS->FreePages        = mOrigFreePages;
  gBS->StartImage       = mOrigStartImage;
  gRT->ResetSystem      = mOrigResetSystem;

  // Calculate new CRC32
  gBS->Hdr.CRC32 = 0;
  gBS->CalculateCrc32 (gBS, sizeof (EFI_BOOT_SERVICES), &gBS->Hdr.CRC32);
  gRT->Hdr.CRC32 = 0;
  gBS->CalculateCrc32 (gRT, sizeof (EFI_RUNTIME_SERVICES), &gRT->Hdr.CRC32);

  // The page allocator hooks are restored, so FAT I/O can no longer recurse.
  mKepCanLogFile = TRUE;
  KepSetBootStage (L"ExitBootServices");

  // Verify Winload Memory Range
  if (mWinloadBase == 0 || mWinloadEnd == 0) {
    KepSetBootStage (L"WinloadScan");
    if (KepFindWinload ()) {
      KepSetBootStage (L"WinloadFoundAtEbs");

      Status = SetWinloadProtection (FALSE);
      if (!EFI_ERROR (Status)) {
        ApplyPlatformErrataPatches (mWinloadBase, mWinloadEnd);
        SetWinloadProtection (TRUE);
        KepSetBootStage (L"WinloadPatchedAtEbs");
      } else {
        KepSetBootStage (L"WinloadUnprotectFailed");
      }
    }
  }

  if (mWinloadBase == 0 || mWinloadEnd == 0) {
    KepSetBootStage (L"EbsNoWinload");
    goto exit;
  }

  // Get Platform Shell Code
  GetPlatformShellCode (&ShellCode, &ShellCodeSize);
  if (ShellCode == NULL || ShellCodeSize == 0) {
    KepSetBootStage (L"EbsNoShellCode");
    goto exit;
  }

  // Unprotect Winload .text Section
  Status = SetWinloadProtection (FALSE);
  if (EFI_ERROR (Status)) {
    KepSetBootStage (L"EbsUnprotectFailed");
    DEBUG ((EFI_D_ERROR, "[KEP] Failed to Unprotect Winload .text Section! Status = %r\n", Status));
    goto exit;
  }

  // Patch Transfer to Kernel
  if (PatchWinloadTransferToKernel (ShellCode, ShellCodeSize)) {
    KepSetBootStage (L"EbsPatched");
  } else {
    KepSetBootStage (L"EbsPatchMissing");
  }

  // Reprotect Winload .text Section
  Status = SetWinloadProtection (TRUE);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "[KEP] Failed to Reprotect Winload .text Section! Status = %r\n", Status));
  }

exit:
  KepSetBootStage (L"EbsReady");

  // Call Original EBS
  Print (L"[KEP] Calling original ExitBootServices\n");

  // Our diagnostics and page attribute changes can invalidate the caller's
  // map key. Refresh it so the first ExitBootServices call succeeds.
  Status = KepRefreshMapKey (&NewMapKey);
  if (!EFI_ERROR (Status)) {
    MapKey = NewMapKey;
  } else {
    Print (L"[KEP] Map key refresh failed: %r\n", Status);
  }

  Status = mOrigExitBootServices (ImageHandle, MapKey);
  mKepCanLogFile = FALSE;
  if (EFI_ERROR (Status)) {
    Print (L"[KEP] ExitBootServices returned: %r\n", Status);
    UnicodeSPrint (Stage, sizeof (Stage), L"EbsFailed:%r", Status);
    KepSetBootStage (Stage);
  }

  return Status;
}

VOID
EFIAPI
KepResetSystemHook (
  IN EFI_RESET_TYPE ResetType,
  IN EFI_STATUS     ResetStatus,
  IN UINTN          DataSize,
  IN VOID           *ResetData OPTIONAL)
{
  switch (ResetType) {
    case EfiResetCold:
      KepSetBootStage (L"ResetSystemCold");
      break;
    case EfiResetWarm:
      KepSetBootStage (L"ResetSystemWarm");
      break;
    case EfiResetShutdown:
      KepSetBootStage (L"ResetSystemShutdown");
      break;
    case EfiResetPlatformSpecific:
      KepSetBootStage (L"ResetSystemPlatformSpecific");
      break;
    default:
      KepSetBootStage (L"ResetSystemUnknown");
      break;
  }

  Print (
    L"[KEP] ResetSystem: type=%u status=%r data_size=0x%lx\n",
    ResetType,
    ResetStatus,
    DataSize
    );
  KepPrintAllocationSummary ();
  gBS->Stall (5 * 1000 * 1000);
  mOrigResetSystem (ResetType, ResetStatus, DataSize, ResetData);
}

VOID
EFIAPI
ReadyToBootHandler (
  IN EFI_EVENT  Event,
  IN VOID      *Context)
{
  // Save Original gBS Functions
  mOrigExitBootServices = gBS->ExitBootServices;
  mOrigAllocatePages    = gBS->AllocatePages;
  mOrigFreePages        = gBS->FreePages;
  mOrigStartImage       = gBS->StartImage;
  mOrigResetSystem      = gRT->ResetSystem;

  // Hook into gBS
  gBS->AllocatePages    = KepAllocatePagesHook;
  gBS->FreePages        = KepFreePagesHook;
  gBS->StartImage       = KepStartImageHook;
  gBS->ExitBootServices = KepExitBootServicesHook;
  gRT->ResetSystem      = KepResetSystemHook;

  // Calculate new CRC32
  gBS->Hdr.CRC32 = 0;
  gBS->CalculateCrc32 (gBS, sizeof (EFI_BOOT_SERVICES), &gBS->Hdr.CRC32);
  gRT->Hdr.CRC32 = 0;
  gBS->CalculateCrc32 (gRT, sizeof (EFI_RUNTIME_SERVICES), &gRT->Hdr.CRC32);

  KepSetBootStage (L"HooksInstalled");

  // Close Event
  gBS->CloseEvent (Event);
}

EFI_STATUS
EFIAPI
KernelErrataPatcherLibConstructor (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS Status;
  EFI_EVENT  ReadyToBootEvent;

  // Create Ready To Boot Event
  Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, ReadyToBootHandler, NULL, &gEfiEventReadyToBootGuid, &ReadyToBootEvent);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "%a: Failed to Create Ready To Boot Event! Status = %r\n", __FUNCTION__, Status));
    return EFI_SUCCESS;
  }

  // Locate Memory Attribute Protocol
  return LocateMemoryAttributeProtocol ();
}
