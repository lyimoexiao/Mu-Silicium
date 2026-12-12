# muyu WinPE overlay

This directory contains the files that are injected into `sources/boot.wim`
for the Xiaomi Pad 7 Pro (`muyu`).

Build the native ARM64 launcher with Zig and patch the custom PECMD image
from the repository root. Use a separate output file for each build.

```powershell
.\tools\build_muyu_devices.ps1 -Zig zig -CheckHost
python tools/pe_patch.py --wim C:\WinPE\boot.wim --out pe-work\boot-muyu.wim --work pe-work\overlay
.\wimlib\wimlib-imagex.exe verify pe-work\boot-muyu.wim
```

`-CheckHost` builds an x64 copy and checks read-only device enumeration.
The patcher moves an existing startup entry to immediately after `winpeshl.exe`
returns from `wpeinit`. With no such entry point it uses the Explorer shell
line. The Microsoft diagnostic image has no PECMD and stays separate.

`muyu-pe-init.cmd` starts `muyu-devices.exe --launch` before any drive scan,
WMI queries or DiskPart commands. Both MMC processes launch in parallel.
Device Manager occupies the left half and Disk Management the right.
The strip underneath shows started and present devices, the service name
or a Device Manager problem code and NTSTATUS. It refreshes every three
seconds. The launcher tracks its own MMC processes for up to one minute
and adjusts the layout when the desktop work area changes.

The full inventory goes to `muyu-pe.log` on the PE volume when it has a
drive letter. Otherwise the script keeps the inventory on `X:`. The native
logger tries volume GUIDs and then `GLOBALROOT\Device\HarddiskVolumeN`
paths for hidden volumes. It appends snapshots and the test load log only
to a FAT32 volume containing both `muyu-boot.log` and `sources\boot.wim`.
The last row shows `FAT32=OK` after a successful write. A dash means
there is no result yet. `E1168` means no matching volume was accessible.
`muyu-devices.exe --report`
prints one snapshot without writing to the PE partition.

The overlay restores missing `storufs.sys` and `ufxsynopsys.sys` from the
matching ARM64 packages in the input WIM's DriverStore. It leaves existing
copies in place and requires a unique source for each missing file.
Additional packages in `Drivers/` are staged under `X:\Drivers` for explicit
testing.

## Boot driver matching

WinPE can bind drivers from its own DriverStore before the startup script
runs. Both ARM64 images tested here (26100.1 and 26100.2605) contain these
matches. Keep the hardware IDs in the muyu DSDT and omit the following
compatible IDs.

| Device | Hardware ID | Omitted ID | WinPE driver |
| --- | --- | --- | --- |
| TLMM GPIO | `QCOM050D` | `QCOMFFEB` | `qcgpio_i.sys` |
| QUP SPI4 | `QCOM060E` | `QCOMFFEC` | `QcTrEE_i.sys` (trusted execution environment) |
| QUP I²C controllers | `QCOM0511` | `QCOMFFEA` | `qci2c_i.sys` (8380 package) |

The GPIO and TrEE drivers search the first 4 KiB of the DSDT for `SOSI`.
The muyu table is shorter and has no such entry. The GPIO driver also has
explicit `SOC_CRITICAL_DEVICE_REMOVED` failure paths. The SPI controller
can match `qcspi8280` by hardware ID alone. The staged `qcgpio8280`
package targets `QCOM060C` and does not match `QCOM050D`. The muyu DSDT
therefore exposes the SPI connection without a pin 54 interrupt or a
dependency on the unbound GPIO controller. Use the polling driver with
this DSDT. The SPI controller needs both an integer `_UID` and the
Unicode `_STR` value `QUP_1_SE_4`. The ARM64 `qcspi8280` driver evaluates
both when adding the device. A missing result can produce Code 31 with
`C000009A`. The SM8650 device tree assigns the engine at `0x00A90000`
to `GCC_QUPV3_WRAP1_S4_CLK`.

## Touch and USB tests

Build the ARM64 NT36532 package with KMDF 1.33 using `tools/build_muyu_touch.ps1`.
Clone the `muyu` branch of `lyimoexiao/nt36532e_win` to `drivers/muyu-touch`
or pass the checkout with `-Source`. The script enables `MUYU_THP`.
Pass the Tianma `novatek_nt36532_o81_fw_tm.bin` from your muyu Android `odm`
image as `-Firmware`. Sign both the driver and the catalog, regenerating the
catalog after signing the `.sys`. Use the test certificate and test-signing
boot entry on the PE test media.

To test without a keyboard, build a separate image with `--touch-test`
and `--out pe-work\muyu-thp2.wim`. This places a marker in System32.
The patcher leaves the BCD and certificate stores alone. Add the public
test certificate to the offline test image's Root and TrustedPublisher
stores. Give the test image its own BCD entry with both `device` and
`osdevice` pointing to its WIM. Enable test signing only for that entry.
Keep the original WIM and default entry available for recovery.

Use DISM from an elevated PowerShell session to register the two packages
in the test image's DriverStore before PnP starts. Use an empty mount
directory. If either installation fails, unmount with `/Discard`.

```powershell
$mount = (New-Item -ItemType Directory pe-work\thp2-mount -ErrorAction Stop).FullName
dism.exe /Mount-Image /ImageFile:pe-work\muyu-thp2.wim /Index:1 /MountDir:$mount
if ($LASTEXITCODE) { throw 'Mount failed' }
try {
    foreach ($driver in 'qcspi8280', 'nt36xxx') {
        dism.exe /Image:$mount /Add-Driver /Driver:Resources\PE\Drivers\$driver\$driver.inf
        if ($LASTEXITCODE) { throw "Could not stage $driver" }
    }
    dism.exe /Image:$mount /Get-Drivers /Format:Table
    if ($LASTEXITCODE) { throw 'Driver enumeration failed' }
} catch {
    dism.exe /Unmount-Image /MountDir:$mount /Discard
    throw
}
dism.exe /Unmount-Image /MountDir:$mount /Commit /CheckIntegrity
if ($LASTEXITCODE) { throw 'Commit failed' }
.\wimlib\wimlib-imagex.exe verify pe-work\muyu-thp2.wim
```

The `THP2` row shows the startup script's results. It waits for the
expected SPI service before trying the touch driver. `ready` means PnP
started the expected service, `bound` means a service was assigned but
the expected one did not start, and `skip` means the script stopped at
SPI. A number is the fallback `drvload` exit code. The live device rows
show the current state. `Ports` reports the root hub's connection status
in port order. `0` means disconnected, `1` connected, `2` failed
enumeration and `?` a failed query.

For manual loading, run `muyu-pe-init.cmd spi` to test the SPI driver.
Run `muyu-pe-init.cmd touch` to load the SPI and touch drivers.
The log records when each `drvload` call starts and returns.

For the USB Host test, package and sign `muyu-usb-host.inf` under
`Drivers/muyu-usb-host`. This sets `RoleSwitchMode=1` on `ACPI\QCOM0497`,
matching the setting in the Windows ARM64 `qcursext.inf` examined for muyu.
Use `muyu-pe-init.cmd usb-host` to load the extension from the test entry.
The PE should already contain the ARM64 URS, UFX and xHCI drivers. Check
`muyu-pe.log` for the role setting, URS child devices and the connected USB
device. Test USB 2.0 and SuperSpeed separately.

The muyu firmware enables the vendor Type-C attach handler for both data
roles and retries failed port reads. A direct change between UFP and DFP
triggers a detach followed by a fresh poll, even if neither poll sampled
the unplugged state. When the power protocol reports DFP
before console setup, the boot manager skips the default peripheral request.
The `TypeC Menu` and `TypeC Ready` records include protocol status and the
reported role. With `Power=Success`, role 0 means detached, 1 means UFP
and 2 means DFP. `Defer=1` means the peripheral request was skipped.
`Samples` counts detached, UFP, DFP and unknown or failed reads in that
order at 250 ms intervals. `Vbus` and `SourceOK` are power protocol
reports, with 255 indicating an unavailable reading. Rebuild the
driver from its original binary with `python Binaries/muyu/make_usb_config.py`.
The firmware writes `USB Menu` and `USB Ready` to `muyu-boot.log` before
entering the menu and at ReadyToBoot. `HC` counts host controllers and
`IF` counts interfaces. Hub, HID and storage counts are per interface.
To test a hotplug, swap the PC cable for a hub with a keyboard at the menu,
then boot PE and compare those entries with the on-screen device state.

Windows USB-C role switching remains experimental. The Android DTS connects
the USB controller to UCSI over PMIC GLINK. The `zeroHYH/muyu-mainline`
board DTS describes a dual-role connector and configures the DWC3 controller
for host operation. A compatible Windows connector driver and role-change
notifications still need verification on muyu.
