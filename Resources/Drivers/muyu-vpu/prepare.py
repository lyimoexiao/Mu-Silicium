import hashlib
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import uuid

import pefile


SOURCE = Path(__file__).resolve().parent
ROOT = SOURCE.parents[2]
WORK = ROOT / "pe-work/vpu-next"
VPU = ROOT / "pe-work/gpu/reference/VPU"
UKE = ROOT / "pe-work/uke-latest/drivers"
UEFI = ROOT / "pe-work/uke-efi/Platforms/Xiaomi/ukePkg/Acpi/UkePeripherals.asl"
DTS = ROOT / "Resources/DTBs/muyu.dts"
MEMORY = ROOT / "Platforms/Xiaomi/muyuPkg/Library/MemoryMapLib/MemoryMapLib.c"
FIRMWARE = "900bd7ff545789b8a0c4cac214a842dfa16071f51bcdc286c12a1d520a7540e9"
REFERENCE = "812970ddc0aaca8e16f8b40a807c548d81ed8a58e650e4fe834e380e7d1da015"
FILES = {
    "QcomIris.inf": "9e14a4c29901f1db82adb87ae5cd1bf1372647e639716c860003301315e234a2",
    "QcomIris.sys": "95e2a4896e0dc58584a2b84e865de5eec67d57886691c284d2ce72fd20c21498",
    "WinQcomIrisMft.dll": "fe7d3a8dfa783cc66c6f3bbce1b5851af7019cc22912750b74072addc4733876",
    "WinQcomIrisMft_x86.dll": "958e423a947b51c6123159d2bb7de5ee468e81d67b73b302f2c1812deae7ebba",
    "qcomiris.cat": "b71bffd25a28dc950e67b8cb99788e33ba2b0d66e80fb2d2be23d1db951c3ebf",
}
DEVICE_GUID = "554b4501-534f-4341-5242-000000000001"
QUERY_GUID = "554b4501-534f-4341-5242-000000000010"
CLASSES = ["7A85501D-3C14-4F90-B217-5348454E4701", "7A85501D-3C14-4F90-B217-5348454E4702"]
FW_PATH = r"C:\Windows\System32\drivers\WinUkeFw\fw_video\vpu30_2v.mbn"
TYPES = {"decoder_input": ["H264", "HEVC", "VP90", "AV01"], "decoder_output": ["NV12", "P010"],
         "encoder_input": ["NV12", "IYUV", "I420", "P010"], "encoder_output": ["H264", "HEVC"]}


def check(ok, label):
    if not ok:
        raise ValueError(label)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def pinned(path, digest):
    raw = path.read_bytes()
    check(sha(raw) == digest, f"unreviewed input {path.name}")
    return raw


def block(text, name):
    match = re.search(r"(?m)^\s*" + re.escape(name) + r"\s*\{", text)
    check(match, f"missing {name}")
    depth = 1
    for index in range(match.end(), len(text)):
        depth += (text[index] == "{") - (text[index] == "}")
        if not depth:
            return text[match.end():index]
    raise ValueError(f"unterminated {name}")


def cells(node, name):
    match = re.search(r"(?m)^\s*" + re.escape(name) + r"\s*=\s*<([^>]+)>;", node)
    check(match, f"missing {name}")
    return [int(word, 0) for word in match[1].split()]


def board(dts, memory):
    check('Muyu based on SM8635"' in dts, "board")
    video = block(dts, "qcom,vidc@aa00000")
    bank = block(dts, "video_region@9899c000")
    clock = block(dts, "clock-controller@aaf0000")
    gcc = block(dts, "clock-controller@100000")
    smmu = block(dts, "apps-smmu@15000000")
    check('compatible = "qcom,cliffs-vidc";' in video and 'status = "okay";' in video, "VIDC")
    check(cells(video, "reg") == [0xaa00000, 0xf0000] and
          cells(clock, "reg") == [0xaaf0000, 0x10000], "MMIO")
    check(cells(video, "interrupts") == [0, 174, 4], "IRQ")
    check(cells(video, "memory-region") == cells(bank, "phandle") and "no-map;" in bank and
          cells(bank, "reg") == [0, 0x9899c000, 0, 0x800000], "video carveout")
    rows = re.findall(r'\{"([^"]+)",\s*(0x\w+),\s*(0x\w+),\s*AddMem,\s*(\w+),\s*\w+,\s*(\w+),', memory)
    owners = [(name, kind, usage) for name, base, size, kind, usage in rows
              if int(base, 0) < 0x9919c000 and int(base, 0) + int(size, 0) > 0x9899c000]
    check(owners == [("PIL_Reserved", "MEM_RES", "Reserv")] and
          any(int(base, 0) <= 0x9899c000 and int(base, 0) + int(size, 0) >= 0x9919c000
              for name, base, size, _, _ in rows if name == "PIL_Reserved"), "UEFI reservation")
    check(cells(gcc, "reg") == [0x100000, 0x1f4200] and
          cells(smmu, "reg")[:2] == [0x15000000, 0x100000] and
          cells(block(dts, "frame@17421000"), "reg")[:2] == [0x17421000, 0x1000], "shared ranges")
    gcc_id, cc_id = cells(gcc, "phandle")[0], cells(clock, "phandle")[0]
    check(cells(video, "clocks") == [gcc_id, 0x8a, cc_id, 6, cc_id, 2, cc_id, 3] and
          cells(video, "resets") == [gcc_id, 0x1a, cc_id, 7, cc_id, 2, cc_id, 8], "clocks/resets")
    core, control = block(dts, "qcom,gdsc@aaf80a4"), block(dts, "qcom,gdsc@aaf804c")
    check(cells(video, "iris-ctl-supply") == cells(control, "phandle") == cells(core, "parent-supply")
          and cells(video, "vcodec-supply") == cells(core, "phandle"), "GDSC hierarchy")
    check(cells(video, "interconnects") == [0x1a2, 2, 0x1a3, 0x224, 0x188, 3, 0x188, 0x200,
                                            0x1bf, 0x1c, 0x1a2, 0x22b], "interconnects")
    streams = {}
    actlr = cells(smmu, "qcom,actlr")
    for name, sid, mask, base, length, vmid in [
        ("non_secure_cb", 0x1940, 0, 0x25800000, 0xba800000, None),
        ("non_secure_pixel_cb", 0x1947, 0, 0x100000, 0xdff00000, None),
        ("secure_non_pixel_cb", 0x1944, 0, 0x1000000, 0x24800000, 11),
        ("secure_bitstream_cb", 0x1941, 4, 0x500000, 0xdfb00000, 9),
        ("secure_pixel_cb", 0x1943, 0, 0x500000, 0xdfb00000, 10),
    ]:
        child = block(video, name)
        check([sid, mask, 0x103] in [actlr[start:start + 3] for start in range(0, len(actlr), 3)], "ACTLR")
        check(cells(child, "iommus") == cells(smmu, "phandle") + [sid, mask] and
              cells(child, "qcom,iommu-dma-addr-pool") == [base, length], name)
        if vmid is None:
            check("dma-coherent;" in child and "qcom,secure-context-bank;" not in child, name)
        else:
            check("qcom,secure-context-bank;" in child and cells(child, "qcom,iommu-vmid") == [vmid], name)
        streams[name] = dict(sid=hex(sid), mask=mask, start=hex(base), end=hex(base + length), vmid=vmid)
    return dict(soc="SM8635", gsi=174 + 32, reserved=["0x9899c000", "0x9919c000"], streams=streams)


def check_asl(text, inactive):
    node = block(re.sub(r"//[^\n]*", "", text), "Device (VID0)")
    compact = re.sub(r"\s+", "", node)
    for item in ['Name(_HID,"QCOM0733")', 'Name(_CID,"UKEV0001")', "Name(_CCA,One)"]:
        check(item in compact, item)
    spans = re.findall(r"Memory32Fixed\(ReadWrite,(0x\w+),(0x\w+)\)", compact)
    check([(int(start, 0), int(size, 0)) for start, size in spans] ==
          [(0xaa00000, 0xf0000), (0xaaf0000, 0x10000)], "ASL MMIO order")
    irq = re.findall(r"Interrupt\(ResourceConsumer,Level,ActiveHigh,Exclusive,*\)\{(0x\w+)\}", compact)
    check(len(irq) == 1 and int(irq[0], 0) == 206, "ASL IRQ")
    if inactive:
        check("Name(_STA,Zero)" in compact and compact.count("_STA") == 1, "inactive VID0 only")


def compile_fragment():
    fragment = (SOURCE / "VID0.asl").read_text()
    check_asl(UEFI.read_text(), False)
    check_asl(fragment, True)
    with tempfile.TemporaryDirectory(dir=WORK) as temp:
        unit = Path(temp) / "fragment.asl"
        unit.write_text('DefinitionBlock ("", "SSDT", 2, "MUYU", "VPUPROBE", 1)\n'
                        '{\nScope (\\_SB)\n{\n' + fragment + '\n}\n}\n', encoding="ascii")
        subprocess.run([ROOT / "tools/iasl/iasl.exe", "-we", unit.name], cwd=temp, check=True)
        check((Path(temp) / "fragment.aml").is_file(), "fragment compile")


def firmware(data):
    check(len(data) == 2331336 and data[:7] == b"\x7fELF\x01\x01\x01", "ELF32")
    check(struct.unpack_from("<HH", data, 16) == (2, 94) and
          struct.unpack_from("<II", data, 24) == (0xf500000, 52) and
          struct.unpack_from("<HHH", data, 40) == (52, 32, 22), "ELF header")
    headers = [struct.unpack_from("<8I", data, 52 + 32 * index) for index in range(22)]
    check(headers[0] == (0, 0, 0, 0, 756, 0, 0x7000000, 0) and
          headers[-1] == (0, 0x238000, 0, 0, 0x12c8, 0x12c8, 0x2000000, 4096), "MDT layout")
    table = data[headers[-1][1]:]
    check(struct.unpack_from("<12I", table) == (0, 7, 24, 0, 224, 1056, 0, 0, 104, 3360, 0, 0), "MBN v7")
    limit = 0
    segments = []
    for index, (kind, offset, virtual, physical, size, span, flags, _) in enumerate(headers):
        check(offset + size <= len(data), "truncated segment")
        if 0 < index < 21:
            check(kind == 1 and flags in (0x8000000, 0x8000005, 0x8000006) and
                  physical == 0xf500000 + virtual and size <= span and virtual + span <= 0x800000, "load range")
            if span:
                check(virtual >= limit, "overlapping segments")
                limit = virtual + span
            segments.append([hex(virtual), size, span])
        digest = hashlib.sha384(data[offset:offset + size]).digest() if size and index != 21 else bytes(48)
        check(table[288 + index * 48:336 + index * 48] == digest, f"segment {index} SHA384")
    check(limit == 0x7ff020 and b"IMAGE_VARIANT_STRING=PROD_IRIS3_2P" in data, "Iris variant")
    return dict(sha256=sha(data), variant="PROD_IRIS3_2P", slots=22, load_segments=segments,
                end_exclusive=hex(0x9899c000 + limit), spare=0x800000 - limit,
                vendor_signature_verified=False)


def stock_image():
    return subprocess.check_output([ROOT / "tools/erofs/bin/dump.erofs.exe", "--cat",
                                    "--path=/firmware/vpu30_2v.mbn", ROOT / "muyu-firmware/odm_a.img"], cwd=WORK)


def compare_release(stock):
    image = ROOT / "pe-work/gpu/uke.ntfs"
    if not image.is_file():
        return {"status": "skipped, release image absent"}
    with image.open("rb") as stream:
        stream.seek(0x1edb53000)
        other = stream.read(len(stock))
    check(sha(other) == REFERENCE, "unexpected UKE NTFS release extent")
    firmware(other)
    delta = [index for index, pair in enumerate(zip(stock, other)) if pair[0] != pair[1]]
    check(len(delta) == 99 and min(delta) >= 0x238540 and max(delta) < 0x2385a8, "payload mismatch")
    return dict(status="identical ELF headers, all PT_LOAD segments and SHA384 table",
                sha256=REFERENCE, differing_bytes=len(delta), first=hex(min(delta)), last=hex(max(delta)))


def inspect_reference():
    files = {name: pinned(VPU / name, digest) for name, digest in FILES.items()}
    inf = files["QcomIris.inf"].decode("ascii")
    check(all(term in inf for term in [r"ACPI\QCOM0733", r"ACPI\UKEV0001", "2.6.1.0"]) and
          not re.search(r"(?im)^\s*(Dependencies|RegisterDlls|AddReg)\s*=", inf), "INF bindings")
    driver = files["QcomIris.sys"]
    kernel = pefile.PE(data=driver)
    check(kernel.FILE_HEADER.Machine == 0xaa64 and kernel.OPTIONAL_HEADER.Subsystem == 1, "kernel architecture")
    for term in ["\\??\\" + FW_PATH, r"\Callback\Adreno740GemDmaBuf", r"\??\C:\Users\Public\winuke_iris.log"]:
        check(term.encode("utf-16-le") in driver, term)
    for guid in [DEVICE_GUID, QUERY_GUID]:
        check(uuid.UUID(guid).bytes_le in driver, guid)
    for name, machine in [("WinQcomIrisMft.dll", 0xaa64), ("WinQcomIrisMft_x86.dll", 0x14c)]:
        raw = files[name]
        module = pefile.PE(data=raw)
        check(module.FILE_HEADER.Machine == machine, name)
        if machine == 0xaa64:
            check(module.DIRECTORY_ENTRY_LOAD_CONFIG.struct.CHPEMetadataPointer, "hybrid MFT metadata")
        exports = {symbol.name for symbol in module.DIRECTORY_ENTRY_EXPORT.symbols}
        check({b"DllGetClassObject", b"DllRegisterServer", b"DllUnregisterServer"} <= exports, "COM exports")
        for guid in CLASSES:
            check(uuid.UUID(guid).bytes_le in raw and guid.encode("utf-16-le") in raw, "COM class")
        for symbol in [b"MFStartup", b"MFTRegister", b"MFTUnregister", b"MFCreateMediaType"]:
            check(symbol + b"\0" in raw, "MF dependency")
        suffix = bytes.fromhex("00001000800000aa00389b71")
        table = b"".join(b"vids" + suffix + fourcc.encode() + suffix
                         for group in TYPES.values() for fourcc in group)
        check(table in raw, "MFT media type table")
    return kernel


def prepare():
    compile_fragment()
    platform = board(DTS.read_text(), MEMORY.read_text())
    package = inspect_reference()
    stock = stock_image()
    result = firmware(stock)
    check(result["sha256"] == FIRMWARE, "unreviewed muyu firmware")
    comparison = compare_release(stock)
    print("PASS SM8635 resources, five stream mappings, reserved memory and inactive VID0")
    print("PASS QcomIris 2.6.1.0, both MFTs and stock Iris3 MBN v7, 22 SHA384 slots")
    print("UKE firmware comparison:", comparison["status"])
    return package, dict(platform=platform, firmware=result, reference=comparison, files=FILES,
                         firmware_path=FW_PATH, mft_classes=CLASSES, mft_type_tables=TYPES, device_guid=DEVICE_GUID,
                         query_guid=QUERY_GUID, deployable=False,
                         blockers=["No verified muyu arbiter or live SMMU handoff",
                                   "Auxiliary mapping to physical page 0x00508000 unresolved",
                                   "Unverified PAS 9, power votes, IRQ and suspend/resume",
                                   "Fixed C: firmware path and separate MFT registration",
                                   "Hardware decode and encode untested"])
