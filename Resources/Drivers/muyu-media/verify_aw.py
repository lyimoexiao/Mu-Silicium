import argparse
import ctypes as ct
import hashlib
import itertools
import json
import re
import struct
import subprocess
import zipfile
from pathlib import Path

import pefile

if not __debug__:
    raise SystemExit("AW validation requires assertions")

root = Path(__file__).resolve().parents[3]
parser = argparse.ArgumentParser()
parser.add_argument("work", type=Path, nargs="?", default=root / "pe-work/media-next")
parser.add_argument("--bundle", action="store_true", help="Create the unsigned archive after validation")
options = parser.parse_args()
work = options.work.resolve()
build = work / "build"
package = build / "manual/muyuawid"
main = root / "Silicium-ACPI/Platforms/Xiaomi/muyu/DSDT.asl"
system = root / "pe-work/adk-diag/verified/Windows/System32"
evidence = {}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def iasl(*arguments):
    result = subprocess.run([root / "tools/iasl/iasl.exe", *arguments], cwd=build,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    log = result.stdout.decode(errors="replace").replace("\r\n", "\n")
    if result.returncode:
        raise ValueError(log)
    return log


def awid_block(text):
    blocks = re.findall(r"(?ms)^([ \t]*)(Device\s*\((?:\\_SB_?\.)?AWID\)\s*\{.*?^\1\})", text)
    assert len(blocks) == 1, "Expected one AWID device"
    return "".join(blocks[0])


def client_resources(disassembly):
    client = re.sub(r"//[^\n]*|\s+", "", awid_block(disassembly))
    assert 'Name(_HID,"MYUM0001")' in client, "AWID HID mismatch"
    assert re.search(r"Name\(_DEP,Package\(0x01\)\{(?:\\_SB_?\.|\^)?IC11,?\}\)", client), "AWID must depend on IC11"
    assert all(token not in client for token in ("OperationRegion(", "Method(", "Store(", "GpioIo("))
    resources = re.findall(r"Name\(_CRS,ResourceTemplate\(\)\{([^{}]*)\}\)", client)
    assert len(resources) == 1 and resources[0].count("I2cSerialBusV2(") == 4, "AWID resource count"
    return sorted(resources[0].split("I2cSerialBusV2("))


def compile_dsdt(name, contents):
    (build / f"{name}.asl").write_text(contents, encoding="utf-8")
    log = iasl("-ln", "-p", name, f"{name}.asl")
    (build / f"{name}.log").write_text(log, encoding="utf-8")
    namespace = (build / f"{name}.nsp").read_text(encoding="utf-8")
    devices = re.findall(r"(?m)^(\\\S+)\s+Device\s+", namespace)
    return devices, sorted(re.findall(r"^(?:Warning|Remark)\s+.*", log, re.M))


def acpi():
    iasl("-we", "-p", "ssdt-check", work / "media.asl")
    aml = (work / "media.aml").read_bytes()
    assert (build / "ssdt-check.aml").read_bytes() == aml, "Stale media.aml"
    iasl("-d", "-p", work / "checked", work / "media.aml")
    checked = (work / "checked.dsl").read_text(encoding="utf-8")
    assert checked.count("Device (") == 1
    expected_resources = client_resources(checked)
    assert all(token not in checked for token in ("OperationRegion (", "Method (", "Store (", "GpioIo ("))
    source = main.read_text(encoding="utf-8")
    assert re.search(r'Device \(IC11\)\s*\{\s*Name \(_HID, "MYUI000B"\)', source)
    assert re.search(r'Device \(I2C8\)\s*\{\s*Name \(_HID, "MYUI0008"\)', source)
    devices, baseline_diagnostics = compile_dsdt("baseline", source)
    baseline = (build / "baseline.aml").read_bytes()
    path = r"\_SB_.AWID"
    installed = path in devices
    assert [name for name in devices if name.endswith(".AWID")] == ([path] if installed else []), "Unexpected AWID scope"
    assert baseline.count(b"MYUM0001") == int(installed), "Conflicting MYUM0001 binding in main DSDT"
    combined = source
    if not installed:
        client = awid_block((work / "media.asl").read_text(encoding="utf-8"))
        combined = source[:source.rindex("}")] + "    Scope (\\_SB)\n    {\n" + client + "\n    }\n}\n"
    combined_devices, diagnostics = compile_dsdt("combined", combined)
    assert diagnostics == baseline_diagnostics and combined_devices.count(path) == 1
    assert sorted(combined_devices) == sorted(devices if installed else devices + [path])
    merged = (build / "combined.aml").read_bytes()
    assert not installed or merged == baseline, "Integrated DSDT must remain byte-identical"
    iasl("-d", "-p", "combined-check", "combined.aml")
    actual = (build / "combined-check.dsl").read_text(encoding="utf-8")
    assert client_resources(actual) == expected_resources, "Main AWID _CRS differs from media.asl"
    assert main.read_text(encoding="utf-8") == source
    for table, signature in ((aml, b"SSDT"), (merged, b"DSDT")):
        assert table.startswith(signature) and sum(table) % 256 == 0
        assert struct.unpack_from("<I", table, 4)[0] == len(table)
        assert table.count(b"MYUM0001") == 1
    descriptors = []
    for address in range(0x34, 0x38):
        expected = bytes.fromhex("8e1900020001020000010600") + struct.pack("<IH", 400000, address) + b"\\_SB.IC11\0"
        assert aml.count(expected) == merged.count(expected) == 1
        start = aml.index(expected)
        descriptors.append(aml[start:start + len(expected)])
    assert b"".join(descriptors) + b"\x79\x00" in aml
    assert aml.count(bytes.fromhex("8e190002000102000001060040420f001000") + b"\\_SB.I2C8\0") == 1
    evidence["acpi"] = {"main": digest(main), "ssdt": digest(work / "media.aml"), "already_present": installed,
                        "awid_count": combined_devices.count(path), "baseline": digest(build / "baseline.aml"),
                        "combined": digest(build / "combined.aml"), "connections": [item.hex() for item in descriptors]}
    action = "already present, unchanged AML" if installed else "added only to DSDT copy"
    print(f"PASS AWID {action}, one MYUM0001, IC11 dependency and four matching connections, no added diagnostics")
    return descriptors


class Connection(ct.Structure):
    _fields_ = [("id", ct.c_uint64), ("size", ct.c_size_t), ("properties", ct.c_ubyte * 40)]


class Result(ct.Structure):
    _fields_ = [(name, ct.c_uint32) for name in ("address", "status", "bytes", "observed")]


class Report(ct.Structure):
    _fields_ = [(name, ct.c_uint32) for name in ("version", "status", "attempted", "matched", "open_failed")]
    _fields_ += [("channel", Result * 4)]


def connections(descriptors, padded=False):
    items = (Connection * 4)()
    for index, descriptor in enumerate(descriptors):
        if padded:
            descriptor = b"\x8e\x1a" + descriptor[2:].replace(b"_SB.", b"_SB_.")
        raw = struct.pack("<II", 1, len(descriptor)) + descriptor
        items[index].id = ((index + 1) << 32) | 0xFEED
        items[index].size = len(raw)
        items[index].properties[:len(raw)] = raw
    return items


CONFIG, CANCEL, NACK, DENIED = 0xC0000182, 0xC0000120, 0xC000000E, 0xC0000022
DATA, TIMEOUT, IO, PROTOCOL = 0xC000009C, 0xC00000B5, 0xC0000185, 0xC0000186
TRANSFER, OPEN, CREATE, QUERY, HUB, MISSING, NOT_I2C, PATH = range(8)


def simulate(descriptors):
    assert ct.sizeof(Report) == 84 and ct.sizeof(Connection) == 56
    library = ct.CDLL(str(build / "aw-test.dll"))
    failure = library.RunQueryTests()
    assert not failure, f"test_awquery.c line {failure}"
    print("PASS CLI cache-only default, explicit --probe, invalid arguments, stale success and failure exit codes")
    order = library.MuyuAwConnections
    order.argtypes = [ct.POINTER(Connection), ct.c_uint32, ct.POINTER(ct.c_uint64)]
    order.restype = ct.c_uint32
    run = library.RunAwCase
    run.argtypes = [ct.POINTER(Connection), ct.c_uint32, ct.c_uint32, ct.c_uint32, ct.c_size_t,
                    ct.c_uint32, ct.POINTER(ct.c_uint32), ct.POINTER(Report)]
    run.restype = ct.c_int
    cases = 0

    def probe(items, fault=TRANSFER, slot=0, status=0, size=3, value=0x2113, expected=0, prepare=False):
        nonlocal cases
        cases += 1
        overall, report = ct.c_uint32(), Report()
        failure = run(items, fault, slot, status, size, value, ct.byref(overall), ct.byref(report))
        assert not failure, f"test_aw.c line {failure}, case {cases}"
        assert overall.value == expected, (cases, hex(overall.value), hex(expected))
        if prepare:
            assert not report.version and not report.attempted
            return
        opening = fault in (CREATE, OPEN, PATH)
        continued = expected in (0, NACK) or (expected == PROTOCOL and status == 0)
        attempted = 0 if opening else (15 if continued else (1 << (slot + 1)) - 1)
        assert report.version == 1 and report.status == expected
        assert report.attempted == attempted and report.open_failed == (1 << slot if opening else 0)
        assert report.matched == (attempted & ~(1 << slot) if expected else 15)
        for index, entry in enumerate(report.channel):
            assert entry.address == index + 0x34
            if index == slot:
                assert entry.status == expected
                assert entry.bytes == (0 if opening or status else min(size, 0xFFFFFFFF))
                assert entry.observed == (value if entry.bytes == 3 else 0)
            elif attempted & (1 << index):
                assert (entry.status, entry.bytes, entry.observed) == (0, 3, 0x2113)
            else:
                assert (entry.status, entry.bytes, entry.observed) == (CANCEL, 0, 0)

    ordered = (ct.c_uint64 * 4)()
    rejected = 0
    for padded in (False, True):
        items = connections(descriptors, padded)
        for permutation in itertools.permutations(items):
            resources = (Connection * 4)(*permutation)
            assert not order(resources, 4, ordered) and list(ordered) == [item.id for item in items]
            probe(resources)
        for offset in range(items[0].size):
            original = items[0].properties[offset]
            for replacement in range(256):
                if replacement != original:
                    items[0].properties[offset] = replacement
                    assert order(items, 4, ordered) == CONFIG and not any(ordered), (offset, replacement)
                    rejected += 1
            items[0].properties[offset] = original
    items = connections(descriptors)
    for count in (0, 1, 2, 3, 5):
        assert order(items, count, ordered) == CONFIG
    for size in (0, 25, 26, 35, 37, 38, 40, 41, 2**64 - 1):
        items[0].size = size
        probe(items, expected=CONFIG, prepare=True)
    items[0].size = 26
    items[0].properties[4] = 18
    probe(items, expected=CONFIG, prepare=True)
    for bad_id in (0, items[1].id):
        items = connections(descriptors)
        items[0].id = bad_id
        probe(items, expected=CONFIG, prepare=True)
    for offset, value in ((24, 0x10), (24, 0x35), (33, ord("2")), (14, 6), (15, 1), (20, 0x40)):
        items = connections(descriptors)
        items[0].properties[offset] = value
        probe(items, expected=CONFIG, prepare=True)
    items = connections(descriptors)
    probe(items, MISSING, expected=CONFIG, prepare=True)
    probe(items, HUB, status=DENIED, expected=DENIED, prepare=True)
    for slot in range(4):
        probe(items, NOT_I2C, slot, expected=CONFIG, prepare=True)
        probe(items, QUERY, slot, 0x102, expected=TIMEOUT, prepare=True)
        probe(items, QUERY, slot, DENIED, expected=DENIED, prepare=True)
        for fault in (CREATE, OPEN, PATH):
            probe(items, fault, slot, DENIED, expected=DENIED)
        for status in (DENIED, NACK, TIMEOUT, DATA, IO, PROTOCOL, 0xC00000A3, 0xC00000BB, CANCEL, 0x80000011):
            probe(items, TRANSFER, slot, status, size=0, expected=status)
        probe(items, TRANSFER, slot, DENIED, size=3, expected=DENIED)
        probe(items, TRANSFER, slot, 0x102, expected=TIMEOUT)
        probe(items, TRANSFER, slot, 0x103, expected=IO)
        for size in (0, 1, 2, 4, 2**32 + 3):
            probe(items, TRANSFER, slot, size=size, expected=DATA)
        for value in (0, 0x1321, 0x2112, 0x5632, 0xFFFF):
            probe(items, TRANSFER, slot, value=value, expected=PROTOCOL)
    evidence["mock"] = {"cases": cases, "descriptor_mutations": rejected, "permutations_per_path": 24}
    print(f"PASS {cases} mocked PnP/IOCTL cases, {rejected} rejected mutations, real MuyuTarget/MuyuAllowed, "
          "one-shot reads, error propagation, cached reports and cleanup")


def verify_package():
    assert {path.name for path in package.iterdir()} == {"muyuawid.inf", "muyuawid.cat", "muyuawid.sys"}
    inf = (package / "muyuawid.inf").read_bytes()
    text = inf.decode("ascii")
    assert re.findall(r"ACPI\\(\w+)", text) == ["MYUM0001"]
    for setting in ("Class = System", "NTarm64.10.0...26100", "KmdfLibraryVersion = 1.33", "StartType = 3",
                    "ServiceBinary = %13%\\muyuawid.sys", "ExcludeFromSelect = *"):
        assert setting in text
    assert not re.search("AddReg|Filters|AddInterface|Include\\s*=", text, re.I)
    cat = (package / "muyuawid.cat").read_bytes()
    assert cat.endswith(b"\x31\x00") and hashlib.sha256(inf).digest() in cat
    evidence["imports"] = {}
    query = build / "manual/aw-query.exe"
    for path, subsystem in ((package / "muyuawid.sys", 1), (query, 3)):
        data = path.read_bytes()
        binary = pefile.PE(data=data, fast_load=True)
        header = binary.OPTIONAL_HEADER
        assert binary.FILE_HEADER.Machine == 0xAA64 and header.Subsystem == subsystem
        assert header.DllCharacteristics & 0x4140 == 0x4140
        security = header.DATA_DIRECTORY[4]
        assert not security.Size and not security.VirtualAddress
        if subsystem == 1:
            assert header.DllCharacteristics & 0x80
            checksum = header.get_field_absolute_offset("CheckSum")
            certificate = security.get_file_offset()
            hashed = data[:checksum] + data[checksum + 4:certificate] + data[certificate + 8:]
            assert hashlib.sha256(hashed).digest() in cat
            offset = data.index("KmdfLibrary".encode("utf-16le"))
            address = header.ImageBase + binary.get_rva_from_offset(offset)
            assert struct.pack("<QII", address, 1, 33) in data
            assert (system / "drivers/Wdf01000.sys").is_file()
        binary.parse_data_directories(directories=[1])
        imports = {}
        for library in binary.DIRECTORY_ENTRY_IMPORT:
            name = library.dll.decode().lower()
            target = system / name
            image = pefile.PE(str(target if target.exists() else system / "drivers" / name), fast_load=True)
            image.parse_data_directories(directories=[0])
            exports = {entry.name for entry in image.DIRECTORY_ENTRY_EXPORT.symbols}
            assert image.FILE_HEADER.Machine == 0xAA64 and all(entry.name in exports for entry in library.imports)
            imports[name] = [entry.name.decode() for entry in library.imports]
        if subsystem == 1:
            assert set(imports) == {"wdfldr.sys", "ntoskrnl.exe", "hal.dll"}
            assert set(imports["ntoskrnl.exe"]) <= {"_vsnwprintf", "DbgPrintEx", "RtlCopyUnicodeString", "memcpy", "memset"}
            assert imports["hal.dll"] == ["KeGetCurrentIrql"]
        else:
            assert set(imports) == {"kernel32.dll"} and "DeviceIoControl" in imports["kernel32.dll"]
        evidence["imports"][path.name] = imports
    files = [*sorted(package.iterdir()), query]
    archive = build / "muyuawid-arm64-unsigned.zip"
    if options.bundle:
        with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED) as bundle:
            for path in files:
                bundle.write(path, path.relative_to(query.parent))
    if archive.exists():
        with zipfile.ZipFile(archive) as bundle:
            assert bundle.testzip() is None and len(bundle.namelist()) == len(files)
            for path in files:
                assert bundle.read(path.relative_to(query.parent).as_posix()) == path.read_bytes()
        files.append(archive)
    evidence["artifacts"] = {path.name: digest(path) for path in [*files, work / "muyu-media.lib"]}
    print("PASS unsigned ARM64 SYS, KMDF 1.33, INF/CAT hashes, CLI and offline ARM64 PE export checks")


if __name__ == "__main__":
    simulate(acpi())
    verify_package()
    (build / "aw-evidence.json").write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")
