#!/usr/bin/env python3
"""Inject the muyu PE overlay into a WinPE boot.wim.

The overlay adds:
  * Windows/System32/muyu-pe-init.cmd and muyu-devices.exe
  * a call to that script from Windows/System32/PECMD.INI
  * X:\\Drivers with the Qualcomm WOA driver packages

The input WIM is never modified in place unless --in-place is given.
"""

from __future__ import annotations

import argparse
import re
import shutil
import stat
import subprocess
import sys
from pathlib import Path


REPO = Path(__file__).resolve().parents[1]
WIMLIB = REPO / "wimlib" / "wimlib-imagex.exe"
PECMD_PATH = "Windows/System32/PECMD.INI"
INIT_NAME = "muyu-pe-init.cmd"
MONITOR = "muyu-devices.exe"
START_COMMAND = r"EXEC -hide %^SystemRoot%\System32\muyu-pe-init.cmd"


def run(args: list[str], **kwargs) -> subprocess.CompletedProcess:
    print("+", " ".join(str(a) for a in args))
    return subprocess.run(args, check=True, **kwargs)


def patch_pecmd(text: str) -> str:
    lines = [
        line for line in text.splitlines(keepends=True)
        if line.strip().casefold() not in {
            START_COMMAND.casefold(), "// muyu: install bundled drivers and open the management consoles"
        }
    ]
    for anchor in (r"exec -wait %^systemroot%\system32\winpeshl.exe", r"shel %systemroot%\explorer.exe"):
        for index, line in enumerate(lines):
            if " ".join(line.casefold().split()) == anchor:
                if not line.endswith("\n"):
                    lines[index] += "\r\n"
                if anchor.startswith("exec") and any(
                    item.strip().casefold().startswith("logo ") for item in lines[:index]
                ):
                    for position in range(index + 1, len(lines)):
                        if lines[position].strip().casefold() == "logo":
                            lines.insert(index + 1, lines.pop(position))
                            index += 1
                            break
                lines.insert(index + 1, START_COMMAND + "\r\n")
                return "".join(lines)
    raise RuntimeError("could not locate winpeshl or Explorer startup in PECMD.INI")


def system_files(wim: Path) -> dict[str, str]:
    result = subprocess.run(
        [str(WIMLIB), "dir", str(wim), "1", "--path=Windows/System32"],
        check=True, capture_output=True, encoding="utf-8", errors="replace"
    )
    paths = [line.strip().replace("\\", "/").lstrip("/") for line in result.stdout.splitlines()]
    return {path.casefold(): path for path in paths}


def restore_drivers(wim: Path, stage: Path, files: dict[str, str], hall: bool) -> list[Path]:
    restored = []
    packages = {"storufs": "storufs", "ufxsynopsys": "ufxsynopsys"}
    if hall:
        packages["vhf"] = "hidvhf"
    for name, package in packages.items():
        if f"windows/system32/drivers/{name}.sys" in files:
            continue
        pattern = rf"windows/system32/driverstore/filerepository/{package}\.inf_arm64_[0-9a-f]+/{name}\.sys"
        sources = [original for path, original in files.items() if re.fullmatch(pattern, path)]
        if len(sources) != 1:
            raise RuntimeError(f"expected one ARM64 DriverStore source for {name}, found {sources}")
        drivers = stage / "Windows" / "System32" / "drivers"
        drivers.mkdir(exist_ok=True)
        run([str(WIMLIB), "extract", str(wim), "1", sources[0],
             f"--dest-dir={drivers}", "--no-acls", "--no-attributes"])
        restored.append(drivers / f"{name}.sys")
    return restored


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wim", required=True, type=Path, help="source boot.wim")
    parser.add_argument(
        "--out",
        type=Path,
        default=REPO / "pe-work" / "boot.wim",
        help="patched WIM to create",
    )
    parser.add_argument(
        "--in-place",
        action="store_true",
        help="patch --wim directly instead of copying it to --out",
    )
    parser.add_argument(
        "--drivers",
        type=Path,
        default=REPO / "Resources" / "PE" / "Drivers",
        help="driver package tree",
    )
    parser.add_argument(
        "--init",
        type=Path,
        default=REPO / "Resources" / "PE" / INIT_NAME,
        help="PE init script",
    )
    parser.add_argument("--work", type=Path, default=REPO / "pe-work")
    parser.add_argument("--monitor", type=Path, default=REPO / "pe-work" / MONITOR)
    parser.add_argument("--sensors", action="store_true",
                        help="load muyu temperature and Hall test packages after touch setup")
    parser.add_argument("--touch-test", action="store_true",
                        help="load SPI and poll the NT36532E in a separate test PE")
    parser.add_argument("--fifo-test", type=Path, metavar="PACKAGE",
                        help="use the signed muyuspi directory instead of qcspi8280")
    args = parser.parse_args()

    if not WIMLIB.is_file():
        raise SystemExit(f"wimlib-imagex not found at {WIMLIB}")
    if not args.wim.is_file():
        raise SystemExit(f"WIM not found: {args.wim}")
    if args.fifo_test and not args.touch_test:
        parser.error("--fifo-test requires --touch-test")
    if args.sensors:
        if not args.fifo_test:
            parser.error("--sensors requires --fifo-test")
        for package in ("uke_gpio", "uke_hall", "uke_tsens"):
            for suffix in ("sys", "inf", "cat"):
                if not (args.drivers / package / f"{package}.{suffix}").is_file():
                    parser.error(f"Missing {package}.{suffix}")
    spi = "muyuspi" if args.fifo_test else "qcspi8280"
    files = system_files(args.wim)
    store = "windows/system32/driverstore/filerepository/"
    if not args.fifo_test and any(path.startswith(store + "muyuspi.inf_") for path in files):
        raise SystemExit("Use a clean source WIM or remove the offline muyuspi package with DISM first")
    if args.fifo_test and any(path.startswith(store + "qcspi8280.inf_") for path in files):
        raise SystemExit("Remove the offline qcspi8280 package from the test copy with DISM first")
    if args.touch_test:
        if args.in_place or args.out.resolve() == args.wim.resolve():
            raise SystemExit("The touch test requires a separate output WIM")
        for package in (spi, "nt36xxx"):
            root = args.fifo_test if package == "muyuspi" else args.drivers / package
            for extension in ("sys", "cat", "inf"):
                path = root / f"{package}.{extension}"
                if not path.is_file():
                    raise SystemExit(f"Test package is missing {path}")
        if args.fifo_test and not (args.fifo_test / "uke-LICENSE.txt").is_file():
            raise SystemExit("Missing uke-LICENSE.txt. Use the package built by build_muyu_spi.ps1")
    if not args.monitor.is_file():
        raise SystemExit("Build the ARM64 monitor with tools/build_muyu_devices.ps1 first")
    with args.monitor.open("rb") as monitor:
        monitor.seek(60)
        monitor.seek(int.from_bytes(monitor.read(4), "little"))
        if monitor.read(6) != b"PE\0\0\x64\xaa":
            raise SystemExit(f"Expected an ARM64 executable: {args.monitor}")

    out = args.wim if args.in_place else args.out
    out.parent.mkdir(parents=True, exist_ok=True)
    if out.resolve() != args.wim.resolve():
        if out.exists():
            out.chmod(stat.S_IREAD | stat.S_IWRITE)
        shutil.copy2(args.wim, out)
        out.chmod(stat.S_IREAD | stat.S_IWRITE)
        print(f"copied {args.wim} -> {out}")

    stage = args.work / "stage"
    extract = args.work / "extract"
    if stage.exists():
        shutil.rmtree(stage)
    if extract.exists():
        shutil.rmtree(extract)
    stage.mkdir(parents=True)
    extract.mkdir(parents=True)

    run(
        [
            str(WIMLIB),
            "extract",
            str(out),
            "1",
            PECMD_PATH,
            f"--dest-dir={extract}",
            "--no-acls",
        ]
    )

    pecmd = extract / "PECMD.INI"
    text = pecmd.read_bytes().decode("utf-16")
    patched = patch_pecmd(text)
    target_pecmd = stage / "Windows" / "System32" / "PECMD.INI"
    target_pecmd.parent.mkdir(parents=True)
    target_pecmd.write_text(patched, encoding="utf-16", newline="")

    system = target_pecmd.parent
    (system / INIT_NAME).write_text(args.init.read_text(encoding="ascii"), encoding="ascii", newline="\r\n")
    shutil.copy2(args.monitor, system / MONITOR)
    additions = [target_pecmd, system / INIT_NAME, system / MONITOR,
                 *restore_drivers(out, stage, files, (args.drivers / "uke_hall").is_dir())]
    removals = []
    for name, enabled in (("muyu-touch-test", args.touch_test), ("muyu-spi-fifo", args.fifo_test),
                          ("muyu-sensors", args.sensors)):
        if enabled:
            marker = system / name
            marker.write_bytes(b"NT36532E THP\r\n")
            additions.append(marker)
        elif f"windows/system32/{name}" in files:
            removals.append(f'delete "\\Windows\\System32\\{name}"')
    have_drivers = args.drivers.is_dir() and any(args.drivers.iterdir())
    if have_drivers:
        excluded = ["muyuspi"]
        if args.fifo_test:
            excluded.append("qcspi8280")
        shutil.copytree(args.drivers, stage / "Drivers", ignore=shutil.ignore_patterns(*excluded))
        if args.fifo_test:
            package = stage / "Drivers" / spi
            package.mkdir()
            for name in ("muyuspi.sys", "muyuspi.cat", "muyuspi.inf", "uke-LICENSE.txt"):
                shutil.copy2(args.fifo_test / name, package / name)
        removals += [f'delete --force --recursive "\\Drivers\\{name}"' for name in excluded]
    else:
        print(f"warning: no driver packages in {args.drivers}; skipping X:\\Drivers")

    commands = args.work / "wimlib-commands.txt"
    add_commands = removals + [
        f'add "{path}" "\\{path.relative_to(stage)}"' for path in additions
    ]
    if have_drivers:
        add_commands.append(f'add "{stage / "Drivers"}" "\\Drivers"')
    commands.write_text("\n".join(add_commands) + "\n", encoding="utf-8")

    with commands.open("rb") as command_file:
        run(
            [str(WIMLIB), "update", str(out), "1", "--check"],
            stdin=command_file,
        )

    listing = system_files(out)
    for path in additions:
        if path.relative_to(stage).as_posix().casefold() not in listing:
            raise SystemExit(f"verification failed: missing {path.name}")

    print(f"patched WIM: {out}")
    print("verify with:")
    print(
        f'  {WIMLIB} dir "{out}" 1 '
        f"--path=Drivers/{spi}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
