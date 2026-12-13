import argparse
import platform
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


source = Path(__file__).resolve().parent
radio = source.parent
units = [source / "Rc0.c", radio / "muyu_rc0.c", radio / "muyu_pcie.c", source / "test_rc0.c"]


def tool(name, directory):
    path = shutil.which(name, path=str(directory) if directory else None)
    if not path:
        raise SystemExit(f"Cannot find {name}. Supply --llvm-bin with the LLVM bin directory.")
    return Path(path).resolve()


def build(work, mde, clang, linker, arch, target):
    includes = mde / "Include"
    intrinsics = mde / "Library/CompilerIntrinsicsLib"
    flags = ["-ffreestanding", "-fshort-wchar", "-std=c11", "-O1", "-Wall", "-Werror",
             "-Wno-pragma-pack", "-DMDEPKG_NDEBUG", "-ffunction-sections", "-fdata-sections",
             "-I", includes, "-I", includes / arch, "-I", radio]
    objects = []
    for unit in [*units, intrinsics / "memset.c", intrinsics / "memcpy.c"]:
        obj = work / f"{arch}-{unit.stem}.obj"
        subprocess.run([clang, f"--target={target}-pc-windows-msvc", *flags, "-c", unit, "-o", obj],
                       cwd=work, check=True)
        objects.append(obj)
    library = work / f"{arch}-rc0.lib"
    subprocess.run([linker, "/lib", f"/out:{library}", objects[0]], cwd=work, check=True)
    image = work / f"{arch}-test.exe"
    subprocess.run([linker, "/entry:main", "/subsystem:console", "/nodefaultlib", "/opt:ref",
                    f"/out:{image}", *objects[1:], library], cwd=work, check=True)
    print(f"PASS {arch} COFF build and link")
    return image


def emulate_arm64(path):
    try:
        import pefile
        import unicorn
        from unicorn import arm64_const as arm
    except ImportError as error:
        raise SystemExit("--emulate-arm64 requires the Python packages pefile and unicorn") from error

    cpu = unicorn.Uc(unicorn.UC_ARCH_ARM64, unicorn.UC_MODE_ARM)
    with pefile.PE(str(path)) as image:
        if image.FILE_HEADER.Machine != 0xaa64 or hasattr(image, "DIRECTORY_ENTRY_IMPORT"):
            raise SystemExit("Expected a freestanding ARM64 executable")
        base = image.OPTIONAL_HEADER.ImageBase
        entry = base + image.OPTIONAL_HEADER.AddressOfEntryPoint
        for section in image.sections:
            address = base + section.VirtualAddress
            size = (max(section.Misc_VirtualSize, section.SizeOfRawData) + 4095) & ~4095
            protection = unicorn.UC_PROT_READ
            if section.Characteristics & 0x80000000:
                protection |= unicorn.UC_PROT_WRITE
            if section.Characteristics & 0x20000000:
                protection |= unicorn.UC_PROT_EXEC
            cpu.mem_map(address, size, protection)
            cpu.mem_write(address, section.get_data())
    stack, stop = 0x210000, 0x400000
    cpu.mem_map(stack - 65536, 65536, unicorn.UC_PROT_READ | unicorn.UC_PROT_WRITE)
    cpu.reg_write(arm.UC_ARM64_REG_SP, stack)
    cpu.reg_write(arm.UC_ARM64_REG_LR, stop)
    cpu.emu_start(entry, stop, timeout=20000000)
    if cpu.reg_read(arm.UC_ARM64_REG_PC) != stop or cpu.reg_read(arm.UC_ARM64_REG_SP) != stack:
        raise SystemExit("ARM64 test timed out or returned with an invalid stack")
    return cpu.reg_read(arm.UC_ARM64_REG_W0)


def report(label, result):
    if result:
        raise SystemExit(f"{label} failed at test_rc0.c:{result}" if 0 < result < 1000
                         else f"{label} exited with status {result}")
    print(f"PASS {label} GCD, session, identity, configuration reads and error propagation")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--llvm-bin", type=Path)
    parser.add_argument("--edk2", type=Path, default=source.parents[3] / "Mu_Basecore")
    parser.add_argument("--emulate-arm64", action="store_true")
    options = parser.parse_args()
    mde = options.edk2.resolve() / "MdePkg"
    if not (mde / "Include/PiDxe.h").is_file():
        raise SystemExit("Initialize Mu_Basecore or supply --edk2 with the directory containing MdePkg.")
    clang = tool("clang", options.llvm_bin)
    linker = tool("lld-link", options.llvm_bin)
    machine = platform.machine().lower()
    targets = {"X64": "x86_64", "AArch64": "aarch64"}
    native = {"amd64": "X64", "x86_64": "X64", "arm64": "AArch64", "aarch64": "AArch64"}.get(machine)
    if not native:
        raise SystemExit(f"Unsupported host architecture {machine}")
    with tempfile.TemporaryDirectory(prefix="rc0-", dir=source) as directory:
        work = Path(directory)
        images = {arch: build(work, mde, clang, linker, arch, target) for arch, target in targets.items()}
        if sys.platform == "win32":
            program = images[native]
        else:
            program = work / "native"
            subprocess.run([clang, "-fshort-wchar", "-std=c11", "-O1", "-Wno-pragma-pack", "-DMDEPKG_NDEBUG",
                            "-I", mde / "Include", "-I", mde / "Include" / native, "-I", radio,
                            *units, "-o", program], cwd=work, check=True)
        report(f"{native} native", subprocess.run([program], cwd=work, timeout=20).returncode)
        if options.emulate_arm64:
            report("AArch64 Unicorn", emulate_arm64(images["AArch64"]))
        elif native != "AArch64":
            print("AArch64 execution skipped. Use --emulate-arm64 to run the cross-built image.")


if __name__ == "__main__":
    main()
