import hashlib
import subprocess

from prepare import ROOT, SOURCE, UKE, WORK, check, sha


CANDIDATE = WORK / "candidate"
ALLOC = "common/tier1_proto/uke_smmu_alloc"
WRAPPER = "uke-soc-arb/src/uke_soc_arb.c"
INTERFACE = "common/include/uke/soc_arb_if.h"
INPUTS = "8252d569a92eb591e70584c9c6894fd5005c35f96ebbf96f67b598ddb7f0a54e"


def inputs():
    names = [f"common/tier0_hdr/uke_{name}.h" for name in
             ("barrier", "buf", "dma_quarantine", "endian", "status", "types")]
    names += [f"common/tier1_proto/uke_{name}.{ext}" for name in ("clk_agg", "rpmh_agg", "smmu_alloc")
              for ext in ("c", "h")]
    names += [INTERFACE, "common/test/uke_common_host_test.c", "common/tier3_km/uke_km_trace.h",
              WRAPPER, "uke-soc-arb/src/uke_soc_arb_hw.h", "uke-soc-arb/src/uke_soc_arb_sleep_if.h"]
    files = {name: (UKE / name).read_bytes() for name in sorted(names)}
    check(sha(b"".join(name.encode() + hashlib.sha256(data).digest() for name, data in files.items())) == INPUTS,
          "unreviewed UKE arbiter, headers or host test")
    return files


def replace_once(text, anchor, replacement):
    check(text.count(anchor) == 1, f"ambiguous UKE anchor {anchor}")
    return text.replace(anchor, replacement)


def section(text, start, stop):
    check(text.count(start) == text.count(stop) == 1, f"missing or repeated UKE region {start}")
    begin = text.index(start)
    return text[begin:text.index(stop, begin)]


def allocator(text):
    text = replace_once(text, "static void SmmuTlbiAndSync", "static uke_bool SmmuTlbiAndSync")
    text = replace_once(text, "            break;\n        }\n    }\n}\n\nstatic uke_bool RangesOverlap",
                        "            return UKE_TRUE;\n        }\n    }\n    return UKE_FALSE;\n}\n\n"
                        "static uke_bool RangesOverlap")
    text = replace_once(text, "if (h->TransMode != req->TransMode)",
                        "if (!h->AllowShare || h->TransMode != req->TransMode)")
    for count, maximum in (("NumSmrs", "SMRS"), ("NumCbs", "CBS")):
        text = replace_once(text, f"alloc->{count} = UKE_SMMU_MAX_{maximum};", "return UKE_STATUS_OUT_OF_RANGE;")
    text = replace_once(text, "alloc->CbReservedHw[cbIdx] != 0U ||",
                        "alloc->CbReservedHw[cbIdx] != 0U || alloc->CbExternalOwned[cbIdx] != 0U ||")
    text = replace_once(text, "if (alloc->SmrRefCount[s] != 0U)",
                        "if (alloc->SmrRefCount[s] != 0U || alloc->ExpectedSmr[s] != 0U)")
    prefix = text[:text.index("UKE_STATUS UkeSmmuAcquire(")]
    acquire = section(text, "UKE_STATUS UkeSmmuAcquire(", "    /* Check if an existing managed handle")
    publish = section(text, "    alloc->CbRefCount[cbIdx]++;", "UKE_STATUS UkeSmmuBindExtraSid(")
    bind = section(text, "UKE_STATUS UkeSmmuBindExtraSid(", "    if (h->ExtraSmrCount >= 4U")
    tail = text[text.index("UKE_STATUS UkeSmmuTlbiSync("):]
    tail = replace_once(tail, "            SmmuTlbiAndSync(alloc, alloc->Handles[i].CbIdx);\n"
                        "            return UKE_STATUS_OK;",
                        """            const UKE_SMMU_HANDLE_REC *handle = &alloc->Handles[i];
            if (handle->ExternalOwned || !BankOwned(alloc, handle) || alloc->CbQuarantined[handle->CbIdx]) {
                return UKE_STATUS_BUSY;
            }
            if (!SmmuTlbiAndSync(alloc, handle->CbIdx)) {
                Quarantine(alloc, handle->CbIdx);
                return UKE_STATUS_TIMEOUT;
            }
            return UKE_STATUS_OK;""")
    routes = (SOURCE / "smmu_routes.inc").read_text(encoding="utf-8")
    for marker, code in [("@ACQUIRE@", acquire), ("@PUBLISH@", publish), ("@BIND@", bind)]:
        routes = replace_once(routes, marker, code.rstrip())
    return prefix + routes + "\n" + tail


def wrapper(text):
    unregister = section(text, "static NTSTATUS ArbIfUnregisterClient(", "static NTSTATUS ArbIfVoteVrm(")
    safe = replace_once(unregister, "    KeReleaseMutex(&dev->SmmuLock, FALSE);",
                        "    ULONG quarantined = dev->SmmuAlloc.QuarantinedRegions;\n"
                        "    KeReleaseMutex(&dev->SmmuLock, FALSE);")
    safe = replace_once(safe, "    InterlockedDecrement(&dev->ActiveClients);",
                        "    ULONG clients = (ULONG)InterlockedDecrement(&dev->ActiveClients);")
    safe = replace_once(safe, "(ULONG)dev->ActiveClients", "clients")
    safe = replace_once(safe, "(ULONG)dev->SmmuAlloc.QuarantinedRegions", "quarantined")
    text = replace_once(text, unregister, safe)
    methods = section(text, "static NTSTATUS ArbIfSmmuAcquire(", "static NTSTATUS ArbIfClkVote(")
    enter = "    KeWaitForSingleObject(&dev->SmmuLock, Executive, KernelMode, FALSE, NULL);"
    leave = "    KeReleaseMutex(&dev->SmmuLock, FALSE);\n    ExReleaseRundownProtection(&dev->HwRundown);"
    check(methods.count(enter) == methods.count(leave) == methods.count("    return MapStatusToNt(st);") == 4,
          "unexpected UKE SMMU lock layout")
    guarded = methods.replace(enter, """    KeWaitForSingleObject(&dev->ClientTableLock, Executive, KernelMode, FALSE, NULL);
    if (!dev->Clients[Client - 1U].Active) {
        KeReleaseMutex(&dev->ClientTableLock, FALSE);
        ExReleaseRundownProtection(&dev->HwRundown);
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
""" + enter)
    guarded = guarded.replace(leave + "\n", "")
    diagnostics = "        WriteDiagDword(L\"SmmuActiveHandles\", (ULONG)dev->SmmuAlloc.ActiveHandleCount);"
    guarded = replace_once(guarded, diagnostics, "        active = dev->SmmuAlloc.ActiveHandleCount;")
    guarded = replace_once(guarded, "    UKE_SMMU_ALLOC_REQ aReq;", "    ULONG active = 0;\n    UKE_SMMU_ALLOC_REQ aReq;")
    guarded = replace_once(guarded, "    WriteDiagDword(L\"SmmuActiveHandles\", (ULONG)dev->SmmuAlloc.ActiveHandleCount);\n"
                           "    WriteDiagDword(L\"SmmuQuarantinedCbs\", (ULONG)dev->SmmuAlloc.QuarantinedRegions);",
                           "    ULONG active = dev->SmmuAlloc.ActiveHandleCount;\n"
                           "    ULONG quarantined = dev->SmmuAlloc.QuarantinedRegions;")
    unlock = """    KeReleaseMutex(&dev->SmmuLock, FALSE);
    KeReleaseMutex(&dev->ClientTableLock, FALSE);
    ExReleaseRundownProtection(&dev->HwRundown);
"""
    result = "    return MapStatusToNt(st);"
    guarded = guarded.replace(result, unlock + result)
    guarded = replace_once(guarded, "        active = dev->SmmuAlloc.ActiveHandleCount;\n    }\n" + unlock,
                           "        active = dev->SmmuAlloc.ActiveHandleCount;\n    }\n" + unlock +
                           '    if (st == UKE_STATUS_OK) {\n        WriteDiagDword(L"SmmuActiveHandles", active);\n    }\n')
    stats = "    ULONG quarantined = dev->SmmuAlloc.QuarantinedRegions;\n"
    guarded = replace_once(guarded, stats + unlock, stats + unlock +
                           '    WriteDiagDword(L"SmmuActiveHandles", active);\n'
                           '    WriteDiagDword(L"SmmuQuarantinedCbs", quarantined);\n')
    text = replace_once(text, methods, guarded)
    return replace_once(text, "    case UKE_STATUS_BUSY:", "    case UKE_STATUS_HW_FAULT:       return STATUS_IO_DEVICE_ERROR;\n"
                        "    case UKE_STATUS_BUSY:")


def generate_candidate():
    files = inputs()
    header = files[ALLOC + ".h"].decode()
    header = replace_once(header, "    uke_u8              Shared;", "    uke_u8              Shared;\n"
                          "    uke_u8              AllowShare;")
    header = replace_once(header, "    UKE_SMMU_HANDLE_REC Handles", """    uke_u32             ExpectedSmr[UKE_SMMU_MAX_SMRS];
    uke_u32             ExpectedS2cr[UKE_SMMU_MAX_SMRS];
    UKE_SMMU_HANDLE_REC Handles""")
    files[ALLOC + ".h"] = header.encode()
    files[ALLOC + ".c"] = allocator(files[ALLOC + ".c"].decode()).encode()
    provider = wrapper(files[WRAPPER].decode())
    files[WRAPPER] = provider.encode()
    for name, data in files.items():
        path = CANDIDATE / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
    interface = files[INTERFACE].decode()
    shim = section(interface, "typedef UINT32 UKE_ARB_CLIENT_HANDLE;", "} UKE_ARB_SMMU_GRANT;") + "} UKE_ARB_SMMU_GRANT;\n"
    (WORK / "host_abi.h").write_bytes(shim.encode())
    methods = section(provider, "static NTSTATUS ArbIfUnregisterClient(", "static NTSTATUS ArbIfVoteVrm(")
    methods += section(provider, "static NTSTATUS ArbIfSmmuAcquire(", "static NTSTATUS ArbIfClkVote(")
    (WORK / "host_methods.inc").write_bytes(methods.encode())
    return dict(input_sha256=INPUTS, candidate_sha256={name: sha(files[name]) for name in
                (ALLOC + ".c", ALLOC + ".h", WRAPPER)}, hardware_access=False, deployable=False)


def model():
    evidence = generate_candidate()
    compiler = next((ROOT / ".tools").glob("zig-*/zig.exe"))
    results = []

    def compile_and_run(label, root, sources):
        common = root / "common/tier1_proto"
        program = WORK / f"model-{label}.exe"
        subprocess.run([compiler, "cc", "-std=c11", "-O2", "-UNDEBUG", "-I", common, "-I", WORK,
                        common / "uke_smmu_alloc.c", common / "uke_rpmh_agg.c", *sources, "-o", program],
                       cwd=WORK, check=True)
        results.extend(subprocess.check_output([program], cwd=WORK, text=True, timeout=60).splitlines())

    test = ["-Wall", "-Wextra", "-Werror", SOURCE / "model.c"]
    compile_and_run("baseline", UKE, ["-DUKE_BASELINE", *test])
    compile_and_run("candidate", CANDIDATE, ["-DMUYU_CANDIDATE", *test])
    compile_and_run("uke-host", CANDIDATE, [CANDIDATE / "common/tier1_proto/uke_clk_agg.c",
                                          CANDIDATE / "common/test/uke_common_host_test.c"])
    return evidence, results
