#pragma once

#include <PiDxe.h>

typedef enum {
  MuyuLinkIdle,
  MuyuLinkPreflight,
  MuyuLinkPins,
  MuyuLinkDomains,
  MuyuLinkInterconnect,
  MuyuLinkClocks,
  MuyuLinkCesta,
  MuyuLinkReset,
  MuyuLinkParf,
  MuyuLinkPhy,
  MuyuLinkPipe,
  MuyuLinkPerst,
  MuyuLinkLtssm,
  MuyuLinkConfig,
  MuyuLinkEndpoint,
  MuyuLinkOnline,
  MuyuLinkStopped
} MUYU_LINK_STAGE;

typedef enum {
  MuyuLinkIccPath,
  MuyuLinkCestaClient
} MUYU_LINK_VOTE;

typedef struct {
  UINT64  Generation;
  BOOLEAN WlanPowerStable;
  BOOLEAN WlanEnSettled;
  BOOLEAN PhyRailsStable;
  BOOLEAN ExclusiveColdPort;
  BOOLEAN PinOwnership;
  BOOLEAN ClockArbitrated;
  BOOLEAN FabricArbitrated;
  BOOLEAN DmaIsolated;
  BOOLEAN FaultContained;
} MUYU_LINK_LEASE;

typedef struct {
  UINT32 Master;
  UINT32 Slave;
  UINT32 AverageKBps;
  UINT32 PeakKBps;
  UINT32 Tag;
  UINT32 Client;
} MUYU_LINK_PATH;

typedef EFI_STATUS (EFIAPI *MUYU_CLOCK_CALL)(VOID *Request);

typedef struct {
  VOID *Context;
  EFI_STATUS (EFIAPI *Check)(VOID *Context, MUYU_LINK_LEASE *Lease);
  EFI_STATUS (EFIAPI *GuardClock)(VOID *Context, MUYU_CLOCK_CALL Call, VOID *Request);
  EFI_STATUS (EFIAPI *Fabric)(VOID *Context, MUYU_LINK_VOTE Vote, BOOLEAN Acquire,
                              CONST MUYU_LINK_PATH *Path, BOOLEAN *Active);
  EFI_STATUS (EFIAPI *Read32)(VOID *Context, UINT32 Address, UINT32 *Value);
  EFI_STATUS (EFIAPI *Write32)(VOID *Context, UINT32 Address, UINT32 Value);
} MUYU_LINK_SERVICES;

typedef enum {
  LinkCoreDomain, LinkPhyDomain, LinkCnoc, LinkAux, LinkConfigAhb, LinkMaster,
  LinkSlave, LinkQ2a, LinkDdr, LinkAggre, LinkReference, LinkRateChange,
  LinkPipe, LinkPhyReset, LinkClockCount
} MUYU_LINK_CLOCK_ID;

typedef struct {
  CONST MUYU_LINK_SERVICES *Services;
  MUYU_LINK_STAGE          Stage;
  EFI_STATUS               Failure;
  EFI_STATUS               Cleanup;
  UINT64                   Generation;
  UINT32                   LastAddress;
  UINT32                   LastValue;
  UINT32                   FaultAddress;
  UINT32                   FaultValue;
  UINT32                   Elbi;
  UINT32                   Negotiated;
  UINT32                   EndpointId;
  UINT32                   Subsystem;
  UINT32                   LinkStatus;
  UINT8                    Revision;
  BOOLEAN                  Uncertain;
  BOOLEAN                  Busy;
  UINT32                   Held;
  UINT32                   Votes;
  UINT32                   SavedBuses;
  UINT32                   SavedAtu[7];
  VOID                     *Clock;
  UINTN                    Id[LinkClockCount];
} MUYU_LINK;

EFI_STATUS
MuyuLinkInspect (
  VOID
  );

EFI_STATUS
MuyuLinkProbe (
  IN OUT MUYU_LINK                *Link,
  IN     CONST MUYU_LINK_SERVICES *Services
  );

EFI_STATUS
MuyuLinkStop (
  IN OUT MUYU_LINK *Link
  );
