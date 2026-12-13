import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

import pefile

from prepare import GEN, INTERMEDIATES, OUT, SOURCE, SNAPSHOT, extract, prepare, sha


REFERENCE, WDK, SDK, VC, LLVM, PE = map(Path, sys.argv[1:])
KIT = "10.0.26100.0"
HOST = OUT / "x64"
ARM = OUT / "arm64"
WINDOWS = OUT / "windows"
BIN = VC / "bin/Hostx64/x64"
CRT_HASH = "54c0cfbe40939e96b7c82d0671608e04b431e3cc5e9d0bd778b8640f598ade0c"
CRT_URL = f"https://download.visualstudio.microsoft.com/download/pr/aad09a18-fd5d-45d3-91e5-9fc87e932d9f/{CRT_HASH}/Microsoft.VC.14.52.CRT.ARM64.Desktop.base.vsix"
OBSERVER = SOURCE.parent / "muyu-adsp/observer.h"
LOG = OUT / "build.log"


def run(*args, cwd=GEN, timeout=120):
    result = subprocess.run(args, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            timeout=timeout, encoding="utf-8", errors="replace")
    with LOG.open("a", encoding="utf-8") as stream:
        print(subprocess.list2cmdline(args), result.stdout, file=stream, sep="\n")
    if result.returncode:
        print(result.stdout)
        result.check_returncode()
    return result.stdout.strip()


def arm_crt():
    installed = VC / "lib/arm64"
    if all((installed / name).exists() for name in ["libcmt.lib", "libvcruntime.lib"]):
        return installed
    cache = OUT / "toolchain"
    cache.mkdir(exist_ok=True)
    archive = cache / "crt.vsix"
    if not archive.is_file():
        run("curl.exe", "-fsSL", "--retry", "2", "-o", archive, CRT_URL, timeout=480)
    if sha(archive) != CRT_HASH:
        raise ValueError("MSVC ARM64 CRT cache does not match the Microsoft 14.52.37029 catalog")
    with zipfile.ZipFile(archive) as package:
        for name in ("libcmt.lib", "libvcruntime.lib"):
            (cache / name).write_bytes(package.read("Contents/VC/Tools/MSVC/14.52.37025/lib/arm64/" + name))
    return cache


def toolchain(arch, crt):
    includes = [VC / "include", WDK / f"Include/{KIT}/um/sensors/1.1", WDK / "Include/wdf/umdf/2.33",
                WDK / f"Include/{KIT}/um", *(SDK / f"Include/{KIT}/{name}" for name in ["um", "shared", "ucrt"])]
    libs = [crt, SDK / f"Lib/{KIT}/um/{arch}", SDK / f"Lib/{KIT}/ucrt/{arch}",
            WDK / f"Lib/{KIT}/um/{arch}/sensors/1.1", WDK / f"Lib/wdf/umdf/{arch}/2.33"]
    os.environ.update(INCLUDE=os.pathsep.join(map(str, includes)), LIB=os.pathsep.join(map(str, libs)))


def compile_files(sources, arch):
    folder = GEN / arch
    folder.mkdir(exist_ok=True)
    flags = ["/nologo", "/c", "/TC", "/std:c11", "/O2", "/MT", "/W4", "/WX", "/D_WIN32_WINNT=0x0A00",
             "/D_CRT_SECURE_NO_WARNINGS", "/I" + str(GEN), "/I" + str(SOURCE), "/I" + str(OBSERVER.parent)]
    compiler = [BIN / "cl.exe"]
    if arch == "arm64":
        compiler = [LLVM / "clang-cl.exe", "--target=aarch64-pc-windows-msvc"]
        flags += ["/guard:cf", "/D_ARM64_", "/DARM64", "/DUNICODE", "/D_UNICODE", "/DNTDDI_VERSION=0x0A00000C"]
    for source in sources:
        umdf = ["/DUMDF_VERSION_MAJOR=2", "/DUMDF_VERSION_MINOR=33", "/DUMDF_MINIMUM_VERSION_REQUIRED=33",
                "/DUMDF_USING_NTSTATUS", '/DWDF_TYPE_DEFAULT_SECTION_NAME=".rdata$wdf"'] if source.name == "uke_sensors.c" else []
        run(*compiler, *flags, *umdf, source, "/Fo" + source.stem + ".obj", cwd=folder)


def link(path, arch, modules, *libs):
    options = ["/nologo", "/WX", "/incremental:no", "/dynamicbase", "/nxcompat", "/Brepro", "/machine:" + arch]
    if arch == "arm64":
        options.extend(["/guard:cf", "/nodefaultlib:oldnames.lib"])
    if path.suffix == ".dll":
        options.extend(["/DLL", "/SUBSYSTEM:WINDOWS,10.00", "/OPT:NOREF", "/OPT:NOICF",
                        "/MERGE:.kmdfclassbind=.data", "/IMPLIB:muyu_ssc.lib"])
    else:
        options += ["/SUBSYSTEM:CONSOLE,10.00", "/OPT:REF", "/OPT:ICF"]
    run(BIN / "link.exe", *options, *[name + ".obj" for name in modules], *libs, "kernel32.lib",
        "/OUT:" + str(path), cwd=GEN / arch)


def verify(path):
    image = pefile.PE(str(path))
    if image.FILE_HEADER.Machine != 0xaa64 or image.OPTIONAL_HEADER.Magic != 0x20b:
        raise ValueError("Expected ARM64 PE32+")
    security = image.OPTIONAL_HEADER.DATA_DIRECTORY[4]
    if security.Size or security.VirtualAddress or hasattr(image, "DIRECTORY_ENTRY_DELAY_IMPORT"):
        raise ValueError("Unexpected signature or delay-load dependency")
    imports = {}
    for library in image.DIRECTORY_ENTRY_IMPORT:
        name = library.dll.decode("ascii").lower()
        entries = [item.name.decode("ascii") if item.name else item.ordinal for item in library.imports]
        imports[name] = entries
        if path.suffix == ".exe":
            target = pefile.PE(str(PE / name), fast_load=True)
            target.parse_data_directories(directories=[0])
            exports = {entry.name.decode("ascii") if entry.name else entry.ordinal
                       for entry in target.DIRECTORY_ENTRY_EXPORT.symbols}
            if target.FILE_HEADER.Machine != 0xaa64 or set(entries) - exports:
                raise ValueError((name, set(entries) - exports))
    exported = [item.name.decode() for item in getattr(getattr(image, "DIRECTORY_ENTRY_EXPORT", None), "symbols", []) if item.name]
    if len({section.Name for section in image.sections}) != len(image.sections):
        raise ValueError("Duplicate section names")
    if path.suffix == ".dll" and ("FxDriverEntryUm" not in exported or "SensorsCx".encode("utf-16le") not in path.read_bytes()):
        raise ValueError(f"Check UMDF/SensorsCx binding, exports {exported}")
    print("PASS ARM64 unsigned", path.name, "imports", {key: len(value) for key, value in imports.items()})
    return dict(sha256=sha(path), size=path.stat().st_size, imports=imports, exports=exported)


def package():
    shutil.copyfile(SOURCE / "README.md", OUT / "README.md")
    inputs = json.loads((OUT / "sensor-data.json").read_bytes())
    contents = {name: OUT / name for name in ("README.md", "sensor-data.json", "LICENSE-uke.txt")}
    contents["muyu-ssc.exe"] = ARM / "muyu-ssc.exe"
    for prefix, bucket in [("etc/sensors", "inputs"), ("firmware", "dsp_modules")]:
        for name, entry in inputs[bucket].items():
            key = f"data/readonly/{prefix}/{name}"
            path = ARM / key
            if sha(path) != entry["sha256"]:
                raise ValueError(f"Input changed during build: {key}")
            contents[key] = path
    output = OUT / "muyu-ssc-arm64.zip"
    with zipfile.ZipFile(output, "w") as archive:
        for name, path in contents.items():
            archive.writestr(zipfile.ZipInfo(name), path.read_bytes(), compress_type=zipfile.ZIP_DEFLATED)
    with zipfile.ZipFile(output) as archive:
        if set(archive.namelist()) != set(contents) or any(archive.read(name) != path.read_bytes() for name, path in contents.items()):
            raise ValueError("Archive verification failed")
    print(f"PASS portable archive verified, {len(contents)} files, no scratch data")
    return dict(sha256=sha(output), files=len(contents))


def main():
    for folder in (GEN, HOST, ARM, WINDOWS, OUT / "tmp"):
        folder.mkdir(exist_ok=True, parents=True)
    os.environ.update(TMP=str(OUT / "tmp"), TEMP=str(OUT / "tmp"), PATH=str(BIN) + os.pathsep + os.environ["PATH"],
                      UKE_MSVC_DIR=str(VC), UKE_SDK_DIR=str(SDK))
    LOG.write_text("", encoding="utf-8")
    prepare(REFERENCE)
    extract()
    inputs = json.loads((OUT / "sensor-data.json").read_bytes())
    for module, info in inputs["dsp_modules"].items():
        symbols = run(LLVM / "llvm-readelf.exe", "--dyn-syms", ARM / "data/readonly/firmware" / module)
        if not re.search(r"FUNC\s+GLOBAL\s+DEFAULT\s+\d+\s+" + re.escape(info["registration"]) + r"$", symbols, re.M):
            raise ValueError(f"Missing registration export for {module}")
        print("PASS Hexagon dynamic export", info["registration"])
    for folder in (ARM, WINDOWS):
        shutil.copyfile(OUT / "LICENSE-uke.txt", folder / "LICENSE-uke.txt")
    protocol = ["uke_ssc_proto", "uke_tftp", "uke_fastrpc"]
    common = [GEN / (name + ".c") for name in protocol]
    toolchain("arm64", arm_crt())
    compile_files([*common, GEN / "uke_sensors.c", SOURCE / "bridge.c"], "arm64")
    driver = WINDOWS / "muyu_ssc.dll"
    link(driver, "arm64", [*protocol, "uke_sensors"], "WdfDriverStubUm.lib", "sensorscxstub.lib",
         "SensorsUtils.lib", "ntdll.lib", "advapi32.lib", "ole32.lib")
    dll_info = verify(driver)
    compile_files([SOURCE / "discovery.c", SOURCE / "probe.c"], "arm64")
    probe = ARM / "muyu-ssc.exe"
    link(probe, "arm64", [*protocol, "bridge", "discovery", "probe"], "bcrypt.lib")
    exe_info = verify(probe)
    toolchain("x64", VC / "lib/x64")
    compile_files([*common, GEN / "protocol_test.c", SOURCE / "bridge.c", SOURCE / "discovery.c",
                   SOURCE / "replay.c", SOURCE / "probe.c", SOURCE / "bridge_test.c"], "x64")
    link(HOST / "protocol_test.exe", "x64", [*protocol, "protocol_test"])
    link(HOST / "replay.exe", "x64", [*protocol, "discovery", "replay"])
    link(HOST / "check.exe", "x64", [*protocol, "bridge", "discovery", "probe"], "bcrypt.lib")
    link(HOST / "bridge_test.exe", "x64", [*protocol, "bridge_test"], "bcrypt.lib")
    for command in ([HOST / "protocol_test.exe"], [HOST / "replay.exe"],
                    [HOST / "check.exe", "--check", "--data", ARM / "data"], [sys.executable, "-B", GEN / "shutdown.py"]):
        output = run(*command)
        if command[0] == HOST / "replay.exe":
            print(next(line for line in output.splitlines() if line.startswith("PASS passive observer")))
        print(output.splitlines()[-1])
    with tempfile.TemporaryDirectory(dir=OUT / "tmp") as temp:
        data = Path(temp) / "data"
        shutil.copytree(ARM / "data/readonly", data / "readonly")
        print(run(HOST / "bridge_test.exe", data, timeout=10).splitlines()[-1])
        path = data / "readonly/etc/sensors/config/sm8635_lsm6dso_0.json"
        path.write_bytes(path.read_bytes().replace(b'"642"', b'"643"'))
        rejected = subprocess.run([HOST / "check.exe", "--check", "--data", data], capture_output=True, timeout=10)
        if rejected.returncode != 8:
            raise ValueError("Registry corruption went undetected")
        message = "PASS same-length 642 to 643 configuration change rejected"
        with LOG.open("a", encoding="utf-8") as stream:
            print(message, file=stream)
        print(message)
    report = dict(reference="f9953984fd1254c415e3fbd524ccf7cf45a3f283", snapshot=SNAPSHOT,
                  observer_header_sha256=sha(OBSERVER), adsp_ioctl_sha256=sha(REFERENCE / "drivers/common/include/uke/adsp_ioctl.h"),
                  pe_direct_import_check=str(PE.relative_to(OUT.parent)) if PE.is_relative_to(OUT.parent) else PE.name,
                  sensor_data_sha256=sha(OUT / "sensor-data.json"), probe=exe_info, driver=dll_info,
                  live_test=False, signed=False, inf_template_sha256=sha(WINDOWS / "muyu_ssc.inf.in"),
                  portable=package())
    (OUT / "manifest.json").write_text(json.dumps(report, indent=2), encoding="utf-8")


if __name__ == "__main__":
    try:
        main()
    finally:
        for path in INTERMEDIATES:
            path.unlink(missing_ok=True)
