#include "Rc0.h"

#define CHECK(Expression) do { if (!(Expression)) return __LINE__; } while (0)

static CONST UINT32 Config[2][64] = {
  {[0] = 0x17cb, [1] = 0x100000, [2] = 0x06040000, [3] = 0x10000,
   [6] = 0x010100, [13] = 0x40, [16] = 0x420010, [20] = 0x230000},
  {[0] = 0x110717cb, [1] = 0x100000, [2] = 0x02800002, [11] = 0xabcd1234,
   [13] = 0x40, [16] = 0x028010, [20] = 0x230000, [32] = 0x080005}
};

static RC0_SESSION Session;
static MUYU_BACKEND Power;
static MUYU_RC0_SNAPSHOT State;
static EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL Bridge;
static RC0_ROOT_BINDING Binding;
static UINT32 Queries, Samples, Reads, FailRead, ChangeAt, FaultPage;
static enum { ForeignOwner, Missing, Unowned, Cached, Protected, Empty, Warning } Fault;
static UINT32 Endpoint[64];

static EFI_STATUS EFIAPI Query (EFI_PHYSICAL_ADDRESS Address, EFI_GCD_MEMORY_SPACE_DESCRIPTOR *Space)
{
  Queries++;
  BOOLEAN Sequencer = Address >= 0x01d01000 && Address < 0x01d0b000;
  Space->BaseAddress = Address;
  Space->Length = 4096;
  Space->GcdMemoryType = EfiGcdMemoryTypeMemoryMappedIo;
  Space->ImageHandle = Sequencer ? (EFI_HANDLE)&Power : (EFI_HANDLE)&Session;
  Space->DeviceHandle = Sequencer ? (EFI_HANDLE)&State : (EFI_HANDLE)&Binding;
  Space->Capabilities = Space->Attributes = EFI_MEMORY_UC;
  if (Address == FaultPage) {
    switch (Fault) {
      case ForeignOwner: Space->DeviceHandle = NULL; break;
      case Missing: Space->GcdMemoryType = EfiGcdMemoryTypeNonExistent; break;
      case Unowned: Space->ImageHandle = NULL; break;
      case Cached: Space->Attributes = EFI_MEMORY_WB; break;
      case Protected: Space->Attributes |= EFI_MEMORY_RP; break;
      case Empty: Space->Length = 0; break;
      case Warning: return EFI_WARN_STALE_DATA;
    }
  }
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI Sample (VOID *Context, MUYU_RC0_SNAPSHOT *Snapshot, UINT64 *Generation)
{
  if (Context != &State || ++Samples != Reads + 1) return EFI_ABORTED;
  *Snapshot = State;
  *Generation = Samples == ChangeAt ? 2 : 1;
  return EFI_SUCCESS;
}

static EFI_STATUS Fetch (UINT32 Bus, UINT32 Offset, UINT32 *Value)
{
  if (Bus > 1 || Offset > 252 || (Offset & 3) || ++Reads != Samples) return EFI_ABORTED;
  *Value = Bus ? Endpoint[Offset / 4] : Config[0][Offset / 4];
  return Reads == FailRead ? EFI_TIMEOUT : EFI_SUCCESS;
}

static EFI_STATUS EFIAPI Load (VOID *Context, UINT32 Address, UINT32 *Value)
{
  if (Context != &Session || (Address & ~0x1000ffU) != 0x60000000) return EFI_ABORTED;
  return Fetch ((Address >> 20) & 1, Address & 255, Value);
}

static EFI_STATUS EFIAPI RootRead (EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL *Root,
                                   EFI_PCI_ROOT_BRIDGE_IO_PROTOCOL_WIDTH Width,
                                   UINT64 Address, UINTN Count, VOID *Output)
{
  if (Root != &Bridge || Width != EfiPciWidthUint32 || Count != 1 || (Address & ~0x010000ffULL))
    return EFI_ABORTED;
  return Fetch ((UINT32)(Address >> 24), (UINT8)Address, Output);
}

static VOID Reset (BOOLEAN UseRoot)
{
  Queries = Samples = Reads = FailRead = ChangeAt = FaultPage = 0;
  Fault = ForeignOwner;
  Power.VerifiedProfile = MUYU_STOCK_VRM;
  Power.VerifiedSharedVotes = Power.VerifiedWlanPdc = Power.VerifiedPhySupplies = Power.VerifiedCesta = 1;
  State.Window = MuyuExpectedCfg0;
  State.LinkStatus = 0x20230000;
  State.BusNumbers = 0x010100;
  State.ConfigLockHeld = State.ResourcesReady = State.AccessAllowed = 1;
  Bridge.ParentHandle = &Session;
  Bridge.Pci.Read = RootRead;
  Binding = (RC0_ROOT_BINDING){&Bridge, &Session, RootRead};
  Session.Map.Query = Query;
  Session.Map.Controller = (RC0_OWNER){&Session, &Binding};
  Session.Map.Sequencer = (RC0_OWNER){&Power, &State};
  Session.Power = &Power;
  Session.Sample = Sample;
  Session.SampleContext = &State;
  Session.Load = UseRoot ? NULL : Load;
  Session.LoadContext = &Session;
  Session.Root = UseRoot ? &Binding : NULL;
  for (UINT32 Index = 0; Index < 64; Index++) Endpoint[Index] = Config[1][Index];
}

static BOOLEAN Reject (EFI_STATUS Expected, UINT32 ExpectedReads)
{
  MUYU_ENDPOINT_INFO Info = {0xfeedc0de, 7, 8, 9, 10};
  return Rc0Identify (&Session, &Info) == Expected && Reads == ExpectedReads &&
         Info.Subsystem == 0xfeedc0de && Info.Revision == 7 && Info.LinkSpeed == 8 &&
         Info.LinkWidth == 9 && Info.MsiCapacity == 10;
}

static int TestBackend (BOOLEAN UseRoot)
{
  Reset (UseRoot);
  MUYU_ENDPOINT_INFO Info;
  CHECK (Rc0Identify (&Session, &Info) == EFI_SUCCESS);
  CHECK (Queries == 273 && Reads == 17 && Samples == 18);
  CHECK (Info.Subsystem == 0xabcd1234 && Info.Revision == 2 && Info.LinkSpeed == 3 &&
         Info.LinkWidth == 2 && Info.MsiCapacity == 16);
  for (UINT32 Step = 1; Step <= 17; Step++) {
    Reset (UseRoot);
    FailRead = Step;
    CHECK (Reject (EFI_TIMEOUT, Step) && Samples == Step);
    Reset (UseRoot);
    ChangeAt = Step + 1;
    CHECK (Reject (EFI_MEDIA_CHANGED, Step) && Samples == Step + 1);
  }
  Reset (UseRoot); State.ConfigLockHeld = 0; CHECK (Reject (EFI_NOT_READY, 0));
  Reset (UseRoot); State.Window.TargetLow = 0; CHECK (Reject (EFI_NOT_READY, 0));
  Reset (UseRoot); State.LinkStatus |= 1U << 27; CHECK (Reject (EFI_NOT_READY, 0));
  Reset (UseRoot); Endpoint[0] = 0xffff0001; CHECK (Reject (EFI_NOT_READY, 9));
  Reset (UseRoot); Endpoint[0] = MAX_UINT32; CHECK (Reject (EFI_NOT_FOUND, 9));
  Reset (UseRoot); Endpoint[0]++; CHECK (Reject (EFI_UNSUPPORTED, 9));
  Reset (UseRoot); Endpoint[16] = 0x24410; CHECK (Reject (EFI_COMPROMISED_DATA, 15));
  Reset (UseRoot); Endpoint[32] |= 0x8000; CHECK (Reject (EFI_COMPROMISED_DATA, 16));
  Reset (UseRoot); Endpoint[20] = 0x220000; CHECK (Reject (EFI_NOT_READY, 17));

  for (UINT32 Bus = 0; Bus <= 1; Bus++) {
    for (UINT32 Width = 0; Width <= 2; Width++) {
      for (UINT32 Offset = 0; Offset < 256; Offset++) {
        Reset (UseRoot);
        UINT32 Size = 1U << Width;
        UINT32 Result = MAX_UINT32;
        EFI_STATUS Status = Rc0ReadConfig (&Session, 0, (Bus << 24) | Offset, Width, 1, &Result);
        if (Offset & (Size - 1)) {
          CHECK (Status == EFI_INVALID_PARAMETER && !Queries && Result == MAX_UINT32);
        } else {
          UINT32 Mask = MAX_UINT32 >> (32 - Size * 8);
          CHECK (Status == EFI_SUCCESS && Reads == 1 && Samples == 2);
          CHECK (Result == (~Mask | (Config[Bus][Offset / 4] >> ((Offset & 3) * 8))));
        }
      }
    }
  }
  UINT32 Output[2] = {11, 12};
  Reset (UseRoot);
  FailRead = 2;
  CHECK (Rc0ReadConfig (&Session, 0, 0, EfiPciWidthUint32, 2, Output) == EFI_TIMEOUT);
  CHECK (Output[0] == 11 && Output[1] == 12);
  Reset (UseRoot);
  ChangeAt = 3;
  CHECK (Rc0ReadConfig (&Session, 0, 0, EfiPciWidthUint32, 2, Output) == EFI_MEDIA_CHANGED);
  CHECK (Output[0] == 11 && Output[1] == 12);
  Reset (UseRoot);
  CHECK (Rc0ReadConfig (&Session, 0, 0x01000001, EfiPciWidthUint8, 7, Output) == EFI_SUCCESS);
  CHECK (Output[0] == 0x00110717 && Output[1] == 0x00001000 && Reads == 2);
  return 0;
}

int main (void)
{
  Reset (FALSE);
  Session.Load = NULL;
  CHECK (Reject (EFI_NOT_FOUND, 0) && !Queries);
  Reset (TRUE); Bridge.ParentHandle = &Power; CHECK (Reject (EFI_ACCESS_DENIED, 0));
  Reset (TRUE); Bridge.Pci.Read = NULL; CHECK (Reject (EFI_ACCESS_DENIED, 0));
  Reset (TRUE); Session.Load = Load; CHECK (Reject (EFI_INVALID_PARAMETER, 0));
  Reset (FALSE); Power.VerifiedCesta = 0; CHECK (Reject (EFI_ACCESS_DENIED, 0) && !Queries);
  CONST EFI_STATUS Expected[] = {EFI_ACCESS_DENIED, EFI_NOT_FOUND, EFI_NOT_READY,
    EFI_ACCESS_DENIED, EFI_ACCESS_DENIED, EFI_COMPROMISED_DATA, EFI_DEVICE_ERROR};
  for (UINT32 Kind = 0; Kind < ARRAY_SIZE (Expected); Kind++) {
    Reset (FALSE);
    FaultPage = 0x01c00000;
    Fault = Kind;
    CHECK (Reject (Expected[Kind], 0) && !Samples);
  }
  for (UINT32 Page = 0; Page < 256; Page++) {
    Reset (FALSE);
    FaultPage = 0x60100000 + Page * 4096;
    RC0_REGION Regions[RcRegionCount];
    CHECK (Rc0CheckRanges (&Session.Map, Regions) == EFI_ACCESS_DENIED);
    CHECK (Regions[RcCfg].Checked == Page * 4096 && Reject (EFI_ACCESS_DENIED, 0) && !Samples);
  }
  Reset (FALSE);
  UINT32 Result = 42;
  for (UINT32 Bit = 8; Bit < 64; Bit++) {
    if (Bit != 24)
      CHECK (Rc0ReadConfig (&Session, 0, 1ULL << Bit, EfiPciWidthUint8, 1, &Result) == EFI_UNSUPPORTED);
  }
  CHECK (Rc0ReadConfig (&Session, 1, 0, EfiPciWidthUint32, 1, &Result) == EFI_UNSUPPORTED);
  CHECK (Rc0ReadConfig (&Session, 0, 0, EfiPciWidthFifoUint8, 1, &Result) == EFI_UNSUPPORTED);
  CHECK (Rc0ReadConfig (&Session, 0, 252, EfiPciWidthUint32, 2, &Result) == EFI_INVALID_PARAMETER);
  CHECK (Rc0ReadConfig (&Session, 0, 0, EfiPciWidthUint8, MAX_UINTN, &Result) == EFI_INVALID_PARAMETER);
  CHECK (!Queries && !Samples && !Reads && Result == 42);
  int Status = TestBackend (FALSE);
  return Status ? Status : TestBackend (TRUE);
}
