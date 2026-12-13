#include <ntddk.h>
#include "bridge.h"

_Static_assert(sizeof(ULONG) == 4, "ULONG");
_Static_assert(sizeof(PCI_SLOT_NUMBER) == 4, "Slot");
_Static_assert(PCI_BUS_INTERFACE_STANDARD_VERSION == 2, "Version");
_Static_assert(__builtin_offsetof(PCI_BUS_INTERFACE_STANDARD, ReadConfig) == 0x20, "Read");
_Static_assert(__builtin_offsetof(PCI_BUS_INTERFACE_STANDARD, WriteConfig) == 0x28, "Write");
_Static_assert(__builtin_offsetof(PCI_BUS_INTERFACE_STANDARD, PrepareMultistageResume) == 0x50, "V1");
_Static_assert(sizeof(PCI_BUS_INTERFACE_STANDARD) == 0x58, "V2");

PPCI_READ_WRITE_CONFIG const MuyuReadContract = MuyuBridgeReadConfig;
PPCI_READ_WRITE_CONFIG const MuyuWriteContract = MuyuBridgeDenyWrite;
