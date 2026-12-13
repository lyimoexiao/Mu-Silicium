# muyu ARM64 WinPE sensor diagnostics

THP16 uses `uke_gpio` version `1.0.12.3` and Hall and TSENS version `1.0.12.2` on English ARM64 Windows PE 26100. All three packages are demand-start diagnostics. THP15.1 reported two Hall inputs and 35 TSENS channels. Operation across power transitions remains unverified.

| Package | Sole ACPI match | Measurement and scope |
| --- | --- | --- |
| `uke_gpio` | `QCOM050D` | GPIOClx input provider for TLMM 99/100 only. Requires the existing `0x0F100000` resource of length `0x300000` and controller interrupt. Retains only `0x0F163000` and `0x0F164000` read-only. Refuses output, pin remux, pull changes and interrupt routing. |
| `uke_hall` | `MYUH0001` | Two distinct GPIO input connections in lid, tablet order. Active-low polling, debounce and VHF HID telemetry. Native lid events, sleep requests and changes to Windows slate mode are disabled during diagnosis. |
| `uke_tsens` | `MYUT0002` | Read-only TSENS v2 sampling for 14 + 16 + 5 channels. Checks the six `0x1ff` resources and their addresses before any reads. No thermal throttling, trip programming or controller enable writes. |

The GIO0, HALL and TSEN resources in the current compiled DSDT agree with `Resources/DTBs/muyu.dts`. Keep `_DEP` and both input-only `GpioIo` descriptors. The 10 reports from `usb-135752` show Code 28 on GPIO and TSENS, no Hall devnode and no sensor install in the captured SetupAPI log. The PE builder copies the three packages, while its normal ADK startup path only binds SPI and touch. A deferred Hall devnode is consistent with the GPIO dependency. The reason for its absence remains unconfirmed until GPIO starts. The reference Qualcomm inbox `qcgpio_i.inf` targets `QCOMFFEB`, which does not match this controller.

## Radio snapshot

When preparing the GPIO controller, `radio-pins.inc` maps each of pins
33, 34, 35, 40–43, 80, 81, 118 and 156 temporarily with read-only,
uncached access. The driver samples control, data and control again,
then unmaps the window. `RadioPinValid` follows that pin order from bit 0.
`0x7FF` means all eleven readings succeeded. `BtUartMuxMask=0xF`
requires four valid pins with UART10 function 1 and local ownership.
These values describe a single preparation attempt. On a failed restart
the previous snapshot can remain in the registry. Use a fresh PE boot,
verify GPIO started and check `PrepStatus` and the validity bits before
interpreting pin levels. GPIO levels alone cannot establish supply voltage.

## Packaging

Build from the repository root with the verified `uke-woa-repository` snapshot, LLVM, Visual Studio linker and WDK/SDK 26100. Use the test signer already provisioned for the target PE.

```powershell
$llvm = (Get-Item .tools/llvm-*/clang*/bin/clang-cl.exe).DirectoryName
$thumbprint = (Get-PfxCertificate -FilePath pe-work/muyu-driver-test.cer).Thumbprint
./tools/build_muyu_sensors.ps1 -LlvmBin $llvm -Wdk .wdk/c -Reference pe-work/uke-ref -OutDir pe-work/sensors-next -SignThumbprint $thumbprint
```

The build checks each embedded signature, the pinned signer and the INF and SYS digests in each signed catalog. These checks do not grant trust to the signer on the build machine. The checked PE has test signing enabled, the signer in its offline ROOT and TrustedPublisher stores, KMDF 1.33, GPIOClx0101, acpiex, VHF and HIDClass. Its previous boot log showed April 1, 2024. The test certificate starts December 12, 2026. Record the PE clock and inspect SetupAPI for certificate validity errors if `drvload` fails. The earlier log contains no evidence that signature rejection caused Code 28.

For a future diagnostic image, replace the three `X:\Drivers\uke_*` sensor subdirectories only. Copy `Resources/PE/muyu-sensors.cmd` as ASCII CRLF to `X:\Windows\System32`. Run `call "%SystemRoot%\System32\muyu-sensors.cmd" status` after `wpeinit` to log the baseline without loading anything. Use `all` only when deliberately running a combined test. Avoid the older unconditional sensor loader in the same session. No new ACPI fragment is required.

## Future device checks

Run each isolated test from a fresh PE session, keeping the marked diagnostic USB mounted. The script uses the English `pnputil` fields observed on this PE. It refuses a different service or an unknown unbound state. Missing Hall enumeration does not trigger installation on another device.

1. `muyu-sensors status` records the initial PnP state. Logs use `muyu-sensors.log` and `muyu-sensors-setupapi.log` on the volume with `muyu-diag.tag` and `sources\boot.wim`. The fallback on `X:` is volatile.
2. `muyu-sensors gpio` checks `uke_gpio` started, `PrepStatus=0` and `MappedBase=0xf163000`. Inspect `Pin99Ctl` and `Pin100Ctl`. Bits `0x23c` must be clear for GPIO input. Confirm the touch controller, storage and USB still respond. Look for `ACPI\MYUH0001\0` in the after snapshot.
3. `muyu-sensors hall` checks or loads GPIO, waits for Hall, verifies the two GPIO connections, zero read status and a submitted HID report. If absent, keep the PnP and SetupAPI logs and check the Resource Hub connection and GPIO provider before changing ACPI.
4. `muyu-sensors watch` records 20 samples at approximately one-second intervals. Move the cover through open, closed, open, folded back and open, holding each for at least three seconds. The low bit of `HallCurrentRaw` represents GPIO 99, the next bit GPIO 100. Check `HallLidClosed`, `HallTabletMode` and changes in `HallLidCloseCount`, `HallLidOpenCount`, `HallTableEnterCount`, `HallTableExitCount`. A successful watch command alone does not prove physical transitions.
5. `muyu-sensors tsens` checks for resources, enabled controllers and at least one valid temperature. Repeat `status` after 12 seconds with the display on. Expect `ResMask=0x3f` and an increasing `PollCount`. Full coverage additionally needs `EnabledMask=7`, `ValidMaskLo=0xffffffff`, `ValidMaskHi=7` and `ValidSensorCount=35`. A lower count is partial coverage. Review `HwVer0..2`, `Ctrl0..2` and `MaxTempMilliC` before interpreting any zeroes.
6. `muyu-sensors all` tests GPIO and Hall in dependency order and runs TSENS independently. A failed sensor stage returns 1 even if another succeeds. A rejected environment or usage error returns 2.

## SSC prerequisites

Accelerometer, gyroscope and ambient light use a separate ADSP/SSC path. The reference `uke_sensors` DLL is unsuitable for this PE as supplied. No SSC package or substitute hardware IDs are included.

- The local `modem_a` backup lists ADSP and ADSP DTB metadata with 53 and 3 segments respectively. The `dsp_a` backup includes sensor libraries. The ODM `json.lst` names 64 available files. Use the device-specific vendor `sns_reg_config`, ODM configuration and private calibration from the device owner's backup. Do not distribute those files or write to the original `persist` volume.
- `sm8635_default_sensors.json`, `sm8635_lsm6dso_0.json`, `sm8635_stk3bcx_0.json` and `sm8635_sip1328.json` select SoC ID 642. The reference `uke_fastrpc.c` supplies 643. The local BMI26x entry excludes 642. LSM6DSO, STK3BCX and SIP1328 are configuration candidates supported by registry filenames. Sensor identity, orientation and actual data require SSC discovery.
- UEFI reports successful `FULL_ADSP` PIL and GLINK startup, a PMIC connection timeout and missing IORT export. Check Windows ownership and live handoff of SMEM, IPCC and GLINK before using QRTR `IPCRTR`, SSC QMI service 400 or FastRPC. The reference ADSP worker waits for the SoC arbiter. Its FastRPC path needs coordinated SMMU allocation for `0x1004/0x80` and `0x1044/0x20`. No corresponding Windows arbiter, ADSP or SSC stack was found in this image. Preserve the firmware carveouts and avoid a second cold PIL boot.
- The reference `uke_sensors.inf` requires WUDFRd, UMDF 2.33 and SensorsCx0102. The inspected WIM lacks `WUDFRd.inf`, `WUDFRd.sys`, `WUDFHost.exe`, `SensorsCx0102.dll` and `SensorsApi.dll`. Use an ARM64 Windows image with the sensor framework for the UMDF stage. Validate QRTR service advertisement, TFTP service 4096, FastRPC configuration and SUID lookup before enabling streams. Replace the reference's fixed `C:\Windows` and `C:\ProgramData` locations with paths appropriate to the target. Verify accelerometer axes and gravity at rest, gyro units and sign, and separate ambient light channels under controlled illumination.
