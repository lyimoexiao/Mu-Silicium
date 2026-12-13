import hashlib
import json
import re
import sys
from pathlib import Path

import pefile

if not __debug__:
    raise SystemExit("Run without -O")

source = Path(__file__).resolve().parent
root = source.parents[3]
media = root / "pe-work/media-next"
work = media / "gpr"
reference = root / "pe-work/uke-latest"


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def inspect_resources():
    dsdt = root / "Silicium-ACPI/Platforms/Xiaomi/muyu/DSDT.asl"
    controller = source.parents[1] / "muyu-spb/spb_bus.c"
    observer = source.parents[1] / "muyu-adsp/muyuadsp.c"
    files = {path: path.read_bytes() for path in (dsdt, controller, observer)}
    table = re.sub(r"//[^\n]*|/\*.*?\*/", "", files[dsdt].decode("utf-8"), flags=re.S)
    nodes = re.split(r"\bDevice\s*\(\s*(\w+)\s*\)", table)
    descriptors = []
    adsp_smem = False
    for name, body in zip(nodes[1::2], nodes[2::2]):
        if 'Name (_HID, "MYUA0001")' in body:
            adsp_smem = bool(re.search(r"Memory32Fixed\s*\(ReadOnly,\s*0x81D00000,\s*0x00200000\)", body))
        for address, bus, sharing in re.findall(
                r'I2cSerialBusV2\s*\(\s*(0x\w+),[^)]*?_SB_?\.(\w+)"[^)]*?\b(Exclusive|Shared)\b', body):
            if (bus == "IC11" and 52 <= int(address, 16) <= 55) or (bus == "I2C0" and int(address, 16) == 14):
                descriptors.append({"device": name, "bus": bus, "address": int(address, 16), "sharing": sharing})
    owners = [entry["device"] for entry in descriptors if entry["bus"] == "IC11"]
    awid = sorted(entry["address"] for entry in descriptors if entry["device"] == "AWID" and
                  entry["sharing"] == "Exclusive" and entry["bus"] == "IC11")
    if "AWID" in nodes[1::2]:
        assert awid == [52, 53, 54, 55] and owners == ["AWID"] * 4, descriptors
    spb = files[controller].decode("utf-8")
    adsp = files[observer].decode("utf-8")
    observed = adsp_smem and "queue.EvtIoRead = ReadReport;" in adsp and "EvtIoDeviceControl" not in adsp
    amp_id = "case SpbAmplifier:\n        return tx == 1 && rx == 2 && selector[0] == 0;" in spb.replace("\r", "")
    usb_mux = "address == 0x0E ? SpbUsbMux" in spb and "SpbUsbMux" not in spb.split("int MuyuTarget(", 1)[1]
    print(f"ASL/source inspection: exclusive AWID={len(awid)}, observer only={observed}, "
          f"amp ID only={amp_id}, USBSS blocked={usb_mux}")
    return {"sha256": {path.relative_to(root).as_posix(): hashlib.sha256(raw).hexdigest()
                       for path, raw in files.items()}, "connections": descriptors,
            "observer_only_pattern": observed, "amp_id_only_pattern": amp_id,
            "usbss_denied_pattern": usb_mux, "runtime_grant": False}


def inputs():
    hashes = {
        media / "muyu-media.lib": "23c055606159ab398be688f71748ba4b5ae84aababfbf53654639d211c6441e4",
        media / "muyu_generated.h": "af7429c3e721cdf78ef7c25ea3b0d9a051352b05cbb45d74a7a6f00464f1b534",
        media / "board.json": "1b0bd31cbddb475fe2b3a1f914ad86e5b9ff539b4a7d180c43c742bda49c4a35",
        source.parent / "audio.c": "6684bf230a637951ff19662cd6eede65dd2a84ded1e44ee13726a5f1f052c103",
        source.parent / "identity.c": "4a97a1f3b12ad5f43d067e83f3cdb245cae0861e59d2ec0e1c6d09401c4d1510",
        source.parent / "muyu_media.h": "552cc751b977e156c07709e5cfc42a49c982392ab63256a6aedb7d669ddac54e",
        reference / "SOURCE-SNAPSHOT.json": "d84afb7630eb213a927744d34b32dbe6ee729fc7395ade2e02946d581eb26161",
    }
    manifest = json.loads((reference / "SOURCE-SNAPSHOT.json").read_bytes())
    entries = {item["path"]: item["sha256"] for item in manifest["files"]}
    for name in ("common/include/uke/adsp_ioctl.h", "uke-adsp/src/uke_adsp_ioctl.h",
                 "uke-adsp/src/uke_adsp_proto.c", "uke-adsp/src/uke_adsp_proto.h",
                 "uke-audio/src/uke_audio_proto.h", "uke-audio/src/uke_audio_ar_proto.c",
                 "uke-adsp/src/uke_adsp.c", "uke-audio/src/uke_audio_hw.c"):
        hashes[reference / "drivers" / name] = entries["drivers/" + name].lower()
    for path, expected in hashes.items():
        assert digest(path) == expected, path
    stock = root / "Resources/DTBs/muyu.dts"
    linux = root / "muyu-mainline-ref/sm8650.dtsi"
    factory = stock.read_text(encoding="utf-8")
    soc = linux.read_text(encoding="utf-8")
    gpr = factory.split("qcom,gpr {", 1)[1].split("spf_core {", 1)[0]
    assert 'qcom,glink-channels = "adsp_apps";' in gpr and "reg = <0x02>" in gpr
    assert "qcom,intents = <0x200 0x14>" in gpr
    iommu = factory.split("qcom,msm-audio-ion {", 1)[1].split("};", 1)[0]
    for statement in ("dma-coherent;", "qcom,smmu-enabled;", "qcom,smmu-sid-mask = <0x00 0x0f>",
                      "qcom,iommu-dma-addr-pool = <0x10000000 0x10000000>",
                      "iommus = <0x129 0x1001 0x80 0x129 0x1061 0x00>"):
        assert statement in iommu, statement
    apm = soc.split("q6apm: service@1", 1)[1].split("q6prm: service@2", 1)[0]
    assert "GPR_APM_MODULE_IID" in apm and '"msm/adsp/audio_pd"' in apm
    assert re.search(r"<&apps_smmu 0x1001 0x80>,\s+<&apps_smmu 0x1061 0x0>", apm)
    assert 'qcom,glink-channels = "adsp_apps";' in soc
    board = json.loads((media / "board.json").read_bytes())
    assert [amp["address"] for amp in board["amps"]] == [52, 53, 54, 55]
    assert board["amp_timing"]["post_pcm_start_ms"] == 10
    endpoints = board["endpoints"]
    assert endpoints["0x4433"]["variants"]["4"] == [3, 0, 65537, 15, 2097156, 0, 1]
    assert endpoints["0x43b2"]["variants"]["2"] == [1, 1, 3]
    assert endpoints["0x43ad"]["variants"]["1"] == [1, 4, 4]
    assert endpoints["0x459b"]["variants"]["1"] == [1, 4, 1]
    assert endpoints["0x459b"]["variants"]["2"] == [1, 4, 3]
    platform = root / "muyu-mainline-ref/kernel/dts/sm8635-xiaomi-muyu.dts"
    dts = platform.read_text(encoding="utf-8")
    assert all(value in dts for value in ("RX_CODEC_DMA_RX_0", "TX_CODEC_DMA_TX_3", "qcom,wcd9395-codec",
                                          "qcom,wcd9395-usbss", "QUINARY_MI2S_RX"))
    amps = dts.split("&i2c11 {", 1)[1].split("\n};", 1)[0]
    for amp in board["amps"]:
        node = amps.split(f'codec@{amp["address"]:x} {{', 1)[1].split("};", 1)[0]
        assert '"awinic,aw88261"' in node and f'tlmm {amp["reset"]} GPIO_ACTIVE_LOW' in node
        assert f'awinic,audio-channel = <{amp["channel"]}>' in node
    paths = [*hashes, stock, linux, platform, source.parent / "link_test.c", *sorted(source.glob("*.c")),
             source / "session.h", source / "build.ps1", source / "verify.py"]
    return {path.relative_to(root).as_posix(): digest(path) for path in paths}


def emulate():
    sys.path.insert(0, str(root / "pe-work/emu-lib"))
    import unicorn
    from unicorn.arm64_const import UC_ARM64_REG_LR, UC_ARM64_REG_PC, UC_ARM64_REG_SP, UC_ARM64_REG_X0

    image = pefile.PE(data=(work / "emulated.dll").read_bytes())
    assert image.FILE_HEADER.Machine == 0xAA64 and not image.OPTIONAL_HEADER.DATA_DIRECTORY[1].Size
    base = image.OPTIONAL_HEADER.ImageBase
    exports = {item.name: base + item.address for item in image.DIRECTORY_ENTRY_EXPORT.symbols}
    engine = unicorn.Uc(unicorn.UC_ARCH_ARM64, unicorn.UC_MODE_ARM)
    engine.mem_map(base, image.OPTIONAL_HEADER.SizeOfImage)
    engine.mem_write(base, image.get_memory_mapped_image())
    stack = 0x40000000
    engine.mem_map(stack, 0x40000, unicorn.UC_PROT_READ | unicorn.UC_PROT_WRITE)
    engine.reg_write(UC_ARM64_REG_SP, stack + 0x40000)
    engine.reg_write(UC_ARM64_REG_LR, base)
    try:
        engine.emu_start(exports[b"RunGprTests"], base, timeout=15000000, count=200000000)
    except unicorn.UcError as error:
        line = int.from_bytes(engine.mem_read(exports[b"FailureLine"], 4), "little")
        pc = engine.reg_read(UC_ARM64_REG_PC)
        raise RuntimeError(f"ARM64 test_session.c:{line}, PC={pc:#x}") from error
    assert engine.reg_read(UC_ARM64_REG_PC) == base, "ARM64 tests did not return"
    assert engine.reg_read(UC_ARM64_REG_X0) == 0, f"ARM64 test_kmdf.c:{engine.reg_read(UC_ARM64_REG_X0)}"
    print("PASS ARM64 session and pinned media library in Unicorn with simulated ADSP and WDF")
    return unicorn.__version__


def verify():
    assert Path.cwd() == work and sys.argv[1] in ("inputs", "outputs")
    snapshot = work / "inputs.json"
    data = inputs()
    if sys.argv[1] == "inputs":
        snapshot.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
        print("PASS factory GPR, coherent audio IOVA pool, both SMMU stream matches, mainline APM, pinned media and uke")
        return
    assert data == json.loads(snapshot.read_bytes())
    image = pefile.PE(str(work / "link-check.dll"))
    assert image.FILE_HEADER.Machine == 0xAA64 and image.OPTIONAL_HEADER.Subsystem == 1
    assert not image.OPTIONAL_HEADER.AddressOfEntryPoint
    imports = {library.dll.decode().lower(): [item.name.decode() for item in library.imports]
               for library in image.DIRECTORY_ENTRY_IMPORT}
    assert set(imports) <= {"ntoskrnl.exe", "hal.dll", "wdfldr.sys"}
    assert "KeGetCurrentIrql" in sum(imports.values(), [])
    assert not re.search("MmMap|ZwWrite|ZwSet|HalSet|IoCreateDevice|IoConnect|AllocatePool", str(imports))
    tests = (work / "test.log").read_text(encoding="utf-8-sig").splitlines()
    assert tests and tests == (work / "sanitizers.log").read_text(encoding="utf-8-sig").splitlines()
    assert tests.count("KMDF through simulated WDF target") == 1 and tests.count("Direct simulated transport") == 1
    artifacts = ("muyu-gpr.lib", "link-check.dll", "gpr-test.exe", "gpr-checked.exe", "emulated.dll")
    results = {"inputs": data, "imports": imports, "tests": tests, "hardware_tested": False,
               "x64_sanitizers": ["address", "undefined (trap)"], "arm64_unicorn": emulate(),
               "source_inspection": inspect_resources(),
               "artifacts": {name: digest(work / name) for name in artifacts}}
    (work / "evidence.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    print("PASS ARM64 native integration, no hardware imports, source and library hashes unchanged")


if __name__ == "__main__":
    verify()
