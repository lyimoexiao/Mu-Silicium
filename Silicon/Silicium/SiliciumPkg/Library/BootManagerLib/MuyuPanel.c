#include <PiDxe.h>
#include <IndustryStandard/Acpi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/MuBootLog.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/AcpiTable.h>
#include <Protocol/GraphicsOutput.h>

#include "BootManager.h"

#define MUYU_MDP  0x0AE01000U
#define MUYU_CC   0x0AF08000U
#define MUYU_FB   0xE3940000U
#define HALF_SIZE ((2136U << 16) | 1600U)
#define DTS_HALF_WIDTH 0x640U
#define DTS_HEIGHT     0x858U
#define DTS_H_FRONT    0x71U
#define DTS_H_BACK     0x10U
#define DTS_H_PULSE    0x10U
#define DTS_V_FRONT    0x1AU
#define DTS_V_BACK     0x92U
#define DTS_V_PULSE    0x02U
#define DTS_H_TOTAL    (DTS_HALF_WIDTH + DTS_H_FRONT + DTS_H_BACK + DTS_H_PULSE)
#define DTS_V_TOTAL    (DTS_HEIGHT + DTS_V_FRONT + DTS_V_BACK + DTS_V_PULSE)
#define DTS_FRAMERATE  120U
#define DTS_CLOCKRATE  0x46E19970U
#define MDP_H_PERIOD   572U

#pragma pack (1)
typedef struct {
  EFI_ACPI_DESCRIPTION_HEADER Header;
  UINT32                      Valid;
  UINT32                      Width;
  UINT32                      Height;
  UINT32                      Pitch;
  UINT32                      Format;
  UINT32                      Bytes;
  UINT64                      Address;
  UINT64                      Ticks;
} MUYU_PANEL_TABLE;
#pragma pack ()

STATIC_ASSERT (sizeof (MUYU_PANEL_TABLE) == 76, "MYDP revision 1");
STATIC_ASSERT (OFFSET_OF (MUYU_PANEL_TABLE, Ticks) == 68, "MYDP tick offset");
STATIC_ASSERT (HALF_SIZE == ((DTS_HEIGHT << 16) | DTS_HALF_WIDTH), "DTS panel size");
STATIC_ASSERT (DTS_V_TOTAL == 2310, "DTS vertical total");

typedef struct {
  UINT32 Pipe[2][10];
  UINT32 Mixer[2][2];
  UINT32 Control[4];
  UINT32 Timing[2][3];
} MUYU_LAYOUT;

typedef struct {
  MUYU_LAYOUT Layout;
  UINT32      Frame[2];
  UINT32      Line[2];
} MUYU_SCANOUT;

STATIC
BOOLEAN
Mapped (
  IN UINTN Address,
  IN UINTN Length
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR Space;

  return (gDS != NULL) && (gDS->GetMemorySpaceDescriptor != NULL) &&
         (gDS->GetMemorySpaceDescriptor (Address, &Space) == EFI_SUCCESS) &&
         (Space.GcdMemoryType == EfiGcdMemoryTypeMemoryMappedIo) &&
         (Space.ImageHandle == NULL) && (Space.DeviceHandle == NULL) &&
         (Space.BaseAddress <= Address) && (Space.Length >= Length) &&
         (Space.Length - 1 <= MAX_UINT64 - Space.BaseAddress) &&
         (Address - Space.BaseAddress <= Space.Length - Length) &&
         ((Space.Capabilities & EFI_MEMORY_UC) != 0) &&
         ((Space.Attributes & (EFI_CACHE_ATTRIBUTE_MASK | EFI_MEMORY_RP)) == EFI_MEMORY_UC);
}

STATIC
BOOLEAN
ClocksReady (
  VOID
  )
{
  STATIC CONST UINT16 Branches[] = { 0xA4, 0x0C, 0x04, 0x08, 0x28, 0x30 };
  CHAR16              Message[128];
  UINT32              Value;

  if (((MmioRead32 (MUYU_CC) & BIT0) != 0) ||
      ((MmioRead32 (MUYU_CC + 0x1000) & 0x80000007U) != BIT31) ||
      ((MmioRead32 (MUYU_CC + 0x1004) & 0x18000) != BIT16)) {
    MuBootLogWrite (L"DPU core clock or power unavailable");
    return FALSE;
  }
  for (UINTN Index = 0; Index < ARRAY_SIZE (Branches); Index++) {
    Value = MmioRead32 (MUYU_CC + Branches[Index]);
    if ((Value & (BIT31 | BIT30 | BIT28 | BIT0)) != BIT0) {
      UnicodeSPrint (Message, sizeof (Message), L"DPU branch +%x=%x unavailable", Branches[Index], Value);
      MuBootLogWrite (Message);
      return FALSE;
    }
  }
  return TRUE;
}

STATIC
BOOLEAN
Sample (
  OUT MUYU_SCANOUT *Scan
  )
{
  STATIC CONST UINT16 PipeRegs[] = { 0, 8, 0xC, 0x10, 0x14, 0x24, 0x30, 0x34, 0x38, 0x170 };
  STATIC CONST UINT16 CtlRegs[] = { 0, 4, 0xF4, 0xFC };
  MUYU_LAYOUT         *Layout = &Scan->Layout;

  if (!ClocksReady ()) {
    return FALSE;
  }
  for (UINTN Index = 0; Index < ARRAY_SIZE (CtlRegs); Index++) {
    Layout->Control[Index] = MmioRead32 (MUYU_MDP + 0x15000 + CtlRegs[Index]);
  }
  for (UINTN Side = 0; Side < 2; Side++) {
    UINTN Pipe  = MUYU_MDP + 0x4000 + Side * 0x2000;
    UINTN Mixer = MUYU_MDP + 0x44000 + Side * 0x1000;
    UINTN Intf  = MUYU_MDP + 0x35000 + Side * 0x1000;

    for (UINTN Index = 0; Index < ARRAY_SIZE (PipeRegs); Index++) {
      Layout->Pipe[Side][Index] = MmioRead32 (Pipe + PipeRegs[Index]);
    }
    Layout->Mixer[Side][0]  = MmioRead32 (Mixer);
    Layout->Mixer[Side][1]  = MmioRead32 (Mixer + 4);
    Layout->Timing[Side][0] = MmioRead32 (Intf);
    Layout->Timing[Side][1] = MmioRead32 (Intf + 8);
    Layout->Timing[Side][2] = MmioRead32 (Intf + 0xC);
    Scan->Frame[Side]       = MmioRead32 (Intf + 0xAC);
    Scan->Line[Side]        = MmioRead32 (Intf + 0xB0);
  }
  return ClocksReady ();
}

STATIC
BOOLEAN
LayoutValid (
  IN CONST MUYU_LAYOUT *Layout
  )
{
  CONST UINT32 *Control = Layout->Control;
  UINT32       Horizontal = Layout->Timing[0][1] >> 16;
  UINT32       Pulse = Layout->Timing[0][1] & 0xFFFF;

  if ((Control[0] != 0x0100002D) || (Control[1] != Control[0]) ||
      ((Control[2] != BIT1) && (Control[2] != (BIT1 | BIT2))) || (Control[3] != 0x30000) ||
      (Horizontal != MDP_H_PERIOD) || (Pulse != DTS_H_PULSE) ||
      (Layout->Timing[0][2] != MDP_H_PERIOD * DTS_V_TOTAL) ||
      (CompareMem (Layout->Timing[0], Layout->Timing[1], sizeof (Layout->Timing[0])) != 0)) {
    return FALSE;
  }
  for (UINTN Side = 0; Side < 2; Side++) {
    CONST UINT32 *Pipe = Layout->Pipe[Side];
    if ((Pipe[0] != HALF_SIZE) || (Pipe[1] != Side * 1600) || (Pipe[2] != HALF_SIZE) ||
        (Pipe[3] != Side * 1600) || (Pipe[4] != MUYU_FB) || ((Pipe[5] & 0xFFFF) != 12800) ||
        (Pipe[6] != 0x237FF) || (Pipe[7] != 0x03020001) || (Pipe[8] != BIT31) || (Pipe[9] != 0) ||
        (Layout->Mixer[Side][0] != (Side ? BIT31 : 0)) || (Layout->Mixer[Side][1] != HALF_SIZE) ||
        (Layout->Timing[Side][0] != 1)) {
      return FALSE;
    }
  }
  return TRUE;
}

STATIC
BOOLEAN
NativeMode (
  IN CONST EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE *Mode
  )
{
  return (Mode != NULL) && (Mode->Mode == 0) && (Mode->MaxMode == 1) &&
         (Mode->Info != NULL) && (Mode->SizeOfInfo >= sizeof (*Mode->Info)) &&
         (Mode->Info->Version == 0) && (Mode->Info->HorizontalResolution == 3200) &&
         (Mode->Info->VerticalResolution == 2136) && (Mode->Info->PixelsPerScanLine == 3200) &&
         (Mode->Info->PixelFormat == PixelBlueGreenRedReserved8BitPerColor) &&
         (Mode->FrameBufferBase == MUYU_FB) && (Mode->FrameBufferSize == 3200 * 2136 * 4);
}

STATIC
EFI_STATUS
PublishPanel (
  VOID
  )
{
  EFI_GRAPHICS_OUTPUT_PROTOCOL      *Gop = NULL;
  EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE *Mode;
  EFI_ACPI_TABLE_PROTOCOL           *Acpi = NULL;
  MUYU_PANEL_TABLE                  Table = { 0 };
  MUYU_SCANOUT                      First;
  MUYU_SCANOUT                      Last;
  CONST MUYU_LAYOUT                 *Layout = &Last.Layout;
  CHAR16                            Message[224];
  UINTN                             Key;

  if ((gBS->HandleProtocol (gST->ConsoleOutHandle, &gEfiGraphicsOutputProtocolGuid, (VOID **)&Gop) != EFI_SUCCESS) ||
      (Gop == NULL) || (Gop->Mode == NULL)) {
    return EFI_NOT_FOUND;
  }
  Mode = Gop->Mode;
  if (!NativeMode (Mode)) {
    return EFI_UNSUPPORTED;
  }
  if (!Mapped (MUYU_CC, 0x2000) || !Mapped (MUYU_MDP, 0x46000)) {
    return EFI_ACCESS_DENIED;
  }
  if (!Sample (&First) || (gBS->Stall (20000) != EFI_SUCCESS) || !Sample (&Last)) {
    return EFI_NOT_READY;
  }
  for (UINTN Side = 0; Side < 2; Side++) {
    CONST UINT32 *Pipe = Layout->Pipe[Side];
    UnicodeSPrint (
      Message, sizeof (Message),
      L"DPU VIG%u Src=%x/%x Out=%x/%x Base=%x Stride=%x Fmt=%x Unpack=%x Op=%x MR=%x LM=%x/%x",
      (UINT32)Side, Pipe[0], Pipe[1], Pipe[2], Pipe[3], Pipe[4], Pipe[5], Pipe[6], Pipe[7], Pipe[8], Pipe[9],
      Layout->Mixer[Side][0], Layout->Mixer[Side][1]
      );
    MuBootLogWrite (Message);
    UnicodeSPrint (
      Message, sizeof (Message), L"DPU INTF%u En=%x Hsync=%x Period=%x Frame=%u/%u Line=%u/%u",
      (UINT32)Side + 1, Layout->Timing[Side][0], Layout->Timing[Side][1], Layout->Timing[Side][2],
      First.Frame[Side], Last.Frame[Side], First.Line[Side], Last.Line[Side]
      );
    MuBootLogWrite (Message);
    if ((First.Frame[Side] == MAX_UINT32) || (Last.Frame[Side] == MAX_UINT32) ||
        (First.Line[Side] == MAX_UINT32) || (Last.Line[Side] == MAX_UINT32)) {
      return EFI_COMPROMISED_DATA;
    }
    if ((First.Frame[Side] == Last.Frame[Side]) && (First.Line[Side] == Last.Line[Side])) {
      MuBootLogWrite (L"DPU counter unchanged, scan activity unconfirmed");
    }
  }
  UnicodeSPrint (
    Message, sizeof (Message), L"DPU CTL0 LM=%x/%x Active=%x Fetch=%x",
    Layout->Control[0], Layout->Control[1], Layout->Control[2], Layout->Control[3]
    );
  MuBootLogWrite (Message);
  if ((CompareMem (&First.Layout, Layout, sizeof (*Layout)) != 0) || !LayoutValid (Layout)) {
    return EFI_COMPROMISED_DATA;
  }
  UnicodeSPrint (
    Message, sizeof (Message),
    L"DPU DTS dualdsi %ux%u@%u hfp=%u hbp=%u hpw=%u vfp=%u vbp=%u vpw=%u htotal=%u vtotal=%u clock=%x mdp-hperiod=%u",
    DTS_HALF_WIDTH, DTS_HEIGHT, DTS_FRAMERATE, DTS_H_FRONT, DTS_H_BACK, DTS_H_PULSE,
    DTS_V_FRONT, DTS_V_BACK, DTS_V_PULSE, DTS_H_TOTAL, DTS_V_TOTAL, DTS_CLOCKRATE, MDP_H_PERIOD
    );
  MuBootLogWrite (Message);
  MuBootLogWrite (L"DPU handoff validates firmware scanout; panel power, backlight and DSI timing remain firmware-owned");
  if ((gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)&Acpi) != EFI_SUCCESS) ||
      (Acpi == NULL) || (Acpi->InstallAcpiTable == NULL)) {
    return EFI_NOT_FOUND;
  }
  if ((Gop->Mode != Mode) || !NativeMode (Mode)) {
    return EFI_COMPROMISED_DATA;
  }
  Table.Header.Signature = SIGNATURE_32 ('M','Y','D','P');
  Table.Header.Revision = 1;
  Table.Header.Length = sizeof (Table);
  CopyMem (Table.Header.OemId, "MUYU  ", 6);
  CopyMem (&Table.Header.OemTableId, "DUALDSI ", 8);
  Table.Header.OemRevision = 1;
  Table.Header.CreatorId = SIGNATURE_32 ('M','U','Y','U');
  Table.Header.CreatorRevision = 1;
  Table.Valid = 1;
  Table.Width = Mode->Info->HorizontalResolution;
  Table.Height = Mode->Info->VerticalResolution;
  Table.Pitch = Mode->Info->PixelsPerScanLine * 4;
  Table.Format = Mode->Info->PixelFormat;
  Table.Bytes = (UINT32)Mode->FrameBufferSize;
  Table.Address = Mode->FrameBufferBase;
  Table.Ticks = GetPerformanceCounter ();
  if (Table.Ticks == 0) {
    return EFI_NOT_READY;
  }
  Table.Header.Checksum = CalculateCheckSum8 ((UINT8 *)&Table, sizeof (Table));
  return Acpi->InstallAcpiTable (Acpi, &Table, sizeof (Table), &Key);
}

VOID
MuyuPanelHandoff (
  VOID
  )
{
  STATIC BOOLEAN Attempted;
  EFI_STATUS     Status;
  CHAR16         Message[96];

  if (!Attempted) {
    Attempted = TRUE;
    Status = PublishPanel ();
    UnicodeSPrint (Message, sizeof (Message), L"DPU MYDP THP19 Handoff=%r Ownership=Firmware", Status);
    MuBootLogWrite (Message);
  }
}
