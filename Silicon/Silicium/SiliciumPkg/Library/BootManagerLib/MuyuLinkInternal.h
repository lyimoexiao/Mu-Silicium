#pragma once

#include "MuyuLink.h"

#define LINK_PARF      0x01C00000U
#define LINK_PHY       0x01C06000U
#define LINK_DBI       0x60000000U
#define LINK_ELBI      0x60000F28U
#define LINK_ATU       0x60001000U
#define LINK_CFG       0x60100000U
#define LINK_PERST     0x0F121000U
#define LINK_CLKREQ    0x0F176000U

#define HELD_PERST     BIT0
#define HELD_CLKREQ    BIT1
#define HELD_ICC       BIT2
#define HELD_CESTA     BIT3
#define HELD_PARF      BIT4
#define HELD_PHY       BIT5
#define HELD_RELEASE   BIT6
#define HELD_LTSSM     BIT7
#define HELD_BUSES     BIT8
#define HELD_ATU       BIT9
#define HELD_RO_WRITE  BIT10

#define LINK_REQUIRE(Expression) do { \
  EFI_STATUS LinkStatus_ = (Expression); \
  if (LinkStatus_ != EFI_SUCCESS) { \
    return EFI_ERROR (LinkStatus_) ? LinkStatus_ : EFI_DEVICE_ERROR; \
  } \
} while (0)

EFI_STATUS MuyuLinkCheck (MUYU_LINK *Link);
EFI_STATUS MuyuLinkClockBind (VOID **Interface, UINT32 *Matched, UINT32 *InUse);
EFI_STATUS MuyuLinkCestaId (VOID *Interface, UINTN *Id);
EFI_STATUS MuyuLinkPowerLevels (UINT32 *Cx, UINT32 *Mx);
EFI_STATUS MuyuLinkClockResolve (MUYU_LINK *Link);
EFI_STATUS MuyuLinkClockVote (MUYU_LINK *Link, MUYU_LINK_CLOCK_ID Index, BOOLEAN Acquire);
EFI_STATUS MuyuLinkClockReset (MUYU_LINK *Link, MUYU_LINK_CLOCK_ID Index, BOOLEAN Assert);
EFI_STATUS MuyuLinkRead (MUYU_LINK *Link, UINT32 Address, UINT32 *Value);
EFI_STATUS MuyuLinkWrite (MUYU_LINK *Link, UINT32 Address, UINT32 Value, UINT32 Mask);
EFI_STATUS MuyuLinkUpdate (MUYU_LINK *Link, UINT32 Address, UINT32 Mask, UINT32 Value);
EFI_STATUS MuyuLinkConfigAccess (MUYU_LINK *Link, UINT32 Address, UINTN Width,
                                 BOOLEAN Write, UINT32 *Value);
EFI_STATUS MuyuLinkWait (MUYU_LINK *Link, UINTN Microseconds);
EFI_STATUS MuyuLinkTrain (MUYU_LINK *Link);
EFI_STATUS MuyuLinkReadEndpoint (MUYU_LINK *Link);
EFI_STATUS MuyuLinkCheckConfig (MUYU_LINK *Link);
EFI_STATUS MuyuLinkRestoreConfig (MUYU_LINK *Link);

EFI_STATUS MuyuLinkConfigRead (MUYU_LINK *Link, UINT8 Bus, UINT8 Device, UINT8 Function,
                               UINT16 Offset, UINT8 Width, UINT32 *Value);
EFI_STATUS MuyuLinkConfigWrite (MUYU_LINK *Link, UINT8 Bus, UINT8 Device, UINT8 Function,
                                UINT16 Offset, UINT8 Width, UINT32 Value);
