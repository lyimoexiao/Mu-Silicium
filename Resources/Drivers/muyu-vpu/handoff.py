import json
import sys


def word(value):
    if isinstance(value, str):
        value = int(value, 0)
    if type(value) is not int or not 0 <= value <= 0xffffffff:
        raise ValueError("expected an unsigned 32-bit register")
    return value


def inspect(snapshot):
    if not isinstance(snapshot, dict) or set(snapshot) != {"idr0", "idr1", "idr2", "smr", "s2cr"}:
        raise ValueError("expected idr0, idr1, idr2, smr and s2cr")
    idr0, idr1, idr2 = (word(snapshot[name]) for name in ("idr0", "idr1", "idr2"))
    count, banks = idr0 & 255, idr1 & 255
    if not 2 <= count <= 128 or not 2 <= banks <= 128 or not idr0 & (1 << 27):
        raise ValueError("unsupported stream matching or bank count")
    if idr1 & (1 << 31) or ((idr2 >> 4) & 15) > 5:
        raise ValueError("incompatible QcomIris page geometry")
    bank_offset = 4096 << (((idr1 >> 28) & 7) + 1)
    if bank_offset + banks * 4096 > 0x100000:
        raise ValueError("context banks exceed the stock MMIO window")
    for name in ("smr", "s2cr"):
        if not isinstance(snapshot[name], list) or len(snapshot[name]) != count:
            raise ValueError("incomplete register pairs")
    overlaps, free = [], 0
    for index in range(count):
        entry = word(snapshot["smr"][index])
        route = word(snapshot["s2cr"][index])
        if entry == 0xffffffff or route == 0xffffffff:
            raise ValueError("unreadable register pair")
        if not entry & (1 << 31):
            free += 1
            continue
        sid, mask = entry & 0x7fff, (entry >> 16) & 0x7fff
        for target in [0x1940, 0x1947]:
            if not ((target ^ sid) & ~mask):
                overlaps.append(dict(index=index, target=hex(target), sid=hex(sid), mask=hex(mask),
                                     s2cr=hex(route)))
    return dict(overlaps=overlaps, unused_entries=free, bank_offset=hex(bank_offset),
                blocked_by_snapshot=bool(overlaps) or free < 2, deployment_authorized=False)


if __name__ == "__main__":
    try:
        result = inspect(json.load(sys.stdin))
    except (ValueError, TypeError) as error:
        print(json.dumps(dict(error=str(error), deployment_authorized=False)))
        raise SystemExit(2)
    print(json.dumps(result, indent=2))
    raise SystemExit(3 if result["blocked_by_snapshot"] else 0)
