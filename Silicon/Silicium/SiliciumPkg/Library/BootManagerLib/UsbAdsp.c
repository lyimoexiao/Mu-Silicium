#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MuBootLog.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>
#include <Protocol/SimpleFileSystem.h>

#include "BootManager.h"

#define PIL_INFO_BYTES  200
#define PIL_ENTRY_SIZE  20
#define ADSP_BASE       0x9D400000U
#define ADSP_DTB_BASE   0xA1900000U
#define ADSP_DTB_END    0xA1980000U

typedef struct {
  UINT64  Revision;
  UINT32  Type;
  CHAR16  Name[32];
  CHAR16  Partition[32];
  EFI_GUID RootGuid;
  EFI_GUID PartitionGuid;
  CHAR16  ImagePath[32];
  UINT32  Subsystem;
  UINT64  MemoryStart;
  UINT64  MemorySize;
  UINT8   ImageLoadInfo;
  UINT8   Reserved;
  UINT8   OverrideElfAddr;
  UINT8   Padding;
  EFI_GUID ProxyGuid;
  UINT8   Backup[0x174 - 0x114];
  CHAR16  PreImage[32];
  UINT8   Remaining[0x238 - 0x1B4];
} MU_PIL_CONFIG;

STATIC_ASSERT (sizeof (MU_PIL_CONFIG) == 0x238, "Unexpected PIL config size");
STATIC_ASSERT (OFFSET_OF (MU_PIL_CONFIG, Partition) == 0x4C, "Unexpected PIL partition offset");
STATIC_ASSERT (OFFSET_OF (MU_PIL_CONFIG, MemoryStart) == 0xF0, "Unexpected PIL memory offset");
STATIC_ASSERT (OFFSET_OF (MU_PIL_CONFIG, ProxyGuid) == 0x104, "Unexpected PIL proxy offset");
STATIC_ASSERT (OFFSET_OF (MU_PIL_CONFIG, PreImage) == 0x174, "Unexpected PIL dependency offset");

typedef struct {
  UINT64     Revision;
  EFI_STATUS (EFIAPI *ProcessImage)(CHAR16 *Name);
  VOID       *Reserved[4];
  EFI_STATUS (EFIAPI *GetConfig)(CHAR16 *Name, MU_PIL_CONFIG *Config);
} MU_PIL;

STATIC EFI_GUID mPilGuid = { 0x1f4f1da3, 0x4d8d, 0x4894, { 0xba, 0x2a, 0x13, 0xd3, 0x20, 0x7f, 0x97, 0x39 } };
STATIC EFI_GUID mAdspProxyGuid = { 0x36fe27e1, 0x33e9, 0x45ad, { 0x98, 0xda, 0xc8, 0x84, 0x38, 0xca, 0x88, 0x16 } };
STATIC EFI_GUID mPartitionRecordGuid = { 0xfe2555be, 0xd716, 0x4686, { 0xb9, 0xd0, 0x79, 0xdb, 0x59, 0x21, 0xb7, 0x0d } };
STATIC CONST CHAR16 mModemName[] = L"modem_a";
STATIC EFI_PARTITION_ENTRY mModemRecord;

STATIC
EFI_STATUS
CheckPilMemory (
  IN UINTN Info
  )
{
  for (UINTN Offset = 0; Offset < PIL_INFO_BYTES; Offset += PIL_ENTRY_SIZE) {
    UINT32 Base = MmioRead32 (Info + Offset + 8);
    UINT32 High = MmioRead32 (Info + Offset + 12);
    UINT32 Size = MmioRead32 (Info + Offset + 16);

    if ((Base == MAX_UINT32) && (High == MAX_UINT32) && (Size == MAX_UINT32)) {
      return EFI_DEVICE_ERROR;
    }
    if ((High == 0) && (Size != 0) && (Base < ADSP_DTB_END) && ((UINT64)Base + Size > ADSP_BASE)) {
      return EFI_ALREADY_STARTED;
    }
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
CheckPilConfig (
  IN MU_PIL *Pil,
  IN BOOLEAN Dtb
  )
{
  CHAR16        *Name = Dtb ? L"full_adsp_dtb" : L"full_adsp";
  MU_PIL_CONFIG Config = { 0 };
  EFI_STATUS    Status = Pil->GetConfig (Name, &Config);

  if (Status != EFI_SUCCESS) {
    return EFI_NOT_FOUND;
  }
  if ((Config.Revision != 5) || (Config.Type != 2) ||
      (StrnCmp (Config.Name, Name, ARRAY_SIZE (Config.Name)) != 0) ||
      (StrnCmp (Config.Partition, mModemName, ARRAY_SIZE (Config.Partition)) != 0) ||
      !IsZeroGuid (&Config.PartitionGuid) || !IsZeroGuid (&Config.RootGuid)) {
    return EFI_COMPROMISED_DATA;
  }
  if ((Config.Subsystem != (Dtb ? 36U : 1U)) ||
      (Config.MemoryStart != (Dtb ? ADSP_DTB_BASE : ADSP_BASE)) ||
      (Config.MemorySize != (Dtb ? 0x80000U : 0x4500000U)) ||
      (Config.ImageLoadInfo != 1) || (Config.OverrideElfAddr != 1) ||
      (StrnCmp (Config.ImagePath, Dtb ? L"\\image\\adsp_dtb" : L"\\image\\adsp", ARRAY_SIZE (Config.ImagePath)) != 0) ||
      (StrnCmp (Config.PreImage, Dtb ? L"" : L"FULL_ADSP_DTB", ARRAY_SIZE (Config.PreImage)) != 0) ||
      (Dtb ? !IsZeroGuid (&Config.ProxyGuid) : !CompareGuid (&Config.ProxyGuid, &mAdspProxyGuid))) {
    MuBootLogWrite (L"ADSP image policy mismatch");
    return EFI_COMPROMISED_DATA;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
CheckAdspFiles (
  IN EFI_HANDLE Handle
  )
{
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs;
  EFI_FILE_PROTOCOL               *Root;
  EFI_FILE_PROTOCOL               *File;
  EFI_STATUS                      Status;
  CHAR16                          *Names[] = { L"\\image\\adsp_dtb.mdt", L"\\image\\adsp.mdt" };

  Status = gBS->HandleProtocol (Handle, &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = Fs->OpenVolume (Fs, &Root);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  for (UINTN Index = 0; Index < ARRAY_SIZE (Names); Index++) {
    UINT8 Header[6];
    UINTN Size = sizeof (Header);

    Status = Root->Open (Root, &File, Names[Index], EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR (Status)) {
      break;
    }
    Status = File->Read (File, &Size, Header);
    File->Close (File);
    if (EFI_ERROR (Status) || (Size != sizeof (Header)) || (CompareMem (Header, "\x7f" "ELF\x01\x01", Size) != 0)) {
      Status = EFI_LOAD_ERROR;
      break;
    }
  }
  Root->Close (Root);
  return Status;
}

STATIC
EFI_STATUS
FindModemVolume (
  OUT EFI_HANDLE *Handle
  )
{
  EFI_HANDLE                  *Handles;
  EFI_PARTITION_INFO_PROTOCOL *Info;
  EFI_BLOCK_IO_PROTOCOL       *Block;
  UINTN                       Count;
  EFI_STATUS                  Status;

  *Handle = NULL;
  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiPartitionInfoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = EFI_NOT_FOUND;
  for (UINTN Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiPartitionInfoProtocolGuid, (VOID **)&Info)) ||
        (Info->Type != PARTITION_TYPE_GPT) ||
        (CompareMem (Info->Info.Gpt.PartitionName, mModemName, sizeof (mModemName)) != 0)) {
      continue;
    }
    if (*Handle != NULL) {
      Status = EFI_NO_MAPPING;
      break;
    }
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&Block)) ||
        (Block->Media == NULL) || !Block->Media->MediaPresent || Block->Media->RemovableMedia ||
        !Block->Media->LogicalPartition) {
      Status = EFI_UNSUPPORTED;
      break;
    }
    *Handle = Handles[Index];
    CopyMem (&mModemRecord, &Info->Info.Gpt, sizeof (mModemRecord));
    Status = EFI_SUCCESS;
  }
  FreePool (Handles);
  return Status;
}

EFI_STATUS
StartUsbAdsp (
  VOID
  )
{
  UINTN               Info = FixedPcdGet32 (PcdUsbAdspPilInfo);
  MU_PIL              *Pil;
  VOID                *Proxy;
  EFI_HANDLE          Volume;
  EFI_PARTITION_ENTRY *Record;
  EFI_STATUS          Status;
  BOOLEAN             Installed = FALSE;

  if ((Info == 0) || !UsbAdspPowerSafe ()) {
    return EFI_NOT_READY;
  }
  Status = CheckPilMemory (Info);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  Status = gBS->LocateProtocol (&mPilGuid, NULL, (VOID **)&Pil);
  if (EFI_ERROR (Status) || (Pil == NULL) || (Pil->Revision != 0x10005) ||
      (Pil->ProcessImage == NULL) || (Pil->GetConfig == NULL)) {
    return EFI_UNSUPPORTED;
  }
  if (EFI_ERROR (gBS->LocateProtocol (&mAdspProxyGuid, NULL, &Proxy))) {
    MuBootLogWrite (L"ADSP proxy unavailable");
    return EFI_NOT_READY;
  }
  Status = CheckPilConfig (Pil, TRUE);
  if (EFI_ERROR (Status)) {
    MuBootLogWrite (L"ADSP DTB config mismatch");
    return Status;
  }
  Status = CheckPilConfig (Pil, FALSE);
  if (EFI_ERROR (Status)) {
    MuBootLogWrite (L"ADSP config mismatch");
    return Status;
  }
  Status = FindModemVolume (&Volume);
  if (EFI_ERROR (Status)) {
    MuBootLogWrite (L"ADSP modem_a unavailable");
    return Status;
  }
  Status = CheckAdspFiles (Volume);
  if (EFI_ERROR (Status)) {
    MuBootLogWrite (L"ADSP metadata unavailable");
    return Status;
  }
  Status = gBS->HandleProtocol (Volume, &mPartitionRecordGuid, (VOID **)&Record);
  if (Status == EFI_UNSUPPORTED) {
    Status = gBS->InstallProtocolInterface (&Volume, &mPartitionRecordGuid, EFI_NATIVE_INTERFACE, &mModemRecord);
    Installed = !EFI_ERROR (Status);
  } else if (!EFI_ERROR (Status) && ((Record == NULL) || (CompareMem (Record, &mModemRecord, sizeof (*Record)) != 0))) {
    return EFI_COMPROMISED_DATA;
  }
  if (EFI_ERROR (Status)) {
    return Status;
  }
  MuBootLogWrite (L"ADSP loading FULL_ADSP from modem_a");
  Status = CheckPilMemory (Info);
  if (!EFI_ERROR (Status)) {
    Status = UsbAdspPowerSafe () ? Pil->ProcessImage (L"full_adsp") : EFI_NOT_READY;
  }
  if (Installed && EFI_ERROR (gBS->UninstallProtocolInterface (Volume, &mPartitionRecordGuid, &mModemRecord))) {
    MuBootLogWrite (L"ADSP partition record still in use");
  }
  return Status;
}
