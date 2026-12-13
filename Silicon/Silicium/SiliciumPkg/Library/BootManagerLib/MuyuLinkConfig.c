#include "MuyuLinkInternal.h"

#define LINK_CFG_BUS_SIZE      0x00100000U
#define LINK_CFG_DEVICE_SHIFT  15
#define LINK_CFG_FUNCTION_SHIFT 12
#define LINK_ATU_CFG_SHIFT     BIT28

STATIC CONST UINT32 mCfg0[] = {
  4, BIT31 | LINK_ATU_CFG_SHIFT, LINK_CFG, 0,
  LINK_CFG + (2 * LINK_CFG_BUS_SIZE) - 1, 0, 0
};

STATIC
UINT32
ConfigAddress (
  UINT8  Bus,
  UINT8  Device,
  UINT8  Function,
  UINT16 Offset
  )
{
  return LINK_CFG +
         ((UINT32)Bus * LINK_CFG_BUS_SIZE) +
         ((UINT32)Device << LINK_CFG_DEVICE_SHIFT) +
         ((UINT32)Function << LINK_CFG_FUNCTION_SHIFT) +
         (Offset & ~3U);
}

STATIC
EFI_STATUS
CheckLink (
  MUYU_LINK *Link
  )
{
  UINT32 Value;

  LINK_REQUIRE (MuyuLinkRead (Link, LINK_PARF + 0x1B0, &Value));
  if ((Value & BIT8) == 0) {
    return EFI_NOT_READY;
  }
  LINK_REQUIRE (MuyuLinkRead (Link, LINK_ELBI, &Link->Elbi));
  if ((Link->Elbi & BIT10) == 0) {
    return EFI_NOT_READY;
  }
  LINK_REQUIRE (MuyuLinkRead (Link, LINK_DBI + 0x80, &Link->LinkStatus));
  if (((Link->LinkStatus & (BIT29 | BIT27)) != BIT29) ||
      ((Link->LinkStatus & 0x03FF0000) != Link->Negotiated)) {
    return EFI_MEDIA_CHANGED;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
CompareWindow (
  MUYU_LINK    *Link,
  CONST UINT32 *Expected
  )
{
  UINT32 Value;

  LINK_REQUIRE (MuyuLinkRead (Link, LINK_DBI + 0x18, &Value));
  if (Value != (Link->SavedBuses | 0x010100)) {
    Link->Uncertain = TRUE;
    return EFI_ACCESS_DENIED;
  }
  for (UINTN Index = 0; Index < ARRAY_SIZE (mCfg0); Index++) {
    LINK_REQUIRE (MuyuLinkRead (Link, LINK_ATU + 4 * Index, &Value));
    if (Value != Expected[Index]) {
      Link->Uncertain = TRUE;
      return EFI_ACCESS_DENIED;
    }
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ProgramWindow (
  MUYU_LINK    *Link,
  CONST UINT32 *Window
  )
{
  LINK_REQUIRE (MuyuLinkWrite (Link, LINK_ATU + 4, 0, MAX_UINT32));
  for (UINTN Index = 0; Index < ARRAY_SIZE (mCfg0); Index++) {
    if (Index != 1) {
      LINK_REQUIRE (MuyuLinkWrite (Link, LINK_ATU + 4 * Index, Window[Index], MAX_UINT32));
    }
  }
  return MuyuLinkWrite (Link, LINK_ATU + 4, Window[1], MAX_UINT32);
}

STATIC
EFI_STATUS
PrepareConfig (
  MUYU_LINK *Link
  )
{
  UINT32 Value;

  STATIC_ASSERT (ARRAY_SIZE (mCfg0) == ARRAY_SIZE (Link->SavedAtu), "CFG0 snapshot");
  LINK_REQUIRE (CheckLink (Link));
  LINK_REQUIRE (MuyuLinkRead (Link, LINK_DBI, &Value));
  if (((UINT16)Value == 0) || ((UINT16)Value == 1) || ((UINT16)Value == MAX_UINT16)) {
    return EFI_UNSUPPORTED;
  }
  LINK_REQUIRE (MuyuLinkRead (Link, LINK_DBI + 0x0C, &Value));
  if (((Value >> 16) & 0x7F) != 1) {
    return EFI_UNSUPPORTED;
  }
  LINK_REQUIRE (MuyuLinkRead (Link, LINK_DBI + 0x18, &Link->SavedBuses));
  Value = Link->SavedBuses & 0xFFFFFF;
  if ((Value != 0) && (Value != 0x010100)) {
    return EFI_ACCESS_DENIED;
  }
  for (UINTN Index = 0; Index < ARRAY_SIZE (mCfg0); Index++) {
    LINK_REQUIRE (MuyuLinkRead (Link, LINK_ATU + 4 * Index, &Link->SavedAtu[Index]));
  }
  LINK_REQUIRE (CheckLink (Link));
  if (Value == 0) {
    LINK_REQUIRE (MuyuLinkWrite (Link, LINK_DBI + 0x18, Link->SavedBuses | 0x010100, MAX_UINT32));
    Link->Held |= HELD_BUSES;
  }
  LINK_REQUIRE (CompareWindow (Link, Link->SavedAtu));
  LINK_REQUIRE (ProgramWindow (Link, mCfg0));
  Link->Held |= HELD_ATU;
  return EFI_SUCCESS;
}

EFI_STATUS
MuyuLinkCheckConfig (
  MUYU_LINK *Link
  )
{
  if ((Link->Held & HELD_ATU) != 0) {
    return CompareWindow (Link, mCfg0);
  }
  if ((Link->Held & HELD_BUSES) != 0) {
    return CompareWindow (Link, Link->SavedAtu);
  }
  return EFI_SUCCESS;
}

EFI_STATUS
MuyuLinkRestoreConfig (
  MUYU_LINK *Link
  )
{
  if ((Link->Held & HELD_ATU) != 0) {
    LINK_REQUIRE (CompareWindow (Link, mCfg0));
    LINK_REQUIRE (ProgramWindow (Link, Link->SavedAtu));
    Link->Held &= ~HELD_ATU;
  }
  if ((Link->Held & HELD_BUSES) != 0) {
    LINK_REQUIRE (CompareWindow (Link, Link->SavedAtu));
    LINK_REQUIRE (MuyuLinkWrite (Link, LINK_DBI + 0x18, Link->SavedBuses, MAX_UINT32));
    Link->Held &= ~HELD_BUSES;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
ReadEndpoint (
  MUYU_LINK *Link,
  UINT32    Offset,
  UINT32    *Value
  )
{
  if ((Offset != 0) && (Offset != 4) && (Offset != 8) && (Offset != 12) && (Offset != 0x2C)) {
    return EFI_ACCESS_DENIED;
  }
  LINK_REQUIRE (CompareWindow (Link, mCfg0));
  LINK_REQUIRE (CheckLink (Link));
  LINK_REQUIRE (MuyuLinkRead (Link, ConfigAddress (1, 0, 0, Offset), Value));
  LINK_REQUIRE (CheckLink (Link));
  LINK_REQUIRE (CompareWindow (Link, mCfg0));
  if (Offset == 0) {
    if ((UINT16)*Value == 1) {
      return EFI_NOT_READY;
    }
    if (((UINT16)*Value == 0) || ((UINT16)*Value == MAX_UINT16)) {
      return EFI_NOT_FOUND;
    }
    if (*Value != 0x110717CB) {
      return EFI_UNSUPPORTED;
    }
  }
  return EFI_SUCCESS;
}

EFI_STATUS
MuyuLinkReadEndpoint (
  MUYU_LINK *Link
  )
{
  UINT32 Id;
  UINT32 Class;
  UINT32 Subsystem;
  UINT32 Value;

  Link->Stage = MuyuLinkConfig;
  LINK_REQUIRE (PrepareConfig (Link));
  Link->Stage = MuyuLinkEndpoint;
  LINK_REQUIRE (ReadEndpoint (Link, 0, &Id));
  LINK_REQUIRE (ReadEndpoint (Link, 4, &Value));
  if ((Value & BIT2) != 0) {
    return EFI_ACCESS_DENIED;
  }
  LINK_REQUIRE (ReadEndpoint (Link, 8, &Class));
  if ((Class >> 16) != 0x0280) {
    return EFI_UNSUPPORTED;
  }
  LINK_REQUIRE (ReadEndpoint (Link, 12, &Value));
  if ((Value & 0x007F0000) != 0) {
    return EFI_UNSUPPORTED;
  }
  LINK_REQUIRE (ReadEndpoint (Link, 0x2C, &Subsystem));
  LINK_REQUIRE (ReadEndpoint (Link, 0, &Id));
  LINK_REQUIRE (CheckLink (Link));
  Link->EndpointId = Id;
  Link->Subsystem = Subsystem;
  Link->Revision = (UINT8)Class;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
CheckConfigTarget (
  MUYU_LINK *Link,
  UINT8     Bus,
  UINT8     Device,
  UINT8     Function,
  UINT16    Offset,
  UINT8     Width
  )
{
  if ((Bus > 1) || (Device != 0) || (Function != 0)) {
    return EFI_NOT_FOUND;
  }
  if (((Width != 1) && (Width != 2) && (Width != 4)) ||
      ((Offset & (Width - 1)) != 0) || (Offset > 0xFFF) ||
      ((UINT32)Offset + Width > 0x1000)) {
    return EFI_INVALID_PARAMETER;
  }
  LINK_REQUIRE (CheckLink (Link));
  return CompareWindow (Link, mCfg0);
}

EFI_STATUS
MuyuLinkConfigRead (
  MUYU_LINK *Link,
  UINT8     Bus,
  UINT8     Device,
  UINT8     Function,
  UINT16    Offset,
  UINT8     Width,
  UINT32    *Value
  )
{
  UINT32     Raw = MAX_UINT32;
  UINT32     Shift;
  UINT32     Mask;
  UINT32     Address;
  EFI_STATUS Status;

  if (Value == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  Status = CheckConfigTarget (Link, Bus, Device, Function, Offset, Width);
  if (Status != EFI_SUCCESS) {
    *Value = MAX_UINT32;
    return Status;
  }
  Shift = ((UINT32)Offset & 3) * 8;
  Mask = (Width == 4) ? MAX_UINT32 : ((1U << (Width * 8)) - 1);
  Address = ConfigAddress (Bus, Device, Function, Offset);
  Status = MuyuLinkConfigAccess (Link, Address, 4, FALSE, &Raw);
  if (Status != EFI_SUCCESS) {
    *Value = MAX_UINT32;
    return Status;
  }
  LINK_REQUIRE (CheckLink (Link));
  LINK_REQUIRE (CompareWindow (Link, mCfg0));
  *Value = (Raw >> Shift) & Mask;
  return EFI_SUCCESS;
}

EFI_STATUS
MuyuLinkConfigWrite (
  MUYU_LINK *Link,
  UINT8     Bus,
  UINT8     Device,
  UINT8     Function,
  UINT16    Offset,
  UINT8     Width,
  UINT32    Value
  )
{
  UINT32     Raw;
  UINT32     Shift;
  UINT32     Mask;
  UINT32     Address;
  EFI_STATUS Status;

  Status = CheckConfigTarget (Link, Bus, Device, Function, Offset, Width);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  Shift = ((UINT32)Offset & 3) * 8;
  Mask = (Width == 4) ? MAX_UINT32 : ((1U << (Width * 8)) - 1);
  Address = ConfigAddress (Bus, Device, Function, Offset);
  if (Width == 4) {
    Raw = Value & Mask;
  } else {
    Status = MuyuLinkConfigAccess (Link, Address, 4, FALSE, &Raw);
    if (Status != EFI_SUCCESS) {
      return Status;
    }
    Raw = (Raw & ~(Mask << Shift)) | ((Value & Mask) << Shift);
  }
  Status = MuyuLinkConfigAccess (Link, Address, 4, TRUE, &Raw);
  if (Status != EFI_SUCCESS) {
    return Status;
  }
  LINK_REQUIRE (CheckLink (Link));
  LINK_REQUIRE (CompareWindow (Link, mCfg0));
  return EFI_SUCCESS;
}
