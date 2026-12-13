import json
from pathlib import Path
import sys

import pefile

from prepare import (DTS, FILES, FIRMWARE, MEMORY, SOURCE, WORK, board, check,
                     check_asl, firmware, prepare, sha, stock_image)
from arbiter import model
from machine import simulate
from probe_test import probe_test
from handoff import inspect


def rejected(operation, *args):
    try:
        operation(*args)
    except ValueError:
        return
    raise ValueError(f"{operation.__name__} accepted invalid input")


def negative_tests():
    stock = stock_image()
    rejected(firmware, stock[:-1])
    for position in [20, 52 + 32 * 8 + 12, 52 + 32 * 20 + 20, 0x1001b0, 0x238120, 0x238120 + 48 * 10]:
        changed = bytearray(stock)
        changed[position] ^= 0x80
        rejected(firmware, changed)
    dts, memory = DTS.read_text(), MEMORY.read_text()
    for original, replacement in [("0x1940", "0x1941"), ("0x1947", "0x1943"), ("0xaa00000", "0xab00000"),
                                  ("0x00 0xae 0x04", "0x00 0xaf 0x04"), ("0xba800000", "0xba900000"),
                                  ("0x9899c000", "0x9899d000"), ("0xaaf0000", "0xaaf1000")]:
        rejected(board, dts.replace(original, replacement), memory)
    rejected(board, dts, memory.replace("PIL_Reserved", "other"))
    fragment = (SOURCE / "VID0.asl").read_text()
    rejected(check_asl, fragment.replace("_STA, Zero", "_STA, 0x0F"), True)
    rejected(check_asl, fragment.replace("0xCE", "0xAE"), True)
    print("PASS 17 negative cases covering firmware, stream IDs, MMIO, memory, IRQ and disabled ACPI")


def test_handoff():
    sample = dict(idr0=0x08000004, idr1=0x60000040, idr2=0x50,
                  smr=[0x80021c00, 0, 0, 0], s2cr=[0, 0, 0, 0])
    check(not inspect(sample)["blocked_by_snapshot"], "unrelated display mapping")
    for mask in range(8):
        record = inspect(dict(sample, smr=[0x80021c00, 0x80001940 | mask << 16, 0, 0]))
        check(record["blocked_by_snapshot"] and len(record["overlaps"]) == 1 + (mask == 7), "masked match")
    check(inspect(dict(sample, smr=[0, 0, "0x80001947", 0]))["blocked_by_snapshot"], "secondary match")
    check(inspect(dict(sample, smr=[0x80001234, 0x80001235, 0, 0x80001237]))["blocked_by_snapshot"], "slots")
    for change in [dict(smr=[]), dict(idr0=0), dict(idr1=0xe0000040), dict(idr2=0x60),
                   dict(s2cr=[0, 0, 0, 0xffffffff]), dict(smr=[0, 0, 0, -1])]:
        rejected(inspect, dict(sample, **change))
    print("PASS handoff screen, display, both SIDs, masked overlaps, exhausted slots and malformed snapshots")


def generate():
    package, report = prepare()
    report["arm64"] = simulate(package)
    negative_tests()
    test_handoff()
    report["arbiter"], report["model"] = model()
    print(*report["model"], sep="\n")
    header = []
    for name, digest, length in [("firmware", FIRMWARE, 2331336), ("mft", FILES["WinQcomIrisMft.dll"], 192512)]:
        raw = ", ".join(f"0x{value:02x}" for value in bytes.fromhex(digest))
        header.append(f"static const BYTE {name}_hash[] = {{{raw}}};")
        header.append(f"static const DWORD {name}_size = {length};")
    (WORK / "fingerprints.h").write_text("\n".join(header) + "\n", encoding="ascii")
    (WORK / "evidence.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


def inspect_probe():
    binary = (WORK / "manual/vpu-check.exe").read_bytes()
    image = pefile.PE(data=binary)
    check(image.FILE_HEADER.Machine == 0xaa64 and image.OPTIONAL_HEADER.Subsystem == 3 and
          image.OPTIONAL_HEADER.DATA_DIRECTORY[4].Size == 0 and
          image.OPTIONAL_HEADER.DllCharacteristics & 0x4140 == 0x4140, "unsigned ARM64 console, CFG/ASLR/NX")
    allowed = {
        b"kernel32.dll": {"CloseHandle", "CreateFileW", "ExitProcess", "GetCurrentProcess",
                          "RtlCaptureContext", "SetUnhandledExceptionFilter", "UnhandledExceptionFilter",
                          "TerminateProcess", "GetFileAttributesW", "GetFileSizeEx", "GetFileType",
                          "GetStdHandle", "GetWindowsDirectoryW", "QueryDosDeviceW", "ReadFile",
                          "WriteFile", "lstrcmpiW"},
        b"advapi32.dll": {"RegGetValueW", "RegOpenKeyExW", "RegCloseKey"},
        b"cfgmgr32.dll": {"CM_Get_Device_Interface_ListW"},
        b"bcrypt.dll": {"BCryptHash"},
    }
    loaded = {table.dll.lower(): {item.name.decode() for item in table.imports}
              for table in image.DIRECTORY_ENTRY_IMPORT}
    check(set(loaded) == set(allowed) and not hasattr(image, "DIRECTORY_ENTRY_DELAY_IMPORT"), str(loaded))
    for library, symbols in loaded.items():
        check(symbols <= allowed[library], str(symbols - allowed[library]))
    check(all(bytes.fromhex(value) in binary for value in [FIRMWARE, FILES["WinQcomIrisMft.dll"]]), "fingerprints")
    probe_test(image)
    print("PASS unsigned ARM64 preflight, reviewed imports, hashes and mitigations")
    print("vpu-check.exe SHA256", sha(binary))


if __name__ == "__main__":
    check(Path.cwd().resolve() == WORK.resolve(), "run via tools/build_muyu_vpu.ps1")
    if sys.argv[1:] == ["prepare"]:
        generate()
    elif sys.argv[1:] == ["probe"]:
        inspect_probe()
    else:
        raise SystemExit("expected prepare or probe")
