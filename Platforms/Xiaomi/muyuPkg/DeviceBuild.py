##
# Copyright (c) Microsoft Corporation.
# SPDX-License-Identifier: BSD-2-Clause-Patent
##

import datetime
import logging
import os
import re
import uuid

from hashlib import sha256
from io import StringIO
from pathlib import Path

from edk2toolext.environment import shell_environment
from edk2toolext.environment.uefi_build import UefiBuilder
from edk2toolext.invocables.edk2_platform_build import BuildSettingsManager
from edk2toolext.invocables.edk2_pr_eval import PrEvalSettingsManager
from edk2toolext.invocables.edk2_setup import (RequiredSubmodule, SetupSettingsManager)
from edk2toolext.invocables.edk2_update import UpdateSettingsManager
from edk2toolext.invocables.edk2_parse import ParseSettingsManager
from edk2toollib.utility_functions import RunCmd


def check_hwio_windows(memory_map: str):
    windows = (
        ("GCC", 0x00100000, 0x00200000),
        ("PCIe AHB", 0x01C00000, 0x8000),
        ("PCIe RSCC", 0x01D00000, 0x15000),
        ("MDSS", 0x0AE00000, 0x00200000),
        ("PCIe AXI", 0x60000000, 0x02000000),
    )
    rows = re.findall(r'\{\s*"([^"]+)"\s*,\s*([^,]+),\s*([^,]+),', memory_map)
    if not rows:
        raise ValueError("Missing muyu memory descriptors")
    for name, address, length in rows:
        start = int(address, 0)
        end = start + int(length, 0)
        for window, base, size in windows:
            if start < base + size and base < end and not (start <= base and end >= base + size):
                raise ValueError(f"{name} splits the {window} HWIO window at {base:#x}, length {size:#x}")


def prepare_pmic_glink(workspace: Path):
    source = workspace / "Binaries/muyu/QcomPkg/Drivers/PmicGlinkDxe/PmicGlinkDxe.efi"
    image = bytearray(source.read_bytes())
    if sha256(image).hexdigest() != "e750298d3a5019d8dfb72a41cd2188298f5847af457d6b32af62c97ffdcced14":
        raise ValueError("Unexpected muyu PmicGlinkDxe revision")

    poll_limit = 100
    for offset in (0x1F5C, 0x20F8, 0x2324, 0x2770, 0x2848, 0x2984):
        if image[offset:offset + 4] != bytes.fromhex("089d0f71"):
            raise ValueError(f"Unexpected GLINK poll comparison at {offset:#x}")
        compare = 0x71000108 | ((poll_limit - 1) << 10)
        image[offset:offset + 4] = compare.to_bytes(4, "little")

    link_register, link_wait, channel_open, channel_wait = 6, 16, 14, 18
    for offset, status in ((0x2304, link_register), (0x23D0, link_wait),
                           (0x20E0, channel_open), (0x2194, channel_wait)):
        if image[offset:offset + 8] != bytes.fromhex("01000014e80f41b2"):
            raise ValueError(f"Unexpected GLINK error path at {offset:#x}")
        image[offset:offset + 4] = (0x52800008 | (status << 5)).to_bytes(4, "little")
        image[offset + 4:offset + 8] = (0xF2F00008).to_bytes(4, "little")

    output = workspace / "Build/muyuPkg/PmicGlinkDxe.efi"
    output.parent.mkdir(parents=True, exist_ok=True)
    if not output.exists() or output.read_bytes() != image:
        output.write_bytes(image)


def prepare_usb_config(workspace: Path):
    source = workspace / "Binaries/muyu/QcomPkg/Drivers/UsbConfigDxe/UsbConfigDxe.patched.efi"
    image = bytearray(source.read_bytes())
    if sha256(image).hexdigest() != "3f156aab9a4542e7244284d7d09eab512159df40820355367316fcf4482d4155":
        raise ValueError("Unexpected muyu UsbConfigDxe revision")
    changes = (
        (0x4974, "00013fd6", "defer the first Type-C poll to the timer"),
        (0x5A48, "280900f9", "reuse the installed peripheral configuration handle after disconnect"),
        (0x5BD4, "280500f9", "reuse the installed host configuration handle after disconnect"),
    )
    for offset, original, purpose in changes:
        if image[offset:offset + 4] != bytes.fromhex(original):
            raise ValueError(f"Unexpected instruction at {offset:#x} while preparing to {purpose}")
        image[offset:offset + 4] = bytes.fromhex("1f2003d5")
    output = workspace / "Build/muyuPkg/UsbConfigDxe.efi"
    output.parent.mkdir(parents=True, exist_ok=True)
    if not output.exists() or output.read_bytes() != image:
        output.write_bytes(image)


def prepare_adsp_pil(workspace: Path):
    source = workspace / "Binaries/muyu/RawFiles/uefipil.cfg"
    config = source.read_bytes().replace(b"\r\n", b"\n")
    if sha256(config).hexdigest() != "af99e1fe3f03a2ab251b9340ad9404add8b3e6b0d9a92487f4b6c0b531584161":
        raise ValueError("Unexpected muyu PIL memory or partition configuration")
    for name in (b"FULL_ADSP_DTB", b"FULL_ADSP"):
        start = config.index(b"[" + name + b"]\n")
        end = config.index(b"\n\n", start)
        section = config[start:end]
        guid = b'PartiGuid = "EBD0A0A2 B9E5 4433 87C0 68B6B72699C7"'
        if section.count(guid) != 1:
            raise ValueError(f"Unexpected partition selector for {name!r}")
        config = config[:start] + section.replace(guid, b"PartiLabel = modem_a") + config[end:]
    output = workspace / "Build/muyuPkg/uefipil.cfg"
    output.parent.mkdir(parents=True, exist_ok=True)
    config = config.replace(b"\n", b"\r\n")
    if not output.exists() or output.read_bytes() != config:
        output.write_bytes(config)


# ####################################################################################### #
#                                Common Configuration                                     #
# ####################################################################################### #
class CommonPlatform ():
    PackagesSupported = ("muyuPkg")
    ArchSupported = ("AARCH64")
    TargetsSupported = ("DEBUG", "RELEASE")
    Scopes = ('muyu', 'gcc_aarch64_linux', 'edk2-build')
    WorkspaceRoot = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
    PackagesPath = (
        "Platforms/Xiaomi",
        "Common/Mu",
        "Common/Mu_OEM_Sample",
        "Mu_Basecore",
        "Silicon/Qualcomm",
        "Silicon/Silicium",
        "Silicium-ACPI",
        "Silicium-ACPI/Platforms/Xiaomi",
        "Silicium-ACPI/Silicon/Qualcomm"
    )

# ####################################################################################### #
#                         Configuration for Update & Setup                                #
# ####################################################################################### #
class SettingsManager (UpdateSettingsManager, SetupSettingsManager, PrEvalSettingsManager, ParseSettingsManager):

    def GetPackagesSupported (self):
        return CommonPlatform.PackagesSupported

    def GetArchitecturesSupported (self):
        return CommonPlatform.ArchSupported

    def GetTargetsSupported (self):
        return CommonPlatform.TargetsSupported

    def GetRequiredSubmodules (self):
        return [
            RequiredSubmodule ("Binaries", True),
            RequiredSubmodule ("Common/Mu", True),
            RequiredSubmodule ("Common/Mu_OEM_Sample", True),
            RequiredSubmodule ("Mu_Basecore", True),
            RequiredSubmodule ("Silicium-ACPI", True),
            RequiredSubmodule ("Silicon/Silicium/OpensslPkg/Library/OpensslLib/openssl", True)
        ]

    def SetArchitectures (self, list_of_requested_architectures):
        unsupported = set(list_of_requested_architectures) - set(self.GetArchitecturesSupported())

        if (len(unsupported) > 0):
            errorString = ("Unsupported Architecture Requested: " + " ".join(unsupported))
            logging.critical (errorString)
            raise Exception (errorString)

        self.ActualArchitectures = list_of_requested_architectures

    def GetWorkspaceRoot (self):
        return CommonPlatform.WorkspaceRoot

    def GetActiveScopes (self):
        return CommonPlatform.Scopes

    def FilterPackagesToTest (self, changedFilesList: list, potentialPackagesList: list) -> list:
        build_these_packages = []
        possible_packages = potentialPackagesList.copy ()

        for f in changedFilesList:
            if "BaseTools" in f:
                if os.path.splitext(f) not in [".txt", ".md"]:
                    build_these_packages = possible_packages
                    break

            if "platform-build-run-steps.yml" in f:
                build_these_packages = possible_packages
                break

        return build_these_packages

    def GetPlatformDscAndConfig (self) -> tuple:
        return ("muyuPkg/muyu.dsc", {})

    def GetName (self):
        return "muyu"

    def GetPackagesPath (self):
        return CommonPlatform.PackagesPath

# ####################################################################################### #
#                         Actual Configuration for Platform Build                         #
# ####################################################################################### #
class PlatformBuilder (UefiBuilder, BuildSettingsManager):
    def __init__ (self):
        UefiBuilder.__init__ (self)

    def AddCommandLineOptions (self, parserObj):
        parserObj.add_argument('-a', "--arch", dest="build_arch", type=str, default="AARCH64", help="Optional - CSV of architecture to build. AARCH64 is used for PEI and DXE and is the only valid option for this platform.")

    def RetrieveCommandLineOptions (self, args):
        if args.build_arch.upper() != "AARCH64":
            raise Exception("Invalid Arch Specified.  Please see comments in DeviceBuild.py::PlatformBuilder::AddCommandLineOptions")

    def GetWorkspaceRoot (self):
        return CommonPlatform.WorkspaceRoot

    def GetPackagesPath (self):
        result = [ shell_environment.GetBuildVars().GetValue("FEATURE_CONFIG_PATH", "") ]

        for a in CommonPlatform.PackagesPath:
            result.append(a)

        return result

    def GetActiveScopes (self):
        return CommonPlatform.Scopes

    def GetName (self):
        return "muyuPkg"

    def GetLoggingLevel (self, loggerType):
        return logging.INFO
        return super().GetLoggingLevel(loggerType)

    def SetPlatformEnv (self):
        logging.debug ("PlatformBuilder SetPlatformEnv")

        self.env.SetValue ("PRODUCT_NAME", "muyu", "Platform Hardcoded")
        self.env.SetValue ("ACTIVE_PLATFORM", "muyuPkg/muyu.dsc", "Platform Hardcoded")
        self.env.SetValue ("TARGET_ARCH", "AARCH64", "Platform Hardcoded")
        self.env.SetValue ("TOOL_CHAIN_TAG", "CLANGPDB", "set default to clangpdb")
        self.env.SetValue ("EMPTY_DRIVE", "FALSE", "Default to false")
        self.env.SetValue ("RUN_TESTS", "FALSE", "Default to false")
        self.env.SetValue ("SHUTDOWN_AFTER_RUN", "FALSE", "Default to false")
        self.env.SetValue ("BLD_*_BUILDID_STRING", "Unknown", "Default")
        self.env.SetValue ("BUILDREPORTING", "TRUE", "Enabling build report")
        self.env.SetValue ("BUILDREPORT_TYPES", "PCD DEPEX FLASH BUILD_FLAGS LIBRARY FIXED_ADDRESS HASH", "Setting build report types")
        self.env.SetValue ("BLD_*_MEMORY_PROTECTION", "TRUE", "Default")
        self.env.SetValue ("BLD_*_SHIP_MODE", "FALSE", "Default")
        self.env.SetValue ("BLD_*_ENABLE_SECUREBOOT", self.env.GetValue("ENABLE_SECUREBOOT"), "Default")
        self.env.SetValue ("BLD_*_FD_BASE", self.env.GetValue("FD_BASE"), "Default")
        self.env.SetValue ("BLD_*_FD_SIZE", self.env.GetValue("FD_SIZE"), "Default")
        self.env.SetValue ("BLD_*_FD_BLOCKS", self.env.GetValue("FD_BLOCKS"), "Default")

        return 0

    def PlatformPreBuild (self):
        memory_map = Path(__file__).parent / "Library/MemoryMapLib/MemoryMapLib.c"
        check_hwio_windows(memory_map.read_text(encoding="utf-8"))
        prepare_pmic_glink(Path(self.GetWorkspaceRoot()))
        prepare_usb_config(Path(self.GetWorkspaceRoot()))
        prepare_adsp_pil(Path(self.GetWorkspaceRoot()))
        return 0

    def PlatformPostBuild (self):
        return 0

    def FlashRomImage (self):
        return 0

if __name__ == "__main__":
    import argparse
    import sys

    from edk2toolext.invocables.edk2_platform_build import Edk2PlatformBuild
    from edk2toolext.invocables.edk2_setup import Edk2PlatformSetup
    from edk2toolext.invocables.edk2_update import Edk2Update

    SCRIPT_PATH = os.path.relpath (__file__)

    parser = argparse.ArgumentParser (add_help=False)

    parse_group = parser.add_mutually_exclusive_group()

    parse_group.add_argument ("--update", "--UPDATE", action='store_true', help="Invokes stuart_update")
    parse_group.add_argument ("--setup",  "--SETUP",  action='store_true', help="Invokes stuart_setup")

    args, remaining = parser.parse_known_args()

    new_args = ["stuart", "-c", SCRIPT_PATH]
    new_args = new_args + remaining

    sys.argv = new_args

    if args.setup:
        Edk2PlatformSetup().Invoke()
    elif args.update:
        Edk2Update().Invoke()
    else:
        Edk2PlatformBuild().Invoke()
