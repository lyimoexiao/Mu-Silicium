##
#
#  Copyright (c) 2011 - 2022, ARM Limited. All rights reserved.
#  Copyright (c) 2014, Linaro Limited. All rights reserved.
#  Copyright (c) 2015 - 2020, Intel Corporation. All rights reserved.
#  Copyright (c) 2018, Bingxing Wang. All rights reserved.
#  Copyright (c) Microsoft Corporation.
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
#
##

################################################################################
#
# Defines Section - statements that will be processed to create a Makefile.
#
################################################################################
[Defines]
  PLATFORM_NAME                  = muyu
  PLATFORM_GUID                  = 1CE99A96-0D60-4CB7-A86F-0F1702198487
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/muyuPkg
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = RELEASE|DEBUG
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = muyuPkg/muyu.fdf
  USE_CUSTOM_DISPLAY_DRIVER      = 0

  #
  # 0 = SM8635
  # 1 = SM7675
  #
  SOC_TYPE                       = 0 

!include PalawanPkg/PalawanPkg.dsc.inc

[PcdsFixedAtBuild]
  #
  # DDR Memory
  #
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x80000000

  #
  # UEFI Stack
  #
  gArmPlatformTokenSpaceGuid.PcdCPUCoresStackBase|0xA760D000
  gArmPlatformTokenSpaceGuid.PcdCPUCorePrimaryStackSize|0x40000

  #
  # SMBIOS
  #
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemManufacturer|"Xiaomi"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemModel|"Pad 7 Pro"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"muyu"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"Pad_7_Pro_muyu"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemBoardModel|"Pad 7 Pro"

  #
  # Simple Frame Buffer
  #
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferWidth|3200
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferHeight|2136
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferColorDepth|32
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferEdid|{0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0x36,0xB9,0x81,0x00,0x00,0x00,0x00,0x00,0xFF,0x22,0x01,0x04,0xA0,0x18,0x10,0x78,0x06,0xEE,0x91,0xA3,0x54,0x4C,0x99,0x26,0x0F,0x50,0x54,0x00,0x00,0x00,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x01,0x04,0xAD,0x80,0xA0,0xC0,0x58,0x3D,0x80,0x30,0x20,0x3A,0x00,0xEF,0xA3,0x00,0x00,0x00,0x1A,0x00,0x00,0x00,0xFC,0x00,0x6D,0x75,0x79,0x75,0x20,0x4F,0x38,0x31,0x0A,0x20,0x20,0x20,0x20,0x00,0x00,0x00,0x10,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x10,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xBC}

  #
  # Platform PEI
  #
  gQcomPkgTokenSpaceGuid.PcdPlatformType|"LA"
  gQcomPkgTokenSpaceGuid.PcdSkipSdCardInit|TRUE
  gSiliciumPkgTokenSpaceGuid.PcdForceBootManager|TRUE
  gSiliciumPkgTokenSpaceGuid.PcdLogUsbDevices|TRUE
  gSiliciumPkgTokenSpaceGuid.PcdLogPciDiagnostics|TRUE
  gSiliciumPkgTokenSpaceGuid.PcdMuyuRadioDiagnostics|TRUE
  gSiliciumPkgTokenSpaceGuid.PcdMuyuPanelHandoff|TRUE
  gSiliciumPkgTokenSpaceGuid.PcdRequirePeLogMarker|TRUE
  gSiliciumPkgTokenSpaceGuid.PcdUseUsbTypeCPartner|TRUE
  gSiliciumPkgTokenSpaceGuid.PcdUsbSpmiArbiterBase|0x0C400000
  gSiliciumPkgTokenSpaceGuid.PcdUsbGlinkInterrupt|0x105
  gSiliciumPkgTokenSpaceGuid.PcdUsbAdspPilInfo|0x1468094C

[LibraryClasses]
  #
  # Memory Libraries
  #
  MemoryMapLib|muyuPkg/Library/MemoryMapLib/MemoryMapLib.inf

  #
  # QCOM Libraries
  #
  ConfigurationMapLib|muyuPkg/Library/ConfigurationMapLib/ConfigurationMapLib.inf

[LibraryClasses.common.DXE_DRIVER]
  MuyuPciCoreLib|muyuPkg/Library/MuyuPciCoreLib/MuyuPciCoreLib.inf

[LibraryClasses.common.DXE_RUNTIME_DRIVER]
  DebugLib|MdePkg/Library/BaseDebugLibNull/BaseDebugLibNull.inf
  SerialPortLib|MdePkg/Library/BaseSerialPortLibNull/BaseSerialPortLibNull.inf
  ReportStatusCodeLib|MdePkg/Library/BaseReportStatusCodeLibNull/BaseReportStatusCodeLibNull.inf

[Components]
  #
  # ACPI Tables
  #
  muyu/AcpiTables.inf

  #
  # PCIe RC0: the platform library performs the documented RC0 bring-up before
  # the generic host bridge publishes PciRootBridgeIo.  The platform PciLib is a
  # guarded backend over the linear 2 MiB CFG0 ECAM at 0x60100000.
  #
  MdeModulePkg/Bus/Pci/PciHostBridgeDxe/PciHostBridgeDxe.inf {
    <LibraryClasses>
      PciHostBridgeLib|muyuPkg/Library/MuyuPciHostBridgeLib/MuyuPciHostBridgeLib.inf
      PciSegmentLib|MdePkg/Library/BasePciSegmentLibPci/BasePciSegmentLibPci.inf
      PciLib|muyuPkg/Library/MuyuPciLib/MuyuPciLib.inf
  }
  MdeModulePkg/Bus/Pci/PciBusDxe/PciBusDxe.inf
