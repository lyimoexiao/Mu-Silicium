import ctypes as ct
import json
import struct
import sys
from pathlib import Path

from prepare import odm, parse_acf, require


class Amplifier(ct.Structure):
    _fields_ = [("channel", ct.c_uint8), ("address", ct.c_uint8), ("reset", ct.c_uint8),
                ("irq", ct.c_uint8), ("pairs", ct.c_void_p), ("count", ct.c_uint32),
                ("monitor", ct.c_void_p), ("length", ct.c_uint32)]


class Read(ct.Structure):
    _fields_ = [("selector", ct.c_uint8 * 2), ("size", ct.c_uint8), ("chip", ct.c_uint16)]


class Sequence(ct.Structure):
    _fields_ = [("data", ct.POINTER(ct.c_uint16 * 5)), ("count", ct.c_uint32)]


class CameraPlan(ct.Structure):
    _fields_ = [("sensor", ct.c_int), ("width", ct.c_uint16), ("height", ct.c_uint16),
                ("bus", ct.c_int), ("address", ct.c_uint8), ("phy", ct.c_uint8),
                ("mclk", ct.c_uint8), ("reset", ct.c_uint8), ("clock", ct.c_uint32),
                ("link", ct.c_uint32), ("sequences", Sequence * 5),
                ("limits", ct.c_uint16 * 7), ("controls", ct.c_uint16 * 6)]


class Transfer(ct.Structure):
    _fields_ = [("data", ct.c_uint8 * 5), ("length", ct.c_uint8)]


class AudioRing(ct.Structure):
    _fields_ = [("address", ct.c_uint64), ("route", ct.c_int), ("stage", ct.c_int),
                ("port", ct.c_uint32), ("token", ct.c_uint32), ("handle", ct.c_uint32),
                ("period", ct.c_uint32), ("pending", ct.c_uint32 * 8)]


def bind(library, name, result, *arguments):
    function = getattr(library, "Muyu" + name)
    function.restype = result
    function.argtypes = arguments
    return function


def identities(library, board):
    identify = bind(library, "Identity", ct.POINTER(Read), ct.c_int, ct.c_uint8)
    match = bind(library, "CheckIdentity", ct.c_int, ct.c_int, ct.c_uint8, ct.c_void_p, ct.c_size_t)
    amplifier = bind(library, "Amplifier", ct.POINTER(Amplifier), ct.c_uint8, ct.c_uint16)
    supported = {(0, address): (b"\0", 0x2113) for address in range(0x34, 0x38)}
    supported.update({(1, 0x10): (b"\x30\x0a", 0x5632), (2, 0x10): (b"\0\0", 0x38E1)})
    for bus in range(4):
        for address in range(256):
            info = identify(bus, address)
            require(bool(info) == ((bus, address) in supported), "Unexpected identity target")
            if info:
                selector, chip = supported[bus, address]
                require(bytes(info.contents.selector[:info.contents.size]) == selector and
                        info.contents.chip == chip, "Wrong selector or ID")
                response = chip.to_bytes(2, "big")
                require(match(bus, address, response, 2) and not match(bus, address, response, 1)
                        and not match(bus, address, response[::-1], 2)
                        and not match(bus, address, None, 2), "ID validation")
    data = odm("/firmware/aw882xx_acf.bin")
    for amp, acf in zip(board["amps"], board["acf"], strict=True):
        address = amp["address"]
        require(not amplifier(address, 0x29), "Unexpected FS19xx match")
        details = amplifier(address, 0x2113).contents
        require((details.address, details.channel, details.reset, details.irq) ==
                (address, amp["channel"], amp["reset"], amp["irq"]), "Amplifier ordering")
        music, monitor = acf["profile-0"], acf["monitor"]
        require(details.count == 57 and ct.string_at(details.pairs, 4 * details.count) ==
                data[music["offset"] + 64:music["offset"] + music["size"]], "Wrong Music profile")
        require(details.length == monitor["size"] and ct.string_at(details.monitor, details.length) ==
                data[monitor["offset"]:monitor["offset"] + monitor["size"]], "Monitor content mismatch")
    mutations = [0, 56, 100, 116, 120] + [entry["offset"] + 15 for channel in board["acf"]
                                          for entry in channel.values()]
    for offset in mutations:
        changed = bytearray(data)
        changed[offset] ^= 1
        try:
            parse_acf(changed)
        except ValueError:
            continue
        raise ValueError(f"Accepted invalid ACF at {offset}")
    print(f"PASS 1024 bus/address pairs, 6 simulated IDs, 4 Music profiles and monitors, {len(mutations)} corrupt ACFs")
    lookup = bind(library, "WcdChannel", ct.POINTER(ct.c_uint8 * 6), ct.c_uint32, ct.c_uint32, ct.c_uint8)
    for name, low, count in (("rx", 0x1170224, 10), ("tx", 0x1170223, 13)):
        channels = {row[1]: row for row in board["wcd"][name]["channels"]}
        require(len(channels) == count, "Incomplete WCD channel map")
        for tag in range(256):
            match = lookup(14, low, tag)
            require(bool(match) == (tag in channels) and not lookup(10, low, tag)
                    and not lookup(14, low ^ 8, tag), "Unsupported WCD ID or tag")
            if match:
                require(list(match.contents) == channels[tag], "WCD port map mismatch")
    require(list(lookup(14, 0x1170223, 0x20).contents) == [1, 0x20, 1, 0x30, 2, 4] and
            list(lookup(14, 0x1170223, 0x26).contents) == [3, 0x26, 1, 0x36, 4, 1],
            "Static TX map must not be replaced with runtime mixer selections")
    print("PASS WCD9395 static SoundWire maps, 10 RX and 13 TX channels, all 256 tags per side")


def parameters(packet):
    require(len(packet) - 40 == struct.unpack_from("<I", packet, 36)[0], "Bad AR command size")
    offset = 40
    result = {}
    while offset < len(packet):
        instance, param, length, error = struct.unpack_from("<4I", packet, offset)
        offset += 16
        require(instance and not error and length % 8 == 0 and offset + length <= len(packet),
                "Malformed AR parameter")
        result.setdefault(param, []).append(struct.unpack_from(f"<{length // 4}I", packet, offset))
        offset += length
    return result


def audio(library, board):
    build = bind(library, "AudioPacket", ct.c_uint32, ct.c_int, ct.c_int, ct.c_uint32, ct.c_uint32,
                 ct.c_void_p, ct.c_uint32)
    accepted = bind(library, "AudioAccepted", ct.c_int, ct.c_void_p, ct.c_uint32, ct.c_void_p, ct.c_uint32)
    cleanup = bind(library, "AudioCleanupPacket", ct.c_uint32, ct.c_int, ct.c_int, ct.c_uint32,
                   ct.c_uint32, ct.c_uint32, ct.c_void_p, ct.c_uint32)
    number, negatives, cleanups = 0, 0, 0
    for route, instance, channels, bits in ((0, "0x4433", 4, 32), (1, "0x43b2", 2, 16),
                                            (2, "0x43ad", 1, 16), (3, "0x459b", 1, 16),
                                            (6, "0x459b", 2, 16)):
        endpoint = board["endpoints"][instance]
        device, stream = (0x4012, 0x4011) if route < 2 else (0x4022, 0x4021)
        for command in range(9):
            output = ct.create_string_buffer(520)
            token = number + 1
            size = build(route, command, 0x9100, token, output, 512)
            if route >= 2 and command == 4:
                require(size == 0, "Playback on capture")
                continue
            require(40 <= size <= 512, f"Invalid size {size} for {route}/{command}")
            data = output.raw[:size]
            word, domains, port, destination, sequence, opcode = struct.unpack_from("<6I", data)
            expected_op = (0, 6, 0, 6, 6, 1, 1, 2, 2)[command]
            require(word == (size << 8 | 0x60) and domains == 0x302 and port == 0x9100 and
                    sequence == token and opcode == 0x01001000 + expected_op,
                    "Wrong GPR header")
            params = parameters(data)
            if command == 0:
                require(params[0x08001002][0][4] == endpoint["module"], "Wrong AudioReach module")
            if command == 1:
                require(params[0x08001017][0][:3] == (48000, channels << 16 | bits, 1), "PCM format")
                selector = 0x0800101B if route == 0 else 0x08001063
                expected = endpoint["variants"][str(channels)]
                require(list(params[selector][0][:len(expected)]) == expected, "Forte endpoint mismatch")
                if route == 0:
                    require(params[0x0800106A][0][0] == 2 and params[0x0800113C][0] == (0, 0, 4, 0),
                            "TDM lane or clock mismatch")
            if command == 3 and route >= 2:
                require(params[0x08001007][0] == (10, 0), "Capture framing")
            if command == 4:
                payload = params[0x0800100C][0]
                encoded = struct.pack(f"<{len(payload)}I", *payload)
                require(payload[:3] == (1, 0x09001000, 16 + channels) and
                        struct.unpack_from("<IHBBHHHH", encoded, 12) == (48000, bits, 1, 1, bits, bits - 1, 1, channels)
                        and encoded[28:] == bytes(range(1, channels + 1)).ljust(4, b"\0"),
                        "PCM payload size, channel count, interleaving or alignment")
            if command >= 5:
                require(params[0x08001005][0] == (1, device if command % 2 else stream), "Subgraph order")
            reply = struct.pack("<8I", 0x2060, 0x203, destination, port, token, 0x02001005, opcode, 0)
            require(accepted(reply, len(reply), data, size), "Valid AR reply rejected")
            for offset in range(len(reply)):
                invalid = bytearray(reply)
                invalid[offset] ^= 1
                require(not accepted(bytes(invalid), len(reply), data, size), "Invalid AR reply accepted")
                negatives += 1
            for limit in range(size):
                ct.memset(output, 0xCD, len(output))
                require(not build(route, command, port, token, output, limit) and
                        output.raw[limit:] == b"\xcd" * (len(output) - limit), "AR buffer overrun")
                negatives += 1
            number += 1
        expected = [(0x01001003, stream), (0x01001003, device),
                    (0x01001004, stream), (0x01001004, device)]
        for stage in range(5):
            for step in range(stage + 1):
                size = cleanup(route, stage, step, 0x9100, step + 1, output, 512)
                if step == stage:
                    require(size == 0, "Too many rollback commands")
                    continue
                command = output.raw[:size]
                expected_opcode, subgraph = expected[4 - stage + step]
                require(struct.unpack_from("<I", command, 20)[0] == expected_opcode and
                        parameters(command)[0x08001005][0] == (1, subgraph), "Wrong graph cleanup order")
                cleanups += 1
        for invalid in (-1, 5, 255):
            require(not cleanup(route, invalid, 0, 1, 1, output, 512), "Invalid graph state")
    for route in (4, 5, 7, -1):
        for command in range(9):
            require(not build(route, command, 1, 1, output, 512), "Unsupported route")
        require(not cleanup(route, 4, 0, 1, 1, output, 512), "Unsupported cleanup route")
    print(f"PASS {number} AudioReach packets, {cleanups} staged cleanup packets, "
          f"{negatives} corrupt replies / short buffers")


def audio_ring(library):
    pointer = ct.POINTER(AudioRing)
    word = ct.c_uint32
    mapping = bind(library, "AudioRingMap", word, pointer, ct.c_int, word, word, ct.c_uint64, word,
                   ct.c_void_p, word)
    submit = bind(library, "AudioRingSubmit", word, pointer, ct.c_int, word, word, ct.c_void_p, word)
    unmap = bind(library, "AudioRingUnmap", word, pointer, ct.c_int, word, ct.c_void_p, word)
    complete = bind(library, "AudioRingReply", ct.c_int, pointer, ct.c_void_p, word, ct.c_void_p)
    output, result = ct.create_string_buffer(512), (word * 2)()
    base, port, handle = 0x1FF000000, 0x9008, 0xACED
    rejected = 0

    def response(source, token, opcode, *params):
        count = len(params) + 6
        return struct.pack(f"<{count}I", (count * 4) << 8 | 0x60, 0x203, source, port, token, opcode, *params)

    def reject(data):
        nonlocal rejected
        before = bytes(ring), bytes(result)
        require(not complete(ring, data, len(data), result) and before == (bytes(ring), bytes(result)),
                "Malformed or stale buffer reply changed state")
        rejected += 1

    for route, period in ((0, 7680), (1, 1920), (2, 960), (3, 960), (6, 1920)):
        ring = AudioRing()
        size = (period * 8 + 4095) & ~4095
        for address, extent in ((base + 1, size), (0, size), (2**64 - 4096, size), (2**36 - 4096, size),
                                (base, size - 1), (base, size + 4096)):
            require(not mapping(ring, route, port, 1, address, extent, output, 512), "Invalid map extent")
        for invalid in (4, 5, 7):
            require(not mapping(ring, invalid, port, 1, base, size, output, 512), "Unsupported ring route")
        require(not mapping(ring, route, port, 1, base, size, output, 12) and not ring.stage, "Short map")
        length = mapping(ring, route, port, 1, base, size, output, 512)
        require(length == 44 and ring.stage == 1 and ring.period == period and
                struct.unpack_from("<IHHIQI", output, 20) == (0x0100100C, 3, 1, 0, base, size), "Invalid map packet")
        require(not submit(ring, 4, 0, 2, output, 512) and
                not mapping(ring, route, port, 2, base, size, output, 512), "Premature submit or remap")
        reject(response(1, 1, 0x02001005, 0x0100100C, 0))
        reject(response(1, 1, 0x02001001, 0))
        reject(response(1, 2, 0x02001001, handle))
        ack = response(1, 1, 0x02001001, handle)
        require(complete(ring, ack, len(ack), result) and ring.stage == 2 and ring.handle == handle, "Map failed")
        reject(ack)
        playback = route < 2
        source = 0x6011 if playback else 0x6204
        require(not submit(ring, 3, 0, 2, output, 512) and not submit(ring, 4, 8, 2, output, 512)
                and not submit(ring, 4, 0, 2, output, 8) and ring.token == 1, "Invalid submission")
        for slot in range(8):
            token = slot + 2
            length = submit(ring, 4, slot, token, output, 512)
            require(length == (68 if playback else 56) and ring.pending[slot] == token and
                    struct.unpack_from("<IIIQII", output, 12) ==
                    (source, token, 0x0400100A if playback else 0x0400100B, base + slot * period, handle, period),
                    "Wrong DMA direction or extent")
            require(not submit(ring, 4, slot, token + 1, output, 512), "Overwriting busy slot")
        require(not unmap(ring, 0, 10, output, 512), "Unmapping while busy")
        for slot in reversed(range(8)):
            address = base + slot * period
            low, high = address & 0xFFFFFFFF, address >> 32
            token = slot + 2
            count = period if playback or slot else 192
            if playback:
                data = response(source, token, 0x05001004, low, high, handle, 0, 0, 0, 0, 0)
                reject(response(source, token, 0x05001004, low, high, handle, 0))
                reject(response(source, token, 0x05001004, low, high, handle, 1, 0, 0, 0, 0))
            else:
                tail = (0xFEDCBA98, 0, 0x80000000 if slot else 0, 1, 0, 0, 0, 0, 0)
                data = response(source, token, 0x05001005, 0, low, high, handle, count, *tail)
                reject(response(source, token, 0x05001005, 0, low, high, handle, count, 0, 0, 1, *tail[3:]))
                for invalid in (0, period - 1, period + 4):
                    reject(response(source, token, 0x05001005, 0, low, high, handle, invalid, *tail))
            for offset in [*range(40), *range(40 if playback else 60, len(data))]:
                bad = bytearray(data)
                bad[offset] ^= 1
                reject(bytes(bad))
            reject(data[:-1])
            require(complete(ring, data, len(data), result) and list(result) == [slot, count] and
                    not ring.pending[slot], "Invalid DMA completion")
            reject(data)
        require(not submit(ring, 4, 1, 9, output, 512) and not unmap(ring, 1, 10, output, 512),
                "Reused token or early unmap")
        require(unmap(ring, 0, 10, output, 512) == 28 and ring.stage == 3 and
                struct.unpack_from("<II", output, 20) == (0x0100100D, handle), "Unmap packet")
        reject(response(1, 10, 0x02001005, 0x0100100D, 1))
        reject(response(1, 10, 0x02001005, 0x0100100C, 0))
        ack = response(1, 10, 0x02001005, 0x0100100D, 0)
        require(complete(ring, ack, len(ack), result) and not ring.stage and not ring.handle and
                not mapping(ring, route, port, 10, base, size, output, 512), "Incorrect unmap completion")
        reject(ack)
    print(f"PASS 5 simulated AudioReach rings, 40 reversed completions, {rejected} rejected replies")


def raw_group(samples):
    return bytes([value >> 2 for value in samples] + [
        sum((value & 3) << (2 * index) for index, value in enumerate(samples))])


def camera_profiles(library, tables):
    lookup = bind(library, "CameraPlan", ct.POINTER(CameraPlan), ct.c_int, ct.c_uint8, ct.c_uint16,
                  ct.c_uint32, ct.c_uint32, ct.c_uint32)
    control = bind(library, "CameraControls", ct.c_int, ct.POINTER(CameraPlan), ct.c_uint32,
                   ct.c_uint32, ct.c_uint32, ct.POINTER(Transfer), ct.c_size_t)
    rails = bind(library, "CameraSupplyMatch", ct.c_int, ct.c_int, ct.POINTER(ct.c_uint32), ct.c_size_t)
    supply = (ct.c_uint32 * 7)(1056000, 1200000, 2800000, 1800000, 1800000, 2800000, 2800000)
    require(not rails(2, supply, 7) and not rails(0, supply, 6) and not rails(1, None, 7), "Invalid LDO array")
    require(rails(0, supply, 7) and rails(1, supply, 7), "Missing camera rail")
    for index in range(7):
        original = supply[index]
        supply[index] = 1050000 if not index else 0
        require(bool(rails(0, supply, 7)) == (index not in (0, 2, 3)) and
                bool(rails(1, supply, 7)) == (index not in (1, 4, 5)), "Camera supply isolation")
        supply[index] = original
    for sensor, bus, chip, phy, mclk, reset, link, name, modes in (
        (0, 2, 0x38E1, 1, 0, 14, 857600000, "s5kjn1", ((4080, 3060), (4080, 2296), (3840, 2160))),
        (1, 1, 0x5632, 4, 4, 3, 842400000, "ov32d40", ((3264, 2448), (3264, 1836))),
    ):
        for width, height in modes:
            arguments = [bus, 0x10, chip, 19200000, width, height]
            plan = lookup(*arguments).contents
            require((plan.sensor, plan.bus, plan.address, plan.phy, plan.mclk, plan.reset, plan.link,
                     plan.clock, plan.width, plan.height) ==
                    (sensor, bus, 0x10, phy, mclk, reset, link, 19200000, width, height), "Mode wiring")
            for index, invalid in enumerate((3 - bus, 0x20, chip ^ 1, 24000000, width * 2, height * 2)):
                bad = arguments.copy()
                bad[index] = invalid
                require(not lookup(*bad), "Mismatched sensor plan accepted")
            for sequence, suffix in zip(plan.sequences, ("prepare", "init", f"{width}x{height}",
                                                        "streamon", "streamoff"), strict=True):
                actual = [[bits, address, value, minimum, maximum] for address, value, bits, minimum, maximum
                          in sequence.data[:sequence.count]]
                require(actual == tables[f"{name}_{suffix}"], "CCI order / timing / data mismatch")
            delays = [(first, last) for _, _, _, first, last in tables[name + "_prepare"] if first]
            require(delays == ([(500, 1000)] if sensor else [(5000, 6000), (10000, 11000)]),
                    "Camera preparation delay")
            frame = 2820 if sensor else 2274 if width == 3840 else 3164
            limits = [frame, 4, 12, 1024, 288, 15872, 7936] if sensor else [frame, 6, 12, 1024, 32, 2048, 1024]
            require(list(plan.limits) == limits, "Timing or gain bounds")
            registers = (0x380E, 0x3500, 0x3508) if sensor else (0x0340, 0x0202, 0x0204)
            commands = (Transfer * 3)()
            for values in ((frame, limits[1], limits[4]), (frame, 1024, limits[6]), (65535, 65523, limits[5])):
                require(control(ct.byref(plan), *values, commands, 3), "Valid camera controls rejected")
                for index, packet in enumerate(commands):
                    count = 3 if sensor and index == 1 else 2
                    expected = registers[index].to_bytes(2, "big") + values[index].to_bytes(count, "big")
                    require(packet.length == len(expected) and bytes(packet.data[:packet.length]) == expected,
                            "CCI control encoding")
            copy = CameraPlan.from_buffer_copy(plan)
            before = bytes(commands)
            require(not control(ct.byref(copy), *values, commands, 3) and
                    not control(ct.byref(plan), *values, commands, 2), "Untrusted control plan")
            for invalid in ((frame - 1, 1024, limits[6]), (65536, 1024, limits[6]),
                            (frame, limits[1] - 1, limits[6]), (frame, frame - 11, limits[6]),
                            (frame, 1024, limits[4] - 1), (frame, 1024, limits[5] + 1)):
                require(not control(ct.byref(plan), *invalid, commands, 3), "Unsafe controls accepted")
            require(bytes(commands) == before, "Outputs changed on control failure")
    print("PASS 5 complete table selections, 30 invalid clock / sensor / mode combinations rejected")
    print("PASS 7 PM8010N rails, 15 exposure / gain / frame tuples, 40 invalid control cases")


def mixed_raw(sensor, width, height):
    pixels = [[(row * 203 + col * 109 + row * col * 37) % 1024 for col in range(8)] for row in range(4)]
    rows = b"".join((raw_group(row[:4]) + raw_group(row[4:])) * (width // 8) + bytes(13) for row in pixels)
    rgb = []
    for row in (0, 2):
        line = []
        for col in range(0, 8, 2):
            group = pixels[row][col:col + 2] + pixels[row + 1][col:col + 2]
            if sensor == 0:
                green1, red, blue, green2 = group
            else:
                blue, green1, green2, red = group
            line.append((red, green1 + green2, blue))
        rgb.append(line)
    luma = b"".join(bytes(16 + min(219, (66 * red + 129 * ((green + 1) // 2) + 25 * blue + 512) // 1024)
                          for red, green, blue in line) * (width // 8) for line in rgb)
    chroma = bytearray()
    for start in (0, 2):
        red, green, blue = map(sum, zip(*(line[col] for line in rgb for col in (start, start + 1))))
        chroma.extend((128 + int((112 * blue - 38 * red - 37 * green) / 4096),
                       128 + int((112 * red - 47 * green - 18 * blue) / 4096)))
    return (rows * (height // 4))[:-13], luma * (height // 4) + bytes(chroma) * (width * height // 32)


def preview(library):
    convert = bind(library, "Preview", ct.c_int, ct.c_int, ct.c_uint32, ct.c_uint32, ct.c_void_p,
                   ct.c_size_t, ct.c_size_t, ct.c_void_p, ct.c_size_t)
    for sensor, width, height in ((0, 4080, 3060), (0, 4080, 2296), (0, 3840, 2160),
                                  (1, 3264, 2448), (1, 3264, 1836)):
        row_bytes = width // 4 * 5
        stride = row_bytes + 13
        area = width * height // 4
        size = area * 3 // 2
        out = ct.create_string_buffer(size + 16)
        for red, green, blue, luma, chroma in (
            (1023, 0, 0, 82, (91, 239)), (0, 0, 1023, 41, (239, 111)),
            (1023, 1023, 1023, 235, (128, 128)), (0, 0, 0, 16, (128, 128)),
            (3, 3, 3, 17, (128, 128)),
        ):
            pair = ((green, red), (blue, green)) if sensor == 0 else ((blue, green), (green, red))
            rows = b"".join(raw_group(values * 2) * (width // 4) + b"\xff" * 13 for values in pair)
            raw = (rows * (height // 2))[:-13]
            require(convert(sensor, width, height, raw, len(raw), stride, out, size), "RAW10 rejected")
            require(out.raw == bytes([luma]) * area + bytes(chroma) * (area // 4) + bytes(16),
                    f"NV12 mismatch {width}x{height} {red}/{green}/{blue}")
        raw, expected = mixed_raw(sensor, width, height)
        require(convert(sensor, width, height, raw, len(raw), stride, out, size) and
                out.raw == expected + bytes(16), "Bayer position, packing or chroma averaging")
        for raw_size, pitch, capacity in ((len(raw) - 1, stride, size), (len(raw), stride, size - 1),
                                          (len(raw), row_bytes - 1, size), (len(raw), 2**64 - 1, size)):
            require(not convert(sensor, width, height, raw, raw_size, pitch, out, capacity), "Unsafe size")
        require(not convert(sensor, width, height, raw, len(raw), stride, raw, size), "Overlapping buffers")
        require(not convert(1 - sensor, width, height, raw, len(raw), stride, out, size), "Wrong mode")
    print("PASS 30 full-size synthetic RAW10 -> NV12 frames, 5 modes, mixed GRBG/BGGR, padding and bounds")


if __name__ == "__main__":
    directory = Path(sys.argv[1])
    library = ct.CDLL(str((directory / "media-test.dll").resolve()))
    board = json.loads((directory / "board.json").read_text(encoding="utf-8"))
    identities(library, board)
    audio(library, board)
    audio_ring(library)
    camera_profiles(library, json.loads((directory / "sensor-tables.json").read_text(encoding="utf-8")))
    preview(library)
