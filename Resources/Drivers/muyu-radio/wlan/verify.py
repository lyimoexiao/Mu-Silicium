import json
import os
import subprocess
import tempfile
from pathlib import Path

import pefile

import build
from build import digest, require, work


def simulate(temp, pins):
    fake = {group: {name: digest(b"") for name in records} for group, records in pins.items()}
    binary = build.compile_helper(temp, temp, fake, simulation=True)
    test = pefile.PE(data=binary, fast_load=True)
    test.parse_data_directories(directories=[1, 13])
    allowed = {
        "kernel32.dll": set(("CompareStringOrdinal ExitProcess GetCommandLineW GetLastError GetStdHandle SetLastError "
                            "WriteFile lstrcatW lstrcmpA lstrcpyW lstrlenA lstrlenW").split()),
        "bcrypt.dll": set(("BCryptCloseAlgorithmProvider BCryptCreateHash BCryptDestroyHash BCryptFinishHash "
                           "BCryptHashData BCryptOpenAlgorithmProvider").split()),
    }
    require(test.FILE_HEADER.Machine == 0x8664 and not hasattr(test, "DIRECTORY_ENTRY_DELAY_IMPORT"), "Unexpected test image")
    for library in test.DIRECTORY_ENTRY_IMPORT:
        names = {item.name.decode() for item in library.imports}
        require(names <= allowed[library.dll.decode().lower()], "Non-simulated system API")
    cases = {
        "unknown": "explicit action required",
        "check": "Preflight passed",
        "desktop": "WindowsPE 26100.1",
        "disk": "RAM disk",
        "revision": "WindowsPE 26100.1",
        "existing": "partial or existing stack",
        "collision": "destination exists",
        "tamper": "SHA256 mismatch",
        "status": "stack not ready",
        "catalog": "register signed catalog",
        "netcfg": "NetCfg install=5",
        "filter": "NetCfg and NDIS registrations",
        "service": "WlanSvc start",
        "rpc": "WlanOpenHandle code=1722",
        "stack": "WLAN API OK, interface count=0",
        "radio-missing": "one unbound",
        "radio-duplicate": "one unbound",
        "radio-bound": "one unbound",
        "radio-busy": "another wireless interface",
        "radio-refused": "DrvLoad=577",
        "radio-empty": "binding or interface missing",
        "radio-wrong": "binding or interface missing",
        "radio-ok": "Connectivity untested",
    }
    written = {"stack", "catalog", "netcfg", "filter", "service", "rpc"}
    driver = {"radio-refused", "radio-empty", "radio-wrong", "radio-ok"}
    for case, expected in cases.items():
        result = subprocess.run([temp / "simulation.exe", case], cwd=temp, capture_output=True, timeout=5)
        text = result.stdout.decode("ascii")
        success = case in ("check", "stack", "radio-ok")
        require(result.returncode == (0 if success else 1) and expected in text, f"{case}: {text}")
        require(("MOCK RAM" in text) == (case in written | driver), "Unexpected staging " + case)
        require(text.count("MOCK DRIVER") == int(case in driver), "Unexpected driver action " + case)
        if case in written | driver and not success:
            require("Reboot RAM PE" in text, "No reset advice " + case)
    return list(cases)


def verify_image(image, report, package):
    inventory = image.inspect()
    require(inventory["InstallationType"] == "WindowsPE" and inventory["CurrentBuild"] == "26100"
            and inventory["UBR"] == 1 and inventory["wim_version"] == "26100.1", "Not the expected PE")
    for name, sha in report["pins"]["base_files"].items():
        require(inventory["files"][Path(name).name]["sha256"] == sha, "Baseline mismatch " + name)
    for name in report["pins"]["stack_files"]:
        require(build.system + name not in image.paths, "File collision " + name)
        parent = (build.system + name).rsplit("/", 1)[0]
        require(parent in image.paths, "Missing parent " + parent)
    require(not inventory["netnwifi_inf"] and not inventory["qcwlan_store"] and not inventory["netsh"]
            and not inventory["svchost"] and not any(inventory["native_filter"].values()), "Unexpected existing stack")
    require(inventory["inf_needs"] and inventory["wdf_registry_only"] == report["images"]["target"]["wdf_registry_only"],
            "Missing base INF or WDF service")
    require(inventory["services"] == report["images"]["target"]["services"], "Service set changed")
    files = {name: (package / "ms" / name).read_bytes() for name in build.stack}
    extra = {name: build.exports(data) for name, data in files.items()}
    files["wlan.exe"] = (package / "wlan.exe").read_bytes()
    files[build.qname + ".sys"] = build.run("7z.exe", "x", "-so", package / "radio.cab", build.qname + ".sys")
    require(digest(files[build.qname + ".sys"]) == report["qualcomm"]["binary"]["sha256"], "Driver identity")
    schema = build.api_schema(image.read(build.system + "apisetschema.dll"))
    for name, data in files.items():
        actual = build.imports(name, data, image, extra, schema)
        require(actual == report["imports"][name] and not actual["direct"]["unresolved"], "Import mismatch " + name)
    require(digest(image.path) == inventory["sha256"], "Image changed during read")
    return {"wim_version": inventory["wim_version"], "sha256": inventory["sha256"], "index": image.index,
            "base_files": len(report["pins"]["base_files"]), "new_files": len(report["pins"]["stack_files"]),
            "existing_stack_services": 0, "direct_imports_checked": sum(item["direct"]["checked"] for item in report["imports"].values()),
            "unresolved_direct": 0, "delay_findings_match_target": True}


def verify(temp):
    package = work / "manual"
    report = json.loads((work / "report.json").read_text(encoding="utf-8"))
    pins = report["pins"]
    files = {item.relative_to(package).as_posix(): digest(item) for item in package.rglob("*") if item.is_file()}
    require(files == report["manual"] and files["radio.cab"] == build.cabhash, "Package mismatch")
    require(digest(build.compile_helper(temp, temp, pins)) == files["wlan.exe"], "ARM64 rebuild mismatch")
    for name, info in report["originals"].items():
        if not info["included"]:
            continue
        require(files["ms/" + name] == info["sha256"] and files["ms/" + info["cat"]] == info["cat_sha256"],
                "Microsoft package integrity")
        build.run(build.sign, "verify", info["verified"], "/q", "/c", package / "ms" / info["cat"], package / "ms" / name)
    for script in ("check", "status", "stack", "radio"):
        name = script + ".cmd"
        require((build.sources / name).read_text("ascii") == (package / name).read_text("ascii"), "Script mismatch " + name)
    tests = simulate(temp, pins)
    print("Passed", len(tests), "isolated mock cases. Reading THP18 WIM.", flush=True)
    target = build.Image(build.media, 1, report["images"]["target"]["sha256"])
    result = {"thp18": verify_image(target, report, package), "simulation": tests,
              "arm64_helper_rebuild_equal": True, "manual_files": len(files),
              "microsoft_members_reverified": sum(info["included"] for info in report["originals"].values()),
              "cab_sha256_matches": True, "runtime_executed": False,
              "bytes": sum((package / name).stat().st_size for name in files)}
    (work / "verified.json").write_text(json.dumps(result, indent=2) + "\n", encoding="ascii")
    print(json.dumps(result["thp18"]))


if __name__ == "__main__":
    os.environ.update({key: str(work) for key in ("TEMP", "TMP", "TMPDIR")})
    with tempfile.TemporaryDirectory(dir=work) as folder:
        verify(Path(folder))
