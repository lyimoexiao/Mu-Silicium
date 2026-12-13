import hashlib
import json
import re
import struct
import subprocess
import sys
import xml.etree.ElementTree as xml
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
MAINLINE = ROOT / "muyu-mainline-ref"
STOCK = ROOT / "Resources/DTBs/muyu.dts"
ACF_HASH = "3a30a3037bdc0ee0121bd8b1dc2af7fa3233f0df797a871c72e5b16b7ea63aa1"
ACDB_HASH = "2bcae6eeab2edb2b59f641ec4bfe7409cb33ad63ffb57b27e3da121c657fb2cf"
SENSOR_HASH = "5cfbf9d74c96fbf92a9e9ab64ac5cad89303960ccb90aa0890b31a4cdb95b11a"
AW_PATCH_HASH = "ec2951f8b8a183f336c36cc1d2a71a07959d6a13868a0d8af52a91fda802795a"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def odm(path, operation="--cat"):
    return subprocess.check_output([ROOT / "tools/erofs/bin/dump.erofs.exe", operation,
                                    "--path=" + path, ROOT / "muyu-firmware/odm_a.img"])


def crc8(data):
    result = 0
    for byte in data:
        result ^= byte
        for _ in range(8):
            result = (result >> 1) ^ (0x8C if result & 1 else 0)
    return result


def parse_acf(data):
    require(len(data) == 5328 and data[:9] == b"\x08\xf9\x15\x0aA2113", "Unexpected ACF header")
    require(struct.unpack_from("<4I", data, 52) == (1024, 16, 80, 1), "Unexpected ACF table")
    channels = [{} for _ in range(4)]
    offset = 1104
    for index in range(16):
        record = struct.unpack_from("<I16s4H4I", data, 80 + 64 * index)
        device, name, channel, bus, addr, profile, kind, size, start, check = record
        require(device == 2 and name.rstrip(b"\0") == b"aw88261" and channel < 4 and
                bus == addr == 0xFFFF, "ACF device mismatch")
        require(start == offset and size in (180, 292) and start + size <= len(data), "ACF bounds")
        offset += size
        payload = data[start:offset]
        require(crc8(payload) == check and sum(payload[4:]) == struct.unpack_from("<I", payload)[0],
                "ACF payload checksum")
        if kind == 4:
            require(size == 292 and profile in (0, 6, 10) and payload[24:32] == b"AW88261\0"
                    and struct.unpack_from("<4I", payload, 4) == (0x1000000, 0, 1, size - 60)
                    and struct.unpack_from("<II", payload, 32) == (2, 2)
                    and struct.unpack_from("<I", payload, 60)[0] * 4 == size - 64, "ACF register table")
            key = f"profile-{profile}"
        else:
            require(kind == 10 and profile == 0 and size == 180 and payload[8:16] == b"AW88261\0",
                    "ACF monitor descriptor")
            key = "monitor"
        require(key not in channels[channel], "Duplicate ACF entry")
        channels[channel][key] = dict(offset=start, size=size, crc8=check)
    require(offset == len(data) and all(len(channel) == 4 for channel in channels), "Incomplete ACF")
    require(sha(data) == ACF_HASH, "Unreviewed amplifier firmware")
    return channels


def words(data, offset, count=1):
    return struct.unpack_from(f"<{count}I", data, offset)


def acdb_endpoints(data):
    require(sha(data) == ACDB_HASH and data[:4] == b"ACDB" and words(data, 8)[0] == len(data) - 12,
            "Unreviewed Forte ACDB")
    offset, tables = 12, {}
    while offset < len(data):
        tag, size = struct.unpack_from("<4sI", data, offset)
        offset += 8
        require(tag not in tables and size <= len(data) - offset, "ACDB chunk")
        tables[tag] = data[offset:offset + size]
        offset += size

    def rows(tag):
        table = tables[tag]
        require(words(table, 0)[0] * 12 == len(table) - 4, f"Invalid {tag} length")
        return struct.iter_unpack("<III", table[4:])

    def pool(offset):
        length, = words(tables[b"POOL"], offset)
        require(offset + 4 + length <= len(tables[b"POOL"]), "ACDB pool bounds")
        if length % 4:
            return {"bytes": tables[b"POOL"][offset + 4:offset + 4 + length].hex()}
        return words(tables[b"POOL"], offset + 4, length // 4)

    modules = {(subgraph, tag): words(tables[b"TMDE"], offset, 3)
               for subgraph, tag, offset in rows(b"TMLU")}
    targets = {0x0700100E: "tdm_out", 0x07001023: "codec_out", 0x07001024: "codec_in"}
    endpoints = {}
    for subgraph, tag, offset in rows(b"MTKT"):
        if tag not in (0xC0000004, 0xC0000005):
            continue
        count, module, instance = modules[subgraph, tag]
        if count != 1 or module not in targets:
            continue
        key_count, row_count = words(tables[b"MTLU"], offset, 2)
        if key_count != 1:
            continue
        variants = {}
        for index in range(row_count):
            channels, definition, location = words(tables[b"MTLU"], offset + 8 + index * 12, 3)
            params, param_iid, param = words(tables[b"MTDE"], definition, 3)
            if param not in (0x0800101B, 0x08001063):
                continue
            values, address = words(tables[b"MTDO"], location, 2)
            require(params == values == 1 and param_iid == instance, "ACDB endpoint lookup mismatch")
            variants[channels] = pool(address)
        if variants:
            endpoints[instance] = dict(kind=targets[module], module=module, subgraph=subgraph,
                                       variants=variants, defaults={})
    offset = 4
    for _ in range(words(tables[b"CSLU"], 0)[0]):
        subgraph, count = words(tables[b"CSLU"], offset, 2)
        offset += 8
        for _ in range(count):
            key, row = words(tables[b"CSLU"], offset, 2)
            offset += 8
            if key != 0:
                continue
            keys, rows_count, defs, offsets = words(tables[b"CDLU"], row, 4)
            require((keys, rows_count) == (0, 1), "ACDB default calibration lookup")
            num, = words(tables[b"CDDE"], defs)
            require(num == words(tables[b"CDDO"], offsets)[0], "ACDB default count")
            for index in range(num):
                instance, param = words(tables[b"CDDE"], defs + 4 + index * 8, 2)
                if instance in endpoints and endpoints[instance]["subgraph"] == subgraph:
                    address, = words(tables[b"CDDO"], offsets + 4 + index * 4)
                    endpoints[instance]["defaults"][hex(param)] = pool(address)
    speaker = endpoints[0x4433]
    require(speaker["variants"][4] == (3, 0, 65537, 15, 32 << 16 | 4, 0, 1)
            and speaker["defaults"]["0x800106a"] == (2,)
            and speaker["defaults"]["0x8001017"] == (48000, 4 << 16 | 32, 1)
            and speaker["defaults"]["0x800113c"] == (0, 0, 4, 0), "Unexpected VA TDM")
    require(endpoints[0x43B2]["variants"][2] == (1, 1, 3) and
            endpoints[0x43AD]["variants"][1] == (1, 4, 4) and
            endpoints[0x459B]["variants"][2] == (1, 4, 3) and
            endpoints[0x459B]["variants"][1] == (1, 4, 1), "Unexpected RX0 / TX3")
    for instance in (0x43AD, 0x459B):
        require(endpoints[instance]["defaults"]["0x8001017"] == (48000, 1 << 16 | 16, 1) and
                endpoints[instance]["defaults"]["0x8001176"] == (0,), "Unexpected capture endpoint")
    return endpoints


def mixer_routes():
    directory = "/etc/audio/sku_cliffs/"
    pal = xml.fromstring(odm(directory + "resourcemanager_cliffs_mtp.xml"))
    backend = xml.fromstring(odm("/etc/backend_conf.xml"))
    mixer = xml.fromstring(odm(directory + "mixer_paths_overlay_static.xml"))
    dynamic = xml.fromstring(odm(directory + "mixer_paths_overlay_dynamic.xml"))
    ucm = (MAINLINE / "device/audio/ucm2/Xiaomi-muyu/HiFi.conf").read_text(encoding="utf-8")
    mic = ucm.split('SectionDevice."Mic"', 1)[1].split("DisableSequence", 1)[0]
    for control in ("MultiMedia3 Mixer TX_CODEC_DMA_TX_3", "TX_AIF1_CAP Mixer DEC0",
                    "TX_AIF1_CAP Mixer DEC1", "ADC1_MIXER Switch", "ADC2_MIXER Switch"):
        require(f"name='{control}' 1" in mic, "Unverified UCM capture path")
    for index in (0, 1):
        require(f"name='TX SMIC MUX{index}' SWR_MIC{index}" in mic, "Unverified UCM microphone")
    paths = {node.get("name"): node for node in mixer.findall("./path")}

    def controls(name, stack=()):
        require(name not in stack, "Cyclic mixer route")
        result = []
        for item in paths[name]:
            if item.tag == "path":
                result.extend(controls(item.get("name"), stack + (name,)))
            else:
                require(item.tag == "ctl", "Unrecognized mixer control")
                result.append((item.get("name"), item.get("value")))
        return result

    routes = {name: controls(name) for name in
              ("speaker", "headphones", "headset-mic", "main-mic", "handset-dmic-endfire")}
    routes["headphones_dynamic"] = [(item.get("name"), item.get("value"))
                                    for item in dynamic.findall("./path[@name='headphones']/ctl")]
    for channel in range(4):
        require((f"aw_dev_{channel}_prof", "Music") in routes["speaker"], "Unexpected AW profile")
    require(all((control, "1") in routes["headphones"] for control in
                ("HPHL_RDAC Switch", "HPHR_RDAC Switch")) and
            ("ADC3 ChMap", "SWRM_TX3_CH1") in routes["main-mic"] and
            ("ADC1 ChMap", "SWRM_TX2_CH1") in routes["handset-dmic-endfire"] and
            ("ADC2 ChMap", "SWRM_TX2_CH2") in routes["headset-mic"] and
            ("MBHC ChMap", "SWRM_TX1_CH3") in routes["headset-mic"] and
            ("TX SMIC MUX5", "SWR_MIC8") in routes["main-mic"] and
            ("ADC3 MUX", "CH3_AMIC3") in routes["main-mic"] and
            ("ADC1 MUX", "CH1_AMIC1") in routes["handset-dmic-endfire"] and
            ("TX SMIC MUX2", "SWR_MIC4") in routes["handset-dmic-endfire"] and
            ("TX SMIC MUX0", "SWR_MIC5") in routes["headset-mic"] and
            ("ADC2 MUX", "CH2_AMIC2") in routes["headset-mic"], "Unexpected microphone route")
    devices = {}
    for entry in pal.find("device_profile"):
        name = entry.findtext("id", "").removeprefix("PAL_DEVICE_")
        if name not in ("OUT_SPEAKER", "OUT_WIRED_HEADPHONE", "OUT_WIRED_HEADSET", "IN_HANDSET_MIC",
                        "IN_WIRED_HEADSET", "IN_USB_HEADSET", "OUT_USB_HEADSET"):
            continue
        path = entry.findtext("back_end_name")
        devices[name] = dict(backend=path, mixer=entry.findtext("snd_device_name"),
                             channels=entry.findtext("channels"), bits=entry.findtext("bit_width"),
                             formats=[node.attrib for node in backend if node.get("name") == path])
    for name, route, channels, bits in (
        ("OUT_SPEAKER", "TDM-LPAIF_VA-RX-PRIMARY", "4", "32"),
        ("OUT_WIRED_HEADPHONE", "CODEC_DMA-LPAIF_RXTX-RX-0", "2", "16"),
        ("IN_WIRED_HEADSET", "CODEC_DMA-LPAIF_RXTX-TX-3", "1", "16"),
    ):
        require(devices[name]["backend"] == route and any(
            (fmt["rate"], fmt["ch"], fmt["bits"]) == ("48000", channels, bits)
            for fmt in devices[name]["formats"]), f"Unexpected {name} format")
    return dict(routes=routes, devices=devices)


def block(text, node):
    match = re.search(rf"(?m)^([ \t]*){re.escape(node)}\s*\{{\s*$", text)
    require(match, f"Missing node {node}")
    return text[match.end():].split("\n" + match[1] + "};", 1)[0]


def cells(text, key):
    match = re.search(rf"(?m)^\s*{re.escape(key)}\s*=\s*<([^>]+)>;", text)
    require(match, f"Missing property {key}")
    return [int(cell, 0) for cell in match[1].split() if cell[0].isdigit()]


def wcd(tree, linux):
    codec = block(tree, "wcd939x-codec")
    ref = block(linux, "wcd939x: audio-codec")
    reset = block(tree, "msm_cdc_pinctrl@32")
    active = block(tree, "wcd_reset_active")
    usb = block(block(tree, "i2c@a80000"), "wcd939x_i2c@e")
    ldo = block(tree, "regulator-pmxr2230-l7")
    bob = block(tree, "regulator-pmxr2230-bob1")
    require(cells(usb, "reg") == [14] and cells(usb, "reset-gpios")[1] == 119 and
            "qcom,wcd9395-usbss" in linux and "qcom,wcd9395-codec" in ref and
            cells(codec, "qcom,wcd-rst-gpio-node") == cells(reset, "phandle") and
            cells(reset, "pinctrl-0") == cells(active, "phandle") and "qcom,lpi-gpios;" in reset and
            'pins = "gpio12";' in active and "reset-gpios = <&lpass_tlmm 12 GPIO_ACTIVE_LOW>" in ref,
            "WCD reset or Type-C mux mismatch")
    require(cells(usb, "vdd-usb-cp-supply") == cells(ldo, "phandle") and
            cells(ldo, "qcom,init-voltage") == cells(block(linux, "vreg_l7b: ldo7"),
                                                      "regulator-min-microvolt") == [1800000] and
            cells(codec, "cdc-vdd-mic-bias-supply") == cells(bob, "phandle") and
            'qcom,init-voltage = "", "2K";' in bob and
            cells(block(linux, "vreg_bob: bob"), "regulator-min-microvolt") ==
            [int.from_bytes(b"\x002K\x00", "big")] and "vdd-mic-bias-supply = <&vreg_bob>" in ref,
            "WCD regulator wiring")
    for supply in ("rx", "tx", "buck", "px"):
        require(cells(codec, f"cdc-vdd-{supply}-supply") == cells(ldo, "phandle") and
                cells(codec, f"qcom,cdc-vdd-{supply}-voltage") == [1800000, 1800000], "WCD LDO voltage")
    for bias in range(1, 5):
        require(cells(codec, f"qcom,cdc-micbias{bias}-mv") == [2750] and
                cells(ref, f"qcom,micbias{bias}-microvolt") == [2750000], "WCD microphone bias")
    result = dict(reset_lpass=12, usbss_reset=119, usbss_i2c0=14, bias_uv=2750000,
                  ldob7_uv=1800000, bobb1_uv=3296000)
    for direction, controller, slave_id, ports in (("rx", "rx_swr_master", 4, [1, 2, 3, 4, 5, 9]),
                                                   ("tx", "va_swr_master", 3, [1, 1, 2, 3])):
        master = block(tree, controller)
        slave = block(master, f"wcd939x-{direction}-slave")
        device = block(linux, f"wcd_{direction}: codec@0,{slave_id}")
        identity = cells(slave, "reg")
        require(cells(codec, f"qcom,{direction}-slave") == cells(slave, "phandle") and
                identity == [14, 0x1170220 + slave_id] and cells(device, "reg") == [0, slave_id] and
                cells(device, f"qcom,{direction}-port-mapping") == ports, "WCD SoundWire identity")
        mapping = cells(master, "qcom,swr-port-mapping")
        channels = cells(codec, f"qcom,{direction}_swr_ch_map")
        require(len(mapping) % 3 == len(channels) % 5 == 0, "Invalid SoundWire port table")
        physical = {tag: (port, mask) for port, tag, mask in zip(*[iter(mapping)] * 3)}
        require(len(physical) == len(mapping) // 3, "Duplicate SoundWire master tag")
        rows = []
        for port, tag, mask, reserved, destination in zip(*[iter(channels)] * 5):
            master_port, master_mask = physical[destination]
            require(not reserved and all(0 < value <= 255 for value in (tag, mask, master_port,
                                                                        master_mask, destination)),
                    "Malformed SoundWire channel")
            rows.append([port, tag, mask, destination, master_port, master_mask])
        require(len({row[1] for row in rows}) == len(rows), "Duplicate SoundWire slave tag")
        result[direction] = dict(id_cells=identity, linux_ports=ports, channels=rows)
    return result


def amplifier_timing():
    patch = next((MAINLINE / "kernel/patches").glob("0006-ASoC-codecs-aw88261-*.patch")).read_bytes()
    require(sha(patch) == AW_PATCH_HASH, "Unreviewed AW88261 timing patch")
    amplifier = patch.decode().split("diff --git a/sound/soc/codecs/aw88261.h", 1)[0]
    waits = re.findall(r"usleep_range\((\d+), (\d+)\)", amplifier)
    delay = re.search(r"msecs_to_jiffies\((\d+)\)", amplifier)
    require(waits == [("1000", "2000"), ("2000", "3000")] and delay[1] == "10", "AW88261 timing")
    return dict(reset_hold_us=[1000, 2000], release_wait_us=[2000, 3000], post_pcm_start_ms=10)


def camera_rails(tree, linux, android, ref, rear):
    regulators = block(linux, "regulators-4")
    require('qcom,pmic-id = "n"' in regulators and "qcom,pm8010-rpmh-regulators" in regulators,
            "Unexpected camera regulator bank")
    names = re.findall(r'"([^"]+)"', re.search(r'regulator-names = ([^;]+);', android)[1])
    lower, upper = (cells(android, "rgltr-" + bound + "-voltage") for bound in ("min", "max"))
    require(len(names) == len(lower) == len(upper), "Camera supply list")
    supplies = [("cam_vio", "vddio", 4 if rear else 5), ("cam_vdig", "vddd" if rear else "dvdd", 1 if rear else 2),
                ("cam_vana", "vdda" if rear else "avdd", 3 if rear else 6)]
    if rear:
        supplies.append(("cam_vaf", "vdd", 7))
    rails = {}
    for key, label, ldo in supplies:
        index = names.index(key)
        provider = block(tree, f"regulator-pm8010n-l{ldo}")
        consumer = block(linux, "gt9764: camera-lens@c") if key == "cam_vaf" else ref
        var = re.search(rf"\b{label}-supply = <&(\w+)>;", consumer)[1]
        regulator = block(regulators, f"{var}: ldo{ldo}")
        nominal = lower[index]
        target = (nominal + 7999) // 8000 * 8000 if ldo == 1 else nominal
        require(cells(provider, "phandle") == cells(android, key + "-supply") and
                nominal == upper[index] and
                cells(provider, "regulator-min-microvolt") == cells(provider, "regulator-max-microvolt") ==
                cells(provider, "qcom,init-voltage") == [nominal] and
                cells(regulator, "regulator-min-microvolt") == cells(regulator, "regulator-max-microvolt") ==
                [target], f"Camera rail mismatch on {key}")
        rails[key] = dict(ldo=ldo, nominal_uv=nominal, linux_uv=target, supply=var)
    return rails


def camera_resources(tree, linux):
    iommu = cells(block(tree, "msm_cam_smmu_ife"), "iommus")
    require(iommu[1:] == cells(block(linux, "&camss"), "iommus") == [0x800, 0x20], "IFE SMMU mismatch")
    resources = {"ife_iommu": iommu[1:]}
    for name, address, size, spi in (("cci0", 0xAC15000, 0x1000, 0x1AA),
                                     ("csiphy1", 0xACE6000, 0x2000, 0x1DE),
                                     ("csiphy4", 0xACEC000, 0x2000, 0x7A)):
        node = block(tree, f"qcom,{name}@{address:x}")
        require(cells(node, "reg") == [address, size] and cells(node, "interrupts") == [0, spi, 1]
                and 'status = "ok";' in node, f"Camera MMIO / IRQ mismatch for {name}")
        resources[name] = dict(base=address, length=size, spi=spi, gsi=spi + 32, trigger="rising")
    return resources


def board():
    tree = STOCK.read_text(encoding="utf-8")
    linux = (MAINLINE / "kernel/dts/sm8635-xiaomi-muyu.dts").read_text(encoding="utf-8")
    amps = []
    require(cells(block(linux, "&i2c11"), "clock-frequency") == [400000] and
            cells(block(tree, "i2c@88c000"), "reg") == [0x88c000, 0x4000], "Speaker controller")
    for channel, gpio in enumerate((30, 149, 123, 124)):
        addr = 0x34 + channel
        android = block(block(tree, "i2c@88c000"), f"aw882xx_smartpa@{addr:x}")
        ref = block(block(linux, "&i2c11"), f"spk_{channel + 1}: codec@{addr:x}")
        require(cells(android, "reg") == cells(ref, "reg") == [addr] and
                cells(android, "reset-gpio")[1] == cells(ref, "reset-gpios")[0] == gpio and
                cells(android, "sound-channel") == cells(ref, "awinic,audio-channel") == [channel]
                and "awinic,aw88261" in ref and cells(android, "irq-gpio")[1] == (47, 69, 31, 129)[channel]
                and "dvdd-supply = <&vreg_l11b>" in ref and "awinic,sync-flag" in ref,
                "Amplifier wiring mismatch")
        amps.append(dict(address=addr, channel=channel, reset=gpio, irq=cells(android, "irq-gpio")[1],
                         position=re.search(r'sound-name-prefix = "(\w+)"', ref)[1]))
    cameras = {}
    for number, name, controller, bus, phy, gpio, clock in (
        (0, "s5kjn1", "qcom,cci0@ac15000", "&cci0_i2c1", 1, 14, 0),
        (1, "ov32d40", "i2c@880000", "&i2c8", 4, 3, 4),
    ):
        android = block(block(tree, controller), f"qcom,cam-sensor{number}")
        ref = block(block(linux, bus), "camera@10")
        endpoint = block(linux, f"csiphy{phy}_ep: endpoint")
        require(cells(android, "csiphy-sd-index") == [phy] and f"csiphy{phy}_ep" in ref and
                f"remote-endpoint = <&{name}_ep>" in endpoint and cells(endpoint, "data-lanes") == [0, 1, 2, 3] and
                cells(android, "clock-rates") == [19200000] and f"CAM_CC_MCLK{clock}_CLK" in ref and
                cells(block(linux, bus), "clock-frequency") == [1000000] and
                cells(android, "gpios")[1] == 64 + clock and "GPIO_ACTIVE_LOW" in ref and
                cells(android, "gpios")[4] == cells(ref, "reset-gpios")[0] == gpio and
                name in ref and cells(ref, "reg") == [16] and cells(ref, "data-lanes") == [0, 1, 2, 3],
                f"Camera wiring mismatch for {name}")
        if number == 0:
            require(cells(android, "cci-master") == [1], "Rear CCI master")
        else:
            require(cells(android, "reg") == [0x20] and
                    cells(block(tree, controller), "qcom,clk-freq-out") == [1000000], "Front OEM I2C")
        cameras[name] = dict(bus=bus, reset=gpio, phy=phy, mclk=clock, hz=19200000, address7=16,
                             pins=cells(android, "gpios")[1::3], lanes=cells(ref, "data-lanes"),
                             rails=camera_rails(tree, linux, android, ref, number == 0),
                             link_hz=int(re.search(r"link-frequencies = /bits/ 64 <(\d+)>", ref)[1]))
    return dict(amps=amps, amp_timing=amplifier_timing(), wcd=wcd(tree, linux),
                cameras=cameras, camera_resources=camera_resources(tree, linux))


def sensor_controls(text, sensor, tables):
    prefix = sensor.upper()
    controls = {}
    for field in ("FRAME_LENGTH_MAX", "EXPOSURE_MIN", "EXPOSURE_MAX_MARGIN", "EXPOSURE_DEFAULT",
                  "ANA_GAIN_MIN", "ANA_GAIN_MAX", "ANA_GAIN_DEFAULT", "DATA_LANES", "BITS_PER_SAMPLE", "ID"):
        value = re.search(rf"(?m)^\+#define {prefix}_{field}\s+(0x\w+|\d+)$", text)
        require(value, f"Missing {sensor} definition {field}")
        controls[field] = int(value[1], 0)
    for field in ("FRAME_LENGTH", "EXPO", "GAIN", "CHIP_ID"):
        reg = re.search(rf"(?m)^\+#define {prefix}_REG_{field}\s+CCI_REG(16|24)\((0x\w+)\)$", text)
        require(reg, f"Missing {sensor} register {field}")
        controls[field] = [int(reg[1]), int(reg[2], 0)]
    require(controls["DATA_LANES"] == 4 and controls["BITS_PER_SAMPLE"] == 10 and
            controls["FRAME_LENGTH_MAX"] == 65535 and
            (controls["CHIP_ID"], controls["ID"]) == (([16, 0], 0x38E1) if sensor == "s5kjn1" else
                                                      ([16, 0x300A], 0x5632)), "Unexpected camera format or ID")
    power = text.split(f"static int {sensor}_power_on(", 1)[1].split("\n+}", 1)[0]
    delays = re.findall(r"usleep_range\((\d+), (\d+)\)", power)
    require(delays == [("5000", "6000"), ("10000", "12000"), ("20000", "25000")],
            "Changed camera power sequence")
    controls["power_delays_us"] = [[int(low), int(high)] for low, high in delays]
    modes = re.findall(r"\.frame_length = (\d+),[^{}]*?\.reg_list = \{\s*\+\s*"
                       rf"\.num_of_regs = ARRAY_SIZE\(({sensor}_\d+x\d+)_regs\)", text)
    controls["frames"] = {name: int(count) for count, name in modes}
    require(len(modes) == (3 if sensor == "s5kjn1" else 2), "Missing frame timing")
    for name, frame_length in controls["frames"].items():
        raw = {}
        for bits, address, value, _, _ in tables[name]:
            for offset, byte in enumerate(value.to_bytes(bits // 8, "big")):
                raw[address + offset] = byte
        register = controls["FRAME_LENGTH"][1]
        require(raw[register] * 256 + raw[register + 1] == frame_length, "Inconsistent frame timing")
    return controls


def sensors(hardware):
    patch = next((MAINLINE / "kernel/patches").glob("0008-media-i2c-*.patch")).read_bytes()
    require(sha(patch) == SENSOR_HASH, "Unreviewed sensor patch")
    text = patch.decode()
    tables = {}
    for name, body in re.findall(r"(?ms)^\+static const struct cci_reg_sequence (\w+)_regs\[\] = \{\n(.*?)^\+\};", text):
        entries = []
        for line in body.splitlines():
            entry = re.fullmatch(r"\+\s*\{ CCI_REG(8|16)\((0x\w+)\), (0x\w+) \},\s*", line)
            require(entry, f"Unknown CCI entry in {name}")
            entries.append([int(value, 0) for value in entry.groups()] + [0, 0])
        tables[name] = entries
    expected = {"ov32d40_init": 811, "ov32d40_3264x2448": 54, "ov32d40_3264x1836": 54,
                "ov32d40_streamon": 4, "ov32d40_streamoff": 4, "s5kjn1_init": 37,
                "s5kjn1_4080x3060": 277, "s5kjn1_4080x2296": 277, "s5kjn1_3840x2160": 277}
    require({name: len(values) for name, values in tables.items()} == expected, "Unexpected sensor tables")
    for sensor in ("s5kjn1", "ov32d40"):
        hardware["cameras"][sensor]["controls"] = sensor_controls(text, sensor, tables)
        for action in ("start", "stop"):
            body = text.split(f"static int __{sensor}_{action}_stream(", 1)[1].split("\n+}", 1)[0]
            if action == "start":
                before, body = body.split("ret = cci_multi_reg_write(", 1)
                tables[sensor + "_prepare"] = direct_commands(before)
                body = body.split("ret = __v4l2_ctrl_handler_setup(", 1)[1]
            key = sensor + ("_streamon" if action == "start" else "_streamoff")
            if key in tables:
                require(f"{key}_regs, ARRAY_SIZE({key}_regs)" in body, "Stream array mismatch")
            else:
                tables[key] = direct_commands(body)
    return tables


def direct_commands(body):
    commands = []
    for line in body.splitlines():
        if "cci_write(" in line:
            match = re.search(r"CCI_REG(8|16)\((0x\w+)\), (0x\w+), NULL\);", line)
            require(match, "Unknown direct sensor write")
            commands.append([int(item, 0) for item in match.groups()] + [0, 0])
        if "usleep_range(" in line:
            match = re.search(r"usleep_range\((\d+), (\d+)\);", line)
            require(match and commands and not commands[-1][3], "Unmatched sensor delay")
            commands[-1][3:] = [int(item) for item in match.groups()]
    require(commands, "Missing camera commands")
    return commands


def camera_header(hardware, tables):
    lines = []
    lines.append("static const uint32_t CameraLdo[2][7] = {")
    for sensor in ("s5kjn1", "ov32d40"):
        values = [0] * 7
        for key, supply in hardware["cameras"][sensor]["rails"].items():
            if key != "cam_vaf":
                values[supply["ldo"] - 1] = supply["linux_uv"]
        lines.append("    { " + ", ".join(map(str, values)) + " },")
    lines.append("};")
    for name, entries in tables.items():
        lines.append(f"static const MUYU_CCI_ENTRY {name}[] = {{")
        for width, address, value, minimum, maximum in entries:
            require(width in (8, 16) and value < 1 << width and address <= 65535 and
                    0 <= minimum <= maximum <= 65535, "CCI field overflow")
            lines.append(f"    {{ 0x{address:04X}, 0x{value:04X}, {width}, {minimum}, {maximum} }},")
        lines.append("};")
    lines.append("static const MUYU_CAMERA_PLAN CameraPlans[] = {")
    for name in tables:
        mode = re.fullmatch(r"(s5kjn1|ov32d40)_(\d+)x(\d+)", name)
        if not mode:
            continue
        sensor, width, height = mode.groups()
        model = "MuyuS5kjn1" if sensor == "s5kjn1" else "MuyuOv32d40"
        bus = "MuyuCci0Master1" if sensor == "s5kjn1" else "MuyuI2C8"
        wiring = hardware["cameras"][sensor]
        limits = wiring["controls"]
        lines.append(f"    {{ {{ {model}, {width}, {height} }}, {bus}, {wiring['address7']}, "
                     f"{wiring['phy']}, {wiring['mclk']}, {wiring['reset']}, "
                     f"{wiring['hz']}, {wiring['link_hz']},")
        for array in (sensor + "_prepare", sensor + "_init", name, sensor + "_streamon", sensor + "_streamoff"):
            lines.append(f"        {{ {array}, {len(tables[array])} }},")
        values = [limits["frames"][name]] + [limits[key] for key in
                  ("EXPOSURE_MIN", "EXPOSURE_MAX_MARGIN", "EXPOSURE_DEFAULT",
                   "ANA_GAIN_MIN", "ANA_GAIN_MAX", "ANA_GAIN_DEFAULT")]
        lines.append("        { " + ", ".join(map(str, values)) + " },")
        for key in ("FRAME_LENGTH", "EXPO", "GAIN"):
            bits, address = limits[key]
            lines.append(f"        {{ 0x{address:04X}, {bits} }},")
        lines.append("    },")
    lines.append("};")
    return "\n".join(lines) + "\n"


def header(hardware, firmware, endpoints):
    lines = []
    for direction in ("rx", "tx"):
        slave = hardware["wcd"][direction]
        name = direction.upper()
        lines.append(f"#define MUYU_{name}_ID 0x{slave['id_cells'][1]:08X}U")
        lines.append(f"static const MUYU_SWR_CHANNEL Wcd{name}[] = {{")
        for row in slave["channels"]:
            lines.append("    { " + ", ".join(map(str, row)) + " },")
        lines.append("};")
    for name, instance, channels in (("SPEAKER", 0x4433, 4), ("HEADPHONES", 0x43B2, 2),
                                     ("DEC2", 0x43AD, 1), ("DEC0", 0x459B, 1), ("STEREO", 0x459B, 2)):
        endpoint = endpoints[instance]
        lines.append(f"#define MUYU_{name}_MODULE 0x{endpoint['module']:08X}U")
        values = ", ".join(f"{value}U" for value in endpoint["variants"][channels])
        lines.append(f"#define MUYU_{name}_CONFIG {{ {values} }}")
    lines.append("static const unsigned char Profiles[] = {")
    for start in range(0, len(firmware), 16):
        lines.append("    " + ", ".join(f"0x{byte:02X}" for byte in firmware[start:start + 16]) + ",")
    lines.append("};")
    lines.append("static const MUYU_AMP Amps[] = {")
    for amp, entries in zip(hardware["amps"], hardware["acf"], strict=True):
        music, monitor = entries["profile-0"], entries["monitor"]
        lines.append("    { %d, %d, %d, %d, Profiles + %d, %d, Profiles + %d, %d }," % (
            amp["channel"], amp["address"], amp["reset"], amp["irq"],
            music["offset"] + 64, (music["size"] - 64) // 4, monitor["offset"], monitor["size"]))
    lines.append("};")
    return "\n".join(lines) + "\n"


def prepare(directory):
    hardware = board()
    modules = odm("/lib64/camera", "--ls")
    for suffix in (b"o81_aac_ov32d40_front_i.bin", b"o81_qtech_s5kjn1sq03_wide_i.bin"):
        require(b"com.qti.sensormodule." + suffix in modules, "Missing ODM camera module")
    firmware = odm("/firmware/aw882xx_acf.bin")
    hardware["acf"] = parse_acf(firmware)
    hardware["audio"] = mixer_routes()
    endpoints = acdb_endpoints(odm("/etc/acdbdata/Forte/Forte_acdb_cal.acdb"))
    hardware["endpoints"] = {hex(key): value for key, value in endpoints.items()}
    tables = sensors(hardware)
    hardware["sha256"] = dict(acf=ACF_HASH, acdb=ACDB_HASH, sensor_patch=SENSOR_HASH, amp_patch=AW_PATCH_HASH)
    for filename, payload in (("board.json", hardware), ("sensor-tables.json", tables)):
        (directory / filename).write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
    (directory / "muyu_generated.h").write_text(header(hardware, firmware, endpoints), encoding="ascii")
    (directory / "camera_generated.h").write_text(camera_header(hardware, tables), encoding="ascii")
    print(f"PASS OEM DTS / Linux / ODM, 16 AW88261 records, {len(endpoints)} ACDB endpoints, "
          f"{len(tables)} sensor tables ({sum(map(len, tables.values()))} entries)")


if __name__ == "__main__":
    prepare(Path(sys.argv[1]))
