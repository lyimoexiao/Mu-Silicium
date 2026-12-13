import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

import build


source = Path(__file__).resolve().parent
driver = build.root / "drivers/muyu-touch"


def section(text, begin, end):
    start = text.index(begin)
    return text[start:text.index(end, start)]


def extract_callback(work):
    internal = (driver / "src/nt36xxx/ntinternal.c").read_text(encoding="utf-8")
    context = (driver / "Include/nt36xxx/ntinternal.h").read_text(encoding="utf-8")
    registers = (driver / "Include/nt36xxx/ntfwupdate.h").read_text(encoding="utf-8")
    report = (driver / "src/report.c").read_text(encoding="utf-8")
    types = (driver / "Include/report.h").read_text(encoding="utf-8")
    hid = (driver / "Include/hid.h").read_text(encoding="utf-8")
    spb = (driver / "src/spb.c").read_text(encoding="utf-8")
    bus = (driver / "Include/spb.h").read_text(encoding="utf-8")
    spi = (build.root / "Resources/PE/muyu-spi/muyuspi.c").read_text(encoding="utf-8")
    device = (driver / "src/device.c").read_text(encoding="utf-8")
    definitions = [
        section(spi, "#define TOUCH_READ_BYTES", "\n"),
        section(registers, "#define EVENT_BUF_ADDR", "\n"),
        section(bus, "#define DEFAULT_SPB_BUFFER_SIZE", "\n"),
        section(hid, "#pragma warning(push)", "//\n// Function prototypes"),
        section(types, "#define MAX_TOUCHES", "NTSTATUS\nReportWakeup"),
        "typedef struct { int ControllerLock;",
        section(context, "MUYU_MATRIX Matrix;", "#endif"),
        section(context, "unsigned char* EventBuffer;", "\n"),
        "} FT5X_CONTROLLER_CONTEXT;",
    ]
    callback = "Ft5xGetObjectStatusFromControllerF12"
    read = section(internal, "NTSTATUS\n" + callback, "#else") + "#endif\n}\n"
    anchor = "    status = MuyuReadFrame(controller, SpbContext);\n"
    if read.count(anchor) != 1:
        raise RuntimeError("THP read callback changed, review integration point")
    hook = "    status = MuyuPenFilterRead(controller, status, pen, nowUs, &routed);\n"
    observe = "    status = MuyuPenObserveRead(controller, status, &routed);\n"
    functions = [
        "typedef struct { PUCHAR buffer; } SpiBuffer;",
        "static BOOLEAN wireHeader(SpiBuffer *spi) {",
        section(spi, "PUCHAR header = spi->buffer", "if (!spi->logged_frame && valid)"),
        "return valid;\n}",
        section(spb, "NTSTATUS\nSpbReadDataSynchronously", "VOID\nSpbTargetDeinitialize"),
        section(report, "VOID\nReportUpdateLocalObjectCache", "VOID\nTchContinuousObjectInterruptServicingEvtTimerFunc"),
        section(internal, "static NTSTATUS MuyuReadFrame", "#endif"),
        read,
        "#define " + callback + " ReadWithPenHook",
        read.replace(anchor, anchor + hook),
        "#undef " + callback,
        "#define " + callback + " ReadWithObserver",
        read.replace(anchor, anchor + observe),
        "#undef " + callback,
        "#define " + callback + " (filterReads == 2 ? ReadWithObserver : filterReads ? ReadWithPenHook : " + callback + ")",
        section(internal, "NTSTATUS\nTchServiceObjectInterrupts", "NTSTATUS\nFt5xSetReportingFlagsF12"),
        section(device, "VOID MuyuPollTouch", "static VOID MuyuStopPoll"),
    ]
    for name, parts in (("types.inc", definitions), ("callback.inc", functions)):
        (work / name).write_text("\n".join(parts), encoding="utf-8")


def check_wdk(work, llvm):
    version = "10.0.26100.0"
    wdk = build.root / ".wdk/c/Include"
    sdk = Path(os.environ["ProgramFiles(x86)"]) / "Windows Kits/10/Include" / version
    includes = [driver / "src", driver / "Include", source, wdk / version / "km",
                wdk / version / "km/crt", sdk / "shared", wdk / "wdf/kmdf/1.33"]
    probe = work / "adapter.c"
    probe.write_text("""
#include <nt36xxx/ntinternal.h>
#include "muyu_pen_touch.h"
NTSTATUS Filter(FT5X_CONTROLLER_CONTEXT *controller, NTSTATUS status, ULONGLONG nowUs, MuyuPenRead *read)
{
    return MuyuPenFilterRead(controller, status, NULL, nowUs, read);
}
NTSTATUS Observe(FT5X_CONTROLLER_CONTEXT *controller, NTSTATUS status, MuyuPenRead *read)
{
    return MuyuPenObserveRead(controller, status, read);
}
""", encoding="utf-8")
    build.run(llvm / "clang-cl.exe", "--target=aarch64-pc-windows-msvc", "/nologo", "/c", "/kernel",
              "/O2", "/GS", "/std:c11", "/DDRIVER", "/D_KERNEL_MODE", "/D_NTDDK_", "/D_WIN32_WINNT=0xA00",
              "/D_WINNT_", "/D_SAMPLE_DESCRIPTOR_", "/D_ARM64_", "/DMUYU_THP", "-Wno-invalid-token-paste",
              *("/I" + str(path) for path in includes), probe, "/Foadapter.obj", cwd=work)
    print("PASS ARM64 /kernel adapter with actual THP, WDK and KMDF headers")


def check_stock(work):
    if not __debug__:
        raise RuntimeError("Stock emulator assertions require Python without -O")
    sys.path.insert(0, str(build.default_work))
    from emulate import Stock

    stock = Stock()
    tail = 0x209000
    stock.write(stock.record + 0x98, "Q", tail)
    stock.write(0x1898ec, "B", 1)
    for name, end in (("long", 5434), ("short", 5138)):
        pair = (work / (name + ".bin")).read_bytes()
        wire, finger = pair[:5435], pair[5435:]
        assert len(wire) == 5435 and wire[314] == 0x1d
        stock.unpack(wire[2:5434])
        for position in (278, 314, 322, 358, 1318, 2278, 3238, end - 1):
            damaged = bytearray(wire)
            damaged[position] ^= 1
            assert stock.parse(damaged[2:5434]) == 0xffffffff
        ignored = bytearray(wire)
        ignored[end] ^= 1
        stock.unpack(ignored[2:5434])
        assert len(finger) == 5435 and finger[314] == 3
        stock.cpu.mem_write(stock.touch, bytes(4800))
        stock.cpu.mem_write(tail, bytes(11))
        assert stock.parse(finger[2:5434]) == 0
        assert stock.cpu.mem_read(stock.touch, 4800) == finger[322:5122]
        assert stock.cpu.mem_read(tail, 11) == finger[5126:5137]
    print("PASS original ARM64 libtouchreport.so fragments: pen, full touch matrix, tail and checksum bounds")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--stock", action="store_true")
    options = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix=".router-", dir=source) as temporary:
        work = Path(temporary)
        compiler, llvm = build.build(work)
        extract_callback(work)
        check_wdk(work, llvm)
        subprocess.run([compiler, "/nologo", "/std:c11", "/MT", "/O2", "/W4", "/WX", "/UNDEBUG",
                        "/utf-8", "/I" + str(work), "/I" + str(driver / "Include"),
                        source / "test_router.c", work / "x64/muyu_pen.lib", "/Ferouter.exe"],
                       check=True, cwd=work)
        subprocess.run([work / "router.exe"], check=True, cwd=work)
        if options.stock:
            check_stock(work)


if __name__ == "__main__":
    main()
