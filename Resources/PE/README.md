# muyu WinPE overlay

This directory contains the files that are injected into `sources/boot.wim`
for the Xiaomi Pad 7 Pro (`muyu`).

- `muyu-pe-init.cmd` is copied to `Windows/System32` and started from
  `Windows/System32/PECMD.INI` after the Explorer shell is up.
- The overlay copies `Drivers/` to `X:\Drivers`. The startup script loads
  `qcspi8280`, `qcuart8280`, `nt36xxx` and `muyu-usb-host` when their packages
  are present. It opens Device Manager and Disk Management after logging
  the device and disk inventory.
- Driver and device state is written to `muyu-pe.log` in the root of the FAT32
  PE partition, next to `muyu-boot.log`.

Use `tools/pe_patch.py` to apply the overlay to a copy of `boot.wim`.

## Touch and USB tests

Build the ARM64 NT36532 package with KMDF 1.33 using `tools/build_muyu_touch.ps1`.
Clone the `muyu` branch of `lyimoexiao/nt36532e_win` to `drivers/muyu-touch`.
Pass the Tianma `novatek_nt36532_o81_fw_tm.bin` from your muyu Android `odm`
image as `-Firmware`. Sign both the driver and the catalog, regenerating the
catalog after signing the `.sys`. Use the test certificate and test-signing
boot entry on the PE test media.

For the USB Host test, package and sign `muyu-usb-host.inf` under
`Drivers/muyu-usb-host`. This sets `RoleSwitchMode=1` on `ACPI\QCOM0497`,
matching the setting in the Windows ARM64 `qcursext.inf` examined for muyu.
The PE should already contain the ARM64 URS, UFX and xHCI drivers. Check
`muyu-pe.log` for the role setting, URS child devices and the connected USB
device. Test USB 2.0 and SuperSpeed separately.

Automatic USB-C role switching remains experimental. The Android DTS connects
the USB controller to UCSI over PMIC GLINK. The `zeroHYH/muyu-mainline`
board DTS describes a dual-role connector and configures the DWC3 controller
for host operation. A compatible Windows connector driver and role-change
notifications still need verification on muyu.
