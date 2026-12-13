#include "MuyuLinkInternal.h"

STATIC
EFI_STATUS
StartPhy (
  MUYU_LINK *Link
  )
{
  STATIC CONST struct {
    UINT16 Offset;
    UINT8  Value;
  } Sequence[] = {
    { 0x0240, 0x03 }, { 0x00C0, 0x01 }, { 0x00CC, 0x62 }, { 0x00D0, 0x02 }, { 0x0060, 0xF8 },
    { 0x0064, 0x01 }, { 0x0000, 0x93 }, { 0x0004, 0x01 }, { 0x00E0, 0x90 }, { 0x00E4, 0x82 },
    { 0x00F4, 0x07 }, { 0x0070, 0x02 }, { 0x0010, 0x02 }, { 0x0074, 0x16 }, { 0x0014, 0x16 },
    { 0x0078, 0x36 }, { 0x0018, 0x36 }, { 0x0110, 0x08 }, { 0x00BC, 0x0A }, { 0x0120, 0x42 },
    { 0x0080, 0x04 }, { 0x0084, 0x0D }, { 0x0020, 0x0A }, { 0x0024, 0x1A }, { 0x0088, 0x41 },
    { 0x0028, 0x34 }, { 0x0090, 0xAB }, { 0x0094, 0xAA }, { 0x0098, 0x01 }, { 0x0030, 0x55 },
    { 0x0034, 0x55 }, { 0x0038, 0x01 }, { 0x0140, 0x14 }, { 0x0164, 0x34 }, { 0x003C, 0x01 },
    { 0x001C, 0x04 }, { 0x0174, 0x16 }, { 0x01BC, 0x0F }, { 0x0170, 0xA0 }, { 0x11A4, 0x38 },
    { 0x10DC, 0x11 }, { 0x1160, 0xBF }, { 0x1164, 0xBF }, { 0x1168, 0xB7 }, { 0x116C, 0xEA },
    { 0x115C, 0x3F }, { 0x1174, 0x5C }, { 0x1178, 0x9C }, { 0x117C, 0x1A }, { 0x1180, 0x89 },
    { 0x1170, 0xDC }, { 0x1188, 0x94 }, { 0x118C, 0x5B }, { 0x1190, 0x1A }, { 0x1194, 0x89 },
    { 0x10CC, 0x00 }, { 0x1008, 0x09 }, { 0x1014, 0x05 }, { 0x104C, 0x08 }, { 0x1050, 0x08 },
    { 0x10D8, 0x0F }, { 0x1118, 0x1C }, { 0x10F8, 0x07 }, { 0x11F8, 0x08 }, { 0x1600, 0x00 },
    { 0x0E84, 0x15 }, { 0x0E90, 0x3F }, { 0x0EE4, 0x02 }, { 0x0E40, 0x09 }, { 0x0E3C, 0x15 },
    { 0x19A4, 0x38 }, { 0x18DC, 0x11 }, { 0x1960, 0xBF }, { 0x1964, 0xBF }, { 0x1968, 0xB7 },
    { 0x196C, 0xEA }, { 0x195C, 0x3F }, { 0x1974, 0x5C }, { 0x1978, 0x9C }, { 0x197C, 0x1A },
    { 0x1980, 0x89 }, { 0x1970, 0xDC }, { 0x1988, 0x94 }, { 0x198C, 0x5B }, { 0x1990, 0x1A },
    { 0x1994, 0x89 }, { 0x18CC, 0x00 }, { 0x1808, 0x09 }, { 0x1814, 0x05 }, { 0x184C, 0x08 },
    { 0x1850, 0x08 }, { 0x18D8, 0x0F }, { 0x1918, 0x1C }, { 0x18F8, 0x07 }, { 0x19F8, 0x08 },
    { 0x1684, 0x15 }, { 0x1690, 0x3F }, { 0x16E4, 0x02 }, { 0x1640, 0x09 }, { 0x163C, 0x15 },
    { 0x02DC, 0x05 }, { 0x0388, 0x77 }, { 0x0398, 0x0B }, { 0x06A4, 0x1E }, { 0x06F4, 0x27 },
    { 0x03E0, 0x0F }, { 0x060C, 0x1D }, { 0x0614, 0x07 }, { 0x0620, 0xC1 }, { 0x0694, 0x00 },
    { 0x03D0, 0x8C }, { 0x0368, 0x17 }, { 0x0370, 0x2E }, { 0x0200, 0x00 }, { 0x0244, 0x03 }
  };
  UINT32 Status;

  STATIC_ASSERT (ARRAY_SIZE (Sequence) == 115, "muyu RC0 PHY");
  Link->Stage = MuyuLinkPhy;
  for (UINTN Index = 0; Index < ARRAY_SIZE (Sequence); Index++) {
    LINK_REQUIRE (MuyuLinkWrite (Link, LINK_PHY + Sequence[Index].Offset, Sequence[Index].Value, 0));
    Link->Held |= HELD_PHY;
  }
  LINK_REQUIRE (MuyuLinkWait (Link, 1000));
  Link->Stage = MuyuLinkPipe;
  LINK_REQUIRE (MuyuLinkClockVote (Link, LinkPipe, TRUE));
  for (UINTN Poll = 0; Poll <= 10; Poll++) {
    LINK_REQUIRE (MuyuLinkRead (Link, LINK_PHY + 0x214, &Status));
    if ((Status & BIT6) == 0) {
      return MuyuLinkWait (Link, 10000);
    }
    if (Poll < 10) {
      LINK_REQUIRE (MuyuLinkWait (Link, 1000));
    }
  }
  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
Gen3Preset (
  MUYU_LINK *Link
  )
{
  UINT32 Header;
  UINT32 Offset = 0x100;
  UINT32 Control;

  for (UINTN Count = 0; Count < 64; Count++) {
    UINT32 Next;

    LINK_REQUIRE (MuyuLinkRead (Link, LINK_DBI + Offset, &Header));
    Next = Header >> 20;
    if ((Next != 0) && ((Next <= Offset) || (Next >= 0x700) || ((Next & 3) != 0))) {
      return EFI_COMPROMISED_DATA;
    }
    if ((Header & 0xFFFF) == 0x19) {
      if ((Offset > 0x6F0) || ((Next != 0) && (Next < Offset + 16)) ||
          ((Header & 0xF0000) == 0)) {
        return EFI_COMPROMISED_DATA;
      }
      LINK_REQUIRE (MuyuLinkRead (Link, LINK_DBI + 0x8BC, &Control));
      if ((Control & BIT0) != 0) {
        return EFI_ACCESS_DENIED;
      }
      LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_DBI + 0x890, 0x03000000, 0));
      LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_DBI + 0x8A8, 0x00FFFF00, 0));
      LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_DBI + 0x890, BIT0, 0));
      LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_DBI + 0x8AC, 0x1F, 0));
      LINK_REQUIRE (MuyuLinkWrite (Link, LINK_DBI + 0x8BC, Control | BIT0, BIT0));
      Link->Held |= HELD_RO_WRITE;
      LINK_REQUIRE (MuyuLinkWrite (Link, LINK_DBI + Offset + 12, 0x55555555, 0));
      LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_DBI + 0x8BC, BIT0, 0));
      Link->Held &= ~HELD_RO_WRITE;
      return EFI_SUCCESS;
    }
    if ((Next == 0) || ((Header & 0xFFFF) == 0)) {
      break;
    }
    Offset = Next;
  }
  return EFI_UNSUPPORTED;
}

EFI_STATUS
MuyuLinkTrain (
  MUYU_LINK *Link
  )
{
  UINT32 Value;
  UINT32 Maximum;
  UINT32 Lanes;

  Link->Stage = MuyuLinkParf;
  LINK_REQUIRE (MuyuLinkRead (Link, LINK_PARF + 0x1B0, &Value));
  if ((Value & BIT8) != 0) {
    return EFI_ACCESS_DENIED;
  }
  LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_PARF + 0x2C48, 9, 9));
  LINK_REQUIRE (MuyuLinkWrite (Link, LINK_PARF + 0x1000, 4, MAX_UINT32));
  LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_PARF + 0x20, BIT5, 0));
  LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_PARF + 0x40, BIT0, 0));
  Link->Held |= HELD_PARF;
  LINK_REQUIRE (MuyuLinkWrite (Link, LINK_PARF + 0x350, 0, MAX_UINT32));
  LINK_REQUIRE (MuyuLinkWrite (Link, LINK_PARF, 0x365E, MAX_UINT32));
  LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_PARF + 0x174, BIT4, BIT4));
  LINK_REQUIRE (MuyuLinkWrite (Link, LINK_PARF + 0x22C, 0, MAX_UINT32));
  LINK_REQUIRE (MuyuLinkWrite (Link, LINK_PARF + 0x358, 0x4000000, MAX_UINT32));
  LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_PARF + 0x1A8, BIT31, BIT31));
  LINK_REQUIRE (StartPhy (Link));
  Link->Stage = MuyuLinkPerst;
  LINK_REQUIRE (MuyuLinkRead (Link, LINK_DBI + 0x7C, &Value));
  Maximum = Value & 15;
  Lanes = (Value >> 4) & 63;
  if ((Maximum == 0) || (Maximum > 3) || (Lanes == 0) || (Lanes > 2)) {
    return EFI_UNSUPPORTED;
  }
  LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_PARF + 0x2C4, BIT0, 0));
  LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_PARF + 0x2C4, BIT8, BIT8));
  LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_DBI + 0x714, BIT5, BIT5));
  LINK_REQUIRE (MuyuLinkRead (Link, LINK_PERST, &Value));
  if (Value != 0x201) {
    return EFI_ACCESS_DENIED;
  }
  LINK_REQUIRE (MuyuLinkRead (Link, LINK_CLKREQ, &Value));
  if (Value != 7) {
    return EFI_ACCESS_DENIED;
  }
  LINK_REQUIRE (MuyuLinkRead (Link, LINK_PHY + 0x214, &Value));
  if ((Value & BIT6) != 0) {
    return EFI_NOT_READY;
  }
  LINK_REQUIRE (MuyuLinkWrite (Link, LINK_PERST + 4, BIT1, BIT1));
  Link->Held |= HELD_RELEASE;
  LINK_REQUIRE (MuyuLinkWait (Link, 1000));
  LINK_REQUIRE (MuyuLinkRead (Link, LINK_PERST + 4, &Value));
  if (Value != 3) {
    return EFI_DEVICE_ERROR;
  }
  LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_DBI + 0x80C, 0x1F00, 0x100));
  if (Maximum == 3) {
    LINK_REQUIRE (Gen3Preset (Link));
  }
  LINK_REQUIRE (MuyuLinkRead (Link, LINK_DBI + 0x78, &Value));
  LINK_REQUIRE (MuyuLinkWrite (Link, LINK_DBI + 0x78, (Value & 0x8FFF) | 0x5000, 0x7000));
  Link->Stage = MuyuLinkLtssm;
  LINK_REQUIRE (MuyuLinkUpdate (Link, LINK_PARF + 0x1B0, BIT8, BIT8));
  Link->Held |= HELD_LTSSM;
  for (UINTN Poll = 0; Poll < 20; Poll++) {
    UINT32 Speed;
    UINT32 Width;

    LINK_REQUIRE (MuyuLinkWait (Link, 5000));
    LINK_REQUIRE (MuyuLinkRead (Link, LINK_ELBI, &Link->Elbi));
    if ((Link->Elbi & BIT10) == 0) {
      continue;
    }
    LINK_REQUIRE (MuyuLinkRead (Link, LINK_DBI + 0x80, &Link->LinkStatus));
    if ((Link->LinkStatus & (BIT29 | BIT27)) != BIT29) {
      continue;
    }
    Speed = (Link->LinkStatus >> 16) & 15;
    Width = (Link->LinkStatus >> 20) & 63;
    if ((Speed == 0) || (Speed > Maximum) || (Width == 0) || (Width > Lanes)) {
      return EFI_DEVICE_ERROR;
    }
    Link->Negotiated = Link->LinkStatus & 0x03FF0000;
    return EFI_SUCCESS;
  }
  return EFI_TIMEOUT;
}
