# muyu ARM64 diagnostic WinPE

THP18 starts from the Microsoft ARM64 ADK WinPE 26100 image for a FAT32
USB drive. It works independently of the tablet's Android partitions.
Use an empty local output directory for each build. Keep stock firmware,
personal calibration, signing keys and Windows images outside Git.

## Build and verify

Use separate local checkouts for these inputs. Preserve upstream file
line endings when cloning the reference trees, since several build
scripts verify the original byte digests.

| Local path | GitHub repository | Tested commit |
| --- | --- | --- |
| `drivers/muyu-touch` | `lyimoexiao/nt36532e_win` | `89aaa40470429712b763f87941468b30d58fc42f` |
| `pe-work/uke-ref` | `MuxYang/uke-woa-repository` | `7051f4a6b0376fd01fc9b2f9d90ec65c7d826060` |
| `pe-work/uke-latest` | `MuxYang/uke-woa-repository` | `f9953984fd1254c415e3fbd524ccf7cf45a3f283` |
| `pe-work/uke-efi` | `MuxYang/Mu-Silicium-uke` | `739df8f9674268f9f167a7c53f81a0ddc8aef153` |
| `pe-work/gpu/kmd` | `MuxYang/uke-woa-adreno732` | `72450021b60d7e5e748636610caaa2d409ac88fc` |

Build the firmware with the pinned `Silicium-ACPI` submodule. The five
I²C controllers require a `GCLK` method and each expects exactly two
memory resources plus its own interrupt. The main table already includes
the AWID connections. Loading the separate AWID SSDT would duplicate them.
The driver scripts use the ARM64 WDK and SDK 10.0.26100.0. The touch
build requires `novatek_nt36532_o81_fw_tm.bin` from the Tianma device.
Keep the locally extracted ODM, vendor and DSP images outside the kit.
See `Resources/Drivers` for each component's additional build inputs.

Set `$adk` to the ADK `Windows Preinstallation Environment\arm64` folder.
Use `$kit` for the local package directory. It contains `muyuspi`, the
other signed packages in `drivers`, and `Muyu` for the ARM64 diagnostic
tools and the optional `Graphics\Adreno735` package. `$cert` is the
public certificate matching the package signer. The full kit check also
requires the GPU package. It disassembles the active DSDT, checks shared
and exclusive resources and verifies each INF against the board IDs.

The WinPE build uses elevated DISM. Only the output BCD and offline
certificate stores receive the test settings. Supply a matching ARM64
Windows image for MMC and an ARM64 DXCore 26100.2454 for the optional
graphics test. The importer checks pinned digests and PE dependencies.
For a build without graphics omit `--dxcore` and the graphics folder,
and pass `--without-graphics` to `check_muyu_resources.py`.

```powershell
.\tools\build_muyu_devices.ps1 -Zig zig -OutDir $kit -CheckHost
zig cc -O2 -UNDEBUG -Idrivers/muyu-touch/Include tools/check_muyu_touch.c -o pe-work/check-touch.exe
if ($LASTEXITCODE) { throw 'Touch check failed to build' }
.\pe-work\check-touch.exe
if ($LASTEXITCODE) { throw 'Touch tracking check failed' }
python tools/check_muyu_spi.py --reference pe-work/uke-ref
if ($LASTEXITCODE) { throw 'SPI clock check failed' }
python tools/check_muyu_resources.py --packages $kit
if ($LASTEXITCODE) { throw 'Resource check failed' }
python tools/check_muyu_gclk.py "$kit\drivers\muyui2c\muyui2c.sys" "$kit\drivers\muyuspb\muyuspb.sys"
if ($LASTEXITCODE) { throw 'Controller clock interface check failed' }
$manual = 'muyupower','muyulight','muyuadsp','muyuspb','muyui2c','muyukbd','muyuuart5','muyuuart10','muyuawid'
.\tools\build_muyu_winpe.ps1 -Arm64 $adk -Packages $kit -Certificate $cert `
    -Manual $manual -Output pe-work\adk-base
python tools/add_muyu_mmc.py --install $install --winpe pe-work\adk-base\Media\sources\boot.wim --vhf `
    --monitor "$kit\muyu-devices.exe" --dxcore $dxcore --output pe-work\adk-test\boot.wim
if ($LASTEXITCODE) { throw 'MMC integration failed' }
.\wimlib\wimlib-imagex.exe verify pe-work\adk-test\boot.wim
```

Use the base `Media` tree with the **verified** second WIM replacing
`sources\boot.wim` in a separate release copy. Both BCD RAM disk entries
refer to this same path. Keep `muyu-diag.tag` and `muyu-boot.log` at
the volume root. Do not add the historical PECMD overlay to this image.

## Startup and diagnostics

The USB loader uses `bootmenupolicy Legacy` and `displaymessage Recovery`
on the default entry in the offline BCD. These settings select the
`Please wait` title and a horizontal progress bar during RAM disk loading.
The bar clears when the boot manager finishes loading the image. The
firmware BootMenu and the default Windows loader remain unchanged.

THP18 uses `--vhf` to supply the Microsoft `MsHidKmdf.inf` include
and the missing `vhfdevice.NT` service binding in a copy of the PE hive.
The importer checks the ARM64 26100.1 files and keeps the PE driver
binaries. Verify both `VHF\HID_DEVICE_SYSTEM_VHF` children in the
inventory after `check`. The power and Hall parent services can start
even when SetupAPI fails to configure the children with `0xe0000219`.

`startnet.cmd` launches VDS and `muyu-devices.exe --launch` before
`wpeinit`. Both MMC processes launch in parallel.
Device Manager occupies the left half and Disk Management the right.
The strip underneath shows started and present devices, the service name
or a Device Manager problem code and NTSTATUS. It refreshes every three
seconds. The launcher tracks its own MMC processes for up to one minute
and adjusts the layout when the desktop work area changes. Each failed
console gets its own read-only fallback pane.

The scripts use `muyu-devices.exe --diagnostic-drive` to identify one
FAT32 drive with `muyu-diag.tag`, `muyu-boot.log` and `sources\boot.wim`.
If no unique drive letter exists, script logs stay on the volatile `X:`
RAM disk. The native logger can also use a hidden FAT32 volume with these
files. It searches volume GUIDs and `GLOBALROOT\Device\HarddiskVolumeN`
paths and appends snapshots to `muyu-pe.log`.
The last row shows `FAT32=scan` during discovery and `FAT32=OK` after a successful write. A dash means
there is no result yet. `E1168` means no matching volume was accessible.
`muyu-devices.exe --report`
prints one snapshot without writing to the PE partition.

Only `muyuspi` and `nt36xxx` enter the offline DriverStore. They retain
the GPIO fallback and raw 20-row rotation. Leave SE DMA disabled until
the IOMMU route has been verified. The remaining twelve packages under
`X:\Drivers` are for manual tests. The GPU kit is separate.

`muyuspi` 1.0.0.15 checks the QUP0 vote register before and after writes.
It preserves wrapper votes while another serial engine is active and
rechecks deferred votes on later D0 cycles. `muyui2c` and `muyuspb`
1.0.0.2 query the wrapper through ACPI. These packages and the UART
drivers must remain readers of shared clock state. The SPI clock update
assumes a single writer. An additional clock writer would need arbitration.
The SPI driver checks up to 32 frames before trying ordered reads.
`TrialGuard=1` uses the payload checksum. Both THP16 boots showed
`PayloadConfirmed=0` and inconsistent sums on the `0x4BF` format.
`TrialGuard=2` allows a timing comparison after eight matching type 3
headers with plausible matrix values. It leaves checksum trust unset.
Compare `ShapeRejects`, `PayloadDrops`, `ShortMismatch` and `OrderedReject`.
The comparison requires eight equal-length pairs, at least six wins and
a median improvement of at least 5% with the default `AllowGpioV14=1`.
After a successful short read and completion of the trial, SPI can end a
transfer at byte 320 if the signature or complement is invalid. A failed
recovery disables early termination for the rest of that D0 session.
`EarlyRejects`, `EarlySavedBytes`, `EarlyRecoveryUs` and `EarlyFailures`
describe the transport. Check `MaxBadGapUs` separately for contact gaps.
After two bad headers, eight consecutive valid finger frames in slow
mode allow one return to fast reads per D0 session.

`nt36xxx` 22.39.18.1 rotates matrix rows before contact detection,
reserves contact IDs pending a lift and excludes pen packets from touch.
After eight valid `0x4BF` type 3 frames the client requests 5136 bytes.
Including the SPI prefix this reduces each transfer from 5435 to 5138
bytes. A failed transfer or change of format returns the next poll to
full length. Both layers reject word counts other than `0x4BF` and
`0x509` and check the transfer length before decoding. After eight
successful short reads, one isolated data error can be reconfirmed with
one valid full read. Check `FastRecoveries`, `ActiveBadFrames`,
`MaxServiceUs`, `ShortActive`, `ShortReads`, `ShortFallbacks`,
`LastShortStatus` and `LastFrameBytes`. A successful active poll taking
at least 1 ms requests a 100 µs timer delay. Idle and error backoff remain.
The tracker allows one missing sample at the start of a single-finger
gesture and uses displacement and timing to handle rapid turns. Weak
samples cannot create contacts. Check fast reversals across the middle,
a quick lift followed by a separate tap, and a two-finger drag. The
first-gap radius now reaches 1024 pixels for strong samples without a
prior velocity estimate. Two taps close together can resemble a swipe.
Compare `ActiveUs` and `MaxActiveUs` against the last THP17 sample
of 43665 and 90011 µs. THP18.1 keeps the THP18 log label. Check
the SPI and touch INF versions to distinguish it from the initial build.

The monitor shows `Active` and `Max` in milliseconds. `Long` counts
single-finger matches of at least 800 pixels. `Swap` counts single-finger
ID replacements, including separate taps with no observed lift. `Forced`
counts releases after three invalid or pen frames. `HIDerr` counts report
failures. Compare changes during one gesture against the prior reading.
`muyu-pe.log` records the last replacement interval in microseconds and
squared distance in pixels, plus empty-frame lifts and pen frames.
`GapMatches` and `OnsetRecoveries` count successful tracking across a
missing sample. `LastChangeFlags` and `LastChangeStep2` describe the
previous contact on the most recent ID replacement.
After four activity snapshots the monitor can save up to twelve more
on the first long match, a replacement, a forced lift or a report error.
Automatic snapshots are spaced at least 15 seconds apart.

| Command in ARM64 PE | Action and evidence |
| --- | --- |
| `muyu-pe-init adk` | Refresh inventory and SPI/touch status. Inspect `muyu-inventory.log`, `muyu-pe.log` and SetupAPI. |
| `muyu-pe-init off` | Record a final device report in `muyu-shutdown.log` and request shutdown via Wpeutil. If Wpeutil returns, record its exit code. Check actual power state separately. |
| `muyu-pe-init check` | Run `observe`, `muyu-sensors all` and `adk` in sequence. Save command exit codes in `muyu-check.log`. Check individual readings even when commands succeed. GPU, UART and I²C remain manual. |
| `muyu-pe-init observe` | Load the ADSP and PMIC observers. Log passive SSC data, Type-C, BCL, S1B/S2B, buttons and RTC to `muyu-observe.log`. Missing backlight does not invalidate PMIC samples. |
| `muyu-sensors all` | Probe GPIO 99/100, the Hall sensor and TSENS. Inspect the one-time radio pin snapshot in `muyu-sensors.log`. |
| `muyu-gpu-test run` | Load the render-only Adreno driver once and check D3D11 hardware readback. Run last. Allow up to 90 seconds for display recovery and log writes before rebooting PE. |

The observer reuses a running service when the ACPI instance and service
name match. If `check` returns `observe=1`, read the summary in `muyu-observe.log`.
`ADSP-load` and `Power-load` are driver load results. A failed load
leaves the corresponding queries marked `skipped`. `ADSP=3` or `SSC=8`
calls for checking the shared memory state and FIFO issue flags. The
`Power-mask` bits indicate missing BCL (1), Type-C (2) and backlight (4)
readings. Missing only the backlight is expected with the I²C drivers
unloaded and does not fail `observe`.

The GPU test stages eight runtime files from `X:\Muyu\Graphics\Runtime`
on the RAM disk. Existing system DLLs are never replaced. Normal boot
uses Basic Display. D3D11 readback does not exercise composition or video
decode. The manual test consumes a one-shot 3D request. External DP
and direct retimer access are disabled in the kernel build. The GPU
builder keeps the modified KMD sources, AGPL license and upstream notice
in its local `source` directory. Keep those with the local test build.
This repository omits the binary kit, UMDs and proprietary firmware.
On THP15.1 the Adreno 735 completed four D3D11 color readbacks while
the internal screen went dark. Output enumeration returned `887A0002`
and the desktop changed from 3200×2136 to 2560×1600. THP16 reported
Code 43 and lost the primary screen before the D3D11 test.
THP17 `2.18.4.6` keeps zero display sources and children. It restores
`FlipOnVSyncMmIo` for WDDM 2.7 capability validation. It has no scanout
backend. The loader checks the exact unbound GPU instance and the running
BasicDisplay device in ARM64 WinPE. During `drvload` it temporarily sets
`Control\GraphicsDrivers\DisableAutoAcpiPostDeivce` to 1 and then restores
the prior state. This undocumented spelling matches the ACPI selection
path in ARM64 dxgkrnl 10.0.26100.1. Recheck it before changing PE builds.

On THP17 the tablet completed four D3D11 clear and readback passes on
Adreno 735. BasicDisplay stayed at 3200×2136 and reported 64 Hz. This
value does not measure panel timing. The older DPU log shows two
1600×2136 pipes reading the same base, with the right source at x=1600.
Applying another byte offset would shift that half twice. Compare `GOP Menu`
and `GOP Ready` in `muyu-boot.log` for a stable BGRX framebuffer at
`0xE3940000`, 3200 pixels per line and 27340800 bytes. These are GOP
metadata only. Native display ownership and dual DSI timing remain untested.

THP18 also draws a shaded triangle using embedded Shader Model 5 bytecode.
The probe checks all 9216 shaded and 19825 background pixels, then uses
GDI to show the readback on BasicDisplay for three seconds. Look for red
at the upper left, green at the upper right and blue at the lower left
on black. Check both sides of the center seam and the restored desktop.
The paint result cannot establish whether either half lit up.

Hardware readback requires both devices to start and three stable native
samples. Loss of the primary screen triggers a recovery attempt limited
to `ACPI\MYUG0735\0` bound to Adreno735 and `ROOT\BasicDisplay\0000`
bound to BasicDisplay. The latter can only restart after confirmed GPU
disablement. Code 5 indicates native mode returned after loss, 6 a PnP
failure, 7 unconfirmed recovery and 8 an install timeout. Code 9 indicates
driver setup failure, 10 a failed rendering probe and 11 a failed preview
after successful readback. Only code 0
passes. Check physical output as well as `muyu-gpu.log`,
`muyu-gpu-setupapi.log` and `muyu-adreno735.log` across sessions.

`PCI roots` counts started and present ACPI PCI roots. `MCFGBytes` and
`IORTBytes` report the table lengths returned by Windows. `WLAN_ID` shows
the first matching `17CB:1107` device ID without its instance suffix.
Service flags indicate registry configuration only. Compare EFI `Radio`
lines with `RadioPinValid` and `BtUartMuxMask` after `muyu-pe-init check`.
`ACPI\MYUU0010\a` identifies UART10. Its presence alone says nothing
about Bluetooth HCI. THP17 records separate ACPI and PCI bus inventories
in `muyu-inventory.log`. The THP17 capture still lacked a PCI root and WLAN
endpoint. THP18 includes ARM64 WinPE-RNDIS for USB tethering tests.
It lacks WiFiCx, NativeWifiP, WlanSvc, qcwlan and BTHPORT. See
`Resources/Drivers/muyu-radio/PCIE.md` for RC0 requirements.

The I²C diagnostics default to `EnabledBuses=0` and `ArmOnce=0`.
Keep them disabled until bus ownership, power and pins are confirmed.
`aw-query.exe` targets amplifier identity only. UART, keyboard, ADSP,
audio, camera, pen, wireless and graphics still need hardware work or
validation. See the individual directories under `Resources/Drivers`.

## Historical troubleshooting

The following notes describe earlier experiments. Old BCD entries,
QC SPI packages and PECMD test flags are not part of THP18.

### Boot driver matching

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

### Touch and USB tests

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

### SPI4 startup and touch diagnostics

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

THP14 pairs `muyuspi` 1.0.0.11 with `nt36xxx` 22.39.14.0. The touch
driver assigns contacts jointly using their measured positions and
recent motion. Motion estimates only affect matching. The driver keeps
the 20-row correction and suppresses movement within two pixels of an
established contact. Test accelerating drags across the seam, crossing
two fingers and lifting one finger while the other keeps moving.

After a valid initial frame, SPI4 alternates eight pairs of full reads.
`BarrierMedianUs` measures the original fast path. `OrderedMedianUs`
measures the ARM64 STLR, LDAR and STR sequence. `OrderedRead=1` requires
at least six wins and a median at least 1% lower. The trial and selected
ordered path check both the header and the payload sum for lengths
`0x4bf` and `0x509`. `OrderedReject` records 1 for an invalid header,
2 for an unknown length or 3 for a checksum mismatch. A failure ends the
trial or disables the ordered path until the next D0 entry. An invalid
ordered sample is discarded. The original barrier method keeps its
existing header checks. `FastSamples` and `FastMeanUs` describe the
first window after selection. Compare `ActiveUs` on the device before
drawing conclusions about the reporting rate.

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

THP12.1 guards the muyu xHCI PCI emulation driver against probing a
second host while the first controller is present. The build also keeps
the USB configuration handles for each role across driver disconnects.
The firmware still requests VBUS shutdown on host detach and disconnects
the controller drivers. The ARM64 simulation uses mocked boot services
and power callbacks. Real hub removal and reinsertion need hardware tests.

For a baseline test, wait for BootMenu, disconnect the PC cable and
connect the hub with the diagnostic USB stick. Wait 5–10 seconds and
select USB Storage. Keep the stick connected while booting or writing
logs. On a separate boot, try reconnecting an empty hub at BootMenu
before adding the stick. Check `muyu-boot.log` on the stick for
`USB THP12.1`, `USB single host guard=Success`, `TypeC Ready` and
`USB Ready`. `ConfigHandles` counts all USB configuration handles,
including the initial protocol. Repeated use of the same roles should
leave this count stable. `Duplicate` counts blocked probes up to that
log line. A later probe during USB Storage boot can appear only on screen.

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
