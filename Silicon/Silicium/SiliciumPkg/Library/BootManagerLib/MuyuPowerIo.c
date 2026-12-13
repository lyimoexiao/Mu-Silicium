#include <PiDxe.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/MuBootLog.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "MuyuPowerInternal.h"

#define POWER_SPMI       0x0C400000U
#define POWER_OBSERVER   (POWER_SPMI + 0x40000U)
#define POWER_WLAN_EN    0x0F123000U
#define POWER_WLAN_SW    0x0F122000U
#define POWER_GPIO_INPUT 1U
#define POWER_GPIO_HIGH  (BIT9 | (7U << 6) | 3U)

STATIC UINT32 mLimit;
enum { PowerSdam = PowerRfClock + 1 };
STATIC UINT32 mApid[PowerSdam + 1];
STATIC UINT32 mFault;
STATIC BOOLEAN mLatch;
STATIC BOOLEAN mOutput;

STATIC
BOOLEAN
Window (UINTN Base, UINTN Length, BOOLEAN Write)
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Space;
  UINT64 Forbidden = EFI_MEMORY_RP | (Write ? (EFI_MEMORY_RO | EFI_MEMORY_WP) : 0);
  return (gDS != NULL) && (gDS->GetMemorySpaceDescriptor != NULL) &&
         (gDS->GetMemorySpaceDescriptor (Base, &Space) == EFI_SUCCESS) &&
         (Space.GcdMemoryType == EfiGcdMemoryTypeMemoryMappedIo) &&
         (Space.BaseAddress <= Base) && (Space.Length >= Length) &&
         (Space.Length - 1 <= MAX_UINT64 - Space.BaseAddress) &&
         (Base - Space.BaseAddress <= Space.Length - Length) &&
         (Space.ImageHandle == NULL) && (Space.DeviceHandle == NULL) &&
         ((Space.Capabilities & EFI_MEMORY_UC) != 0) &&
         ((Space.Attributes & (EFI_CACHE_ATTRIBUTE_MASK | Forbidden)) == EFI_MEMORY_UC);
}

EFI_STATUS
PowerPause (UINTN Microseconds)
{
  if ((gBS == NULL) || (gBS->Stall == NULL)) {
    return EFI_UNSUPPORTED;
  }
  EFI_STATUS Status = gBS->Stall (Microseconds);
  return ((Status == EFI_SUCCESS) || EFI_ERROR (Status)) ? Status : EFI_DEVICE_ERROR;
}

STATIC
UINT32
Peripheral (UINTN Index)
{
  if (Index == PowerRfClock) {
    return 0x054;
  }
  return (Index == PowerSdam) ? 0x070 : mPowerRails[Index].Ppid;
}

STATIC
UINT32
Mapped (UINT32 Apid)
{
  return (MmioRead32 (POWER_SPMI + 0x2000 + Apid * 4) >> 8) & 0xFFF;
}

EFI_STATUS
PowerOpen (VOID)
{
  if ((FixedPcdGet32 (PcdUsbSpmiArbiterBase) != POWER_SPMI) ||
      (gBS == NULL) || (gBS->Stall == NULL) ||
      !Window (POWER_SPMI, 8, FALSE) || ((MmioRead32 (POWER_SPMI) >> 28) != 7)) {
    return EFI_UNSUPPORTED;
  }
  mLimit = MmioRead32 (POWER_SPMI + 4) & 0x7FF;
  if ((mLimit == 0) || (mLimit > 896) || !Window (POWER_SPMI + 0x2000, mLimit * 4, FALSE)) {
    return EFI_COMPROMISED_DATA;
  }
  for (UINTN Index = 0; Index <= PowerSdam; Index++) {
    mApid[Index] = mLimit;
  }
  for (UINT32 Apid = 0; Apid < mLimit; Apid++) {
    UINT32 Ppid = Mapped (Apid);
    for (UINTN Index = 0; Index <= PowerSdam; Index++) {
      if (Ppid == Peripheral (Index)) {
        mApid[Index] = (mApid[Index] == mLimit) ? Apid : MAX_UINT32;
      }
    }
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
Observe (UINTN Index, UINT8 Offset, UINT16 *Value)
{
  UINT32 Apid = mApid[Index];
  UINTN Channel = POWER_OBSERVER + (UINTN)Apid * 0x20;
  BOOLEAN Pair = (Offset == 0) || (Offset == 4) || (Offset == 0x40) || (Offset == 0x42);
  UINT32 Mask = Pair ? 0xFFFF : 0xFF;
  if ((mFault & (1U << Index)) != 0) {
    return EFI_DEVICE_ERROR;
  }
  if ((Apid >= mLimit) || !Window (Channel, 0x1C, TRUE) ||
      ((MmioRead32 (POWER_SPMI + 4) & 0x7FF) != mLimit) || (Mapped (Apid) != Peripheral (Index))) {
    return EFI_NO_MAPPING;
  }
  MmioWrite32 (Channel, BIT27 | ((UINT32)Offset << 4) | (Pair ? BIT0 : 0));
  for (UINTN Attempt = 0; Attempt < 100; Attempt++) {
    UINT32 State = MmioRead32 (Channel + 8) & 15;
    if (State == BIT0) {
      UINT32 Result = MmioRead32 (Channel + 0x18) & Mask;
      if (((Result == Mask) && (Index != PowerSdam)) || (Mapped (Apid) != Peripheral (Index))) {
        return EFI_COMPROMISED_DATA;
      }
      *Value = (UINT16)Result;
      return EFI_SUCCESS;
    }
    if ((State != 0) || (PowerPause (1) != EFI_SUCCESS)) {
      mFault |= 1U << Index;
      return EFI_DEVICE_ERROR;
    }
  }
  mFault |= 1U << Index;
  return EFI_TIMEOUT;
}

EFI_STATUS
PowerSelectors (UINT16 *S3E, UINT16 *S1B)
{
  if ((S3E == NULL) || (S1B == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  EFI_STATUS Status = Observe (PowerSdam, 0xAC, S3E);
  return (Status == EFI_SUCCESS) ? Observe (PowerSdam, 0xAE, S1B) : Status;
}

EFI_STATUS
PowerReference (BOOLEAN Log)
{
  EFI_STATUS Route = PowerClockRoute ();
  EFI_STATUS Status = EFI_SUCCESS;
  UINT16 Samples[2][4] = { { 0 } };
  CHAR16 Message[168];
  for (UINTN Pass = 0; Pass < 2; Pass++) {
    Status = Observe (PowerRfClock, 4, &Samples[Pass][0]);
    if (Status != EFI_SUCCESS) {
      break;
    }
    if (Samples[Pass][0] != 0x0906) {
      Status = EFI_UNSUPPORTED;
      break;
    }
    Status = Observe (PowerRfClock, 8, &Samples[Pass][1]);
    if (Status == EFI_SUCCESS) {
      Status = Observe (PowerRfClock, 0x46, &Samples[Pass][2]);
    }
    if (Status == EFI_SUCCESS) {
      Status = Observe (PowerRfClock, 8, &Samples[Pass][3]);
    }
    if (Status != EFI_SUCCESS) {
      break;
    }
  }
  if (Status == EFI_SUCCESS) {
    if ((Samples[0][1] != Samples[0][3]) ||
        (CompareMem (Samples[0], Samples[1], sizeof (Samples[0])) != 0)) {
      Status = EFI_MEDIA_CHANGED;
    } else if ((Samples[0][1] & BIT7) == 0) {
      Status = EFI_NOT_READY;
    } else {
      Status = Route;
    }
  }
  if (Log || (Status != EFI_SUCCESS)) {
    UnicodeSPrint (Message, sizeof (Message),
                   L"Power RF1 PPID=54 APID=%x Id=%x S=%x/%x,%x/%x En=%x/%x Route=%r %r",
                   mApid[PowerRfClock], Samples[0][0], Samples[0][1], Samples[0][3], Samples[1][1],
                   Samples[1][3], Samples[0][2], Samples[1][2], Route, Status);
    MuBootLogWrite (Message);
  }
  return Status;
}

EFI_STATUS
PowerRead (UINTN Index, POWER_READING *Reading)
{
  EFI_STATUS Status;
  if ((Index >= PowerCount) || (Reading == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  ZeroMem (Reading, sizeof (*Reading));
  Status = Observe (Index, 4, &Reading->Identity);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  if (Reading->Identity != mPowerRails[Index].Identity) {
    return EFI_UNSUPPORTED;
  }
  Status = Observe (Index, 0, &Reading->Revision);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  UINT32 Major = Reading->Revision >> 8;
  UINT32 Minor = Reading->Revision & 0xFF;
  UINT32 MaxVersion = (Index <= PowerS3B) ? 0x20 : ((Index == PowerS3E) ? 0x60 : 0x42);
  if ((Minor > 15) || ((Major * 16 + Minor) > MaxVersion)) {
    return EFI_UNSUPPORTED;
  }
  Status = Observe (Index, 8, &Reading->Before);
  if (Status == EFI_SUCCESS) {
    Status = Observe (Index, 0x40, &Reading->Programmed);
  }
  if ((Status == EFI_SUCCESS) && ((Reading->Before & BIT7) != 0)) {
    Status = Observe (Index, 0x42, &Reading->Running);
  }
  if (Status == EFI_SUCCESS) {
    Status = Observe (Index, 0x45, &Reading->Mode);
  }
  if (Status == EFI_SUCCESS) {
    Status = Observe (Index, 0x46, &Reading->Enable);
  }
  if (Status == EFI_SUCCESS) {
    Status = Observe (Index, 8, &Reading->After);
  }
  return Status;
}

#define PDC_RF      0x0B300000U
#define PDC_BB      0x0B310000U
#define PDC_GLOBAL  0x0B5E2300U
#define PDC_GTCS    0x0B5F6800U
#define PDC_STRIDE  0xC8U
#define PDC_SLOT    0x10U
#define PDC_ENABLE  0x5500U
#define PDC_CONTROL 0x4500U
#define PDC_HEADER  (PDC_GTCS + 12U)
#define PDC_GTCS_SIZE 0x800U

typedef struct {
  UINT8 Index;
  UINT8 Offset;
  UINT16 Data;
} POWER_TCS;

STATIC CONST POWER_TCS mCommands[10][5] = {
  { {PowerWlan,0,0}, {PowerRfClock,4,0}, {PowerS2B,0,1256}, {PowerS3B,0,616}, {PowerS1B,0,1824} },
  { {PowerL7B,8,7}, {PowerL4E,8,4}, {PowerL18B,8,4}, {PowerL5B,8,3}, {PowerS2B,8,3} },
  { {PowerS3E,4,0}, {PowerS3B,8,3}, {PowerS1B,8,3}, {PowerBob,8,2}, {PowerS3E,8,3} },
  { {PowerS3E,0,420}, {PowerS3B,0,616} },
  { {PowerS3E,8,3}, {PowerS3B,8,3} },
  { {PowerS3E,8,3}, {PowerS3B,8,7} },
  { {PowerS3E,0,940}, {PowerS3B,0,976} },
  { {PowerWlan,0,1}, {PowerRfClock,4,1}, {PowerS1B,8,7}, {PowerS3B,8,7}, {PowerS2B,8,7} },
  { {PowerS3B,0,976}, {PowerS1B,0,1864}, {PowerS2B,0,1316}, {PowerBob,8,6}, {PowerS3E,8,3} },
  { {PowerL7B,8,7}, {PowerL4E,8,7}, {PowerL5B,8,7}, {PowerS3E,4,1}, {PowerL18B,8,7} }
};

STATIC CONST UINT8 mRfMask[] = { 0x1E, 0x1B, 0x16, 0, 0, 0, 2, 0x1E, 0x17, 7 };
STATIC CONST UINT8 mBbMask[] = { 0, 0, 0x10, 3, 3, 3, 3, 0, 0x10, 0 };
STATIC_ASSERT (ARRAY_SIZE (mCommands) == ARRAY_SIZE (mRfMask), "RF TCS count");
STATIC_ASSERT (ARRAY_SIZE (mCommands) == ARRAY_SIZE (mBbMask), "BB TCS count");
STATIC_ASSERT (12U + ARRAY_SIZE (mCommands[0]) * PDC_SLOT <= PDC_STRIDE, "GTCS row size");
STATIC_ASSERT (ARRAY_SIZE (mCommands) * PDC_STRIDE <= PDC_GTCS_SIZE, "GTCS window size");

STATIC
BOOLEAN
EnabledSlot (UINT32 Row, UINT32 Slot)
{
  return (Row < ARRAY_SIZE (mCommands)) && (Slot < ARRAY_SIZE (mCommands[0])) &&
         (((mRfMask[Row] | mBbMask[Row]) & (1U << Slot)) != 0);
}

BOOLEAN
PowerPdcAddress (IN UINT32 Address)
{
  if (((Address & 3U) != 0) || (Address < PDC_RF + PDC_CONTROL) ||
      (Address >= PDC_GTCS + PDC_GTCS_SIZE)) {
    return FALSE;
  }
  if ((Address == PDC_GLOBAL) || (Address == PDC_RF + PDC_CONTROL) ||
      (Address == PDC_BB + PDC_CONTROL)) {
    return TRUE;
  }
  for (UINT32 Row = 0; Row < ARRAY_SIZE (mCommands); Row++) {
    UINT32 Offset = PDC_ENABLE + Row * PDC_STRIDE;
    if ((Address == PDC_RF + Offset) || (Address == PDC_BB + Offset)) {
      return TRUE;
    }
  }
  if (Address < PDC_HEADER) {
    return FALSE;
  }
  UINT32 Relative = Address - PDC_HEADER;
  UINT32 Within = Relative % PDC_STRIDE;
  return ((Within % PDC_SLOT) <= 8U) && EnabledSlot (Relative / PDC_STRIDE, Within / PDC_SLOT);
}

STATIC
EFI_STATUS
Expect (MUYU_POWER_READ32 Read, VOID *Context, UINT32 Address, UINT32 Mask, UINT32 Expected)
{
  UINT32 Value = MAX_UINT32;
  if (!PowerPdcAddress (Address)) {
    return EFI_ACCESS_DENIED;
  }
  EFI_STATUS Status = Read (Context, Address, &Value);
  if ((Status == EFI_SUCCESS) && (Value != MAX_UINT32) && ((Value & Mask) == Expected)) {
    return EFI_SUCCESS;
  }
  CHAR16 Message[148];
  UnicodeSPrint (Message, sizeof (Message), L"Power PDC Addr=%x Read=%r Raw=%x Mask=%x Expected=%x",
                 Address, Status, Value, Mask, Expected);
  MuBootLogWrite (Message);
  return EFI_ERROR (Status) ? Status : (Status == EFI_SUCCESS ? EFI_NOT_READY : EFI_DEVICE_ERROR);
}

EFI_STATUS
PowerPdc (MUYU_POWER_READ32 ReadProtected32, VOID *Context, BOOLEAN Log)
{
  EFI_STATUS Status = EFI_SUCCESS;
  CHAR16 Message[112];
  UINTN DomainSize = PDC_ENABLE - PDC_CONTROL + (ARRAY_SIZE (mCommands) - 1) * PDC_STRIDE + sizeof (UINT32);
  UINT32 Mapped = (Window (PDC_RF + PDC_CONTROL, DomainSize, FALSE) ? BIT0 : 0) |
                  (Window (PDC_BB + PDC_CONTROL, DomainSize, FALSE) ? BIT1 : 0) |
                  (Window (PDC_GLOBAL, 4, FALSE) ? BIT2 : 0) |
                  (Window (PDC_GTCS, PDC_GTCS_SIZE, FALSE) ? BIT3 : 0);
  if ((ReadProtected32 == NULL) || (Mapped != 15)) {
    Status = (Mapped != 15) ? EFI_NO_MAPPING : EFI_UNSUPPORTED;
  }
  for (UINT32 Pass = 0; (Status == EFI_SUCCESS) && (Pass < 2); Pass++) {
    Status = Expect (ReadProtected32, Context, PDC_GLOBAL, BIT10 | BIT11 | BIT13, 0);
    for (UINT32 Domain = 0; (Status == EFI_SUCCESS) && (Domain < 2); Domain++) {
      UINT32 Base = Domain == 0 ? PDC_RF : PDC_BB;
      Status = Expect (ReadProtected32, Context, Base + PDC_CONTROL, BIT8 | BIT0, BIT8 | BIT0);
    }
    for (UINT32 Row = 0; (Status == EFI_SUCCESS) && (Row < ARRAY_SIZE (mCommands)); Row++) {
      UINT32 Offset = Row * PDC_STRIDE;
      Status = Expect (ReadProtected32, Context, PDC_RF + PDC_ENABLE + Offset, 31, mRfMask[Row]);
      if (Status == EFI_SUCCESS) {
        Status = Expect (ReadProtected32, Context, PDC_BB + PDC_ENABLE + Offset, 31, mBbMask[Row]);
      }
      for (UINT32 Slot = 0; (Status == EFI_SUCCESS) && (Slot < ARRAY_SIZE (mCommands[0])); Slot++) {
        if (!EnabledSlot (Row, Slot)) {
          continue;
        }
        CONST POWER_TCS *Command = &mCommands[Row][Slot];
        UINT32 Address = PowerAddress (Command->Index);
        if (Address == 0) {
          return EFI_NOT_FOUND;
        }
        UINT32 Header = PDC_HEADER + Offset + Slot * PDC_SLOT;
        Status = Expect (ReadProtected32, Context, Header, MAX_UINT32, Row < 5 ? 0x10000 : 0x10100);
        if (Status == EFI_SUCCESS) {
          Status = Expect (ReadProtected32, Context, Header + 4, 0x7FFFC, Address + Command->Offset);
        }
        if (Status == EFI_SUCCESS) {
          Status = Expect (ReadProtected32, Context, Header + 8, MAX_UINT32, Command->Data);
        }
      }
    }
  }
  if (Log || (Status != EFI_SUCCESS)) {
    UnicodeSPrint (Message, sizeof (Message), L"Power PDC GCD=%x ProtectedRead=%u Verify=%r",
                   Mapped, ReadProtected32 != NULL, Status);
    MuBootLogWrite (Message);
  }
  return Status;
}

STATIC
BOOLEAN
PinsMapped (VOID)
{
  return Window (POWER_WLAN_EN, 8, TRUE) && Window (POWER_WLAN_SW, 8, FALSE);
}

EFI_STATUS
PowerPinIdle (VOID)
{
  if (mLatch || mOutput || !PinsMapped () ||
      (MmioRead32 (POWER_WLAN_SW) != POWER_GPIO_INPUT) ||
      (MmioRead32 (POWER_WLAN_SW + 4) != 0) ||
      (MmioRead32 (POWER_WLAN_EN) != POWER_GPIO_INPUT) ||
      (MmioRead32 (POWER_WLAN_EN + 4) != 0) ||
      (MmioRead32 (POWER_WLAN_EN) != POWER_GPIO_INPUT)) {
    return EFI_ACCESS_DENIED;
  }
  return EFI_SUCCESS;
}

EFI_STATUS
PowerPinAssert (VOID)
{
  EFI_STATUS Status = PowerPinIdle ();
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  mLatch = TRUE;
  MmioWrite32 (POWER_WLAN_EN + 4, BIT1);
  if ((MmioRead32 (POWER_WLAN_EN + 4) != BIT1) ||
      (MmioRead32 (POWER_WLAN_EN) != POWER_GPIO_INPUT)) {
    return EFI_DEVICE_ERROR;
  }
  MmioWrite32 (POWER_WLAN_EN, POWER_GPIO_HIGH);
  mOutput = MmioRead32 (POWER_WLAN_EN) == POWER_GPIO_HIGH;
  return mOutput ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

EFI_STATUS
PowerPinReady (VOID)
{
  if (!mOutput || !PinsMapped () || (MmioRead32 (POWER_WLAN_EN) != POWER_GPIO_HIGH) ||
      (MmioRead32 (POWER_WLAN_EN + 4) != (BIT0 | BIT1)) ||
      (MmioRead32 (POWER_WLAN_SW) != POWER_GPIO_INPUT)) {
    return EFI_DEVICE_ERROR;
  }
  return (MmioRead32 (POWER_WLAN_SW + 4) == BIT0) ? EFI_SUCCESS : EFI_NOT_READY;
}

EFI_STATUS
PowerPinRelease (VOID)
{
  UINT32 Config;
  UINT32 Data;

  if (!mLatch && !mOutput) {
    return EFI_SUCCESS;
  }
  if (!PinsMapped ()) {
    return EFI_NO_MAPPING;
  }
  Config = MmioRead32 (POWER_WLAN_EN);
  Data = MmioRead32 (POWER_WLAN_EN + 4);
  if ((Config != (mOutput ? POWER_GPIO_HIGH : POWER_GPIO_INPUT)) ||
      (Data > (BIT0 | BIT1)) || (mOutput && ((Data & BIT1) == 0)) ||
      (MmioRead32 (POWER_WLAN_EN) != Config)) {
    return EFI_ACCESS_DENIED;
  }
  if ((Data & BIT1) != 0) {
    MmioWrite32 (POWER_WLAN_EN + 4, 0);
  }
  if (((MmioRead32 (POWER_WLAN_EN + 4) & BIT1) != 0) || (MmioRead32 (POWER_WLAN_EN) != Config)) {
    return EFI_DEVICE_ERROR;
  }
  if (Config == POWER_GPIO_HIGH) {
    MmioWrite32 (POWER_WLAN_EN, POWER_GPIO_INPUT);
  }
  if ((MmioRead32 (POWER_WLAN_EN) != POWER_GPIO_INPUT) || (MmioRead32 (POWER_WLAN_EN + 4) != 0)) {
    return EFI_DEVICE_ERROR;
  }
  mLatch = FALSE;
  mOutput = FALSE;
  return EFI_SUCCESS;
}
