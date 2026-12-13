import argparse
import ctypes as ct
import json
from pathlib import Path
import struct

work = Path(__file__).resolve().parents[3] / "pe-work/pen-next"
panels = {"tm": 1, "csot": 2}
models = {"m80p": 0x4d80, "p81c": 0x5081}
report_format = struct.Struct("<BBHHHhh")


class Sample(ct.Structure):
    _fields_ = [
        ("portrait_x", ct.c_uint16), ("portrait_y", ct.c_uint16),
        ("tilt_x", ct.c_int16), ("tilt_y", ct.c_int16),
        ("marker", ct.c_uint16), ("number", ct.c_uint16), ("dropped", ct.c_uint16),
        ("hover", ct.c_uint8), ("present", ct.c_uint8), ("ring", ct.c_uint8), ("slice", ct.c_uint8),
        ("signal_x", ct.c_int32), ("signal_y", ct.c_int32)
    ]


class Pressure(ct.Structure):
    _fields_ = [("time_us", ct.c_uint64), ("raw", ct.c_uint16)]


class State(ct.Structure):
    _fields_ = [
        ("panel", ct.c_int), ("model", ct.c_int), ("sample", Sample),
        ("frame_us", ct.c_uint64), ("ble_us", ct.c_uint64), ("clock_us", ct.c_uint64),
        ("pending", Pressure * 10), ("current", Pressure), ("head", ct.c_uint), ("count", ct.c_uint),
        ("tip", ct.c_uint8), ("barrel", ct.c_uint8)
    ]


def load():
    decoder = ct.CDLL(str(work / "x64/decoder.dll"))
    state = ct.POINTER(State)
    decoder.MuyuPenInit.argtypes = [state, ct.c_int, ct.c_int]
    decoder.MuyuPenDecode.argtypes = [state, ct.c_char_p, ct.c_uint, ct.POINTER(Sample)]
    decoder.MuyuPenBle.argtypes = [state, ct.c_char_p, ct.c_uint, ct.c_uint64]
    decoder.MuyuPenFrame.argtypes = [*decoder.MuyuPenBle.argtypes, ct.c_int, ct.c_void_p]
    decoder.MuyuPenPoll.argtypes = [state, ct.c_uint64, ct.c_void_p]
    decoder.MuyuPenDisconnect.argtypes = [state, ct.c_void_p]
    return decoder


def replay(panel, model, events):
    decoder = load()
    state = State()
    if decoder.MuyuPenInit(state, panels[panel], models[model]) != 1:
        raise ValueError("Unknown panel or pen")
    for event in events:
        kind = event["type"]
        time_us = event["us"]
        if not isinstance(time_us, int) or not 0 < time_us < 2**64:
            raise ValueError("Invalid monotonic timestamp in microseconds")
        payload = bytes.fromhex(event.get("hex", ""))
        output = ct.create_string_buffer(report_format.size)
        result = {"us": time_us, "type": kind}
        if kind == "ble":
            status = decoder.MuyuPenBle(state, payload, len(payload), time_us)
            if status == 1:
                result["raw"] = int.from_bytes(payload[1:3], "little")
                status = decoder.MuyuPenPoll(state, time_us, output)
        elif kind == "frame":
            sample = Sample()
            if decoder.MuyuPenDecode(state, payload, len(payload), sample) == 1:
                result["panel"] = {name: getattr(sample, name) for name, _ in Sample._fields_}
            status = decoder.MuyuPenFrame(state, payload, len(payload), time_us,
                                          bool(event.get("barrel", False)), output)
        elif kind == "poll":
            status = decoder.MuyuPenPoll(state, time_us, output)
        elif kind == "disconnect":
            status = decoder.MuyuPenDisconnect(state, output)
        else:
            raise ValueError(f"Unknown event {kind}")
        if status == 1:
            result["hid"] = dict(zip(("id", "flags", "x", "y", "pressure", "tilt_x", "tilt_y"),
                                     report_format.unpack(output.raw)))
        elif status < 0:
            result["error"] = status
        yield result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Decode offline muyu THP and BLE records")
    parser.add_argument("panel", choices=panels)
    parser.add_argument("pen", choices=models)
    parser.add_argument("capture", type=Path)
    arguments = parser.parse_args()
    with arguments.capture.open(encoding="utf-8-sig") as stream:
        for record in replay(arguments.panel, arguments.pen, (json.loads(line) for line in stream if line.strip())):
            print(json.dumps(record))
