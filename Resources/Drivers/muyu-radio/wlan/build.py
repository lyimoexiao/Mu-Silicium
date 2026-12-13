import hashlib
import io
import json
import os
import re
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path
from xml.etree import ElementTree

import pefile
from Registry import Registry


sources = Path(__file__).resolve().parent
repo = sources.parents[3]
work = Path(os.environ.get("MUYU_WLAN_DIR", repo / "pe-work/wlan-test")).resolve()
tools = repo / "wimlib/wimlib-imagex.exe"
sdk = Path(r"C:\Program Files (x86)\Windows Kits\10")
kit = "10.0.26100.0"
sign = sdk / "bin" / kit / "x64/signtool.exe"
catalog = repo / "pe-work/radio/catalog"
cab = catalog / "d8265830-14dc-43bb-9a44-33e654974577.cab"
desktop = repo / "packages/install.wim"
recovery = work / "winre.wim"
media = Path(os.environ.get("MUYU_PE_WIM", repo / "pe-work/adk-test/boot.wim")).resolve()
system = "windows/system32/"
net_id = "{E475CF9A-60CD-4439-A75F-0079CE0E18A1}"
net_key = r"Control\Network\{4d36e974-e325-11ce-bfc1-08002be10318}" + "\\" + net_id
svc_names = "NetAdapterCx WifiCx NativeWifiP WdiWiFi WlanSvc Ndisuio Ndis RpcSs EapHost CryptSvc qcwlan Wcmsvc Wdf01000".split()
stack = ("wificx.sys nwifi.sys wlansvc.dll wlanmsm.dll wlanapi.dll wlansec.dll onex.dll "
         "wlansvcpal.dll wlanhlp.dll wlanext.exe mobilenetworking.dll wlancfg.dll").split()
baseline = ("ntoskrnl.exe netadaptercx.sys wdf01000.sys wdfldr.sys ndis.sys ndisuio.sys wlanutil.dll "
            "netcfg.exe drvload.exe expand.exe apisetschema.dll svchost.exe netsh.exe").split()
check_extra = ["wdiwifi.sys", "vwififlt.sys"]
resources = ["nwifi.sys.mui", "wlancfg.dll.mui", "wlanapi.dll.mui", "wlansvc.dll.mui", "wlanext.exe.mui"]
qname = "qcwlanhmt8380"
cabhash = "5b2933f8c066c392cc70a30cf65e96207d4e5cdc6d0e20fb2bbe998234494a41"
rehash = "356c49dbf129f68f5f849a2d46ef9d01fd5c140beb57878f27d57cd73b7ca288"
installhash = "374ad0c29447289c0c87cf38e74ca12b7d51520182eb3a57b826dc5c2ac2bda5"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def run(*args):
    return subprocess.check_output(args, cwd=work)


def digest(item):
    if isinstance(item, bytes):
        return hashlib.sha256(item).hexdigest()
    with item.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def binary(data):
    result = pefile.PE(data=data, fast_load=True)
    require(result.FILE_HEADER.Machine == 0xAA64, "Not ARM64")
    return result


def metadata(data, resource=False):
    image = pefile.PE(data=data, fast_load=True) if resource else binary(data)
    if resource:
        require(image.OPTIONAL_HEADER.AddressOfEntryPoint == image.OPTIONAL_HEADER.SizeOfCode == 0, "Executable MUI")
    image.parse_data_directories(directories=[2])
    version = image.VS_FIXEDFILEINFO[0]
    parts = (version.FileVersionMS, version.FileVersionLS)
    numbers = [part for word in parts for part in (word >> 16, word & 65535)]
    return {"version": ".".join(map(str, numbers)), "machine": "resource-only" if resource else "ARM64",
            "embedded_signature_bytes": image.OPTIONAL_HEADER.DATA_DIRECTORY[4].Size,
            "sha256": digest(data), "bytes": len(data)}


def value(hive, path, name):
    try:
        result = hive.open(path).value(name).value()
        return [item for item in result if item] if isinstance(result, list) else result
    except (Registry.RegistryKeyNotFoundException, Registry.RegistryValueNotFoundException):
        return None


def inspect_registry(raw_system, raw_software, packages):
    hive = Registry.Registry(io.BytesIO(raw_system))
    software = Registry.Registry(io.BytesIO(raw_software))
    control = "ControlSet%03d\\" % value(hive, "Select", "Current")
    current = r"Microsoft\Windows NT\CurrentVersion"
    result = {name: value(software, current, name) for name in
              ["BuildLabEx", "CurrentBuild", "UBR", "InstallationType"]}
    services = {}
    for name in svc_names:
        path = control + "Services\\" + name
        keys = ["Type", "Start", "ImagePath", "Group", "DependOnService", "ServiceSidType", "RequiredPrivileges"]
        config = {key: value(hive, path, key) for key in keys}
        config.update({key: value(hive, path + r"\Parameters", key) for key in
                       ["ServiceDll", "ServiceMain", "ServiceDllUnloadOnStop"]})
        services[name] = {key: item for key, item in config.items() if item is not None} or None
    result["services"] = services
    wdf = {}
    for name in ["WifiCx", "NetAdapterCx", "KmdfLibrary"]:
        root = control + "Control\\Wdf\\Kmdf\\" + name + "\\Versions"
        try:
            for major in hive.open(root).subkeys():
                for child in [major, *major.subkeys()]:
                    for item in child.values():
                        if item.name() == "Service":
                            wdf[child.path().split("Kmdf\\")[-1]] = item.value()
        except Registry.RegistryKeyNotFoundException:
            pass
    result["wdf_registry_only"] = wdf
    result["native_filter"] = {
        "component": value(hive, control + net_key, "ComponentId"),
        "service": value(hive, control + net_key + r"\Ndi", "Service"),
        "media": value(hive, control + net_key + r"\Ndi\Interfaces", "FilterMediaTypes"),
        "filter_class": value(hive, control + "Control\\NetworkSetup2\\Filters\\" + net_id + "\\Kernel", "FilterClass"),
    }
    result["svchost"] = value(software, current + "\\Svchost", "WlansvcGroup")
    result["coinit"] = value(software, current + "\\Svchost\\WlansvcGroup", "CoInitializeSecurityParam")
    result["netsh"] = value(software, "Microsoft\\NetSh", "wlancfg")
    result["cbs"] = {name: value(software, "Microsoft\\Windows\\CurrentVersion\\Component Based Servicing\\Packages\\" + name,
                                 "CurrentState") for name in packages}
    return result


def relative(name):
    if name.endswith(".mui"):
        return ("drivers/" if ".sys." in name else "") + "en-us/" + name
    return ("drivers/" if name.endswith(".sys") else "") + name


class Image:
    def __init__(self, path, index, expected=None):
        self.path = path
        self.index = str(index)
        actual = digest(path)
        require(not expected or actual == expected, "Source changed: " + path.name)
        desc = ElementTree.fromstring(run(tools, "info", path, "--xml")).find(f"IMAGE[@INDEX='{index}']")
        require(desc.findtext("WINDOWS/ARCH") == "12", "Wrong WIM architecture")
        self.report = {"sha256": actual, "index": index, "name": desc.findtext("NAME"),
                       "wim_version": ".".join(desc.findtext("WINDOWS/VERSION/" + key) for key in ("BUILD", "SPBUILD"))}
        listing = run(tools, "dir", path, self.index, r"--path=\Windows").decode(errors="replace")
        self.paths = {item.lower().replace("\\", "/").lstrip("/") for item in listing.splitlines()}
        self.sxs = {}
        for item in self.paths:
            if re.fullmatch(r"windows/winsxs/arm64_[^/]+_10\.0\.26100\.1_(?:none|en-us)_[^/]+/[^/]+", item):
                self.sxs.setdefault(item.split("/")[-1], []).append(item)
        self.providers = {}

    def read(self, path):
        require(path in self.paths, "Missing " + path)
        return run(tools, "extract", self.path, self.index, path, "--to-stdout")

    def inspect(self):
        packages = sorted(path.split("/")[-1][:-4] for path in self.paths if path.startswith("windows/servicing/packages/winpe-")
                          and "wifi-package" in path and path.endswith(".mum"))
        self.report.update(inspect_registry(self.read(system + "config/system"), self.read(system + "config/software"), packages))
        self.report["files"] = {}
        for name in stack + baseline + check_extra + [qname + ".sys"]:
            path = system + relative(name)
            self.report["files"][name] = metadata(self.read(path)) if path in self.paths else None
        self.report["netnwifi_inf"] = "windows/inf/netnwifi.inf" in self.paths
        self.report["qcwlan_store"] = sorted(path.split("/")[-1] for path in self.paths
                                             if re.fullmatch(system + "driverstore/filerepository/[^/]+/qcwlan[^/]*.inf", path))
        machine = self.read("windows/inf/machine.inf").replace(b"\0", b"").lower()
        self.report["inf_needs"] = all(section in machine for section in (b"[pciaspmoptin.hw]", b"[pcid3coldsupported.hw]"))
        return self.report

    def original(self, name):
        require(len(self.sxs.get(name, [])) == 1, "Ambiguous 26100.1 source " + name)
        return self.read(self.sxs[name][0])

    def exports(self, name):
        if name not in self.providers:
            path = system + relative(name)
            self.providers[name] = exports(self.read(path)) if path in self.paths else None
        return self.providers[name]


def exports(data):
    module = binary(data)
    module.parse_data_directories(directories=[0])
    names = set()
    for export in getattr(getattr(module, "DIRECTORY_ENTRY_EXPORT", None), "symbols", []):
        names.add("#" + str(export.ordinal))
        if export.name:
            names.add(export.name.decode())
    return names


def api_schema(data):
    schema = next(section.get_data() for section in binary(data).sections if section.Name.rstrip(b"\0") == b".apiset")
    version, size, flags, count, offset = struct.unpack_from("<5I", schema)
    require(version == 6 and size <= len(schema), "Unsupported API schema")

    def string(start, length):
        return schema[start:start + length].decode("utf-16le").lower()

    api = {}
    for number in range(count):
        _, start, length, hashed, values, total = struct.unpack_from("<6I", schema, offset + number * 24)
        hosts = {}
        for instance in range(total):
            _, alias, alias_length, target, target_length = struct.unpack_from("<5I", schema, values + instance * 20)
            hosts[string(alias, alias_length)] = string(target, target_length)
        contract = string(start, hashed)
        require(contract not in api, "Duplicate API set family")
        api[contract] = hosts
    return api


def imports(source, data, target, extra, api):
    module = binary(data)
    module.parse_data_directories(directories=[1, 13])
    result = {}
    for kind, field in (("direct", "DIRECTORY_ENTRY_IMPORT"), ("delay", "DIRECTORY_ENTRY_DELAY_IMPORT")):
        entry = {"checked": 0, "providers": {}, "unresolved": {}}
        for library in getattr(module, field, []):
            name = library.dll.decode().lower()
            if name.startswith(("api-", "ext-")):
                mapping = api.get(name.rsplit("-", 1)[0], {})
                host = mapping.get(source, mapping.get(""))
                if not host:
                    entry["unresolved"][name] = "unmapped contract"
                    continue
            else:
                host = name
            symbols = extra[host] if host in extra else target.exports(host)
            if symbols is None:
                entry["unresolved"][name] = "missing " + host
                continue
            imported = [item.name.decode() if item.name else "#" + str(item.ordinal) for item in library.imports]
            missing = sorted(set(imported) - symbols)
            if missing:
                entry["unresolved"][name] = {host: missing}
            entry["providers"][host] = entry["providers"].get(host, 0) + len(imported)
            entry["checked"] += len(imported) - sum(item not in symbols for item in imported)
        result[kind] = entry
    return result


def cat_hash(data):
    if not data.startswith(b"MZ"):
        return hashlib.sha256(data).digest()
    header = pefile.PE(data=data, fast_load=True).OPTIONAL_HEADER
    offset = header.get_field_absolute_offset("CheckSum")
    signature = header.DATA_DIRECTORY[4]
    start = signature.get_file_offset()
    end = signature.VirtualAddress or len(data)
    require(end + signature.Size == len(data), "Unexpected certificate layout")
    return hashlib.sha256(data[:offset] + data[offset + 4:start] + data[start + 8:end]).digest()


def verify_member(member, directory, catalogs, already):
    data = member.read_bytes()
    fingerprint = cat_hash(data)
    policy = "/kp" if member.suffix == ".sys" else "/pa"
    possible = [path for path, raw in catalogs.items() if fingerprint in raw]
    require(possible, "No catalog for " + member.name)
    chosen = min(possible, key=lambda item: len(item.name))
    run(sign, "verify", policy, "/q", "/c", chosen, member)
    if directory:
        output = directory / chosen.name
        if not output.exists():
            shutil.copyfile(chosen, output)
    return {"cat": chosen.name, "cat_sha256": digest(chosen), "verified": policy, "hash_in_pe_catroot": fingerprint in already}


def requested_versions(data, names):
    image = binary(data)
    requested = {}
    for name in names:
        offset = data.index((name + "\0").encode("utf-16le"))
        address = image.OPTIONAL_HEADER.ImageBase + image.get_rva_from_offset(offset)
        reference = data.index(struct.pack("<Q", address))
        requested[name] = "%d.%d" % struct.unpack_from("<II", data, reference + 8)
    return requested


def class_registration(path, names):
    data = path.read_bytes()
    image = binary(data)
    image.parse_data_directories(directories=[1])
    base = image.OPTIONAL_HEADER.ImageBase
    slot = next(item.address for library in image.DIRECTORY_ENTRY_IMPORT if library.dll.lower() == b"wdfldr.sys"
                for item in library.imports if item.name == b"WdfRegisterClassLibrary")
    dump = next((repo / ".tools/llvm-23.1.7").glob("*/bin/llvm-objdump.exe"))
    listing = run(dump, "-d", "-j", "INIT", "--no-show-raw-insn", path).decode()
    instructions = [(int(address, 16), " ".join(operation.split())) for address, operation in
                    re.findall(r"(?m)^([0-9a-f]+):[ \t]+(.+)$", listing)]
    candidates = []
    for position in range(len(instructions) - 6):
        block = instructions[position:position + 7]
        lines = [operation for address, operation in block]
        if lines[2:4] != [f"adrp x8, {slot & ~4095:#x}", f"ldr x8, [x8, #{slot & 4095:#x}]"]:
            continue
        page = re.fullmatch(r"adrp x8, (0x[0-9a-f]+)", lines[0])
        offset = re.fullmatch(r"add x0, x8, #(0x[0-9a-f]+)", lines[1])
        require(page and offset and lines[4].startswith("add x2, sp, ") and lines[5].startswith("mov x1, x")
                and lines[6] == "blr x8" and block[6][0] == block[0][0] + 24, "Unknown WDF registration sequence")
        rva = int(page[1], 16) + int(offset[1], 16) - base
        size, major, minor, patch, *callbacks = struct.unpack("<4I4Q", image.get_data(rva, 48))
        require(size == 48 and patch == 0 and all(image.get_section_by_rva(address - base).Characteristics & 0x20000000
                                                for address in callbacks), "Invalid WDF class record")
        candidates.append({"version": f"{major}.{minor}", "class_record_rva": hex(rva),
                           "registration_call_rva": hex(block[6][0] - base), "requested": requested_versions(data, names)})
    require(len(candidates) == 1, "Ambiguous registration")
    return candidates[0]


def candidate(temp):
    require(digest(cab) == cabhash, "Unexpected CAB")
    unpacked = temp / "original"
    run("7z.exe", "x", "-y", "-o" + str(unpacked), cab)
    files = sorted(unpacked.iterdir())
    require(len(files) == 34 and all(path.is_file() for path in files), "Unexpected CAB members")
    driver_cat = unpacked / (qname + ".cat")
    for path in files:
        if path != driver_cat:
            run(sign, "verify", "/kp", "/q", "/c", driver_cat, path)
    inf = (unpacked / (qname + ".inf")).read_text("utf-16")
    require(re.search(r"AddService\s*=\s*qcwlan,\s*2,", inf) and "NTARM64.10.0...22000" in inf and
            re.search(r"(?im)^%[^%]+%\s*=\s*QcWlan_BERYLLIUM\.ndi\s*,\s*PCI\\VEN_17CB&DEV_1107\s*$", inf) and
            re.search(r'BDFileName\s*=\s*"bdwlan.elf"', inf), "Unexpected driver INF")
    service_block = re.search(r"(?im)^\[QcWlan\.Service\]\s*([^\[]+)", inf)[1]
    config = {key: value.strip() for key, value in re.findall(r"(?m)^(\w+)\s*=\s*([^;\r\n]+)", service_block)}
    expected = {"ServiceType": "1", "StartType": "3", "ErrorControl": "1",
                "ServiceBinary": r"%13%\qcwlanhmt8380.sys", "LoadOrderGroup": "NDIS"}
    require(all(config.get(key) == value for key, value in expected.items()) and "Dependencies" not in config and
            re.search(r"(?im)^KmdfLibraryVersion\s*=\s*1\.33\s*$", inf), "Unexpected service definition")
    data = (unpacked / (qname + ".sys")).read_bytes()
    requested = requested_versions(data, ["KmdfLibrary", "NetAdapterCx", "WifiCx"])
    inf_version = re.search(r"DriverVer\s*=\s*[^,]+,([\d.]+)", inf)[1]
    require(requested == {"KmdfLibrary": "1.33", "NetAdapterCx": "2.2", "WifiCx": "1.2"}, "WDF binding changed")
    return data, {"sha256": cabhash, "members_kp": len(files) - 1, "catalog_sha256": digest(driver_cat),
                  "inf_version": inf_version, "service": "qcwlan", "service_config": config,
                  "binary": metadata(data), "requested": requested,
                  "board_compatibility": "unverified", "generic_section": "QcWlan_BERYLLIUM.ndi"}


def write_pins(temp, hashes):
    lines = []
    for group, entries in hashes.items():
        lines.append("static const Record " + group + "[] = {")
        for name, sha in entries.items():
            path = name.replace("/", "\\\\")
            lines.append('    {L"' + path + '", "' + sha + '"},')
        lines.append("};")
    (temp / "pins.h").write_text("\n".join(lines), encoding="ascii")


def compile_helper(temp, package, hashes, simulation=False):
    include = sdk / "Include" / kit
    arch = "x64" if simulation else "arm64"
    triple = "x86_64" if simulation else "aarch64"
    library = sdk / "Lib" / kit / "um" / arch
    llvm = next((repo / ".tools/llvm-23.1.7").glob("*/bin/clang.exe")).parent
    write_pins(temp, hashes)
    obj = temp / "wlan.obj"
    source = "simulation.c" if simulation else "wlan.c"
    output = package / ("simulation.exe" if simulation else "wlan.exe")
    libs = ["kernel32", "bcrypt"] if simulation else ["kernel32", "advapi32", "bcrypt", "wintrust", "cfgmgr32"]
    run(llvm / "clang.exe", f"--target={triple}-pc-windows-msvc", "-ffreestanding", "-fno-stack-protector",
        "-fno-builtin", "-Oz", "-Wall", "-Werror", "-I", temp, "-isystem", include / "um", "-isystem", include / "shared",
        "-isystem", include / "ucrt", "-c", sources / source, "-o", obj)
    run(llvm / "lld-link.exe", "/entry:entry", "/nodefaultlib", "/subsystem:console", "/machine:" + arch, "/timestamp:0",
        "/out:" + str(output), obj, *(library / (name + ".lib") for name in libs))
    return output.read_bytes()


def build(temp):
    dest = temp / "manual"
    dest.mkdir()
    payload = dest / "ms"
    payload.mkdir()
    print("Checking local image identities and service registrations", flush=True)
    client = Image(desktop, 3, installhash)
    source_wim = recovery if recovery.exists() else temp / "winre.wim"
    if not source_wim.exists():
        with source_wim.open("xb") as output:
            subprocess.run([tools, "extract", desktop, "3", "windows/system32/recovery/winre.wim", "--to-stdout"],
                           cwd=work, check=True, stdout=output)
    winre = Image(source_wim, 1, rehash)
    pe = Image(media, 1)
    images = {"target": pe, "winre": winre, "client": client}
    report = {"images": {name: item.inspect() for name, item in images.items()}}
    require(pe.report["InstallationType"] == "WindowsPE" and pe.report["wim_version"] == "26100.1"
            and pe.report["UBR"] == 1 and not any(pe.report["services"][name] for name in
            ("WifiCx", "NativeWifiP", "WlanSvc", "qcwlan")), "Target is not the clean PE")
    require(len(winre.report["cbs"]) == 4 and set(winre.report["cbs"].values()) == {112}, "Missing WinRE packages")
    require(winre.report["native_filter"]["component"] == "ms_nativewifip" and winre.report["coinit"] == 1 and
            winre.report["services"]["WlanSvc"]["DependOnService"] == ["nativewifip", "RpcSs", "Ndisuio"], "Registry changed")
    print("Checking signed catalog membership and matching WinSxS revisions", flush=True)
    source = temp / "cats"
    source.mkdir()
    run(tools, "extract", source_wim, "1", system + "catroot/*/*.cat", "--dest-dir=" + str(source), "--no-acls", "--no-attributes")
    catalogs = {path: path.read_bytes() for path in source.glob("*.cat")}
    already = run(tools, "extract", media, "1", system + "catroot/*/*.cat", "--to-stdout")
    report["catroot_scanned"] = len(catalogs)
    report["originals"] = {}
    files = {}
    for name in stack + check_extra + resources + ["netnwifi.inf"]:
        data = winre.original(name)
        info = {"source": winre.sxs[name][0], "included": name not in check_extra}
        if name.endswith(".inf"):
            require(data == winre.read("windows/inf/netnwifi.inf"), "INF changed")
            text = data.replace(b"\0", b"").decode("ascii", "ignore")
            require("MS_NativeWifiP" in text and "FilterRunType" in text and net_id in text, "Unexpected network component")
            info["sha256"] = digest(data)
        else:
            info.update(metadata(data, name in resources))
            require(info["version"] == "10.0.26100.1", "Mismatched revision " + name)
            require(system + relative(name) not in pe.paths, "Would overwrite " + name)
            if info["included"] and name not in resources:
                files[name] = data
        path = (payload if info["included"] else temp) / name
        path.write_bytes(data)
        info.update(verify_member(path, payload if info["included"] else None, catalogs, already))
        report["originals"][name] = info
    require(winre.original("wlanutil.dll") == pe.read(system + "wlanutil.dll"), "Unexpected existing wlanutil")
    for name in ["wificx.sys", "nwifi.sys", "wlansvc.dll", "wdiwifi.sys"]:
        current = temp / name
        current.write_bytes(winre.read(system + relative(name)))
        winre.report["files"][name].update(verify_member(current, None, catalogs, already))
    pe_cats = temp / "pe"
    pe_cats.mkdir()
    run(tools, "extract", media, "1", system + "catroot/*/*.cat", "--dest-dir=" + str(pe_cats), "--no-acls", "--no-attributes")
    for name in ("wdf01000.sys", "netadaptercx.sys", "ndis.sys", "ndisuio.sys"):
        current = temp / name
        current.write_bytes(pe.read(system + relative(name)))
        info = pe.report["files"][name]
        if info["embedded_signature_bytes"]:
            run(sign, "verify", "/kp", "/q", current)
            info["verified"] = "embedded /kp"
        else:
            info.update(verify_member(current, None, {path: path.read_bytes() for path in pe_cats.glob("*.cat")}, already))
    print("Checking original vendor CAB, WDF requirements and symbol providers", flush=True)
    driver, report["qualcomm"] = candidate(temp)
    report["wdf_registration_calls"] = {
        "WifiCx": class_registration(payload / "wificx.sys", ["KmdfLibrary", "NetAdapterCx"]),
        "NetAdapterCx": class_registration(temp / "netadaptercx.sys", ["KmdfLibrary"]),
    }
    require(winre.original("netadaptercx.sys") == (temp / "netadaptercx.sys").read_bytes(), "Base NetAdapterCx differs")
    require(report["wdf_registration_calls"]["WifiCx"]["version"] == "1.2" and
            report["wdf_registration_calls"]["NetAdapterCx"]["version"] == "2.5" and
            pe.report["files"]["wdf01000.sys"]["version"] == "1.33.26100.1", "Unexpected WDF provider")
    api = api_schema(pe.read(system + "apisetschema.dll"))
    supplied = {name: exports(data) for name, data in files.items()}
    files[qname + ".sys"] = driver
    report["imports"] = {name: imports(name, data, pe, supplied, api) for name, data in files.items()}
    report["unmodified_pe_missing"] = {name: sorted(imports(name, data, pe, {}, api)["direct"]["unresolved"])
                                       for name, data in files.items()}
    report["winre_active_on_pe"] = {name: imports(name, winre.read(system + relative(name)), pe, {}, api)["direct"]["unresolved"]
                                    for name in ("wificx.sys", "nwifi.sys", "wlansvc.dll")}
    re_api = api_schema(winre.read(system + "apisetschema.dll"))
    report["delay_gaps_resolvable_in_winre"] = {}
    for name, result in report["imports"].items():
        gaps = result["delay"]["unresolved"]
        if gaps:
            reference = imports(name, files[name], winre, {}, re_api)["delay"]["unresolved"]
            report["delay_gaps_resolvable_in_winre"][name] = sorted(set(gaps) - set(reference))
    for name in ("WlanOpenHandle", "WlanEnumInterfaces", "WlanFreeMemory", "WlanCloseHandle"):
        require(name in supplied["wlanapi.dll"], "Missing WLAN API " + name)
    require("WlanSvcMain" in supplied["wlansvc.dll"], "Missing service entry")
    require(pe.report["inf_needs"], "Missing machine.inf sections")
    hashes = {"base_files": {relative(name): pe.report["files"][name]["sha256"] for name in baseline},
              "stack_files": {relative(name): digest(payload / name) for name in stack + resources},
              "metadata_files": {path.name: digest(path) for path in sorted(payload.iterdir()) if path.suffix in (".cat", ".inf")},
              "vendor_cab": {"radio.cab": cabhash}}
    require(len(hashes["metadata_files"]) == 4, "Unexpected number of required Microsoft catalogs")
    report["pins"] = hashes
    helper = compile_helper(temp, dest, hashes)
    report["imports"]["wlan.exe"] = imports("wlan.exe", helper, pe, {}, api)
    for name, result in report["imports"].items():
        require(not result["direct"]["unresolved"], "Unresolved direct import " + name + str(result["direct"]["unresolved"]))
    for script in ("check", "stack", "status", "radio"):
        text = (sources / (script + ".cmd")).read_text(encoding="ascii")
        (dest / (script + ".cmd")).write_bytes(text.replace("\n", "\r\n").encode("ascii"))
    shutil.copyfile(cab, dest / "radio.cab")
    require(digest(dest / "radio.cab") == cabhash, "CAB changed during build")
    report["manual"] = {path.relative_to(dest).as_posix(): digest(path) for path in sorted(dest.rglob("*")) if path.is_file()}
    publish = work / "manual"
    require(digest(media) == pe.report["sha256"], "Target changed")
    dest.rename(publish)
    (work / "report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print("Completed", len(report.get("manual", {})), "package files")


if __name__ == "__main__":
    work.mkdir(parents=True, exist_ok=True)
    require(not any((work / item).exists() for item in ("manual", "report.json", "verified.json")),
            "Use a fresh MUYU_WLAN_DIR")
    os.environ.update({key: str(work) for key in ("TEMP", "TMP", "TMPDIR")})
    with tempfile.TemporaryDirectory(dir=work) as folder:
        build(Path(folder))
