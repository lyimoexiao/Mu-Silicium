import struct
import sys
import uuid

from prepare import DEVICE_GUID, QUERY_GUID, ROOT, check

sys.path.insert(0, str(ROOT / "pe-work/emu-lib"))
import unicorn as uc
from unicorn import arm64_const as arm


STACK = 0x100000
CONTEXT = 0x110000
STUBS = 0x120000
IRP = 0x130000


def simulate(package):
    base = package.OPTIONAL_HEADER.ImageBase
    cpu = uc.Uc(uc.UC_ARCH_ARM64, uc.UC_MODE_ARM)
    cpu.mem_map(base, package.OPTIONAL_HEADER.SizeOfImage)
    cpu.mem_write(base, package.get_memory_mapped_image())
    for address in [STACK, CONTEXT, STUBS, IRP]:
        cpu.mem_map(address, 0x10000)
    cpu.reg_write(arm.UC_ARM64_REG_SP, STACK)
    imports = {item.name: item.address for table in package.DIRECTORY_ENTRY_IMPORT for item in table.imports}
    callbacks = [b"IoGetDeviceInterfaces", b"KeDelayExecutionThread", b"MmMapIoSpace",
                 b"RtlInitUnicodeString", b"ZwCreateFile", b"ZwWriteFile", b"ZwClose",
                 b"acquire", b"bind", b"arc", b"bcm"]
    stubs = {name: STUBS + index * 4 for index, name in enumerate(callbacks)}
    mappings, requests, votes, delays = [], [], [], []
    logs = []
    failure = None
    queries = 0

    def store(address, value):
        cpu.mem_write(address, struct.pack("<Q", value))

    def register(index):
        return getattr(arm, "UC_ARM64_REG_X" + str(index))

    def execute(start, stop, values):
        for index, value in values.items():
            cpu.reg_write(register(index), value)
        cpu.emu_start(base + start, base + stop, count=50000)
        check(cpu.reg_read(arm.UC_ARM64_REG_PC) == base + stop, f"unexpected path from {start:#x}")

    def stub(engine, address, width, opaque):
        nonlocal queries
        name = callbacks[(address - STUBS) // 4]
        args = [engine.reg_read(register(index)) for index in range(6)]
        result = 0
        if name == b"IoGetDeviceInterfaces":
            check(engine.mem_read(args[0], 16) == uuid.UUID(DEVICE_GUID).bytes_le, "device interface")
            store(args[3], 0)
            queries += 1
        elif name == b"KeDelayExecutionThread":
            delays.append(-struct.unpack("<q", engine.mem_read(args[2], 8))[0])
        elif name == b"RtlInitUnicodeString":
            check(args[1] == base + 0x210e0, "log path")
        elif name == b"ZwCreateFile":
            store(args[0], 7)
        elif name == b"ZwWriteFile":
            logs.append(bytes(engine.mem_read(args[5], engine.reg_read(register(6)))).decode("ascii").strip())
        elif name == b"ZwClose":
            check(args[0] == 7, "mock log handle")
        elif name == b"MmMapIoSpace":
            mappings.append(args[:3])
            result = 0x300000 + len(mappings) * 0x10000
        elif name == b"acquire":
            request = bytes(engine.mem_read(args[2], 40))
            requests.append(struct.unpack("<HHIQQIII4B", request))
            engine.mem_write(args[3], struct.pack("<III4xQ8x", 17, 4, 5, 0x15085000))
        elif name == b"bind":
            check(args[2:5] == [17, 0x1947, 0], "secondary SID")
        else:
            rail = bytes(engine.mem_read(args[2], 16)).split(b"\0")[0].decode("ascii")
            votes.append([rail, args[3]] if name == b"arc" else [rail, args[3], args[4]])
        engine.reg_write(register(0), 0xc000009a if failure == name else result)
        engine.reg_write(arm.UC_ARM64_REG_PC, engine.reg_read(arm.UC_ARM64_REG_LR))

    for name in callbacks[:7]:
        store(imports[name], stubs[name])
    for offset, name in [(0xc0, b"acquire"), (0xc8, b"bind"), (0x90, b"arc"), (0x98, b"bcm")]:
        store(CONTEXT + offset, stubs[name])
    cpu.hook_add(uc.UC_HOOK_CODE, stub, begin=STUBS, end=STUBS + 4 * (len(callbacks) - 1))
    execute(0x5118, 0x53f8, {20: CONTEXT})
    status = cpu.reg_read(register(22)) & 0xffffffff
    check(status == 0xc00000a3 and queries == 1020 and sum(delays) == 150000000, "missing arbiter")
    store(STACK + 0x28, IRP)
    execute(0x53f8, 0x5988, {})
    completion = struct.unpack("<I", cpu.mem_read(IRP + 0x30, 4))[0]
    check(len(logs) == 1 and "IRIS_ARB_CONNECT" in logs[0] and "c00000a3" in logs[0].lower(), "arbiter log")
    check(completion == 0 and not mappings and not requests, "missing arbiter PnP completion")
    print("PASS absent arbiter, 1020 simulated lookups / 15000 ms, 0xC00000A3, PnP success without MMIO")
    location = IRP + 0x800
    store(IRP + 0xb8, location)
    execute(0x52b8, 0x5304, {0: IRP, 20: CONTEXT})
    guid, size, version, output = struct.unpack("<QHH4xQ", cpu.mem_read(location - 0x40, 24))
    check(cpu.mem_read(guid, 16) == uuid.UUID(QUERY_GUID).bytes_le and
          (size, version, output) == (0xb0, 1, CONTEXT + 0x58), "QUERY_INTERFACE")
    for failure, stop in [(b"acquire", 0x5a88), (b"bind", 0x5a94), (None, 0x572c)]:
        mappings.clear()
        requests.clear()
        execute(0x55cc, stop, {20: CONTEXT, 21: CONTEXT + 0x8000})
        check(mappings[:4] == [[0xaa00000, 0xf0000, 0], [0x132000, 0x1000, 0],
                               [0xaaf0000, 0x10000, 0], [0x15000000, 0x2000, 0]], "fixed MMIO")
        check(len(mappings) == (4 if failure else 5), "unexpected context bank mapping")
        check(requests == [(0x1940, 0, 1, 0x25800000, 0xba800000, 0x1f300, 0xff44, 3, 0, 255, 0, 0)],
              "primary SMMU request")
    check(mappings[-1] == [0x15085000, 4096, 0], "context bank grant")
    execute(0x6b14, 0x6b5c, {8: 0})
    execute(0x6b14, 0x128e8, {8: 0x103})
    pages = [[cpu.reg_read(register(index)) for index in (1, 2)]]
    execute(0x6b3c, 0x128e8, {0: 0})
    pages.append([cpu.reg_read(register(index)) for index in (1, 2)])
    check(pages == [[0xffade000, 0x17421000], [0xffadf000, 0x508000]], "auxiliary pages")
    print("PASS ACTLR gate and two high IOVA helper calls, physical page 0x00508000 unresolved")
    execute(0xaa20, 0xab00, {19: CONTEXT, 25: CONTEXT + 0x7000})
    check(votes == [["mmcx.lvl", 256], ["mxc.lvl", 256], ["MM1", 0, 1], ["CN0", 0, 1]], "RPMh votes")
    print("PASS QUERY_INTERFACE v1/176, acquire/bind failures, two SIDs, grant, four simulated votes")
    return dict(no_arbiter=dict(queries=queries, requested_delay_ms=sum(delays) // 10000,
                                status=hex(status), completion=completion, log=logs[0]),
                fixed_mappings=[[hex(address), hex(length)] for address, length, _ in mappings[:4]],
                acquire=requests[0], extra_sid=0x1947, votes=votes,
                auxiliary_pages=[[hex(iova), hex(physical)] for iova, physical in pages])
