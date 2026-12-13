"""Check the compiled muyu DSDT against a staged ARM64 diagnostic kit."""

import argparse
import re
import struct
import subprocess
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
BUSES = {
    "I2C0": ("MYUI0000", 0xA80000, 0x181, {0x11}),
    "I2C3": ("MYUI0003", 0xA8C000, 0x184, {0x4C}),
    "I2C8": ("MYUI0008", 0x880000, 0x195, set()),
    "IC11": ("MYUI000B", 0x88C000, 0x269, {0x34, 0x35, 0x36, 0x37}),
    "IC12": ("MYUI000C", 0x890000, 0x26A, {0x11}),
}
DEVICES = {
    "MYUG0735": "adreno735", "MYUA0001": "muyuadsp", "MYUP0001": "muyupower",
    "MYUM0001": "muyuawid", "MYUL0001": "muyulight", "QCOM050D": "uke_gpio",
    "MYUH0001": "uke_hall", "MYUT0002": "uke_tsens", "MYUK0001": "muyukbd",
    "MYUU0010": "muyuuart10", "QCOM0616": "muyuuart5", "QCOM060E": "muyuspi",
    "NTTS3653": "nt36xxx",
    **{device: "muyui2c" if name == "I2C3" else "muyuspb"
       for name, (device, *_) in BUSES.items()},
}
CLOCK_REGIONS = {
    "Q0CB": (0x123000, 0x1C), "Q0VR": (0x152008, 4),
    "Q1CB": (0x123150, 0x1C), "Q1VR": (0x152010, 4),
}
CLOCK_BRANCHES = {
    "I2C0": 0x118004, "I2C3": 0x118284, "I2C8": 0x11E004,
    "IC11": 0x11E3AC, "IC12": 0x11E4E4,
}


def disassemble(aml, iasl):
    data = aml.read_bytes()
    if (len(data) < 36 or data[:4] != b"DSDT" or struct.unpack_from("<I", data, 4)[0] != len(data)
            or sum(data) % 256 or data[16:24].rstrip(b" \0") != b"SM8635"):
        raise ValueError("Expected a valid SM8635 DSDT")
    with tempfile.TemporaryDirectory() as temporary:
        local = Path(temporary, "DSDT.aml")
        local.write_bytes(data)
        subprocess.run([iasl, "-d", local], check=True, capture_output=True)
        text = local.with_suffix(".dsl").read_text()
    return re.sub(r"//[^\n]*|/\*.*?\*/", "", text, flags=re.S)


def resources(source):
    fixed = re.compile(r"Memory32Fixed\s*\((\w+),\s*(0x\w+),\s*(0x\w+)")
    memory = sorted((int(base, 16), int(size, 16)) for _, base, size in fixed.findall(source))
    if len(memory) != source.count("Memory32Fixed") or (0x81D00000, 0x200000) not in memory:
        raise ValueError("Missing or unrecognized memory resource")
    panel = re.split(r"\bDevice\s*\(DPU0\)", source)
    if len(panel) != 2:
        raise ValueError("Missing or duplicate DPU0")
    body = re.split(r"\bDevice\s*\(", panel[1], maxsplit=1)[0]
    if ('"MYUD0001"' not in body or "Interrupt" in body or
            [(mode, int(start, 16), int(length, 16)) for mode, start, length in fixed.findall(body)] !=
            [("ReadOnly", 0xAE01000, 0x46000), ("ReadOnly", 0xAF08000, 0x2000)]):
        raise ValueError("Unexpected DPU resources")
    limit = 0
    for base, size in memory:
        if not size or base < limit or base + size > 2**32:
            raise ValueError(f"Overlapping or invalid MMIO range at {base:#x}")
        limit = base + size
    regions = re.findall(r"OperationRegion\s*\((\w+),\s*SystemMemory,\s*(0x\w+),\s*(0x\w+)\)", source)
    expected_regions = {**CLOCK_REGIONS, "DWC3": (0x0A60C100, 0x200)}
    if (len(regions) != len(expected_regions) or len(regions) != source.count("OperationRegion")
            or {name: (int(base, 16), int(size, 16)) for name, base, size in regions} != expected_regions
            or (0x0A600000, 0x100000) not in memory):
        raise ValueError("Unexpected QUP or USB operation region")
    for name, (base, size) in CLOCK_REGIONS.items():
        if any(start < base + size and start + length > base for start, length in memory):
            raise ValueError(f"Device resource overlaps shared clock region {name}")
    interrupt = re.compile(r"Interrupt\s*\(([^)]*)\)\s*\{([^}]*)\}")
    interrupts = {}
    for options, numbers in interrupt.findall(source):
        mode = tuple(field.strip() for field in options.split(",")[:4])
        for number in numbers.split(","):
            if not number.strip():
                continue
            irq = int(number, 0)
            if irq in interrupts and (not mode[3].startswith("Shared") or mode != interrupts[irq]):
                raise ValueError(f"Interrupt conflict at GSI {irq:#x}")
            interrupts[irq] = mode
    if not {0x14C, 0x73, 0x185, 0x129, 0x186, 0x268, 0xA2, 0xA5}.issubset(interrupts):
        raise ValueError("Missing GPU, SPI, UFS, UART or USB interrupt")
    for name, (device, base, irq, _) in BUSES.items():
        body = re.split(rf"\bDevice\s*\({name}\)", source)
        if len(body) != 2:
            raise ValueError(f"Missing or duplicate {name} controller")
        block = re.split(r"\bDevice\s*\(", body[1], maxsplit=1)[0]
        windows = [(mode, int(start, 16), int(length, 16)) for mode, start, length in fixed.findall(block)]
        clock = "Q0CK" if name in ("I2C0", "I2C3") else "Q1CK"
        if (f'"{device}"' not in block or windows != [("ReadWrite", base, 0x4000),
                                                     ("ReadOnly", CLOCK_BRANCHES[name], 0x48)]
                or not re.search(rf"Method \(GCLK, 0, NotSerialized\)\s*{{\s*Return \({clock} \(\)\)", block)
                or not any(int(values.split(",")[0], 0) == irq for _, values in interrupt.findall(block))):
            raise ValueError(f"Wrong controller resources for {name}")
    connections = re.findall(
        r'I2cSerialBusV2\s*\((0x\w+),\s*ControllerInitiated,\s*(0x\w+),\s*'
        r'AddressingMode7Bit,\s*"\\\\_SB\.(\w+)",\s*0x00,\s*ResourceConsumer,\s*,\s*Exclusive,', source)
    actual = [(bus, int(address, 16)) for address, speed, bus in connections if int(speed, 16) == 400000]
    expected = {(bus, address) for bus, (_, _, _, addresses) in BUSES.items() for address in addresses}
    if len(actual) != source.count("I2cSerialBus") or len(actual) != len(expected) or set(actual) != expected:
        raise ValueError(f"Unexpected or duplicate I2C resource in {actual}")
    print(f"PASS {len(memory)} memory ranges, {len(regions)} operation regions, "
          f"{len(interrupts)} GSIs and {len(actual)} I2C connections")


def bindings(source, packages, graphics=True):
    expected = DEVICES.copy()
    if (packages / "Muyu/Panel").exists():
        expected["MYUD0001"] = "muyupanel"
    if not graphics:
        del expected["MYUG0735"]
    ids = re.findall(r'Name\s*\(_HID,\s*"([^"]+)"', source)
    if re.search(r"QCOMFF(EA|EB|EC)", source):
        raise ValueError("Unsafe platform-wide compatible ID")
    claimed = {}
    for package in sorted(packages.rglob("*.inf")):
        if package == packages / "Muyu/Wlan/ms/netnwifi.inf":
            continue
        text = package.read_text(encoding="utf-8-sig")
        matches = re.findall(r"(?im)^\s*%[^%]+%\s*=\s*[^,\n]+,\s*ACPI\\(\w+)\s*$", text)
        if not matches:
            raise ValueError(f"Missing dedicated ACPI binding in {package}")
        for device in matches:
            device = device.upper()
            if ids.count(device) != 1 or device in claimed or expected.get(device) != package.stem.lower():
                raise ValueError(f"Ambiguous or unexpected binding for {device} in {package}")
            claimed[device] = package.stem.lower()
        if package.stem.lower() in {"muyui2c", "muyuspb"}:
            version = re.search(r"(?im)^DriverVer\s*=\s*[^,\n]+,\s*(\d+\.\d+\.\d+\.\d+)\s*$", text)
            if not version or tuple(map(int, version[1].split("."))) < (1, 0, 0, 2):
                raise ValueError(f"Controller predates the shared GCLK interface in {package}")
    if claimed != expected:
        raise ValueError(f"Unmatched devices {expected.keys() - claimed.keys()}")
    print(f"PASS {len(claimed)} unique ACPI matches across {len(set(claimed.values()))} packages")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--packages", type=Path, required=True)
    parser.add_argument("--without-graphics", action="store_true", help="Require a kit without Adreno735")
    parser.add_argument("--aml", type=Path, default=ROOT / "Silicium-ACPI/Platforms/Xiaomi/muyu/DSDT.aml")
    parser.add_argument("--iasl", type=Path, default=ROOT / "tools/iasl/iasl.exe")
    args = parser.parse_args()
    table = disassemble(args.aml, args.iasl)
    resources(table)
    bindings(table, args.packages, not args.without_graphics)
