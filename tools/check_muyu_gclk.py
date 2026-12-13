import argparse
import struct
from pathlib import Path

import pefile


def has_gclk(data):
    image = pefile.PE(data=data, fast_load=True)
    if image.FILE_HEADER.Machine != 0xAA64:
        raise ValueError("Expected ARM64")
    request = b"AeiBGCLK"
    if request in data:
        return True
    chunks = struct.unpack("<4H", request)
    for section in image.sections:
        if not section.Characteristics & 0x20000000:
            continue
        words = [item[0] for item in struct.iter_unpack("<I", section.get_data())]
        for pos, word in enumerate(words):
            if word & ~31 != 0xD2800000 | (chunks[0] << 5):
                continue
            register = word & 31
            expected = [0xF2800000 | (index << 21) | (value << 5) | register
                        for index, value in enumerate(chunks[1:], 1)]
            stream = iter(words[pos + 1:pos + 17])
            if all(instruction in stream for instruction in expected):
                return True
    return False


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("drivers", type=Path, nargs="+")
    for driver in parser.parse_args().drivers:
        if not has_gclk(driver.read_bytes()):
            raise SystemExit(f"Missing ACPI V1 GCLK request in {driver}")
        print(f"PASS ARM64 ACPI V1 GCLK request in {driver.name}")
