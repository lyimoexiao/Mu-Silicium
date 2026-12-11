# muyu WinPE overlay

This directory contains the files that are injected into `sources/boot.wim`
for the Xiaomi Pad 7 Pro (`muyu`).

- `muyu-pe-init.cmd` is copied to `Windows/System32` and started from
  `Windows/System32/PECMD.INI` after the Explorer shell is up.
- `Drivers/` contains ARM64 Qualcomm WOA driver packages. They are exposed in
  the PE as `X:\Drivers`. `qcspi8280` and `qcuart8280` are loaded with the
  WinPE `drvload` tool; the other packages are left for manual installation
  from Device Manager.
- Driver and device state is written to `muyu-pe.log` in the root of the FAT32
  PE partition, next to `muyu-boot.log`.

Use `tools/pe_patch.py` to apply the overlay to a copy of `boot.wim`.
