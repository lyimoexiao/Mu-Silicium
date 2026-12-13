"""Add the ARM64 Windows management consoles to a separate ADK WinPE image."""

import argparse
import base64
import ctypes as ct
import hashlib
import os
import re
import shutil
import struct
import subprocess
import tempfile
import xml.etree.ElementTree as xml
from contextlib import contextmanager
from pathlib import Path

import pefile

ROOT = Path(__file__).resolve().parents[1]
WIM = ROOT / "wimlib/wimlib-imagex.exe"
REG = ct.WinDLL("offreg.dll")
SYSTEM = Path("Windows/System32")
CONSOLES = ("devmgmt.msc", "diskmgmt.msc")
COMPONENTS = ("m..-management-console", "m..console-nodemanager", "pnpdevicemanager",
              "diskmanagement", "diskmanagement-snapin", "d..gement-vdsinterface")
GRAPHICS = {
    "d3d11.dll": "8bc2ce9df3b9ad010622bdd71547b49aa8c8445b03a7d6c183ecb8367cdc282f",
    "d3d11on12.dll": "5170a5c4d5a2f535d87f694fdea50abda624cae08f4d9e6f0d3228c918489c2f",
    "d3d12.dll": "3d7996ba567265adec6b6bf06f9743b37e5038da045601c6a059e6e0893c1ba8",
    "d3d12core.dll": "a701b72f1e0c6708e965f82055fdeda706f8436c2082cb0ad10e302e66b07dae",
    "d3dscache.dll": "d134581d205bf0caebeab634b83f52058797ba6c9aaab948e2b331d617946000",
    "directxdatabasehelper.dll": "914aadce9110caedcc09196412b058274c5f32b03a46496bd86e0f756fe09b41",
    "dxgi.dll": "82548af6a26a87f8b3040905fd8ab0b4c65caa07b82abced329af7cee7e660f6",
    "dxcore.dll": "38a62c946dcf7364bf44ca283c4905cb6a5319342039d002010bdc7e50413181",
}
OPTIONAL_GRAPHICS = {
    ("d3d11.dll", "ext-ms-mf-pal-l2-1-0.dll"): {
        b"XboxIsAsyncComputeOnlyDevice", b"XboxGetAsyncComputeShaderCaps", b"XboxGetAsyncComputeDDICreationFlag",
        b"XboxGetAsyncComputeD3DCreationFlag", b"XboxGetAsyncCompute3DPipeplineCaps"},
    ("dxgi.dll", "ext-ms-mf-pal-l2-1-0.dll"): {b"XboxGetMultiplaneOverlayPriority"},
    ("dxgi.dll", "dcomp.dll"): {b"DCompositionCreateDevice3", 1100, 1101, 1102},
    ("dxgi.dll", "ext-ms-onecore-dcomp-l1-1-0.dll"): {b"DCompositionCreateSurfaceHandle"},
    ("d3d11.dll", "ext-ms-onecore-dcomp-l1-1-0.dll"): {b"DCompositionCreateSurfaceHandle"},
}


class DeltaInput(ct.Structure):
    _fields_ = [("data", ct.c_char_p), ("size", ct.c_size_t), ("editable", ct.c_int)]


class DeltaOutput(ct.Structure):
    _fields_ = [("data", ct.c_void_p), ("size", ct.c_size_t)]


def manifest_dictionary():
    versions = Path(os.environ["SystemRoot"], "WinSxS").glob("*_microsoft-windows-servicingstack_*/wcp.dll")
    library = max(versions, key=lambda item: tuple(map(int, item.parent.name.split("_")[3].split("."))))
    with pefile.PE(str(library), fast_load=True) as binary:
        binary.parse_data_directories(directories=[2])
        kind = next(entry for entry in binary.DIRECTORY_ENTRY_RESOURCE.entries if entry.id == 614)
        data = kind.directory.entries[0].directory.entries[0].data.struct
        return binary.get_data(data.OffsetToData, data.Size)


def read_manifest(path, dictionary):
    content = path.read_bytes()
    if content.startswith(b"DCM\x01"):
        delta = ct.WinDLL("msdelta.dll", use_last_error=True)
        delta.ApplyDeltaB.argtypes = [ct.c_longlong, DeltaInput, DeltaInput, ct.POINTER(DeltaOutput)]
        delta.DeltaFree.argtypes = [ct.c_void_p]
        result = DeltaOutput()
        if not delta.ApplyDeltaB(0, DeltaInput(dictionary, len(dictionary), 0),
                                 DeltaInput(content[4:], len(content) - 4, 0), ct.byref(result)):
            raise ct.WinError(ct.get_last_error())
        try:
            content = ct.string_at(result.data, result.size)
        finally:
            delta.DeltaFree(result.data)
    return xml.fromstring(content)


def check(status):
    if status:
        raise ct.WinError(status)


@contextmanager
def hive(path):
    handle = ct.c_void_p()
    check(REG.OROpenHive(str(path), ct.byref(handle)))
    try:
        yield handle
    finally:
        check(REG.ORCloseHive(handle))


@contextmanager
def key(handle, path, create=False):
    child = ct.c_void_p()
    if create:
        if "\\" in path:
            parent, leaf = path.rsplit("\\", 1)
            with key(handle, parent, True) as ancestor:
                check(REG.ORCreateKey(ancestor, leaf, None, 0, None, ct.byref(child), None))
        else:
            check(REG.ORCreateKey(handle, path, None, 0, None, ct.byref(child), None))
    else:
        check(REG.OROpenKey(handle, path, ct.byref(child)))
    try:
        yield child
    finally:
        check(REG.ORCloseKey(child))


def value(handle, name):
    kind, size = ct.c_ulong(), ct.c_ulong()
    check(REG.ORGetValue(handle, None, name, ct.byref(kind), None, ct.byref(size)))
    buffer = ct.create_string_buffer(size.value)
    check(REG.ORGetValue(handle, None, name, ct.byref(kind), buffer, ct.byref(size)))
    return kind.value, buffer.raw


def registrations(manifests):
    result = {}
    for manifest in manifests:
        for node in manifest.findall(".//{*}registryKey"):
            path = node.attrib["keyName"].rstrip("\\")
            if path.startswith("HKEY_CLASSES_ROOT\\"):
                path = "Classes\\" + path.split("\\", 1)[1]
            elif path.startswith("HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\MMC"):
                path = path.split("\\", 2)[2]
            else:
                continue
            values = result.setdefault(path, set())
            for entry in node.findall("{*}registryValue"):
                values.add(entry.get("name", ""))
    return result


def copy_registrations(source, target, output, entries):
    count = 0
    with hive(source) as donor, hive(target) as winpe:
        for path, names in entries.items():
            with key(donor, path) as src, key(winpe, path, True) as dest:
                for name in names:
                    kind, data = value(src, name)
                    if kind in (1, 2):
                        text = re.sub(r"(?i)\b[A-Z]:\\Windows\\", lambda match: "X:\\Windows\\",
                                      data.decode("utf-16-le"))
                        data = text.encode("utf-16-le")
                    check(REG.ORSetValue(dest, name, kind, data, len(data)))
                    if value(dest, name) != (kind, data):
                        raise ValueError(f"Failed to copy {path} {name}")
                    count += 1
        output.parent.mkdir(parents=True, exist_ok=True)
        check(REG.ORSaveHive(winpe, str(output), 10, 0))
    print(f"Imported {count} values in {len(entries)} console keys")


def extract(image, index, paths, output):
    subprocess.run([WIM, "extract", image, str(index), *paths, "--no-acls", "--quiet",
                    "--preserve-dir-structure", "--dest-dir=" + str(output)], check=True)


def prepare_vhf(args, donor, base, stage):
    include = Path("Windows/INF/mshidkmdf.inf")
    driver = SYSTEM / "drivers/mshidkmdf.sys"
    registry = SYSTEM / "config/SYSTEM"
    parent = Path("Windows/INF/hidvhf.inf")
    repository = SYSTEM / "DriverStore/FileRepository/mshidkmdf.inf_arm64_7c5613d8edf33056/mshidkmdf.inf"
    extract(args.install, args.index, ["\\" + str(path) for path in (include, repository, driver)], donor)
    extract(args.winpe, 1, ["\\" + str(path) for path in (parent, driver, registry)], base)
    required = {
        donor / include: "086cfd93451de78d172384de4956a04443eb5d92576db316471085066558f92a",
        base / parent: "a503d2f43ccf901ce5142ce5f4b468430e64c0d3b9123c704f8d8daa5f898abd",
        base / driver: "c363d97c5f036acc7a863e98d949c32873a056b37aabef02a17b37a3a9fe272c",
    }
    for path, digest in required.items():
        if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise ValueError(f"Unexpected ARM64 26100.1 HID component {path}")
    if (donor / driver).read_bytes() != (base / driver).read_bytes():
        raise ValueError("Windows and PE HID miniports differ")
    if (donor / include).read_bytes() != (donor / repository).read_bytes():
        raise ValueError("Windows HID INF copies differ")
    for path in (include, repository):
        (stage / path).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(donor / path, stage / path)
    config = r"DriverDatabase\DriverPackages\hidvhf.inf_arm64_39cca68a2a1ac05f\Configurations\vhfdevice.NT"
    with hive(base / registry) as winpe:
        with key(winpe, r"ControlSet001\Services\mshidkmdf") as service:
            image = value(service, "ImagePath")[1].decode("utf-16-le").rstrip("\0")
            if image.lower() != r"\systemroot\system32\drivers\mshidkmdf.sys":
                raise ValueError(f"Unexpected HID miniport service {image}")
        with key(winpe, config) as target:
            if value(target, "IncludedInfs") != (7, "MsHidKmdf.inf\0\0".encode("utf-16-le")):
                raise ValueError("Unexpected VHF dependencies")
            binding = "mshidkmdf\0".encode("utf-16-le")
            try:
                existing = value(target, "Service")
            except FileNotFoundError:
                check(REG.ORSetValue(target, "Service", 1, binding, len(binding)))
            else:
                if existing != (1, binding):
                    raise ValueError("Refusing to replace a different VHF service")
        (stage / registry).parent.mkdir(parents=True, exist_ok=True)
        check(REG.ORSaveHive(winpe, str(stage / registry), 10, 0))
    with hive(stage / registry) as saved, key(saved, config) as target:
        if value(target, "Service") != (1, binding):
            raise ValueError("VHF binding was not saved")
    print("Verified VHF include and mshidkmdf service for ARM64 PE 26100.1")


def manifests_for(image, index, work):
    result = subprocess.check_output([WIM, "dir", image, str(index), "--path=/Windows/WinSxS/Manifests"])
    listing = result.decode("utf-8", "replace").splitlines()
    paths = []
    for component in COMPONENTS:
        prefix = "arm64_microsoft-windows-" + component + "_31bf3856ad364e35_10.0.26100."
        choices = [path for path in listing if Path(path).name.lower().startswith(prefix)]
        if not choices:
            raise ValueError(f"Missing 26100 ARM64 component {component}")
        paths.append(max(choices, key=lambda path: int(Path(path).name[len(prefix):].split("_")[0])))
    extract(image, index, paths, work)
    dictionary = manifest_dictionary()
    return [read_manifest(work / path.lstrip("\\/"), dictionary) for path in paths]


def prepare_files(image, index, work, manifests, stage):
    directories = {"$(runtime.system32)\\": SYSTEM, "$(runtime.wbem)\\": SYSTEM / "wbem",
                   "$(runtime.windows)\\SystemResources\\": Path("Windows/SystemResources")}
    payload = {}
    for manifest in manifests:
        for node in manifest.findall("{*}file"):
            name = node.attrib["name"]
            if Path(name).name != name:
                raise ValueError(f"Invalid component file {name}")
            file = directories[node.attrib["destinationPath"]] / name
            payload[file] = base64.b64decode(node.find(".//{*}DigestValue").text)
    localized = ["mmc.exe", "mmcbase.dll", "mmcndmgr.dll", "mmcshext.dll", "cic.dll",
                 "devmgr.dll", "dmdskres.dll", "dmdskres2.dll", "dmutil.dll", "apphelp.dll"]
    extras = [SYSTEM / "en-US" / (name + ".mui") for name in localized]
    extras.extend(SYSTEM / "en-US" / name for name in CONSOLES)
    extras.append(SYSTEM / "apphelp.dll")
    paths = [*payload, *extras]
    extract(image, index, ["\\" + str(file) for file in paths] + [r"\Windows\System32\config\SOFTWARE"], work)
    for file in paths:
        original = work / file
        if file in payload and hashlib.sha256(original.read_bytes()).digest() != payload[file]:
            raise ValueError(f"Component hash mismatch for {file}")
        if file.suffix.lower() in (".dll", ".exe", ".ocx"):
            with pefile.PE(str(original), fast_load=True) as binary:
                if binary.FILE_HEADER.Machine != 0xaa64:
                    raise ValueError(f"Expected native ARM64 {file}")
        (stage / file).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(original, stage / file)
    print(f"Verified {len(payload)} manifest hashes and staged {len(paths)} files")


def prepare_graphics(args, donor, stage):
    listing = subprocess.check_output([WIM, "dir", args.winpe, "1", "--path=/Windows/System32"])
    existing = {line.lower().replace("/", "\\") for line in listing.decode("utf-8", "replace").splitlines()}
    paths = [f"\\windows\\system32\\{name}" for name in GRAPHICS if name != "dxcore.dll"]
    if existing.intersection(paths + [r"\windows\system32\dxcore.dll"]):
        raise ValueError("Refusing to overwrite an existing graphics runtime")
    extract(args.install, args.index, paths, donor)
    for name, expected in GRAPHICS.items():
        source = args.dxcore if name == "dxcore.dll" else donor / SYSTEM / name
        if hashlib.sha256(source.read_bytes()).hexdigest() != expected:
            raise ValueError(f"Unexpected Microsoft ARM64 graphics component {source}")
        with pefile.PE(str(source), fast_load=True) as binary:
            if binary.FILE_HEADER.Machine != 0xaa64:
                raise ValueError(f"Expected native ARM64 {name}")
        shutil.copyfile(source, stage / SYSTEM / name)
    print("Verified and staged eight ARM64 DirectX components")


def api_hosts(path):
    with pefile.PE(str(path), fast_load=True) as binary:
        section = next(item for item in binary.sections if item.Name.rstrip(b"\0") == b".apiset")
        data = section.get_data()
    version, size, _, count, entries = struct.unpack_from("<5I", data)
    if version != 6 or size > len(data) or entries + count * 24 > size:
        raise ValueError("Unsupported WinPE API set schema")

    def text(offset, length):
        if offset + length > size:
            raise ValueError("Invalid API set string")
        return data[offset:offset + length].decode("utf-16-le").lower()

    hosts = {}
    for index in range(count):
        _, name, length, hashed, values, total = struct.unpack_from("<6I", data, entries + index * 24)
        if hashed > length:
            raise ValueError("Invalid API set hash length")
        contract = text(name, hashed)
        for position in range(total):
            _, alias, alias_size, dest, dest_size = struct.unpack_from("<5I", data, values + position * 20)
            if dest_size:
                hosts[contract, text(alias, alias_size)] = text(dest, dest_size)
    return hosts


def verify_imports(image, stage, base, graphics=None):
    hosts = api_hosts(base / SYSTEM / "apisetschema.dll")
    dependencies = {}
    missing = set()
    files = list((stage / SYSTEM).iterdir())
    if graphics:
        files.extend(graphics.glob("*.dll"))
    for path in files:
        if path.suffix.lower() not in (".dll", ".ocx", ".exe"):
            continue
        with pefile.PE(str(path), fast_load=True) as binary:
            binary.parse_data_directories(directories=[1, 13])
            for field in ("DIRECTORY_ENTRY_IMPORT", "DIRECTORY_ENTRY_DELAY_IMPORT"):
                for entry in getattr(binary, field, []):
                    contract = entry.dll.decode("ascii").lower()
                    optional = OPTIONAL_GRAPHICS.get((path.name.lower(), contract))
                    if (field == "DIRECTORY_ENTRY_DELAY_IMPORT" and optional
                            and {symbol.name or symbol.ordinal for symbol in entry.imports} == optional):
                        print(f"{path.name} has {len(optional)} optional delay imports from {contract} absent from PE")
                        continue
                    prefix = re.sub(r"-\d+\.dll$", "", contract)
                    module = hosts.get((prefix, path.name.lower()), hosts.get((prefix, ""), contract))
                    if Path(module).name != module:
                        raise ValueError(f"Unexpected DLL name {module}")
                    for symbol in entry.imports:
                        dependencies.setdefault(module, set()).add((path.name, symbol.name or symbol.ordinal))
    loaded = {}
    for module in dependencies:
        if (stage / SYSTEM / module).is_file():
            loaded[module] = stage / SYSTEM / module
        elif module == "comctl32.dll":
            listing = subprocess.check_output([WIM, "dir", image, "1", "--path=/Windows/WinSxS"])
            choices = [Path(line.lstrip("\\/")) for line in listing.decode("utf-8", "replace").splitlines()
                       if re.search(r"arm64_microsoft.windows.common-controls_\w+_6\..*[\\/]comctl32.dll$", line, re.I)]
            loaded[module] = base / max(choices)
        else:
            loaded[module] = base / SYSTEM / module
    extract(image, 1, ["\\" + str(path.relative_to(base)) for path in loaded.values()
                       if path.is_relative_to(base)], base)
    for module, path in loaded.items():
        with pefile.PE(str(path), fast_load=True) as binary:
            binary.parse_data_directories(directories=[0])
            exports = {identifier for item in binary.DIRECTORY_ENTRY_EXPORT.symbols
                       for identifier in (item.name, item.ordinal)}
            for origin, name in dependencies[module]:
                if name not in exports:
                    missing.add(f"{origin} imports {module}!{name}")
    if missing:
        raise ValueError("\n".join(sorted(missing)))
    print(f"Verified {sum(map(len, dependencies.values()))} direct and delay imports across {len(loaded)} DLLs")


def verify_consoles(root, entries):
    with hive(root / SYSTEM / "config/SOFTWARE") as registry:
        for path in entries:
            if not path.startswith("Classes\\TypeLib\\") or not path.endswith(("\\win32", "\\win64")):
                continue
            with key(registry, path) as library:
                location = value(library, "")[1].decode("utf-16-le").rstrip("\0")
                name = Path(re.sub(r"\\\d+$", "", location)).name
                if not (root / SYSTEM / name).is_file():
                    raise ValueError(f"Missing type library {location}")
        for console in CONSOLES:
            snapins = xml.parse(root / SYSTEM / console).findall(".//SnapinCache/Snapin")
            if len(snapins) < 2:
                raise ValueError(f"Invalid MMC console {console}")
            for snapin in snapins:
                clsid = snapin.attrib["CLSID"]
                with key(registry, f"Microsoft\\MMC\\SnapIns\\{clsid}") as registration:
                    value(registration, "NameStringIndirect")
                with key(registry, f"Classes\\CLSID\\{clsid}\\InprocServer32") as server:
                    name = Path(value(server, "")[1].decode("utf-16-le").rstrip("\0")).name
                    if not (root / SYSTEM / name).is_file():
                        raise ValueError(f"Missing {name} for {clsid}")
                    print(console, clsid, name)


def build(args, work):
    stage = work / "stage"
    donor = work / "donor"
    manifests = manifests_for(args.install, args.index, donor)
    prepare_files(args.install, args.index, donor, manifests, stage)
    if args.dxcore:
        prepare_graphics(args, donor, stage)
        listing = subprocess.check_output([WIM, "dir", args.winpe, "1"]).decode("utf-8", "replace")
        gpu = Path("Muyu/Graphics/Adreno735")
        records = {path.lower().replace("/", "\\") for path in listing.splitlines()}
        if "\\" + str(gpu / "Adreno735.inf").lower() in records:
            native = ["adreno740_d3d11umd.dll", "adreno740_d3d12umd.dll", "adreno740_ogl.dll", "vulkan_freedreno.dll"]
            extract(args.winpe, 1, ["\\" + str(gpu / name) for name in native], donor)
            for name in native:
                with pefile.PE(str(donor / gpu / name), fast_load=True) as library:
                    if library.FILE_HEADER.Machine != 0xaa64:
                        raise ValueError(f"Expected ARM64 graphics driver {name}")
            print("Checking four native ARM64 graphics drivers against the PE runtime")
    software = SYSTEM / "config/SOFTWARE"
    base = work / "base"
    if args.vhf:
        prepare_vhf(args, donor, base, stage)
    extract(args.winpe, 1, [r"\Windows\System32\config\SOFTWARE", r"\Windows\System32\wpeinit.exe",
                            r"\Windows\System32\vds.exe", r"\Windows\System32\muyu-spi-fifo",
                            r"\Windows\System32\apisetschema.dll", r"\Windows\System32\net.exe"], base)
    with pefile.PE(str(base / SYSTEM / "wpeinit.exe"), fast_load=True) as binary:
        if binary.FILE_HEADER.Machine != 0xaa64:
            raise ValueError("Expected ARM64 WinPE")
    entries = registrations(manifests)
    copy_registrations(donor / software, base / software, stage / software, entries)
    if args.monitor:
        with pefile.PE(str(args.monitor), fast_load=True) as binary:
            if binary.FILE_HEADER.Machine != 0xaa64:
                raise ValueError("Expected ARM64 launcher")
        shutil.copyfile(args.monitor, stage / SYSTEM / "muyu-devices.exe")
    for name in ("muyu-pe-init.cmd", "startnet.cmd"):
        script = ROOT / "Resources/PE" / name
        (stage / SYSTEM / name).write_text(script.read_text(encoding="ascii"), encoding="ascii", newline="\r\n")
    verify_consoles(stage, entries)
    verify_imports(args.winpe, stage, base, donor / "Muyu/Graphics/Adreno735")
    if args.dxcore:
        runtime = stage / "Muyu/Graphics/Runtime"
        runtime.mkdir(parents=True)
        for name in GRAPHICS:
            (stage / SYSTEM / name).rename(runtime / name)
    target = work / "boot.wim"
    shutil.copyfile(args.winpe, target)
    files = [file.relative_to(stage) for file in stage.rglob("*") if file.is_file()]
    changes = "".join(f'add "{stage / file}" "\\{file}"\n' for file in files)
    subprocess.run([WIM, "update", target, "1", "--check", "--no-acls"], input=changes.encode(), check=True,
                   stdout=subprocess.DEVNULL)
    subprocess.run([WIM, "verify", target], check=True, stdout=subprocess.DEVNULL)
    verified = work / "verified"
    extract(target, 1, ["\\" + str(file) for file in files], verified)
    for file in files:
        if (stage / file).read_bytes() != (verified / file).read_bytes():
            raise ValueError(f"WIM readback mismatch for {file}")
    verify_consoles(verified, entries)
    if target.stat().st_size >= 2**32:
        raise ValueError("WIM exceeds FAT32 file size limit")
    target.rename(args.output)
    print("Verified", args.output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--install", required=True, type=Path)
    parser.add_argument("--index", type=int, default=1)
    parser.add_argument("--winpe", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--monitor", type=Path)
    parser.add_argument("--vhf", action="store_true", help="Restore the ARM64 PE 26100.1 VHF miniport INF and binding")
    parser.add_argument("--dxcore", type=Path, help="Add DirectX diagnostics using Microsoft ARM64 DXCore 26100.2454")
    options = parser.parse_args()
    if options.output.exists():
        parser.error("Specify a new output path")
    options.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=options.output.resolve().parent) as temporary:
        build(options, Path(temporary))
