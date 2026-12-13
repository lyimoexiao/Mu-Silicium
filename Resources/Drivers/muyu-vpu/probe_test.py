import hashlib
import struct
import uuid

from machine import uc, arm
from prepare import CLASSES, DEVICE_GUID, FW_PATH, VPU, check, stock_image


def probe_test(image):
    base = image.OPTIONAL_HEADER.ImageBase
    imports = [item for table in image.DIRECTORY_ENTRY_IMPORT for item in table.imports]
    files = {FW_PATH: stock_image(), r"C:\Windows\System32\WinQcomIrisMft.dll": (VPU / "WinQcomIrisMft.dll").read_bytes()}
    stub_base = 0x400000
    cases = {
        "complete": (0, "Preflight=observations-only"),
        "winpe": (3, "FixedPathChecks=skipped"),
        "bad_firmware": (3, "StockFirmwareSHA256=missing-or-mismatch"),
        "no_arbiter": (3, "LiveArbiterInterface=missing-or-mismatch"),
        "quarantined": (3, "SmmuQuarantinedCbs=0x00000001"),
        "no_mft": (3, "EncoderCategory=missing-or-mismatch"),
        "no_output": (2, ""),
    }

    def run(case):
        cpu = uc.Uc(uc.UC_ARCH_ARM64, uc.UC_MODE_ARM)
        cpu.mem_map(base, image.OPTIONAL_HEADER.SizeOfImage)
        cpu.mem_write(base, image.get_memory_mapped_image())
        cpu.mem_map(0x200000, 0x10000)
        cpu.reg_write(arm.UC_ARM64_REG_SP, 0x20ff00)
        cpu.mem_map(stub_base, 0x1000)
        cookie = image.DIRECTORY_ENTRY_LOAD_CONFIG.struct.SecurityCookie
        cpu.mem_write(cookie, struct.pack("<Q", 0x2bb890abcd10))
        for index, item in enumerate(imports):
            cpu.mem_write(item.address, struct.pack("<Q", stub_base + index * 4))
        output, opened, exits = [], [], []

        def wide(address):
            raw = bytes(cpu.mem_read(address, 512))
            return raw.decode("utf-16-le", errors="ignore").split("\0")[0]

        def reply(engine, address, width, unused):
            name = imports[(address - stub_base) // 4].name.decode()
            args = [engine.reg_read(arm.UC_ARM64_REG_X0 + index) for index in range(7)]
            result = 0
            if name == "ExitProcess":
                exits.append(args[0])
                engine.emu_stop()
                return
            if name == "GetStdHandle":
                result = 12
            elif name == "WriteFile":
                check(args[0] == 12, "stdout only")
                output.append(bytes(cpu.mem_read(args[1], args[2])).decode("ascii"))
                cpu.mem_write(args[3], struct.pack("<I", args[2]))
                result = int(case != "no_output")
            elif name == "GetWindowsDirectoryW":
                root = r"X:\Windows" if case == "winpe" else r"C:\Windows"
                cpu.mem_write(args[0], (root + "\0").encode("utf-16-le"))
                result = len(root)
            elif name == "lstrcmpiW":
                result = int(wide(args[0]).lower() != wide(args[1]).lower())
            elif name == "CreateFileW":
                path = wide(args[0])
                check(case != "winpe" and path in files and args[1] == 0x80000000 and
                      args[4] == 3 and args[5] == 0x200000, "read-only regular file paths")
                opened.append(path)
                result = len(opened)
            elif name == "GetFileType":
                result = 1
            elif name == "GetFileSizeEx":
                cpu.mem_write(args[1], struct.pack("<Q", len(files[opened[-1]])))
                result = 1
            elif name == "ReadFile":
                data = files[opened[-1]]
                check(args[2] == len(data), "fixed length read")
                if case == "bad_firmware" and opened[-1] == FW_PATH:
                    data = data[:-1] + bytes([data[-1] ^ 1])
                cpu.mem_write(args[1], data)
                cpu.mem_write(args[3], struct.pack("<I", len(data)))
                result = 1
            elif name == "CloseHandle":
                result = 1
            elif name == "BCryptHash":
                check(args[0] == 0x41 and args[6] == 32, "SHA256")
                cpu.mem_write(args[5], hashlib.sha256(cpu.mem_read(args[3], args[4])).digest())
            elif name == "GetFileAttributesW":
                check(case != "winpe" and wide(args[0]) == r"C:\Windows\System32\mfplat.dll", "fixed MF path")
                result = 0x80
            elif name == "CM_Get_Device_Interface_ListW":
                check(cpu.mem_read(args[0], 16) == uuid.UUID(DEVICE_GUID).bytes_le and args[4] == 0, "live GUID")
                cpu.mem_write(args[2], ("\0\0" if case == "no_arbiter" else "arb\0\0").encode("utf-16-le"))
            elif name == "RegGetValueW":
                if args[2]:
                    check(wide(args[1]) == r"SYSTEM\CurrentControlSet\Services\uke_soc_arb\Parameters\Diag", "arbiter key")
                    values = dict(ArbReady=1, CmdDbArcBound=7, CmdDbBcmBound=6, SmmuNumSmrs=128,
                                  SmmuNumCbs=64, SmmuCbBaseOff=0x80000, SmmuQuarantinedCbs=int(case == "quarantined"))
                    cpu.mem_write(args[5], struct.pack("<I", values[wide(args[2])]))
                else:
                    check(any(guid in wide(args[1]) for guid in CLASSES), "COM class")
                    cpu.mem_write(args[5], ("C:\\Windows\\System32\\WinQcomIrisMft.dll\0").encode("utf-16-le"))
            elif name == "RegOpenKeyExW":
                check(args[3] == 1 and any(guid in wide(args[1]) for guid in CLASSES), "read-only MFT class")
                result = 2 if case == "no_mft" and CLASSES[1] in wide(args[1]) else 0
                cpu.mem_write(args[4], struct.pack("<Q", 23))
            elif name == "RegCloseKey":
                check(args[0] == 23, "registry handle")
            elif name == "QueryDosDeviceW":
                check(wide(args[0]) == "QcomIris", "DOS link")
                result = 8
            else:
                raise ValueError(f"unhandled import {name}")
            engine.reg_write(arm.UC_ARM64_REG_X0, result)
            engine.reg_write(arm.UC_ARM64_REG_PC, engine.reg_read(arm.UC_ARM64_REG_LR))

        cpu.hook_add(uc.UC_HOOK_CODE, reply, begin=stub_base, end=stub_base + 0xfff)
        cpu.emu_start(base + image.OPTIONAL_HEADER.AddressOfEntryPoint, 0, count=100000)
        expected, phrase = cases[case]
        check(exits == [expected] and phrase in "".join(output), f"preflight {case}: {exits} {output}")
        check(opened == ([] if case in ("winpe", "no_output") else list(files)), "unexpected file access")

    for case in cases:
        run(case)
    print("PASS ARM64 preflight in virtual Windows API environment:", ", ".join(cases))
