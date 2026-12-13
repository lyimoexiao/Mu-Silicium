"""Offline THP19 MYDP regression. Run with .venv/Scripts/python.exe -B."""

import ctypes as ct
import hashlib
import json
import lzma
import os
from pathlib import Path
import re
import struct
import subprocess
import uuid
import zlib

import capstone
import pefile


ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "pe-work/thp19/panel-efi"
BOOT = ROOT / "Silicon/Silicium/SiliciumPkg/Library/BootManagerLib"
PANEL = ROOT / "Resources/Drivers/muyu-gpu/panel"
DRIVERS = ROOT / "Binaries/muyu/QcomPkg/Drivers"
TICKS = 0xFE0123456789ABCD
U32 = ct.c_uint32
U64 = ct.c_uint64
OCTET = ct.c_uint8

HOST = r'''
#include "Silicon/Silicium/SiliciumPkg/Library/BootManagerLib/MuyuPanel.c"
typedef UINT8 UCHAR;
typedef UINT32 ULONG;
typedef UINT64 ULONGLONG;
#include "Resources/Drivers/muyu-gpu/panel/handoff.h"

typedef struct {
  UINT32 Handles, Descriptors, Reads, Stalls, Locates, Counters, Installs, Logs, Warnings, Errors;
  UINT32 Addresses[112];
  UINT8 Table[76];
} RECORD;

STATIC_ASSERT (sizeof (RECORD) == 564, "host ABI");
STATIC_ASSERT (sizeof (UINTN) == 8, "64-bit required");

static EFI_BOOT_SERVICES Boot;
static EFI_DXE_SERVICES Dxe;
static EFI_SYSTEM_TABLE System;
static EFI_GRAPHICS_OUTPUT_PROTOCOL Gop;
static EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE Mode, OtherMode;
static EFI_GRAPHICS_OUTPUT_MODE_INFORMATION Info;
static EFI_ACPI_TABLE_PROTOCOL Acpi;
EFI_BOOT_SERVICES *gBS = &Boot;
EFI_DXE_SERVICES *gDS = &Dxe;
EFI_SYSTEM_TABLE *gST = &System;
EFI_GUID gEfiGraphicsOutputProtocolGuid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
EFI_GUID gEfiAcpiTableProtocolGuid = EFI_ACPI_TABLE_PROTOCOL_GUID;
static RECORD *Trace;
static const char *Fault;
static UINT32 DescriptorIndex;
static const UINT32 *Values;
static UINT64 Tick;

static BOOLEAN Is(const char *Name) {
  const char *Cursor = Fault;
  while (*Cursor && *Cursor == *Name) { ++Cursor; ++Name; }
  return *Cursor == *Name;
}

void *memset(void *Dest, int Value, UINTN Length) {
  volatile UINT8 *Bytes = Dest;
  while (Length--) *Bytes++ = (UINT8)Value;
  return Dest;
}

VOID *EFIAPI CopyMem(VOID *Dest, CONST VOID *Src, UINTN Length) {
  UINT8 *Output = Dest;
  const UINT8 *Input = Src;
  while (Length--) *Output++ = *Input++;
  return Dest;
}

INTN EFIAPI CompareMem(CONST VOID *First, CONST VOID *Second, UINTN Length) {
  const UINT8 *Left = First, *Right = Second;
  for (UINTN Index = 0; Index < Length; ++Index)
    if (Left[Index] != Right[Index]) return (INTN)Left[Index] - Right[Index];
  return 0;
}

UINT8 EFIAPI CalculateCheckSum8(CONST UINT8 *Bytes, UINTN Length) {
  UINT8 Sum = 0;
  while (Length--) Sum -= *Bytes++;
  return Sum;
}

UINTN EFIAPI UnicodeSPrint(CHAR16 *Buffer, UINTN Size, CONST CHAR16 *Format, ...) {
  if (!Buffer || Size < sizeof(CHAR16) || !Format) Trace->Errors++;
  else Buffer[0] = 0;
  return 0;
}

EFI_STATUS EFIAPI MuBootLogWrite(CONST CHAR16 *Message) {
  const CHAR16 *Warning = L"DPU counter unchanged, scan activity unconfirmed";
  if (!Message) Trace->Errors++;
  else {
    while (*Message && *Message == *Warning) { ++Message; ++Warning; }
    if (!*Message && !*Warning) Trace->Warnings++;
  }
  Trace->Logs++;
  return Is("log_failure") ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

static EFI_STATUS EFIAPI Lookup(EFI_HANDLE Handle, EFI_GUID *Protocol, VOID **Object) {
  if (Handle != &System || Protocol != &gEfiGraphicsOutputProtocolGuid || Trace->Handles++)
    Trace->Errors++;
  if (Is("handle_error")) return EFI_DEVICE_ERROR;
  *Object = Is("no_gop") ? NULL : &Gop;
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI Describe(EFI_PHYSICAL_ADDRESS Base, EFI_GCD_MEMORY_SPACE_DESCRIPTOR *Space) {
  UINT32 Index = Trace->Descriptors++;
  if (Index > 1 || Base != (Index ? 0xAE01000 : 0xAF08000) || Trace->Reads || Trace->Handles != 1)
    Trace->Errors++;
  memset(Space, 0, sizeof(*Space));
  Space->GcdMemoryType = EfiGcdMemoryTypeMemoryMappedIo;
  Space->BaseAddress = Base;
  Space->Length = Index ? 0x46000 : 0x2000;
  Space->Capabilities = Space->Attributes = EFI_MEMORY_UC;
  if (Is("dal_window")) {
    Space->BaseAddress = 0xAE00000;
    Space->Length = 0x200000;
    Space->Attributes |= EFI_MEMORY_XP;
  }
  if (Index != DescriptorIndex) return EFI_SUCCESS;
  if (Is("gcd_error")) return EFI_NOT_FOUND;
  if (Is("gcd_type")) Space->GcdMemoryType = EfiGcdMemoryTypeSystemMemory;
  if (Is("gcd_image")) Space->ImageHandle = &System;
  if (Is("gcd_device")) Space->DeviceHandle = &System;
  if (Is("gcd_above")) Space->BaseAddress++;
  if (Is("gcd_short")) Space->Length--;
  if (Is("gcd_shift")) Space->BaseAddress--;
  if (Is("gcd_empty")) Space->Length = 0;
  if (Is("gcd_wrap")) Space->Length = MAX_UINT64 - Base + 2;
  if (Is("gcd_last")) Space->Length = MAX_UINT64 - Base + 1;
  if (Is("gcd_cap")) Space->Capabilities = EFI_MEMORY_WB;
  if (Is("gcd_attr")) Space->Attributes = 0;
  if (Is("gcd_rp")) Space->Attributes |= EFI_MEMORY_RP;
  if (Is("gcd_mixed")) Space->Attributes |= EFI_MEMORY_WC;
  return EFI_SUCCESS;
}

UINT32 EFIAPI MmioRead32(UINTN Address) {
  UINT32 Index = Trace->Reads++;
  if (Index >= 112 || Trace->Descriptors != 2 || Trace->Stalls != (Index >= 56) ||
      Address > MAX_UINT32 || (Address & 3)) {
    Trace->Errors++;
    return 0;
  }
  Trace->Addresses[Index] = (UINT32)Address;
  return Values[Index];
}

static EFI_STATUS EFIAPI Delay(UINTN Microseconds) {
  if (Microseconds != 20000 || Trace->Reads != 56 || Trace->Stalls++) Trace->Errors++;
  if (Is("gop_change")) Info.HorizontalResolution++;
  if (Is("mode_change")) Mode.Mode++;
  if (Is("max_change")) Mode.MaxMode++;
  if (Is("version_change")) Info.Version++;
  if (Is("height_change")) Info.VerticalResolution++;
  if (Is("pitch_change")) Info.PixelsPerScanLine++;
  if (Is("format_change")) Info.PixelFormat = PixelBltOnly;
  if (Is("base_change")) Mode.FrameBufferBase += 1ULL << 32;
  if (Is("size_change")) Mode.FrameBufferSize += 1ULL << 32;
  if (Is("info_shortened")) Mode.SizeOfInfo--;
  if (Is("info_lost")) Mode.Info = NULL;
  if (Is("mode_lost")) Gop.Mode = NULL;
  if (Is("mode_replaced")) {
    CopyMem(&OtherMode, &Mode, sizeof(Mode));
    Gop.Mode = &OtherMode;
  }
  if (Is("reenter")) MuyuPanelHandoff();
  return Is("stall_failure") ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

static EFI_STATUS EFIAPI Locate(EFI_GUID *Protocol, VOID *Registration, VOID **Object) {
  if (Trace->Reads != 112 || Protocol != &gEfiAcpiTableProtocolGuid || Registration || Trace->Locates++)
    Trace->Errors++;
  *Object = Is("no_acpi") ? NULL : &Acpi;
  if (Is("late_change")) Mode.FrameBufferBase++;
  return Is("locate_error") ? EFI_NOT_FOUND : EFI_SUCCESS;
}

UINT64 EFIAPI GetPerformanceCounter(VOID) {
  if (Trace->Locates != 1 || Trace->Counters++) Trace->Errors++;
  return Tick;
}

static EFI_STATUS EFIAPI Install(EFI_ACPI_TABLE_PROTOCOL *This, VOID *Buffer, UINTN Size, UINTN *Key) {
  if (This != &Acpi || Size != 76 || !Buffer || !Key || Trace->Counters != 1 || Trace->Installs++) {
    Trace->Errors++;
    return EFI_INVALID_PARAMETER;
  }
  CopyMem(Trace->Table, Buffer, Size);
  *Key = 9;
  return Is("install_error") ? EFI_OUT_OF_RESOURCES : EFI_SUCCESS;
}

__declspec(dllexport) UINT64 Verify(const UINT8 *Buffer, UINT32 Length) {
  return VerifiedTicks(Buffer, Length);
}

__declspec(dllexport) EFI_STATUS Run(RECORD *Record, const UINT32 *Input, UINT64 Ticks,
                                    const char *Failure, UINT32 Target, UINT32 Wrapper) {
  Trace = Record;
  Fault = Failure;
  Values = Input;
  Tick = Ticks;
  DescriptorIndex = Target;
  System.ConsoleOutHandle = &System;
  Boot.HandleProtocol = Lookup;
  Boot.LocateProtocol = Locate;
  Boot.Stall = Delay;
  gDS = Is("no_ds") ? NULL : &Dxe;
  Dxe.GetMemorySpaceDescriptor = Is("no_descriptor") ? NULL : Describe;
  Acpi.InstallAcpiTable = Is("no_install") ? NULL : Install;
  Gop.Mode = Is("no_mode") ? NULL : &Mode;
  Mode.Mode = Is("bad_mode");
  Mode.MaxMode = Is("max_mode") ? 2 : 1;
  Mode.Info = Is("no_info") ? NULL : &Info;
  Mode.SizeOfInfo = sizeof(Info) - Is("short_info") + Is("long_info");
  Mode.FrameBufferBase = 0xE3940000ULL + ((UINT64)Is("base") << 32);
  Mode.FrameBufferSize = 27340800ULL + ((UINT64)Is("size") << 32);
  Info.Version = Is("version");
  Info.HorizontalResolution = 3200 + Is("width");
  Info.VerticalResolution = 2136 + Is("height");
  Info.PixelsPerScanLine = 3200 + Is("pitch");
  Info.PixelFormat = Is("format") ? PixelRedGreenBlueReserved8BitPerColor : PixelBlueGreenRedReserved8BitPerColor;
  if (!Wrapper) return PublishPanel();
  MuyuPanelHandoff();
  return EFI_SUCCESS;
}
'''


class Record(ct.Structure):
    _fields_ = [(name, U32) for name in "handles descriptors reads stalls locates counters installs logs warnings errors".split()]
    _fields_ += [("addresses", U32 * 112), ("table", OCTET * 76)]


def build():
    llvm = next((ROOT / ".tools").glob("llvm-*/clang+llvm-*/bin/clang.exe")).parent
    env = os.environ.copy()
    for key in ("TEMP", "TMP"):
        env[key] = str(OUT / "tmp")
    (OUT / "tmp").mkdir(exist_ok=True, parents=True)
    (OUT / "host.c").write_text(HOST, encoding="ascii")
    include = ROOT / "Mu_Basecore/MdePkg/Include"
    for arch, target, source, output in [
        ("AArch64", "aarch64", BOOT / "MuyuPanel.c", "panel-arm64.obj"),
        ("X64", "x86_64", "host.c", "host.obj"),
    ]:
        subprocess.run([
            llvm / "clang.exe", "--target=" + target + "-pc-windows-msvc", "-std=c11", "-O2",
            "-ffreestanding", "-fno-builtin", "-fno-stack-protector", "-fshort-wchar", "-Werror",
            "-I", ROOT, "-I", include, "-I", include / arch, "-I", ROOT / "Silicon/Silicium/SiliciumPkg/Include",
            "-c", source, "-o", output,
        ], cwd=OUT, env=env, check=True)
    assert struct.unpack_from("<H", (OUT / "panel-arm64.obj").read_bytes())[0] == 0xAA64
    symbols = subprocess.check_output([llvm / "llvm-nm.exe", "-u", "panel-arm64.obj"],
                                      cwd=OUT, env=env, text=True)
    assert {line.split()[-1] for line in symbols.splitlines() if line.strip()} == {
        "CalculateCheckSum8", "CompareMem", "CopyMem", "GetPerformanceCounter", "MmioRead32", "MuBootLogWrite",
        "UnicodeSPrint", "gBS", "gDS", "gEfiAcpiTableProtocolGuid", "gEfiGraphicsOutputProtocolGuid", "gST"}
    (OUT / "arm64-undefined.txt").write_text(symbols, encoding="ascii")
    for filename in ("host.dll", "first-error.dll"):
        subprocess.run([llvm / "lld-link.exe", "/dll", "/noentry", "/nodefaultlib", "/out:" + filename,
                        "/noimplib", "host.obj"], cwd=OUT, env=env, check=True)
    return load("host.dll")


def load(filename):
    assert ct.sizeof(Record) == 564
    library = ct.CDLL(str(OUT / filename))
    library.Run.argtypes = [ct.POINTER(Record), ct.POINTER(U32), U64, ct.c_char_p, U32, U32]
    library.Run.restype = U64
    library.Verify.argtypes = [ct.POINTER(OCTET), U32]
    library.Verify.restype = U64
    return library


BRANCHES = {"ahb": 0xA4, "mdp": 0x0C, "pclk0": 4, "pclk1": 8, "byte0": 0x28, "byte1": 0x30}
BLOCKS = {
    "MDP": (0x1000, 0x8F000), "MDP_CTL_0": (0x16000, 0x1000),
    "MDP_VP_0_VIG_0_SSPP": (0x5000, 0x400), "MDP_VP_0_VIG_1_SSPP": (0x7000, 0x400),
    "MDP_VP_0_LAYER_0": (0x45000, 0x400), "MDP_VP_0_LAYER_1": (0x46000, 0x400),
    "MDP_INTF_1": (0x36000, 0x300), "MDP_INTF_2": (0x37000, 0x300),
    "DISP_CC_DISP_CC_REG": (0x108000, 0x18000),
}
MDSS = 0xAE00000
CC = 0xAF08000
MDP = 0xAE01000


def binary(name, suffix=""):
    data = (DRIVERS / name / (name + suffix + ".efi")).read_bytes()
    image = pefile.PE(data=data, fast_load=True)
    assert image.FILE_HEADER.Machine == 0xAA64 and image.OPTIONAL_HEADER.ImageBase == 0
    assert all(section.VirtualAddress == section.PointerToRawData for section in image.sections)
    return data


def cstring(data, address):
    return data[address:data.index(b"\0", address)].decode("ascii")


def image_check(clock, dal):
    path = OUT.parent / "Mu-muyu-thp19.img"
    if not path.is_file():
        print("SKIP THP19 image unavailable")
        return None
    image = path.read_bytes()
    assert image.startswith(b"ANDROID!")
    kernel_size = struct.unpack_from("<I", image, 8)[0]
    body = zlib.decompress(image[4096:4096 + kernel_size], 31)
    guid = uuid.UUID("EE4E5898-3914-4259-9D6E-DC7BD79403CF").bytes_le
    sections = [match.start() - 4 for match in re.finditer(re.escape(guid), body)
                if body[match.start() - 1] == 2 and body[match.start() + 16:match.start() + 18] == b"\x18\0"]
    assert len(sections) == 1
    start = sections[0]
    end = start + int.from_bytes(body[start:start + 3], "little")
    assert start + 24 < end <= len(body)
    archive = lzma.LZMADecompressor(lzma.FORMAT_ALONE, memlimit=128 << 20)
    volume = archive.decompress(body[start + 24:end], max_length=96 << 20)
    assert archive.eof and b"_FVH" in volume
    blobs = {"ClockDxe.patched": clock, "DALSYSDxe": dal,
             "handoff_marker": "DPU MYDP THP19 Handoff=%r".encode("utf-16-le")}
    assert all(blob in volume for blob in blobs.values())
    print("PASS THP19 image exact embedded ClockDxe.patched, DALSYSDxe and MYDP marker")
    warning = "DPU counter unchanged, scan activity unconfirmed".encode("utf-16-le")
    print("IMAGE counter warning present:", warning in volume, "(source regression runs independently)")
    if warning in volume:
        blobs["counter_warning"] = warning
    return dict(sha256=hashlib.sha256(image).hexdigest(), fv_offsets={
        name: hex(volume.index(blob)) for name, blob in blobs.items()})


def firmware():
    raw = binary("ClockDxe")
    patched = binary("ClockDxe", ".patched")
    dal = binary("DALSYSDxe")
    result = {"firmware_sha256": {name: hashlib.sha256(data).hexdigest() for name, data in
              [("ClockDxe", raw), ("ClockDxe.patched", patched), ("DALSYSDxe", dal)]}}
    result["image"] = image_check(patched, dal)
    assert len(raw) == len(patched) and raw[:0xA5A0] == patched[:0xA5A0] and raw[0xA5A8:] == patched[0xA5A8:]
    window = struct.pack("<QQ", MDSS, 0x200000)
    assert raw[0x1F2F8:0x1F308] == window
    root = dal.index(window + struct.pack("<Q", MDSS)) - 8
    name, base, size, mapped, start = struct.unpack_from("<5Q", dal, root)
    assert cstring(dal, name) == "MDSS" and mapped == base == MDSS
    result["dal_mdss"] = dict(offset=hex(root), base=hex(base), size=hex(size), table=hex(start))
    blocks = {}
    for offset in range(start, len(dal) - 23, 24):
        pointer, relative, length = struct.unpack_from("<QQQ", dal, offset)
        if not pointer:
            break
        label = cstring(dal, pointer)
        if label in BLOCKS:
            assert label not in blocks and BLOCKS[label] == (relative, length), label
            assert relative + length <= size
            blocks[label] = dict(row=hex(offset), address=hex(base + relative), size=hex(length))
        if blocks.keys() == BLOCKS.keys():
            break
    assert blocks.keys() == BLOCKS.keys()
    result["dal_blocks"] = blocks
    rows = {}
    for short, relative in BRANCHES.items():
        label = f"disp_cc_mdss_{short}_clk"
        pointer = raw.index(label.encode() + b"\0")
        matches = []
        for match in re.finditer(re.escape(struct.pack("<Q", pointer)), raw):
            row = match.start()
            branch, reset, vote, mask, ops = struct.unpack_from("<5Q", raw, row + 24)
            if reset == CC:
                matches.append(row)
                assert branch == CC + relative and not vote and not mask and ops == 0x32518
        assert len(matches) == 1, label
        rows[label] = dict(row=hex(matches[0]), address=hex(CC + relative), reset=hex(CC))
    result["clock_branches"] = rows
    gdsc_name, _, gdsc, extra, vote, mask, gdsc_ops = struct.unpack_from("<7Q", raw, 0x28B00)
    assert cstring(raw, gdsc_name) == "disp_cc_mdss_core_gdsc"
    assert (gdsc, extra, vote, mask, gdsc_ops) == (0xAF09000, 0, 0, 0, 0x32600)
    assert struct.unpack_from("<4Q", raw, 0x32518 + 16) == (0xF86C, 0xF8A4, 0xF8CC, 0xF8F0)
    assert struct.unpack_from("<2Q", raw, gdsc_ops + 16) == (0xFC24, 0xFC58)
    engine = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    instructions = {}
    for begin, end in [(0x62D0, 0x62E4), (0xC440, 0xC460), (0xF86C, 0xF8CC),
                       (0xF8F0, 0xF90C), (0xFC24, 0xFC74)]:
        for item in engine.disasm(raw[begin:end], begin):
            instructions[item.address] = (item.mnemonic + " " + item.op_str).rstrip()
    assert instructions[0x62D0] == "mov w8, #0x68" and instructions[0x62D8] == "add x0, x8, #0x18"
    assert instructions[0x62DC] == "bl #0xc440" and instructions[0xC444] == "ldr x8, [x0, #0x20]"
    assert instructions[0xC44C] == "ldr x1, [x8, #0x18]" and instructions[0xC454] == "br x1"
    assert [instructions[addr] for addr in range(0xF8AC, 0xF8C4, 4)] == [
        "ldr w8, [x8]", "lsr w8, w8, #0x1c", "cmp w8, #0",
        "ccmp w8, #2, #4, ne", "cset w0, eq", "ret"]
    assert instructions[0xF884] == "mov w9, #1" and instructions[0xF88C] == "tst w8, w9"
    assert instructions[0xF8FC] == "and w0, w8, #1" and instructions[0xFC64] == "lsr w0, w8, #0x1f"
    result["clock_read_instructions"] = {hex(addr): text for addr, text in instructions.items()}
    result["clock_gdsc"] = dict(row="0x28b00", address=hex(gdsc), ops=hex(gdsc_ops))
    print("PASS original + patched ClockDxe, six named CBCR rows, reset, GDSC, ARM64 status tests and DAL MDSS blocks")
    return result


def model():
    clocks = [("reset", CC, 0), ("gdsc", CC + 0x1000, 0x80000000), ("cfg", CC + 0x1004, 0x10000)]
    clocks += [(label, CC + offset, 1) for label, offset in BRANCHES.items()]
    layout = []

    def block(label, name, fields):
        offset, length = BLOCKS[name]
        for field, relative, value in fields:
            address = MDSS + offset + relative
            assert 0 <= relative <= length - 4 and MDP <= address <= MDP + 0x46000 - 4
            layout.append((label + "." + field, address, value))

    block("ctl", "MDP_CTL_0", [
        ("lm0", 0, 0x100002D), ("lm1", 4, 0x100002D), ("active", 0xF4, 6), ("fetch", 0xFC, 0x30000)])
    half = (2136 << 16) | 1600
    for side, origin in enumerate((0, 1600)):
        block(f"vig{side}", f"MDP_VP_0_VIG_{side}_SSPP", [
            ("size", 0, half), ("src", 8, origin), ("out_size", 12, half), ("out", 16, origin),
            ("base", 20, 0xE3940000), ("stride", 36, 12800), ("format", 48, 0x237FF),
            ("unpack", 52, 0x03020001), ("op", 56, 1 << 31), ("mr", 0x170, 0)])
        block(f"lm{side}", f"MDP_VP_0_LAYER_{side}", [("op", 0, side << 31), ("size", 4, half)])
        block(f"intf{side + 1}", f"MDP_INTF_{side + 1}", [
            ("enable", 0, 1), ("hsync", 8, (572 << 16) | 16), ("period", 12, 572 * 2310),
            ("frame", 0xAC, 22836), ("line", 0xB0, 1220)])
    assert len(layout) == 38 and len(set(address for _, address, _ in layout + clocks)) == 47
    last = [(label, address, value + (2 if label.endswith(".frame") else 500 if label.endswith(".line") else 0))
            for label, address, value in layout]
    return clocks + layout + clocks + clocks + last + clocks


def references(sequence):
    dts = (ROOT / "Resources/DTBs/muyu.dts").read_text(encoding="utf-8")
    for text in ["reg = <0xaf00000 0x20000>", "reg = <0xaf09000 0x04>", "reg = <0xae00000 0x84000 ",
                 "qcom,sde-off = <0x1000>", "qcom,sde-ctl-off = <0x16000 ", "qcom,sde-sspp-off = <0x5000 0x7000 ",
                 "qcom,sde-mixer-off = <0x45000 0x46000 ", "qcom,sde-intf-off = <0x35000 0x36000 0x37000 ",
                 'qcom,sde-intf-type = "dp", "dsi", "dsi", "dp"', "0xae36000 0x300>", "0xae37000 0x300>"]:
        assert text in dts, text
    dsdt = (ROOT / "Silicium-ACPI/Platforms/Xiaomi/muyu/DSDT.asl").read_text(encoding="utf-8")
    device = dsdt.split('"MYUD0001"', 1)[1].split("Device (", 1)[0]
    ranges = [(int(base, 16), int(length, 16)) for base, length in
              re.findall(r"Memory32Fixed\s*\(ReadOnly,\s*(0x\w+),\s*(0x\w+)\)", device)]
    assert sorted(ranges) == [(MDP, 0x46000), (CC, 0x2000)]
    for _, address, _ in sequence:
        assert any(base <= address <= base + length - 4 for base, length in ranges)
    dsc = (ROOT / "Platforms/Xiaomi/muyuPkg/muyu.dsc").read_text(encoding="utf-8")
    for flag in ("PcdLogUsbDevices", "PcdMuyuPanelHandoff"):
        assert f".{flag}|TRUE" in dsc
    panel_dts = dts.split("qcom,mdss_dsi_o81_36_02_0a_dualdsi_dsc_vid {", 1)[1]
    timing = panel_dts.split("timing@120 {", 1)[1].split("timing@144 {", 1)[0]

    def dts_value(name):
        match = re.search(rf"{re.escape(name)} = <0x([0-9a-f]+)>;", timing)
        assert match, name
        return int(match.group(1), 16)

    expected_timing = {
        "qcom,mdss-dsi-panel-width": 0x640,
        "qcom,mdss-dsi-panel-height": 0x858,
        "qcom,mdss-dsi-h-front-porch": 0x71,
        "qcom,mdss-dsi-h-back-porch": 0x10,
        "qcom,mdss-dsi-h-pulse-width": 0x10,
        "qcom,mdss-dsi-v-front-porch": 0x1A,
        "qcom,mdss-dsi-v-back-porch": 0x92,
        "qcom,mdss-dsi-v-pulse-width": 0x02,
        "qcom,mdss-dsi-panel-framerate": 0x78,
        "qcom,mdss-dsi-panel-clockrate": 0x46E19970,
    }
    assert {name: dts_value(name) for name in expected_timing} == expected_timing
    assert expected_timing["qcom,mdss-dsi-panel-width"] + \
        expected_timing["qcom,mdss-dsi-h-front-porch"] + \
        expected_timing["qcom,mdss-dsi-h-back-porch"] + \
        expected_timing["qcom,mdss-dsi-h-pulse-width"] == 1745
    assert expected_timing["qcom,mdss-dsi-panel-height"] + \
        expected_timing["qcom,mdss-dsi-v-front-porch"] + \
        expected_timing["qcom,mdss-dsi-v-back-porch"] + \
        expected_timing["qcom,mdss-dsi-v-pulse-width"] == 2310
    inf = (PANEL / "MuyuPanel.inf").read_text(encoding="ascii")
    assert "[Panel.NTarm64.10.0]" in inf and "NTarm64.10.0...26100" not in inf
    assert "CatalogFile=MuyuPanel.cat" in inf and "ServiceBinary=%13%\\MuyuPanel.sys" in inf
    assert inf.count("ACPI\\") == 1 and "ACPI\\MYUD0001" in inf and "MYUG" not in inf
    efi = (BOOT / "MuyuPanel.c").read_text(encoding="utf-8")
    assert "DTS_HALF_WIDTH" in efi and "DTS_V_TOTAL" in efi and "MDP_H_PERIOD" in efi
    assert "firmware scanout" in efi and "Ownership=Firmware" in efi
    code = (PANEL / "panel.c").read_text(encoding="ascii")
    assert "PostSource" in code and "PresentCount" in code and "FirmwarePost" in code
    loader = (PANEL / "loader.c").read_text(encoding="ascii")
    assert "DisableAutoAcpiPostDeivce" in loader and "attempt < 240" in loader
    assert loader.index('Tool(DRVLOAD') < loader.index('RegDeleteValueW(key, L"Arm")')
    assert "State=%ls" in loader and "PostSource" in loader and "SystemDPI" in loader
    command = (ROOT / "Resources/PE/muyu-panel.cmd").read_text(encoding="ascii")
    run = command.split(":run\n", 1)[1].split(":restore\n", 1)[0]
    both = command.split(":check\n", 1)[1].split(":run\n", 1)[0]
    assert "goto execute" in run and "muyu-gpu-test.cmd" not in run
    assert 'muyu-gpu-test.cmd" run' in both
    assert "Continuing with panel-only test" in both and "GPU_RESULT" in both
    init = (ROOT / "Resources/PE/muyu-pe-init.cmd").read_text(encoding="ascii")
    assert 'muyu-panel.cmd" run' not in init and "panel check=" in init
    for script in ("muyu-panel.cmd", "muyu-pe-init.cmd", "startnet.cmd"):
        text = (ROOT / "Resources/PE" / script).read_text(encoding="ascii")
        assert not re.search(r"(?i)(applieddpi|logpixels|setdisplayconfig|changedisplaysettings|win8dpiscaling)", text)
    edid = [int(value, 16) for value in re.search(
        r"PcdFrameBufferEdid\|\{([^}]+)\}", dsc).group(1).replace("\n", " ").split(",")]
    assert len(edid) == 128 and not sum(edid) % 256 and edid[126] == 0
    assert (edid[21], edid[22]) == (24, 16)
    assert (edid[66], edid[67]) == (239, 163)
    print("PASS muyu DTS, MYUD0001 read-only resources, USB logging, panel PCDs, exact INF catalog, arm lifetime, manual run, check-only startup and no DPI override")
    old = ROOT / "pe-work/thp17/gpu/source"
    if old.is_dir():
        source = "\n".join((old / path).read_text(encoding="utf-8") for path in
                           ["mdp_scanout.h", "src/disp_mpo.h", "src/disp.c"])
        macros = {key: int(value, 16) for key, value in re.findall(
            r"^#define\s+(\w+)\s+(0x[0-9a-fA-F]+)", source, re.M)}
        expected = [macros[key] for key in ("DPU9_MPO_CTL_LAYER_LM0", "DPU9_MPO_CTL_LAYER_LM1",
                                            "DPU_CTL_INTF_ACTIVE", "DPU_CTL_FETCH_PIPE_ACT")]
        addresses = [MDP + macros["DPU_CTL0_OFFSET"] + offset for offset in expected]
        for side in (0, 1):
            for prefix, base, keys in [
                ("DPU9_MPO_SSPP_", f"DPU_SSPP_VIG{side}_OFFSET",
                 "SRC_SIZE SRC_XY OUT_SIZE OUT_XY SRC0_ADDR SRC_YSTRIDE0 SRC_FORMAT SRC_UNPACK SRC_OP_MODE MULTIRECT"),
                ("DPU9_MPO_LM_", f"DPU9_MPO_LM{side}_OFF", "OP_MODE OUT_SIZE"),
                ("DPU_INTF_", f"DPU_INTF{side + 1}_OFFSET",
                 "TIMING_EN HSYNC_CTL VSYNC_PERIOD_F0 FRAME_COUNT_REG LINE_COUNT_REG")]:
                addresses.extend(macros["MDP_BASE_PA"] + macros[base] + macros[prefix + key] for key in keys.split())
        assert addresses == [address for _, address, _ in sequence[9:47]]
        assert macros["SHENG_PA_DISP_CC"] + macros["SHENG_CC_CFG_GDSCR"] == CC + 0x1004
        print("PASS historical reference KMD macros for 38 offsets and CFG_GDSCR (reference only)")
    else:
        print("SKIP archived KMD sources unavailable")
    for version in (15, 16, 19):
        name = "muyu-boot.log" if version == 19 else "muyu-adreno735.log"
        path = ROOT / f"pe-work/thp{version}/before" / name
        if not path.is_file():
            print("SKIP missing", path)
            continue
        data = path.read_bytes()
        log = data.decode("utf-16" if data.startswith(b"\xff\xfe") else "utf-8-sig")
        if version == 19:
            assert "GOP Ready Mode=0/1 Size=3200x2136 PixelsPerLine=3200 Format=1 Base=E3940000 Bytes=27340800 Version=0 " in log
        else:
            for fragment in ["3200x2136 pitch=12800 pa=0xe3940000 fmt=22",
                             "pipe[0]@0x4000 src0=0xe3940000 sz=0x8580640 xy=0x0 mr=0x0",
                             "pipe[1]@0x6000 src0=0xe3940000 sz=0x8580640 xy=0x640 mr=0x0",
                             "ctl=0x15000 fetch=0x30000 unpack=0x03020001/0x03020001",
                             "ctlLm=0x0100002d/0x0100002d lmOp=0x00000000/0x80000000 lmSz=0x08580640/0x08580640",
                             "outXy=0x00000000/0x00000640 fmt=0x000237ff", "qos op=0x80000000",
                             "INTF1 LIVE en=1 htotal=572 vtotal=2310"]:
                assert fragment in log, fragment
        print("PASS archived partial evidence", path.relative_to(ROOT))


def checksum(data):
    result = bytearray(data)
    result[9] = 0
    result[9] = -sum(result) & 255
    return bytes(result)


def acpi(ticks):
    return checksum(struct.pack("<4sIBB6s8sI4sI6IQQ", b"MYDP", 76, 1, 0, b"MUYU  ", b"DUALDSI ",
                                1, b"MUYU", 1, 1, 3200, 2136, 12800, 1, 27340800, 0xE3940000, ticks))


def consumer(library, table):
    def verify(data, length=76):
        return library.Verify((OCTET * len(data)).from_buffer_copy(data), length)

    assert table == acpi(TICKS) and sum(table) % 256 == 0 and verify(table) == TICKS
    assert not library.Verify(None, 76)
    for length in [*range(76), 77, 0xFFFFFFFF]:
        assert not verify(table, length)
    for index in range(76):
        damaged = bytearray(table)
        damaged[index] ^= 1
        assert not verify(damaged), index
        if index < 9 or 36 <= index < 68:
            assert not verify(checksum(damaged)), index
        elif 10 <= index < 36:
            assert verify(checksum(damaged)) == TICKS, index
        elif index >= 68:
            assert verify(checksum(damaged)) == TICKS ^ (1 << (8 * (index - 68)))
    assert verify(acpi(0)) == 0
    print("PASS 76-byte ACPI exact equality, null, 78 invalid lengths, 76 damaged bytes, 41 rechecksummed semantic changes")
    print("OBSERVED corrected OEM / creator changes accepted, changed ticks returned verbatim; Arm checks expected QWORD separately")


NOT_FOUND, UNSUPPORTED, DENIED = 14, 3, 15
NOT_READY, COMPROMISED, NO_MEMORY = 6, 33, 9


def regression(library, sequence):
    names, addresses, values = map(list, zip(*sequence))
    cases = []
    risks = {}

    def run(label, code=0, *, fault="", target=0, change=None, count=112, ticks=TICKS,
            descriptors=2, locate=1, counter=1, install=1, wrapper=False, skip=False, warnings=0):
        stimulus = values.copy()
        for index, value in (change or {}).items():
            stimulus[index] = value
        trace = Record()
        status = library.Run(ct.byref(trace), (U32 * 112)(*stimulus), ticks, fault.encode(), target, wrapper)
        assert not trace.errors, (label, "service ordering", trace.errors)
        assert trace.warnings == warnings, (label, trace.warnings, warnings)
        assert status == (code | (1 << 63) if code else 0), (label, hex(status), code)
        observed = (trace.handles, trace.descriptors, trace.reads, trace.stalls, trace.locates,
                    trace.counters, trace.installs)
        expected = (1, descriptors, count, int(count > 56 or fault == "stall_failure"),
                    locate, counter, install)
        if skip:
            expected = (0,) * 7
        assert observed == expected, (label, observed, expected)
        assert list(trace.addresses[:trace.reads]) == addresses[:trace.reads], label
        table = bytes(trace.table)
        if install and not skip:
            assert library.Verify(trace.table, 76) == ticks and table == acpi(ticks), label
        else:
            assert table == bytes(76), label
        cases.append(dict(case=label, status=hex(status) if not wrapper else None, reads=trace.reads,
                          installs=trace.installs, logs=trace.logs, warnings=trace.warnings, changes=change or {}))
        return trace

    baseline = run("nominal")
    (OUT / "MYDP.bin").write_bytes(bytes(baseline.table))
    (OUT / "reads.tsv").write_text("index\tregister\taddress\tsynthetic_input\n" + "".join(
        f"{index}\t{names[index]}\t{address:#010x}\t{values[index]:#010x}\n"
        for index, address in enumerate(baseline.addresses)), encoding="ascii")
    consumer(library, bytes(baseline.table))
    active = names.index("ctl.active")
    run("active 2", change={active: 2, active + 56: 2})
    run("ticks one", ticks=1)
    run("ticks all bits", ticks=0xFFFFFFFFFFFFFFFF)
    for fault in ("dal_window", "long_info", "log_failure"):
        run(fault, fault=fault)
    early = dict(locate=0, counter=0, install=0)
    for fault in ("handle_error", "no_gop", "no_mode", "no_info", "bad_mode", "max_mode",
                  "short_info", "version", "width", "height", "pitch", "format", "base", "size",
                  "no_ds", "no_descriptor"):
        code = NOT_FOUND if fault in ("handle_error", "no_gop", "no_mode") else UNSUPPORTED
        if fault in ("no_ds", "no_descriptor"):
            code = DENIED
        run(fault, code, fault=fault, count=0, descriptors=0, **early)
    for target in (0, 1):
        run(f"gcd_last_{target}", fault="gcd_last", target=target)
        for kind in "error type image device above short shift empty wrap cap attr rp mixed".split():
            run(f"gcd_{kind}_{target}", DENIED, fault="gcd_" + kind, target=target,
                descriptors=target + 1, count=0, **early)
    run("stall_failure", NOT_READY, fault="stall_failure", count=56, **early)
    for fault in ("locate_error", "no_acpi", "no_install"):
        run(fault, NOT_FOUND, fault=fault, counter=0, install=0)
    run("zero ticks", NOT_READY, ticks=0, install=0)
    run("install_error", NO_MEMORY, fault="install_error")
    print("PASS GOP, GCD bounds and ownership, Stall(20000), ACPI lookup, zero ticks, failed InstallAcpiTable")

    invalid = {0: [1, 0xFFFFFFFF], 1: [0, 0x80000001, 0x80000002, 0x80000004, 0xFFFFFFFF],
               2: [0, 0x8000, 0x18000, 0xFFFFFFFF]}
    for stage in (0, 47, 56, 103):
        for position, rejected in invalid.items():
            index = stage + position
            for bad in rejected:
                run(f"clock {index} {bad:#x}", NOT_READY, change={index: bad}, count=index + 1, **early)
    for stage in (0, 47, 56, 103):
        for branch in range(3, 9):
            index = stage + branch
            for nibble in range(16):
                for enabled in (0, 1):
                    value = (nibble << 28) | enabled
                    label = f"{names[index]} @{index}={value:#010x}"
                    if not enabled or nibble not in (0, 2):
                        run(label, NOT_READY, change={index: value}, count=index + 1, **early)
                    else:
                        run(label, change={index: value})
    print("PASS four checkpoints, 768 CBCR combinations, only ClockDxe states 0/2 with enable bit accepted")

    stable = [index for index in range(9, 47) if not names[index].endswith((".frame", ".line"))]
    assert len(stable) == 34
    for index in stable:
        mask = 0x10000 if names[index].endswith(".hsync") else 1
        for positions in ([index], [index + 56], [index, index + 56]):
            run(f"{names[index]} {positions}", COMPROMISED,
                change={offset: values[offset] ^ mask for offset in positions}, **early)
    run("valid but different CTL active", COMPROMISED, change={active: 2}, **early)
    for key in ("hsync", "period"):
        run("both wrong " + key, COMPROMISED, change={
            index: value + (65536 if key == "hsync" else 1)
            for index, value in enumerate(values) if names[index].endswith("." + key)}, **early)
    print("PASS 34 layout fields mutated first, last and both, conflicting valid layouts and symmetric timing errors")

    counters = [index for index, name in enumerate(names) if name.endswith((".frame", ".line"))]
    for index in counters:
        run(f"invalid counter @{index}", COMPROMISED, change={index: 0xFFFFFFFF}, **early)
    run("all_ones", COMPROMISED, change={index: 0xFFFFFFFF for index in counters}, **early)
    for pulse in (0, 1, 16, 571, 572, 573, 65535):
        change = {index: (572 << 16) | pulse for index, name in enumerate(names) if name.endswith(".hsync")}
        if pulse == 16:
            run(f"hsync {pulse}", change=change)
        else:
            run(f"hsync {pulse}", COMPROMISED, change=change, **early)
    print("PASS eight individual all-ones counters plus combined fault and exact HSYNC pulse 16; 0, 1, 571, 572, 573, 65535 rejected")
    frozen = {
        "all_zero": {index: 0 for index in counters},
        "both_frozen": {index: values[index - 56] for index in counters if index >= 56},
        "right_frozen": {index: values[index - 56] for index in counters
                         if index >= 56 and names[index].startswith("intf2.")},
        "left_frozen": {index: values[index - 56] for index in counters
                        if index >= 56 and names[index].startswith("intf1.")},
    }
    for label, change in frozen.items():
        run(label, change=change, warnings=1 if label in ("right_frozen", "left_frozen") else 2)
    for field in (".frame", ".line"):
        run("unchanged " + field, change={index: values[index - 56] for index in counters
                                         if index >= 56 and names[index].endswith(field)})
    risks["accepted_with_activity_warning"] = list(frozen)
    run("stride_high_ffff", change={index: value | 0xFFFF0000 for index, value in enumerate(values)
                                     if names[index].endswith(".stride")})
    run("stride_high_different_sides", change={index: value | 0x120000 for index, value in enumerate(values)
                                              if names[index] == "vig1.stride"})
    stride = names.index("vig1.stride")
    run("stride_high_unstable", COMPROMISED, change={stride: values[stride] | 0x120000}, **early)
    print("PASS per-side inactivity warnings, frame-only and line-only movement, stable stride high halves preserved")
    print("OBSERVED changing only stride high bits between samples fails full layout comparison")
    for fault in ("gop_change", "mode_change", "max_change", "version_change", "height_change", "pitch_change",
                  "format_change", "base_change", "size_change", "info_shortened", "info_lost", "mode_lost",
                  "mode_replaced", "late_change"):
        run(fault, COMPROMISED, fault=fault, counter=0, install=0)
    print("PASS 14 GOP changes at Stall or ACPI lookup rejected before timestamp and installation")
    run("wrapper reentry", fault="reenter", wrapper=True)
    run("wrapper retry", wrapper=True, skip=True)
    library = load("first-error.dll")
    first = run("wrapper cold failure", fault="stall_failure", count=56, wrapper=True, **early)
    retry = run("wrapper after transient failure", wrapper=True, skip=True)
    assert first.logs == 1 and retry.logs == 0
    risks["wrapper_after_stall_failure"] = "second invocation performs no lookup, read, log or install"
    print("PASS wrapper recursion and repeat guarded; observed no retry after transient Stall failure")
    return cases, risks


def loader_run():
    zig = next((ROOT / ".tools").glob("zig-*/zig.exe"))
    source = ROOT / "pe-work/thp19/panel2/loader-run-replay.c"
    output = source.with_suffix(".exe")
    env = dict(os.environ, TEMP=str(OUT / "tmp"), TMP=str(OUT / "tmp"))
    subprocess.run([zig, "cc", "-target", "x86_64-windows-gnu", "-O2", "-s",
                    "-DUNICODE", "-D_UNICODE", f"-I{PANEL}", source, "-o", output,
                    "-luser32", "-lgdi32"], env=env, check=True)
    result = subprocess.run([output], cwd=source.parent, env=env,
                            capture_output=True, text=True, timeout=30)
    assert result.returncode == 0, result.stderr
    assert "PASS 3 loader run-path checks" in result.stderr, result.stderr
    print("PASS loader run path with Adreno735 already running and a delayed PnP start retaining the arm")


def main():
    if not __debug__:
        raise RuntimeError("Run without Python -O to enable assertions")
    evidence = firmware()
    sequence = model()
    references(sequence)
    library = build()
    print("PASS ARM64 product object and native x64 test DLL built using repository EDK2 headers")
    loader_run()
    cases, risks = regression(library, sequence)
    evidence["sources"] = {path.relative_to(ROOT).as_posix(): hashlib.sha256(path.read_bytes()).hexdigest()
                           for path in [BOOT / "MuyuPanel.c", PANEL / "handoff.h", PANEL / "panel.c"]}
    evidence["observations"] = risks
    for name, data in [("evidence", evidence), ("cases", cases)]:
        (OUT / (name + ".json")).write_text(json.dumps(data, indent=2) + "\n", encoding="ascii")
    print(f"PASS {len(cases)} service scenarios including characterized limitations. No device access.")


if __name__ == "__main__":
    main()
