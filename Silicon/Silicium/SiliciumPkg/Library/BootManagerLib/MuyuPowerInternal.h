#pragma once

#include "MuyuPower.h"

enum {
  PowerS1B, PowerS2B, PowerS3B, PowerS3E, PowerL4E, PowerL7B, PowerL5B,
  PowerL3B, PowerL4B, PowerCount, PowerRfClock = PowerCount, PowerBob, PowerL18B, PowerWlan, PowerNames
};

typedef struct {
  CHAR8   Name[9];
  UINT16  Ppid;
  UINT16  Identity;
  UINT16  Minimum;
  UINT16  Maximum;
} POWER_RAIL;

typedef struct {
  UINT16 Identity;
  UINT16 Revision;
  UINT16 Programmed;
  UINT16 Running;
  UINT16 Mode;
  UINT16 Enable;
  UINT16 Before;
  UINT16 After;
} POWER_READING;

typedef struct {
  UINT32 Address;
  UINT16 Version;
  UINT32 Enable;
  UINT32 Millivolts;
  EFI_STATUS EnableStatus;
  EFI_STATUS VoltageStatus;
} POWER_RESOURCE;

extern CONST POWER_RAIL mPowerRails[PowerCount];

EFI_STATUS PowerOpen (VOID);
EFI_STATUS PowerSelectors (OUT UINT16 *S3E, OUT UINT16 *S1B);
EFI_STATUS PowerRead (IN UINTN Index, OUT POWER_READING *Reading);
EFI_STATUS PowerClockRoute (VOID);
EFI_STATUS PowerReference (IN BOOLEAN Log);
BOOLEAN PowerPdcAddress (IN UINT32 Address);
EFI_STATUS PowerPdc (IN MUYU_POWER_READ32 ReadProtected32 OPTIONAL, IN VOID *Context OPTIONAL, IN BOOLEAN Log);
UINT32 PowerAddress (IN UINTN Index);
EFI_STATUS PowerDiscover (OUT POWER_RESOURCE Resources[PowerCount]);
EFI_STATUS PowerRequest (IN UINTN Index, IN BOOLEAN Voltage, IN UINT32 Expected, OUT VOID **Client);
EFI_STATUS PowerCheckVotes (VOID);
EFI_STATUS PowerDestroy (IN VOID *Client);
EFI_STATUS PowerPinIdle (VOID);
EFI_STATUS PowerPinAssert (VOID);
EFI_STATUS PowerPinReady (VOID);
EFI_STATUS PowerPinRelease (VOID);
EFI_STATUS PowerPause (IN UINTN Microseconds);
