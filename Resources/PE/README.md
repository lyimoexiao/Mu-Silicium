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
logger first tries the test tablet's `Harddisk0\Partition33` path, then
volume GUIDs and `GLOBALROOT\Device\HarddiskVolumeN` paths for hidden
volumes. It appends snapshots and the test load log only
to a FAT32 volume containing both `muyu-boot.log` and `sources\boot.wim`.
The last row shows `FAT32=scan` during discovery and `FAT32=OK` after a successful write. A dash means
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
`C000009A`. On the test tablet, adding the string moved the failure to
`C000003B`. The driver looks up a platform interface before loading SPI
firmware. The exact failing call still needs a kernel trace.

The vendor Cliffs DTB uses clock ID 73 (`GCC_QUPV3_WRAP0_S4_CLK`) for
`spi@a90000`. SM8650 uses the WRAP1 name for this address. Match the
physical engine, interrupt, pins and clock registers across the trees.
Keep `_STR` unchanged for the older test entry.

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

## THP4 SPI4 FIFO test

THP4 replaces the 8280 SPI package in a separate ARM64 PE. The `muyuspi`
KMDF driver checks `ACPI\QCOM060E` memory resources against the muyu SPI4
range `0x00A90000` through `0x00A93FFF`. It uses the Cliffs clock votes,
GPIOs 16–19, an existing GENI SPI image and 32-bit FIFO words. The only
supported target is chip select 0, mode 0, 8 bits, 19.2 MHz. The test uses
synchronous transfers and polling. It does not set up DMA, change SMMU
entries, program flash or require a Windows GPIO interrupt driver.

THP3 reported Code 39 with `C0000018` before recording the first hardware
step. Both ARM64 packages had two `.data` sections with different memory
attributes. THP4 places constant WDF context descriptions in `.rdata`,
uses the Microsoft linker with the Windows 10 native subsystem and checks
for link warnings. A hardware test is needed to establish the cause.

Build with LLVM, Visual Studio C++ tools, Zig, SDK and WDK 10.0.26100.0.
`$wdk` points to the
directory containing `Include`, `Lib` and `bin`. `$llvm` contains
`clang-cl.exe`. Both driver builds locate Microsoft `link.exe` through
`vswhere` or accept `-Linker` with its full path. `$thumbprint` identifies the signing
certificate for the isolated PE. The build checks the two MIT hardware
helper files against the pinned revision and includes their license.

```powershell
git clone https://github.com/MuxYang/uke-woa-repository.git pe-work/uke-ref
git -C pe-work/uke-ref checkout --detach 7051f4a6b0376fd01fc9b2f9d90ec65c7d826060
.\tools\build_muyu_spi.ps1 -LlvmBin $llvm -Wdk $wdk -Reference pe-work/uke-ref `
    -OutDir pe-work/thp4 -SignThumbprint $thumbprint
.\tools\build_muyu_touch.ps1 -LlvmBin $llvm -Wdk $wdk -Firmware $firmware `
    -OutDir pe-work/thp4/drivers/nt36xxx -SignThumbprint $thumbprint
.\tools\build_muyu_devices.ps1 -Zig zig -OutDir pe-work/thp4 -CheckHost
python tools/pe_patch.py --wim C:\WinPE\boot.wim --out pe-work/thp4/muyu-thp4.wim `
    --work pe-work/thp4/overlay --monitor pe-work/thp4/muyu-devices.exe `
    --drivers pe-work/thp4/drivers --touch-test --fifo-test pe-work/thp4/muyuspi
```

Use a clean PECMD image with the test certificate installed. Set `$firmware`
to the Tianma firmware path. Use the DISM procedure above on the THP4 copy
with `pe-work/thp4/muyuspi/muyuspi.inf` and
`pe-work/thp4/drivers/nt36xxx/nt36xxx.inf`. If starting from a copy of
a previous test, identify and remove both older SPI and touch packages
by their published OEM names in that copy first.
The patcher updates the `X:\Drivers` fallback packages
and System32 markers. Only DISM changes the offline DriverStore.
Verify the final WIM and use a separate one-time test-signing entry.

`Load` tracks startup before the first hardware access. Zero means no
entry was recorded. Values 1 through 5 indicate entry into `DriverEntry`,
successful `WdfDriverCreate`, entry into `AddController`, successful
`WdfDeviceCreate` and successful `SpbDeviceInitialize`, respectively.

The last row reports the furthest `Step` reached in the current power
cycle. `Rev` is the low 16 bits of the GENI firmware revision. `Err` is
the recorded initialization or transfer error. The FAT32 snapshot also
contains the core clock, FIFO depths, interface flags and IRQ status.

| Step | Evidence |
| --- | --- |
| 0 | No driver progress recorded |
| 1 | Resource check started |
| 2 | Clock branches ready |
| 3 | Clock rate selected |
| 4 | SPI protocol and FIFO dimensions accepted |
| 5 | Pin and controller initialization completed |
| 6 | SPB target connected |
| 7 | Write completed |
| 8 | Read completed |
| 9 | Read of at least 5,435 bytes completed |

A completed transfer alone cannot establish that the controller returned
valid touch data. Check the Touch and HID rows and verify input on screen.

## USB role checks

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

The `philmb3487/muyu6.17-dt` tree at `64d318d` sets `dr_mode = "host"`
on the DWC3 node. It describes only the high-speed PHY on that node.
The original muyu DTB describes OTG, role switching and SuperSpeed.
The following resources agree across both trees.

| Block | Board resources |
| --- | --- |
| DWC3 | `0x0A600000`, GIC SPI 133, SMMU stream ID `0x40` |
| USB 2.0 PHY | `0x088E3000`, LDO B2 and B4 |
| PM7550BA eUSB2 repeater | SPMI SID 7, `0xFD00`, LDO B7 and B17 |

Use `zeroHYH/muyu-mainline` and the original DTB for the Type-C switch
and the Novatek SPI peripheral. The 6.17 board file omits the touchscreen.
The original DTB's 12 host tuning values for the repeater match the Pad 7
`uke` implementation. The values do not determine the negotiated data role.

For a cold host test, disconnect the PC, use a passive OTG adapter with
a mouse, wait ten seconds at BootMenu, then start PE. Compare the last
`TypeC Ready` and `USB Ready` records before `ExitBootServices` with
`Ports`, `Hub` and `USB` after PE starts. Test powered docks separately.
Keep the PMIC in charge of VBUS and preserve peripheral mode for Mass Storage.
