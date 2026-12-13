import hashlib
import json
from pathlib import Path
import re
import subprocess


SOURCE = Path(__file__).resolve().parent
REPO = SOURCE.parents[2]
OUT = REPO / "pe-work/ssc-next"
GEN = OUT / "generated"
SNAPSHOT = "d84afb7630eb213a927744d34b32dbe6ee729fc7395ade2e02946d581eb26161"
INTERMEDIATES = []


def stage(name, text):
    path = GEN / name
    path.write_text(text, encoding="utf-8")
    INTERMEDIATES.append(path)


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def replace(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"Unexpected reference at {old}")
    return text.replace(old, new)


def region(text, start, end):
    begin = text.index(start)
    return text[begin:text.index(end, begin)]


def adapt_driver(text):
    macros = region(text, "#define UKE_TFTP_ROOT_DIR_W", "/* Read once")
    text = text.replace(macros, '#include "paths.h"\n\n')
    for suffix, field in [
        (r"\\readonly\\etc\\sensors\\config", "config"),
        (r"\\readonly\\etc\\sensors", "sensors"),
        (r"\\readonly\\firmware", "firmware"),
        (r"\\readonly", "readonly"),
        (r"\\readwrite", "scratch"),
        (r"\\tftp.log", "tftpLog"),
    ]:
        text = text.replace(f'UKE_TFTP_ROOT_DIR_W L"{suffix}"', "paths." + field)
    text = text.replace("UKE_TFTP_ROOT_DIR_W", "paths.root").replace("UKE_ADSP_FW_FALLBACK_W", "paths.firmware")
    text = re.sub(r' +\(void\)CreateDirectoryW\(L"C:.*\n', "", text)
    for name, field in [("fastrpc.log", "rpcLog"), ("status.txt", "status")]:
        text = replace(text, r'L"C:\\ProgramData\\UKE\\uke_sensors\\' + name + '"', "paths." + field)
    text = replace(text, "    g_DebugFileLogs = RegGetValueW", """    if (!MuyuInitPaths(NULL) || !MuyuPrepareRegistry()) return STATUS_OBJECT_PATH_NOT_FOUND;
    g_DebugFileLogs = RegGetValueW""")
    text = text.replace("Xiaomi Pad 7", "Xiaomi muyu").replace("SM7675", "SM8635").replace("0x7675", "0x8635")
    text = text.replace("STK3BCx SSC ALS", "SM8635 SSC ALS").replace("SIP1328 SSC Rear ALS", "SM8635 SSC Rear ALS")
    text = text.replace(r"Services\\uke_sensors", r"Services\\muyu_ssc")
    text = replace(text, "if (rsp.Found != 0U)", """if (br == sizeof(rsp) && rsp.Found == 1U && rsp.Service == req.Service &&
        rsp.Port != 0U && rsp.Port != MAXDWORD && rsp.Node != MAXDWORD)""")
    text = replace(text, "if (rxRsp->Length < 7U) continue;", """if (rxRsp->Length < 7U || rxRsp->LocalPort != UKE_SSC_LOCAL_QRTR_PORT ||
                    rxRsp->RemotePort != dev->SscPort || rxRsp->RemoteNode != dev->SscNode) continue;""")
    text = replace(text, "if (qrsp.HasClientId) {", """if (qrsp.ResultCode || qrsp.ErrorCode || qrsp.SscErr) {
                        dev->LastError = qrsp.SscErr ? qrsp.SscErr : ERROR_INVALID_DATA;
                        UpdateSscTelemetry(dev);
                    } else if (qrsp.HasClientId) {""")
    text = replace(text, "HandleSscIndication(dev, &qind);", """if (!dev->SscClientId || dev->SscClientId == qind.ClientId)
                        HandleSscIndication(dev, &qind);""")
    text = replace(text, "if (UkeSscDecodeSuidEvent(", """if (el.Suid.Low == UKE_SSC_SUID_LOOKUP_LO && el.Suid.High == UKE_SSC_SUID_LOOKUP_HI &&
                UkeSscDecodeSuidEvent(""")
    text = replace(text, "sizeof(*Rsp), &bytes, NULL)) {\n        return TRUE;", """sizeof(*Rsp), &bytes, NULL)) {
        if (bytes == sizeof(*Rsp) && Rsp->Length <= sizeof(Rsp->Data)) return TRUE;
        SetLastError(ERROR_INVALID_DATA);""")
    text = replace(text, "return DeviceIoControl(AdspHandle, IOCTL_UKE_ADSP_FASTRPC_INVOKE,", "if (!DeviceIoControl(AdspHandle, IOCTL_UKE_ADSP_FASTRPC_INVOKE,")
    text = replace(text, "Io, sizeof(*Io), &br, NULL) ? TRUE : FALSE;", """Io, sizeof(*Io), &br, NULL)) return FALSE;
    if (br == sizeof(*Io)) return TRUE;
    SetLastError(ERROR_INVALID_DATA);
    return FALSE;""")
    text = replace(text, "arsp.DspRetval != 0) {", "br != sizeof(arsp) || arsp.DspRetval != 0 || !arsp.SmmuOk) {")
    text = replace(text, "dev->FastRpcSmmuOk  = arsp.SmmuOk;", """if (br == sizeof(arsp) && !arsp.SmmuOk && !arsp.DspRetval) SetLastError(ERROR_NOT_READY);
                dev->FastRpcSmmuOk  = arsp.SmmuOk;""")
    text = replace(text, "nextInLen = inCap;", """dev->FastRpcLastErr = ERROR_INVALID_DATA;
                UpdateFastRpcTelemetry(dev);
                break;""")
    text = replace(text, "if (strcmp(ReqPath, \"/\") == 0) {", """if (strcmp(ReqPath, "/") == 0) {
        if (IsWrite) return FALSE;""")
    text = replace(text, "    memcpy(Dst, canonDst,", """    if (!MuyuSafePath(canonDst)) return FALSE;
    memcpy(Dst, canonDst,""")
    text = replace(text, """            if (AppendRelPathW(OutPath, Cap, paths.firmware, ReqPath + plen) &&
                GetFileAttributesW(OutPath) != INVALID_FILE_ATTRIBUTES) {
                return TRUE;
            }
            return AppendRelPathW(OutPath, Cap, paths.firmware, ReqPath + plen);""",
                   "            return AppendRelPathW(OutPath, Cap, paths.firmware, ReqPath + plen);")
    text = replace(text, "    if (strncmp(ReqPath, roGeneric,", """    if (AppendRelPathW(OutPath, Cap, paths.firmware, ReqPath) &&
        GetFileAttributesW(OutPath) != INVALID_FILE_ATTRIBUTES) return TRUE;
    if (strncmp(ReqPath, roGeneric,""")
    text = replace(text, "    return AppendRelPathW(OutPath, Cap, paths.readonly, ReqPath);\n}\n\nstatic void *TftpOpenRead",
                   """    if (AppendRelPathW(OutPath, Cap, paths.sensors, ReqPath) &&
        GetFileAttributesW(OutPath) != INVALID_FILE_ATTRIBUTES) return TRUE;
    if (AppendRelPathW(OutPath, Cap, paths.config, ReqPath) &&
        GetFileAttributesW(OutPath) != INVALID_FILE_ATTRIBUTES) return TRUE;
    return AppendRelPathW(OutPath, Cap, paths.readonly, ReqPath);
}

static void *TftpOpenRead""")
    if 'C:\\' in text or "0x7675" in text:
        raise ValueError("Unported driver path or identifier")
    return text


def prepare(reference):
    manifest = reference / "SOURCE-SNAPSHOT.json"
    if sha(manifest) != SNAPSHOT:
        raise ValueError("Expected uke-latest snapshot f995398")
    files = {entry["path"]: entry["sha256"] for entry in json.loads(manifest.read_bytes())["files"]}

    def read(name):
        path = reference / name
        if sha(path) != files[name]:
            raise ValueError(f"Reference hash mismatch for {name}")
        return path.read_text(encoding="utf-8")

    (GEN / "uke").mkdir(exist_ok=True, parents=True)
    (OUT / "LICENSE-uke.txt").write_text(read("LICENSE"), encoding="utf-8")
    stage("uke/adsp_ioctl.h", read("drivers/common/include/uke/adsp_ioctl.h"))
    for name in ["uke_fastrpc.c", "uke_fastrpc.h", "uke_ssc_proto.c", "uke_ssc_proto.h",
                 "uke_tftp.c", "uke_tftp.h", "uke_sensors_telemetry.h", "uke_sensors.c"]:
        text = read("drivers/uke-sensors/src/" + name)
        if name == "uke_fastrpc.c":
            text = replace(text, r'"643\n"', r'"642\n"')
        if name == "uke_ssc_proto.h":
            text = replace(text, "    uint32_t Available;", "    uint32_t Available;\n    uint32_t HasAvailable;")
        if name == "uke_ssc_proto.c":
            text = replace(text, "outAttrs->Available = (uint32_t)fp.IntVal;", """if (fp.IntVal > 1U) return 0;
                            outAttrs->HasAvailable = 1U;
                            outAttrs->Available = (uint32_t)fp.IntVal;""")
            text = replace(text, "if (t == 0x02U && l == 4U) {", """if ((t == 0x02U && (hasResult || l != 4U)) ||
            (t == 0x10U && (outRsp->HasClientId || l != 8U)) ||
            (t == 0x11U && (outRsp->HasSscErr || l != 4U))) return 0;
        if (t == 0x02U && l == 4U) {""")
            text = replace(text, "if (t == 0x01U && l == 8U) {", """if ((t == 0x01U && (hasClient || l != 8U)) ||
            (t == 0x02U && (hasPayload || l < 2U))) return 0;
        if (t == 0x01U && l == 8U) {""")
            text = replace(text, "if (i == boundCount) {", """if (i == boundCount && (id->Low || id->High) &&
            !(id->Low == UKE_SSC_SUID_LOOKUP_LO && id->High == UKE_SSC_SUID_LOOKUP_HI)) {""")
            text = replace(text, "n = (uint32_t)sizeof(outList->DataType) - 1U;",
                           "return 0;")
            text = replace(text, "memcpy(outList->DataType,", """if (!n || memchr(f.Bytes, 0, n) || hasDt) return 0;
            memcpy(outList->DataType,""")
        if name == "uke_sensors.c":
            text = adapt_driver(text)
            workers = region(text, "static BOOL ReceiveQrtr(", "static DWORD WINAPI SscWorkerThread(")
            workers += region(text, "static VOID EnsureParentDirsW(", "static NTSTATUS EvtSensorStart(")
            workers += region(text, "static VOID JoinWorker(", "static VOID StopWorkerThreads(")
            stage("workers.inc", workers.replace("UKE_ADSP_USER_PATH_W", "transportPath"))
        stage(name, text)
    test = read("drivers/uke-sensors/tests/uke_ssc_host_test.c").replace("643", "642")
    stage("protocol_test.c", test)
    shutdown = read("drivers/uke-sensors/tests/test_worker_shutdown.py")
    stage("shutdown.py", shutdown.replace('DRIVER / "src/uke_sensors.c"', 'Path(__file__).with_name("uke_sensors.c")'))
    inf = read("drivers/uke-sensors/uke_sensors.inf")
    inf = re.sub(r"^%DeviceDesc%.*ROOT.*\n", "", inf, flags=re.M)
    inf = inf.replace("UKES0005", "@SSC_HID@").replace("uke_sensors", "muyu_ssc").replace("UkeSensors", "MuyuSsc")
    inf = inf.replace("Xiaomi Pad 7", "Xiaomi muyu").replace("SM7675", "SM8635").replace("xiaomi-uke", "xiaomi-muyu")
    inf = inf.replace("UKE Sensors", "Muyu SSC").replace("17134", "26100").replace("12/12/2026,1.0.0.28", "12/13/2026,0.1.0.0")
    (OUT / "windows/muyu_ssc.inf.in").write_text(inf, encoding="ascii")


def extract():
    root = OUT / "arm64/data/readonly/etc/sensors"
    (root / "config").mkdir(exist_ok=True, parents=True)
    records = {}

    def get(partition, name):
        image = REPO / f"muyu-firmware/{partition}_a.img"
        data = subprocess.check_output([REPO / "tools/erofs/bin/dump.erofs.exe", "--cat",
                                        "--path=/etc/sensors/" + name, image])
        if not data:
            raise ValueError(name)
        (root / name).write_bytes(data)
        records[name] = dict(image=image.name, sha256=sha(root / name), size=len(data))
        return data.decode("utf-8-sig")

    registry = get("vendor", "sns_reg_config")
    if "file=input=json.lst" not in registry or "file=soc_id=/sys/devices/soc0/soc_id" not in registry:
        raise ValueError("Unexpected registry sources")
    names = get("odm", "config/json.lst").splitlines()
    if len(set(names)) != 64 or len(names) != 64:
        raise ValueError("Unexpected ODM manifest")
    candidates = {}
    for name in names:
        if not re.fullmatch(r"[\w.-]+\.json", name, re.ASCII):
            raise ValueError(name)
        raw = get("odm", "config/" + name)
        if name in ("sm8635_default_sensors.json", "sm8635_lsm6dso_0.json", "sm8635_stk3bcx_0.json",
                    "sm8635_sip1328.json", "sm8635_qmc6308_0.json", "sm8635_bmi26x_0.json"):
            selector = json.JSONDecoder().raw_decode(raw, raw.index("{", raw.index('"config"') + 8))[0]
            match = "642" in selector["soc_id"] and "MTP" in selector["hw_platform"]
            if match == ("bmi26x" in name):
                raise ValueError(name)
            candidates[name] = dict(selector=selector, selected=match)
    if len(candidates) != 6 or {entry.name for entry in (root / "config").iterdir()} != set(names) | {"json.lst"}:
        raise ValueError("Incomplete or stale sensor tree")
    firmware = OUT / "arm64/data/readonly/firmware"
    firmware.mkdir(exist_ok=True)
    modules = {}
    for config, library, image, command in [
        ("sm8635_dynamic_sensors.json", "sns_tppe.so", "dsp_a.img",
         ["7z", "x", "-so", REPO.parent / "muyu-backup/raw-v2/dsp_a.img", r"adsp\sns_tppe.so"]),
        ("chre_dynamic_sensors.json", "chre_qsh_shim.so", "vendor_a.img",
         [REPO / "tools/erofs/bin/dump.erofs.exe", "--cat", "--path=/lib/rfsa/adsp/chre_qsh_shim.so",
          REPO / "muyu-firmware/vendor_a.img"]),
    ]:
        profile = json.loads((root / "config" / config).read_bytes())
        entries = profile["sns_dynamic_libraries"]
        entry, = [value for value in entries.values() if isinstance(value, dict) and "reg_fun" in value]
        symbol = entry["reg_fun"]["data"]
        if entry["name"]["data"] != library or "642" not in profile["config"]["soc_id"]:
            raise ValueError(config)
        data = subprocess.check_output(command)
        if data[:6] != b"\x7fELF\x01\x01" or data[16:20] != b"\x03\x00\xa4\x00" or symbol.encode() + b"\0" not in data:
            raise ValueError(f"Expected a Hexagon shared object exporting {symbol}")
        path = firmware / library
        path.write_bytes(data)
        modules[library] = dict(image=image, member=str(command[-1]) if image == "dsp_a.img" else command[2][7:],
                                sha256=sha(path), size=len(data), registration=symbol)
    table = []
    for name, item in [*records.items(), *modules.items()]:
        filename = name.removeprefix("config/")
        digest = ", ".join(f"0x{byte:02x}" for byte in bytes.fromhex(item["sha256"]))
        table.append(f'{{"{filename}", {item["size"]}, {{{digest}}}}},\n')
    stage("config_files.inc", "".join(table))
    (OUT / "sensor-data.json").write_text(json.dumps(dict(soc_id=642, platform="MTP",
        candidates=candidates, inputs=records, dsp_modules=modules), indent=2))
    print("PASS vendor registry + 64 ODM JSONs + 2 Hexagon modules, 642/MTP selectors, BMI26x excluded by selector")
