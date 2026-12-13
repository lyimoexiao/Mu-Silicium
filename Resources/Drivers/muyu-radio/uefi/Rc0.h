#pragma once

#include <PiDxe.h>
#include <Protocol/PciRootBridgeIo.h>
#include "muyu_pcie.h"
#include "muyu_rc0.h"

enum { RcParf, RcPhy, RcDbi, RcIatu, RcCfg, RcSm, RcCrm, RcRegionCount };

typedef struct {
  EFI_HANDLE Image;
  EFI_HANDLE Device;
} RC0_OWNER;

typedef struct {
  EFI_GET_MEMORY_SPACE_DESCRIPTOR Query;
  RC0_OWNER Controller;
  RC0_OWNER Sequencer;
} RC0_MAP;

typedef struct {
  UINT64 Address;
  UINT64 Length;
  UINT64 Checked;
  EFI_STATUS Status;
} RC0_REGION;

typedef EFI_STATUS (EFIAPI *RC0_SAMPLE)(VOID *Context, MUYU_RC0_SNAPSHOT *State, UINT64 *Generation);
typedef EFI_STATUS (EFIAPI *RC0_LOAD)(VOID *Context, UINT32 Address, UINT32 *Value);

typedef struct {
  EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL *Bridge;
  EFI_HANDLE ExpectedParent;
  EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL_IO_MEM ExpectedRead;
} RC0_ROOT_BINDING;

typedef struct {
  RC0_MAP Map;
  CONST MUYU_BACKEND *Power;
  RC0_SAMPLE Sample;
  VOID *SampleContext;
  RC0_LOAD Load;
  VOID *LoadContext;
  CONST RC0_ROOT_BINDING *Root;
} RC0_SESSION;

EFI_STATUS Rc0CheckRanges (CONST RC0_MAP *Map, RC0_REGION Regions[RcRegionCount]);
EFI_STATUS Rc0ReadConfig (CONST RC0_SESSION *Session, UINT32 Segment, UINT64 PciAddress,
                          EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL_WIDTH Width, UINTN Count, VOID *Buffer);
EFI_STATUS Rc0Identify (CONST RC0_SESSION *Session, MUYU_ENDPOINT_INFO *Info);
