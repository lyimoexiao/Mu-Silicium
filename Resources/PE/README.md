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

When reusing a test entry, use BCDEdit to encode both RAM disk paths.
Replacing the UTF-16 filename in a BCD blob leaves stale length fields
when the name grows, as it did from `muyu-thp9.wim` to `muyu-thp10.wim`.
BCDEdit could not enumerate that loader even though both filenames
appeared in the store. The new EFI then ran with a THP9 PE.

In an elevated PowerShell session, use a local copy of the tablet BCD
and the identifier of the **test loader** already in that copy.
`$entry` is the loader GUID and `$options` is the GUID following the
comma in a working RAM disk entry on the same media.

```powershell
.\tools\set_muyu_pe_ramdisk.ps1 -Store pe-work\BCD.input -Entry $entry `
    -RamdiskOptions $options -WimName muyu-thp10.wim -Output pe-work\BCD.checked
```

The tool checks the SDI reference, sets both paths in a temporary copy
and verifies that BCDEdit can read them back. It creates a new output
file and preserves the boot order, one-time selection and signing settings.
Keep the WIM in `\sources` on the PE volume. Check the version in the
new `muyu-pe.log` records separately from the EFI version in `muyu-boot.log`.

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

## SPI4 startup and touch diagnostics

THP6 replaces the 8280 SPI package in a separate ARM64 PE. The `muyuspi`
KMDF driver checks `ACPI\QCOM060E` memory resources against the muyu SPI4
range `0x00A90000` through `0x00A93FFF`. It uses the Cliffs clock votes,
GPIOs 16–19, an existing GENI SPI image and 32-bit FIFO words. The only
supported target is chip select 0, mode 0, 8 bits, 19.2 MHz. The test uses
synchronous transfers and polling. It leaves SMMU entries untouched and
does not require a Windows GPIO interrupt driver.

THP3 reported Code 39 with `C0000018` before recording the first hardware
step. Both ARM64 packages had two `.data` sections with different memory
attributes. THP4 places constant WDF context descriptions in `.rdata`,
uses the Microsoft linker with the Windows 10 native subsystem and checks
for link warnings. THP5 set the KMDF version macros for both drivers.
The touch target then connected to SPI4, but the first FIFO transfer timed
out with `C00000B5`. The recorded `GENI_IF_DISABLE_RO` value was `1`.

THP6 checked bit 0 of `0x64` for FIFO disable and bit 0 of `0xE20` for
SE DMA availability. When FIFO is disabled, the driver requires SE DMA,
allocates a device-owned KMDF common buffer and uses its logical addresses
for separate transmit and receive regions. A 16-byte internal loopback
must succeed before the first touch transaction. The driver polls with
GSI events and external SE interrupts disabled. On a transfer failure it
stops accepting new transfers until the next power cycle. The normal FIFO
path is still available on a FIFO-enabled engine. The `--fifo-test` flag
selects the `muyuspi` package and leaves mode selection to the driver.

The THP6 PE reset during Windows startup after `EbsReady`. No crash dump
was available. The muyu device tree assigns SPI4 TX and RX to the GPI
controller, which has a different IOMMU stream ID from the QUP wrapper.
The SE DMA mapping used by Windows still needs verification.

THP7 keeps the touch package and installs `muyuspi` 1.0.0.4 with
`Parameters\AllowSeDma` set to zero. If FIFO is disabled, the driver
records `InitialMode`, `GsiEvents`, `DmaIf` and `DmaBlocked=1`. It then
returns `STATUS_NOT_SUPPORTED` before creating a DMA adapter, changing
the pins or submitting a transfer. `DMA off`, `Step=3` and `C00000BB`
are expected in this case. Touch will remain unavailable on that path.
Keep this setting until the DMA route has been verified.

With the SPI test marker present, the monitor requests the ACPI IORT
from Windows and checks its signature, length and checksum before saving
`muyu-iort.bin` alongside `muyu-pe.log` on the PE FAT32 volume. Use the
binary only if the current report says `IORT save status=0`. Other
values are Win32 errors. A missing IORT is useful diagnostic information
and does not stop the rest of the report.

THP7 reached the desktop with `InitialMode=1`, `GsiEvents=0F`,
`Interface=1`, `DmaIf=1` and Windows error 1168 for IORT. The THP8 EFI
also checks the ACPI SDT protocol after connecting the boot volumes.
Use `muyu-efi-iort.bin` only when the same boot records
`EFI IORT export=Success` in `muyu-boot.log`.

THP8 keeps SE DMA disabled. `muyuspi` 1.0.0.5 enables
`Parameters\AllowGpioSpi` for the idle muyu engine with firmware revision
`0x102` and the THP7 interface and event values. This experimental path
drives SPI mode 0 in software using GPIO 16 for MISO, 17 for MOSI, 18
for clock and 19 for active-low chip select. The 19.2 MHz ACPI setting
identifies the target. Software transfer speed depends on MMIO latency.
The driver saves the pin settings and output latches, initializes chip
select high first and restores the pins on shutdown or setup failure.
It releases chip select after a timeout and refuses further transfers
until the next power cycle. It leaves the GENI mode and GSI events alone.

`GPIO SPI` indicates that pin configuration succeeded. The separate
`GPIO` row can still show Code 28 because the Windows GPIO controller
driver is absent. Look for `Chip=0E326503`, touch stage 10, a started HID
device and a response to a finger. `GpioIdle` packs the output latch and
input sample of GPIO 16 through 19 in successive nibbles, starting at
the low end. `ProbeBytes` contains the first four bytes of the first
read on the wire. `FrameUs` measures the first large frame in microseconds.
Set both SPI policy values to zero to stop at step 3 on a FIFO-disabled
engine without changing the pins.

THP9 pairs `muyuspi` 1.0.0.6 with `nt36xxx` 22.39.10.253. The GPIO
path restores the saved pin controls if setup fails during readback.
The touch driver retains the last coordinates on lift and uses the
normal polling interval for a valid frame with no contacts.

In the test PE, wait for the full-screen crosshair. Hold one finger on
each target for about half a second, then lift it. Repeat the same point
if the crosshair stays put. The first four positions determine an affine
map. An independent fifth target checks it. The monitor also checks a
20-row shift of the 40-row sensor matrix if the first fit fails. With
inconsistent samples, Escape or a 75-second timeout, the original mapping
stays active. Calibration lasts for the current RAM boot.

The monitor appends the five target, raw and Windows pointer coordinates
to `muyu-pe.log` on the PE volume. `Saved=1` means a mapping was written
to the PE registry. Touch the screen again and look for `Cal=1` in the
monitor to confirm the driver accepted it. The diagnostic band follows
the desktop work area when Explorer starts after the two consoles.

The THP9 five-point capture on the Tianma panel confirmed a 20-row
offset. THP10 pairs `muyuspi` 1.0.0.7 with `nt36xxx` 22.39.10.254.
The touch INF supplies the half-swap with an identity affine map.
`Cal=1` should appear automatically. A missing or invalid map still
allows the five-point test. The driver can bridge one missing sample
in an established contact and track a nearby weaker signal for up to
two frames. The active polling delay is 1 ms after the transfer.

THP10 reads the first valid frame with the original GPIO timing.
Subsequent 5,435-byte reads use ordered ARM64 register accesses with
data memory barriers around the MISO sample. After two consecutive
bad headers the driver reverts to the original timing until the next
D0 entry. Short reads and writes keep their original timing. DMA
remains disabled on the FIFO-disabled engine.

Drag across the middle of the panel for ten seconds, try quick taps
and then lift both fingers after a two-finger gesture. `Fast=1` means
the faster transfer path is selected. `Active` shows the average interval
between consecutive active polls in milliseconds. The PE records up to
four additional snapshots at least 15 seconds apart after activity.
Compare `FrameUs`, `FastFrameUs` and `ActiveUs` in `muyu-pe.log`.
`BadFrames` counts failed reads or header checks. `WeakFrames` counts
weak matches, `Bridged` counts recovered gaps and `ReportErrors` counts
HID reporting failures on valid frames.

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
    -OutDir pe-work/thp10 -SignThumbprint $thumbprint
.\tools\build_muyu_touch.ps1 -LlvmBin $llvm -Wdk $wdk -Firmware $firmware `
    -OutDir pe-work/thp10/drivers/nt36xxx -SignThumbprint $thumbprint
.\tools\build_muyu_devices.ps1 -Zig zig -OutDir pe-work/thp10 -CheckHost
```

Use the DISM procedure above to install both new packages in a test copy
of the image. After committing the copy to `pe-work/thp10/serviced.wim`, run

```powershell
python tools/pe_patch.py --wim pe-work/thp10/serviced.wim --out pe-work/thp10/muyu-thp10.wim `
    --work pe-work/thp10/overlay --monitor pe-work/thp10/muyu-devices.exe `
    --drivers pe-work/thp10/drivers --touch-test --fifo-test pe-work/thp10/muyuspi
```

Use a clean PECMD image with the test certificate installed. Set `$firmware`
to the Tianma firmware path. The two packages are
`pe-work/thp10/muyuspi/muyuspi.inf` and
`pe-work/thp10/drivers/nt36xxx/nt36xxx.inf`. If starting from a copy of
a previous test, identify and remove both older SPI and touch packages
by their published OEM names in that copy first.
The patcher updates the `X:\Drivers` fallback packages
and System32 markers. Only DISM changes the offline DriverStore.
Verify the final WIM and use a separate one-time test-signing entry.

`SpiLoad` tracks SPI startup before the first hardware access. Zero means no
entry was recorded. Values 1 through 5 indicate entry into `DriverEntry`,
successful `WdfDriverCreate`, entry into `AddController`, successful
`WdfDeviceCreate` and successful `SpbDeviceInitialize`, respectively.

The last row reports the furthest `Step` reached in the current power
cycle. `Rev` is the low 16 bits of the GENI firmware revision. `SpiErr`
records the SPI failure. The two numbers after `Touch` are the touch
driver's `Load` and `Stage`. `Err` belongs to that driver.
In `muyu-pe.log`, `Mode=00000001` selects DMA and `Loop=00000000`
indicates a successful loopback. `TxStatus`, `RxStatus`, `GeniStatus`,
`DmaDebug`, `TxCount`, `RxCount` and `Length` describe the loopback or
the failed transfer. `AfterReset` records DMA state after error recovery.

| Step | Evidence |
| --- | --- |
| 0 | No driver progress recorded |
| 1 | Resource check started |
| 2 | Clock branches ready |
| 3 | Clock rate selected |
| 4 | SPI protocol and FIFO dimensions accepted |
| 5 | Pins and controller ready, including loopback in DMA mode |
| 6 | SPB target connected |
| 7 | Write completed |
| 8 | Read completed |
| 9 | Read of at least 5,435 bytes completed |
| 10 | First valid fast GPIO frame received |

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
the unplugged state. An initial DFP reading defers the default peripheral
request until the power protocol reports a PC connection.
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
THP6 sends the controller initialization event on detached starts as well
as UFP starts. THP5 skipped it when detached and Windows reported Code 10
on xHCI. Use the `USB PMIC` lines to compare Type-C, DCDC and repeater
readings before and after negotiation. Access uses the read-only SPMI
observer. The last byte for `PPID=72B` is the Type-C mode register.

The muyu firmware carries the vendor `GLinkDxe` as a raw FV section.
On a detached start with no CC orientation, VBUS or active source, it
loads the transport after console setup and checks the PMIC GLINK
protocol revision. It queries UCSI 1.x capabilities and requests dual
power or data roles only where supported. The port must still be idle
before each command. The firmware never forces VBUS. A PC connection
at boot skips this negotiation for the entire boot. For a host test,
disconnect the PC before starting the tablet. If a detached start stalls,
try a boot with the PC connected and retrieve `muyu-boot.log` via Mass Storage.

THP6.1 handles the muyu IPCC interrupt before starting GLINK. The device
tree routes IPCC to level-high SPI 229 (GIC ID `0x105`). The firmware
registers a handler, masks this source and checks its state before using
the vendor polling path. If the source is re-enabled, the handler masks
it before EOI. An existing handler or a failed mask check skips GLINK.
The handler leaves IPCC messages for the vendor transport.

THP6.2 bounds polling in the muyu `PmicGlinkDxe` driver. Five loops
compare byte counters against 999, so they can wrap indefinitely when
the remote endpoint stays silent. The platform pre-build step verifies
the original driver's SHA-256 and changes the retry comparisons in a
build copy. Link, channel, transmit and response waits each allow 100
polls with a 10 ms stall on retry. This also shortens the separate
32-bit response loop. The vendor error paths remain intact. If the
connection fails, the boot manager skips UCSI and proceeds to the menu.

THP8 targets the slot A installation on muyu. The stock device tree routes
the `PMIC_RTR_ADSP_APPS` channel through the ADSP SMEM transport. When
the port is idle, the firmware checks the vendor PIL image records in
IMEM and skips loading if an image overlaps the ADSP or DTB carveout.
The build selects `modem_a` for `FULL_ADSP` and its `FULL_ADSP_DTB`
prerequisite in a copy of the vendor configuration. It preserves the
vendor memory ranges, image paths, proxy and authentication process.

Before calling PIL, EFI checks for a single non-removable GPT volume
named `modem_a`, the PIL protocol, the ADSP proxy, matching partition
selectors and two ELF metadata files opened for reading. It temporarily
exposes the real GPT entry to the vendor partition lookup when needed.
The `UCSI ADSP PIL` result reports the load attempt. `Already Started`
means the memory was occupied and the loader was skipped. GLINK can still
try the existing endpoint if the port remains idle.

THP8 distinguishes four `UCSI PMIC Connect` failures in the build copy
of `PmicGlinkDxe` while retaining the bounded waits.

| Result | Failure |
| --- | --- |
| Not Ready | Link callback registration |
| No Response | ADSP transport did not come up |
| Not Found | PMIC channel open request |
| Time Out | PMIC channel did not become open |

THP8 stopped at `ADSP config mismatch` before loading the ADSP. The
vendor parser normalizes the image names to `full_adsp_dtb` and
`full_adsp` while preserving the `FULL_ADSP_DTB` dependency string.
THP9 checks those exact values along with the subsystem IDs, image paths,
load flags, carveouts, partition selectors and proxy GUIDs.

For the THP9 baseline, start with the port empty. Check for `USB THP9`, `UCSI IPCC IRQ=105
Poll=Success`, `UCSI ADSP PIL`, `UCSI GLINK`, `UCSI PMIC Connect` when opening a new
channel, `UCSI reading version` and `UCSI DRP` in `muyu-boot.log`. The `IPCC`
counter records handler invocations. Zero is expected if the source
remained masked. Attach the hub at BootMenu and compare `TypeC Ready`,
`Vbus` and USB interface counts. Successful command completion alone
does not prove a hub has power.

On THP9 the ADSP loaded and the PMIC channel timed out. A hub attached
at BootMenu still enumerated in EFI and PE. A hub attached during
power-on produced a gray screen with no conclusive failure marker.

THP10 schedules `UsbConfigDxe` from the BDS firmware volume after
console setup and the ADSP checks. A build copy skips the immediate
attach callback during driver initialization and keeps the periodic
100 ms poll. For a pre-attached host the PIL path requires the same
DFP role and CC orientation on each check, no sink, no detected VBUS
and no active source. UCSI role commands require an idle port. A PC
connection skips the ADSP load. The firmware never forces VBUS.

Test with an unpowered hub attached before boot, then repeat with the
port empty and connect the hub at BootMenu. Compare `USB THP10 console
connected`, `USB before dispatch`, `UCSI ADSP PIL`, `USB dispatch
result`, `USB first poll window passed`, `TypeC Menu` and `USB Ready`.
If the screen stays gray, disconnect the hub and reboot with the PC
cable attached to retrieve both logs through Mass Storage.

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
