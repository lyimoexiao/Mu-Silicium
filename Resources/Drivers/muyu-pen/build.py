import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess

source = Path(__file__).resolve().parent
root = source.parents[2]
default_work = root / "pe-work/pen-next"
reference = root / "pe-work/uke-latest/drivers/uke-pen"
units = ["panel", "muyu_pen", "router"]
exports = ["MuyuPenInit", "MuyuPenDecode", "MuyuPenBle", "MuyuPenFrame", "MuyuPenPoll",
           "MuyuPenCheckFrame", "MuyuPenRouteFrame",
           "MuyuPenDisconnect", "MuyuPenHidDescriptor,data", "MuyuPenHidDescriptorSize,data"]


def run(*command, cwd=None):
    cwd = cwd or work
    process = subprocess.run(command, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    text = process.stdout.decode("utf-8", errors="replace").replace("\r", "").strip()
    with (work / "build.log").open("a", encoding="utf-8") as log:
        print(subprocess.list2cmdline(command), text, sep="\n", file=log)
    if process.returncode:
        print(text)
        process.check_returncode()
    return text


def compile_core(llvm, output, target):
    objects = [name + ".obj" for name in units]
    for name in units:
        run(llvm / "clang-cl.exe", f"--target={target}-pc-windows-msvc", "/nologo", "/c",
            "/std:c11", "/O2", "/W4", "/WX", "/Zl", "/Brepro", "/clang:-ffreestanding",
            "/clang:-fno-builtin", source / (name + ".c"), "/Fo" + name + ".obj", cwd=output)
    run(llvm / "llvm-lib.exe", "/out:muyu_pen.lib", *objects, cwd=output)
    if output == arm:
        wdk = root / ".wdk/c/Lib/10.0.26100.0/km/arm64"
        options = ["/noentry", "/nodefaultlib", wdk / "bufferoverflowfastfailk.lib", wdk / "libcntpr.lib"]
    else:
        options = ["libcmt.lib", "libvcruntime.lib", "libucrt.lib", "kernel32.lib"]
    run(llvm / "lld-link.exe", "/dll", "/brepro", "/wx", "/machine:" + output.name, *options,
        "/out:decoder.dll", "muyu_pen.lib", *["/export:" + name for name in exports], cwd=output)
    print(f"PASS {target} C11 /W4 /WX static library + test DLL")


def environment():
    program_files = Path(os.environ["ProgramFiles(x86)"])
    vswhere = program_files / "Microsoft Visual Studio/Installer/vswhere.exe"
    compiler = Path(run(vswhere, "-latest", "-products", "*", "-requires",
                        "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                        "-find", r"VC\Tools\MSVC\*\bin\Hostx64\x64\cl.exe").splitlines()[-1])
    vc = compiler.parents[3]
    sdk = program_files / "Windows Kits/10"
    kit = "10.0.26100.0"
    includes = [vc / "include", *(sdk / "Include" / kit / folder for folder in ("ucrt", "shared", "um"))]
    libs = [vc / "lib/x64", *(sdk / "Lib" / kit / folder / "x64" for folder in ("ucrt", "um"))]
    os.environ.update(INCLUDE=os.pathsep.join(map(str, includes)), LIB=os.pathsep.join(map(str, libs)))
    return compiler


def compare_uke(compiler):
    common = [compiler, "/nologo", "/std:c11", "/W4", "/WX", "/O2", "/MT", "/I" + str(reference / "src")]
    reference_units = [reference / "src/uke_pen_proto.c", reference / "src/uke_pen_hand.c"]
    run(*common, "/c", *(source / (name + ".c") for name in units),
        "/Fomsvc-objects\\", cwd=host)
    for test in ("uke_pen_hand_test", "uke_pen_host_test"):
        run(*common, "/D_CRT_SECURE_NO_WARNINGS", *reference_units, reference / "tests" / (test + ".c"),
            "/Fe" + test + ".exe", cwd=host)
        print(run(host / (test + ".exe"), cwd=host))
    run(*common, "/LD", *reference_units, "/Feuke_reference.dll", "/link", "/export:UkePenHandParse",
        "/export:UkePenScalePressureRange", cwd=host)


def build(output=default_work, compare=False):
    global work, arm, host
    work = output.resolve()
    arm = work / "arm64"
    host = work / "x64"
    for directory in [arm, host / "msvc-objects", work / "tmp"]:
        directory.mkdir(parents=True, exist_ok=True)
    os.environ.update(TEMP=str(work / "tmp"), TMP=str(work / "tmp"), PYTHONDONTWRITEBYTECODE="1")
    (work / "build.log").write_text("", encoding="utf-8")
    compiler = environment()
    llvm = sorted((root / ".tools").glob("llvm-*/clang*/bin/clang-cl.exe"))[-1].parent
    compile_core(llvm, host, "x86_64")
    compile_core(llvm, arm, "aarch64")
    if compare:
        compare_uke(compiler)
    records = {}
    for directory in (arm, host):
        for name in ("muyu_pen.lib", "decoder.dll", *(unit + ".obj" for unit in units)):
            path = directory / name
            records[path.relative_to(work).as_posix()] = hashlib.sha256(path.read_bytes()).hexdigest()
    (work / "artifacts.json").write_text(json.dumps(records, indent=2) + "\n", encoding="utf-8")
    return compiler, llvm


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--compare", action="store_true")
    parser.add_argument("--output", type=Path, default=default_work)
    arguments = parser.parse_args()
    build(arguments.output, arguments.compare)
