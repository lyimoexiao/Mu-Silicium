#include "MuyuLinkInternal.h"

STATIC CONST UINT32 mCfg0[] = { 4, BIT31, LINK_CFG, 0, LINK_CFG + 0xFFF, 0x01000000, 0 };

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
  if ((Link->SavedAtu[1] & BIT31) != 0) {
    return EFI_ACCESS_DENIED;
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
  LINK_REQUIRE (MuyuLinkRead (Link, LINK_CFG + Offset, Value));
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
