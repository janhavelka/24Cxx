"""The bench file (H17) and the ranges of numbers from the command line (H05, H11)."""
import json
import math
import re

OPTION_CLASSES = ("setting", "load", "bus", "stored", "address")     # each needs its option, permanent has its own runner

FIELDS = dict(format=str, format_version=int, board=str, label=str, target=str, baud=int, dtr=bool, part=str, part_proof=str,
              probe=dict, supply_mv=int, wiring=str, other_devices=list, allowed_classes=list, off=list, operator=str,
              select=list, fw_version=str, load=dict, scratch=dict, ranges=dict, chip_serial=str)
USB_OTG = ("esp32s2", "esp32s3", "esp32p4")         # chips that can have a console over USB CDC with TinyUSB, only this one needs DTR
MAY_MISS = {"select", "fw_version", "load", "scratch", "ranges", "chip_serial"}

NUMBERS = dict(command_limit_s=(2, 3600, float), soak_seconds=(1, 7 * 86400, float), soak_cycles=(1, 10**9, int), max_writes=(0, 10**6, int))


class BenchError(ValueError):
    """The bench file cannot be used. The text says why."""


def number(option, text):
    """A finite number inside the range of this option, else ValueError."""
    low, high, kind = NUMBERS[option]
    value = kind(text)
    if not math.isfinite(value) or not low <= value <= high:
        raise ValueError(f"{option} must be from {low} to {high}")
    return value


def read_bench(text, needed=(), has_probe=True):
    """The checked content of a bench file. needed: classes the plan uses. has_probe: False if the console has no probe (StatusLED), None if nobody knows yet."""
    def no_double(pairs):
        if len(dict(pairs)) != len(pairs):
            raise BenchError("a field stands there twice")
        return dict(pairs)

    def no_constant(name):
        raise BenchError(f"{name} is not a number")

    try:
        bench = json.loads(text, object_pairs_hook=no_double, parse_constant=no_constant)
    except json.JSONDecodeError as problem:
        raise BenchError(f"not JSON: {problem}") from None

    def need(good, why):
        if not good:
            raise BenchError(why)

    need(isinstance(bench, dict), "not a JSON object")
    need(not set(bench) - set(FIELDS), f"unknown fields {sorted(set(bench) - set(FIELDS))}")
    missing = set(FIELDS) - MAY_MISS - set(bench)
    need(not missing, f"missing fields {sorted(missing)}")
    for name, value in bench.items():
        need(type(value) is FIELDS[name] and value != "", f"{name} must be {FIELDS[name].__name__} and not empty")
    need((bench["format"], bench["format_version"]) == ("hil-bench", 1), "format must be hil-bench, format_version 1")
    need(re.fullmatch("[0-9a-f]{6}", bench["board"]), "board must be 6 hex digits as version shows them, the words on the board belong into label")
    need(bench["part_proof"] in ("register", "person"), "part_proof must be register or person")
    need(has_probe is None or bool(bench["probe"]) == has_probe, "probe must name what the command probe shows, and only if the console has it")
    need(not bench["dtr"] or bench["target"] in USB_OTG, f"dtr may be true only for a console over USB CDC with TinyUSB, so only for {', '.join(USB_OTG)}")

    allowed = bench["allowed_classes"]
    need(len(set(allowed)) == len(allowed) and set(allowed) <= set(OPTION_CLASSES), f"allowed_classes may hold {list(OPTION_CLASSES)}, each once")
    need(set(needed) <= set(allowed), f"the plan needs {sorted(set(needed) - set(allowed))}, allowed_classes does not have it")
    if "load" in allowed:
        load = bench.get("load", {})
        need(bench["off"], "load is allowed, so off must name the commands that switch it off")
        need("text" in load and _positive(load.get("max_on_s")), "load is allowed, so load must have text and max_on_s")
    if "bus" in allowed:
        need(all(isinstance(x, dict) and x.get("general_call_ok") is True for x in bench["other_devices"]),
             "bus is allowed, so every other device needs general_call_ok: true")
    if "scratch" in bench:
        area = bench["scratch"]
        need(set(area) == {"address", "length"} and all(type(x) is int and x >= 0 for x in area.values()), "scratch must have address and length")
    for name, limits in bench.get("ranges", {}).items():
        need(isinstance(limits, list) and len(limits) == 2 and all(type(x) is int for x in limits) and limits[0] <= limits[1],
             f"ranges: {name} must be [lowest, highest] as whole numbers")
    need(all(isinstance(x, str) and x for x in bench["off"] + bench.get("select", [])), "off and select must be lists of commands")
    for device in (bench["probe"], *bench["other_devices"]):            # data sheets write 0x4B, the console shows 0x4b
        if isinstance(device, dict) and re.fullmatch("0[xX][0-9a-fA-F]+", str(device.get("addr"))):
            device["addr"] = device["addr"].lower()
    return bench


def _positive(value):
    return type(value) in (int, float) and math.isfinite(value) and value > 0
