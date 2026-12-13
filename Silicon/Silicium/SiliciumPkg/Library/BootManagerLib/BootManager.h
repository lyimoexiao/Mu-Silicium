#ifndef _PLATFORM_BOOT_MANAGER_H_
#define _PLATFORM_BOOT_MANAGER_H_

EFI_STATUS
RegisterKeyCallback (IN EFI_DEVICE_PATH_PROTOCOL *DevicePath);

VOID
UnregisterKeyCallback ();

BOOLEAN
EnterBootManager ();

BOOLEAN
UsbPortIsIdle (VOID);

BOOLEAN
UsbAdspPowerSafe (VOID);

VOID
RequestUsbDualRole (VOID);

EFI_STATUS
StartUsbAdsp (VOID);

VOID
LogPciDiagnostics (IN CONST CHAR16 *Phase);

VOID
LogRadioDiagnostics (IN CONST CHAR16 *Phase);

VOID
LogRadioMappings (VOID);

VOID
MuyuPanelHandoff (VOID);

EFI_STATUS
MuyuPdcInspect (VOID);

#endif /* _PLATFORM_BOOT_MANAGER_H_ */
