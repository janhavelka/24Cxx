"""Tests a 24Cxx memory on a board. Usage: python tools/run_24cxx_hil.py --help

The plan `normal` writes only to the first 64 bytes of `scratch` of the bench file and puts them back. `--plan id_page` writes to the
Identification Page of a part that has one. No plan can lock that page, this has its own example and its own script."""
import sys
import zlib

from testkit import BASE, main, row

# Part as `probe` names it: word for `model`, bytes, bytes in a page, pointer bytes, place of the bank bits in the I2C address, bytes in the Identification Page
PARTS = {
    "Zetta ZD24C02B": ("zetta", 256, 8, 1, 0, 0),
    "24C01": ("24c01", 128, 8, 1, 0, 0),
    "24C02": ("24c02", 256, 8, 1, 0, 0),
    "24C04": ("24c04", 512, 16, 1, 0, 0),
    "24C08": ("24c08", 1024, 16, 1, 0, 0),
    "24C16": ("24c16", 2048, 16, 1, 0, 0),
    "24C32": ("24c32", 4096, 32, 2, 0, 0),
    "24C64": ("24c64", 8192, 32, 2, 0, 0),
    "24C128": ("24c128", 16384, 64, 2, 0, 0),
    "24C256": ("24c256", 32768, 64, 2, 0, 0),
    "24C512": ("24c512", 65536, 128, 2, 0, 0),
    "Microchip 24LC1025": ("24lc1025", 131072, 128, 2, 2, 0),
    "ST M24M01": ("m24m01", 131072, 256, 2, 0, 0),
    "Zetta ZD24C32A": ("zd24c32a", 4096, 32, 2, 0, 32),
    "Zetta ZD24C128A": ("zd24c128a", 16384, 64, 2, 0, 64),
    "Zetta ZD24C256A": ("zd24c256a", 32768, 64, 2, 0, 64),
    "Zetta ZD24C512A": ("zd24c512a", 65536, 128, 2, 0, 128),
    "Zetta ZD24C1MA": ("zd24c1ma", 131072, 256, 2, 0, 256),
    "ST M24M01-D": ("m24m01d", 131072, 256, 2, 0, 256),
}
ADDR, DATA, OFFSET, INTEGERS = "<addr:0..524287>", "<data:hex 1..64>", "<offset:0..255>", "u8|bool|u16|u32|u64|i32|i64|u16be|u32be|u64be"
COMMANDS = BASE + [
    row("color", "<on|off>"),
    row("init", cls="setting"), row("bind", cls="setting"), row("end", cls="setting"), row("recover", cls="setting"),
    row("ready", cls="read"), row("forget", "<pointer|chip>", "read"), row("settings"),
    row("model", "<zetta|24c01|24c02|24c04|24c08|24c16|24c32|24c64|24c128|24c256|24c512|24lc1025|m24m01>"),
    row("model", "<zd24c32a|zd24c128a|zd24c256a|zd24c512a|zd24c1ma|m24m01d>"),
    row("layout", "<size:128..524288> <page:1..256> <ptr:1..2> <bits:0..3> <shift:0..2> <ms:1..1000>"),
    row("addr"), row("addr", "<0x50..0x57>"), row("timeout", "<ms:1..1000>"), row("limits", "<tx:2..130> <rx:1..128>"),
    row("writecycle", "<ms:0..1000>"), row("offline", "<0..255>"), row("ackpoll", "<on|off>"), row("clockstep", "<ms:1..1000>"), row("pointer", "<on|off>"),
    row("scan", cls="read"), row("probe", "<addr:0x00..0x7f>", "read"),
    row("raw read", "<addr:0x50..0x5f> <pointer:0..0xffff> <size:1..128>", "read"), row("raw current", "<addr:0x50..0x5f> <size:1..128>", "read"),
    row("raw write", f"<addr:0x50..0x57> <pointer:0..0xffff> {DATA}", "stored"), row("busreset", cls="bus"), row("stats"), row("stats reset"),
    row("wp"), row("wp", "on", "setting"), row("wp", "off", "setting"),
    row("read", f"{ADDR} <size:1..524288>", "read"), row("read once", f"{ADDR} <size:1..128>", "read"),
    row("sync read", f"{ADDR} <size:1..128>", "read"), row("sync once", f"{ADDR} <size:1..128>", "read"), row("sync byte", ADDR, "read"),
    row("sync current", "<size:1..128>", "read"), row("current", "<size:1..128>", "read"),
    row("text", f"{ADDR} <size:1..524288>", "read"), row("crc", f"{ADDR} <size:1..524288>", "read"), row("where", ADDR),
    row("verify", f"{ADDR} {DATA}", "read"), row("verify once", f"{ADDR} {DATA}", "read"),
    row("get", f"<{INTEGERS}|f32|f64> {ADDR}", "read"),
    row("put", f"<{INTEGERS}> {ADDR} <value:text 24>", "stored"), row("put", f"<f32|f64> {ADDR} <value:float>", "stored"),
    row("write", f"{ADDR} {DATA}", "stored"), row("write once", f"{ADDR} {DATA}", "stored"), row("wverify", f"{ADDR} {DATA}", "stored"),
    row("update", f"{ADDR} {DATA}", "stored"), row("uverify", f"{ADDR} {DATA}", "stored"),
    row("fill", f"{ADDR} <value:0..255> <size:1..524288>", "stored"), row("fillverify", f"{ADDR} <value:0..255> <size:1..524288>", "stored"),
    row("page read", f"{OFFSET} <size:1..256>", "read"), row("page write", f"{OFFSET} {DATA}", "stored"), row("page wverify", f"{OFFSET} {DATA}", "stored"),
    row("page state", cls="read"), row("uid", cls="read"),
    row("job read", f"{ADDR} <size:1..256>", "read"), row("job current", "<size:1..256>", "read"), row("job verify", f"{ADDR} {DATA}", "read"),
    row("job write", f"<plain|verify> {ADDR} {DATA}", "stored"), row("job fill", f"<plain|verify> {ADDR} <value:0..255> <size:1..524288>", "stored"),
    row("job update", f"<plain|verify> {ADDR} {DATA}", "stored"), row("job pageread", f"{OFFSET} <size:1..256>", "read"),
    row("job pagewrite", f"<plain|verify> {OFFSET} {DATA}", "stored"), row("job uid", cls="read"), row("job state", cls="read"),
    row("job step", "<transfers:1..1000>", "setting"), row("job go", cls="setting"), row("job end", "<cancel|timeout>", "setting"),
    row("job limit", "<ms:0..2147483647>"),
    row("selftest", cls="read"), row("stress", "<1..100000>", "read"),
    row("test write", f"{ADDR} <size:1..256> <rounds:1..100>", "stored"), row("test page", f"{OFFSET} <size:1..256> <rounds:1..100>", "stored"),
    row("restore", cls="stored"),
]
# Type of `put` and `get`: value, its bytes in the memory
TYPES = dict(u8=("200", "c8"), bool=("1", "01"), u16=("4660", "3412"), u32=("305419896", "78563412"), u64=("81985529216486895", "efcdab8967452301"),
             i32=("-2", "feffffff"), i64=("-3", "fdffffffffffffff"), u16be=("4660", "1234"), u32be=("305419896", "12345678"),
             u64be=("81985529216486895", "0123456789abcdef"), f32=("1.5", "0000c03f"), f64=("-2.25", "00000000000002c0"))
# Setting of the driver: its name in `settings` and two values
SETTINGS = dict(timeout=("timeout_ms", "1", "100"), writecycle=("writecycle_ms", "10", "20"), offline=("offline", "3", "5"),
                clockstep=("clockstep_ms", "2", "10"), ackpoll=("ackpoll", "off", "on"), pointer=("pointer", "off", "on"))
NOISE = bytes(i * 37 + 11 & 0xFF for i in range(64))
PLAN = dict(library="EEPROM24Cxx", chip="24Cxx", start_writes="none", commands=COMMANDS, cycles_of_life=500_000)       # the smallest number of all sheets, ZD24C1MA at 105 C
NOT_SENT = {"color": "is for people", "wp on": "the firmware has no write protect pin", "wp off": "the firmware has no write protect pin"}


def says(command, **fields):
    return dict(command=command, expect=dict(fields=fields))


def fails(command, code, **fields):
    return dict(command=command, expect=dict(code=code, fields=fields))


def by_hand(command, *moves, **end):
    """A job that the next steps move on"""
    return [dict(command=command, job="steps"), *moves, dict(command=None, **end)]


GO, STEP, WRITING_STEP = dict(command="job go"), dict(command="job step 1"), dict(command="job step 1", expect=dict(effect="changed"))


def data_of(answer):
    return "".join(value for name, value in answer.items() if name.split(".")[0] == "data")


def same_data(name):
    """The rows have other numbers in the answer of a job, so the key `same` cannot compare them."""
    return lambda answer, saved: None if data_of(answer) == data_of(saved[name]) != "" else f"other bytes than in {name}"


class Bytes:
    """The bytes that a plan writes, as the steps so far should have made them. The first step of a case writes all of them."""

    def __init__(self, start, names, page):
        self.start, self.names, self.page, self.now = start, names, page, bytearray(32 * len(names))

    def after(self):
        return {name: self.now[32 * i:32 * i + 32].hex() for i, name in enumerate(self.names)}

    def write(self, command, data, offset=0, most=128, **expect):
        """A step that writes with at most so many bytes in one transfer. An update leaves out the pages that have their bytes already."""
        at, end, count, is_update = offset, offset + len(data), 0, "update" in command or "uverify" in command
        while at < end:
            n = min(end - at, self.page - (self.start + at) % self.page, most)
            new = data[at - offset:at - offset + n]
            count += not is_update or self.now[at:at + n] != new
            self.now[at:at + n], at = new, at + n
        effect = "changed" if count else "none"
        return dict(command=command.format(at=self.start + offset, hex=data.hex()) + " confirm", expect=dict(effect=effect, fields=expect or dict(writes=str(count))), after=self.after())

    def fill(self, value, command="fillverify"):
        return self.write(f"{command} {{at}} {value} {len(self.now)}", bytes([value]) * len(self.now))

    def job(self, command, data, *moves, offset=0, code="OK"):
        step = self.write(command, data, offset)
        return by_hand(step["command"], *moves, expect=dict(code=code, effect="changed"), after=step["after"])


def normal(bench):
    part, base, at = bench["probe"]["model"], bench["probe"]["addr"], bench["scratch"]["address"]
    word, size, page, pointer, shift, id_page = PARTS[part]
    first, bank, whole_ms = int(base, 16), 256 ** pointer, 5000 + size // 2       # 100 kHz needs 0.1 ms for a byte
    bank_count = max(size // bank, 1)
    banks = {first | x << shift for x in range(bank_count)}
    devices = {f"0x{x:02x}" for x in banks | ({x ^ 8 for x in banks} if id_page else set())} | {x["addr"] for x in bench["other_devices"]}
    nobody = [x for x in range(0x50, 0x58) if not x & bank_count - 1 << shift and f"0x{x:02x}" not in devices]
    b, first_page = Bytes(at, ["data.0", "data.1"], page), min(page - at % page, 64)
    selftest = dict(command="selftest", job=True, limit_ms=20000 + 6 * size)
    outside = [(f"crc {start} {length}", f"outside {start}") for start, length in ((0, at), (at + 64, size - at - 64)) if length]
    outside_is_same = [dict(command=command, limit_ms=whole_ms, same=name) for command, name in outside]
    back = [f"model {word}", "addr {addr.0}", "limits {tx.0} {rx.0}", "job limit {job_limit_ms}", *(f"{command} {{{name}.0}}" for command, (name, *_) in SETTINGS.items()), "init"]
    data_back = {"data.0": f"uverify {at} {{data.0}} confirm", "data.1": f"uverify {at + 32} {{data.1}} confirm"}

    def writes(name, *steps, **more):
        return dict(id=name, kind="check", own=["data."], steps=list(steps), **more or dict(range=[at, 64]))

    def setting(name, own, *steps):
        """Settings of the driver live in the ESP32 and take effect with init. The memory is read after each one."""
        return dict(id=name, kind="check", state=["settings"], own=own.split(), restore=back, steps=list(steps))

    def now(command, after={}):
        """A step that changes only these settings"""
        return dict(command=command, after=after)

    def is_whole(answer, saved):
        return None if answer["crc32"] == saved["whole"]["crc32"] else "selftest and crc read other bytes"

    def is_crc(answer, saved):
        return None if f"0x{zlib.crc32(bytes.fromhex(data_of(answer))):08x}" == saved["crc"]["crc32"] else "crc does not fit to the bytes"

    def all_there(answer, saved):
        seen = {value for name, value in answer.items() if name.split(".")[0] == "addr"}
        return None if seen == devices else f"found {sorted(seen)}, the bench file names {sorted(devices)}"

    layout = "layout {size.1} {page.1} {ptr.1} {bits.1} {shift.1} {cycle_ms.1}"
    cases = [
        dict(id="start", kind="check", steps=[
            says("settings", **{"model.1": part, "addr.1": base, "size.1": str(size), "page.1": str(page), "id_page": str(id_page)}),
            says("status", state="READY", to_restore="0"), says("addr", addr=base), fails("wp", "UNSUPPORTED"),
            says(f"where {at + 1}", page_start=str(at + 1 - (at + 1) % page), page_left=str(page - (at + 1) % page), bank_left=str(min(bank - (at + 1) % bank, size - at - 1)))]),
        dict(id="devices", kind="check", steps=[
            dict(command="scan", job=True, limit_ms=15000, judge=all_there), dict(command=f"probe {base}"), fails("probe 0x7f", "I2C_NACK_ADDR")]),
        dict(id="whole memory", kind="check", steps=[
            dict(command=f"crc 0 {size}", limit_ms=whole_ms, save="whole"), dict(selftest, judge=is_whole),
            *(dict(command=command, limit_ms=whole_ms, save=name) for command, name in outside),
            dict(command="crc 0 128", save="crc"), dict(command="read 0 128", judge=is_crc)]),
        dict(id="reads", kind="check", steps=[
            dict(command="read 0 16", save="read 0 16"), dict(command="read 8 8", save="read 8 8"),
            *(dict(command=command, judge=same_data("read 0 16")) for command in ("read once 0 16", "sync read 0 16", "sync once 0 16", f"raw read {base} 0 16")),
            dict(command="sync byte 0", judge=lambda answer, saved: None if int(answer["value"]) == int(data_of(saved["read 0 16"])[:2], 16) else "another byte"),
            *(step for command in ("sync current 8", "current 8", f"raw current {base} 8") for step in (dict(command="read 0 8"), dict(command=command, judge=same_data("read 8 8")))),
            dict(command=f"read {size - 1} 1"),                # only the sheet of this part says that the pointer goes on at 0
            *([dict(command="current 8", save="after the end"), dict(command="read 0 8", judge=same_data("after the end"))] if part == "Zetta ZD24C02B" else [fails("current 8", "INVALID_PARAM")]),
            dict(command="read 0 1"), dict(command="forget pointer"), fails("current 1", "INVALID_PARAM")]),
        dict(id="Identification Page", kind="check", steps=[
            dict(command=f"page read 0 {id_page}") if id_page else fails("page read 0 1", "UNSUPPORTED"),
            dict(command="uid") if part == "Zetta ZD24C32A" else fails("uid", "UNSUPPORTED"),
            dict(command="page state") if part == "ST M24M01-D" else fails("page state", "UNSUPPORTED")]),
        dict(id="refused", kind="check", steps=[
            dict(command="stats reset"),
            *(fails(command, "UNKNOWN_COMMAND") for command in ("nonsense", "read_all 0", "lock")),
            *(fails(command, "BAD_ARGUMENT") for command in ("read", "read 0 0", "read 0 1 extra", "read -1 1", "read 1e3 1", "read 0xGG 1", "read 4294967296 1", "current 0", "crc 0 0", "stress 0", "stress 100001", "addr 0x58", "timeout 0", "limits 1 1")),
            *(fails(command, "ADDRESS_OUT_OF_RANGE") for command in (f"read {size} 1", f"read {size - 1} 2", f"crc 0 {size + 1}", f"verify {size - 1} 0000")),
            says("stats", reads="0", writes="0", probes="0", failed="0")]),
        dict(id="cancel", kind="check", steps=[
            dict(command="stress 100000", job=True, limit_ms=86400000, cancel_ms=200, expect=dict(code="CANCELLED")),
            dict(command="stats", save="stats", wait_ms=300), dict(command="stats", same="stats")]),
        setting("jobs by hand", "job_limit_ms",
            dict(command="read 0 64", save="read 0 64"),
            *by_hand("job read 0 64", STEP, judge=same_data("read 0 64")),
            dict(command="read 0 8"), *by_hand("job current 8", GO, judge=same_data("read 8 8")),
            dict(command="job read 0 64", job="steps"), fails("read 0 1", "BUSY"), fails("init", "BUSY"), dict(command="job end cancel"), dict(command=None, expect=dict(code="DRIVER_CANCELLED")),
            *by_hand("job read 0 64", dict(command="job end timeout"), expect=dict(code="TIMEOUT")),
            now("job limit 1", {"job_limit_ms": "1"}), dict(command="job read 0 64", job="steps"), fails("job step 1", "TIMEOUT"), dict(command=None, expect=dict(code="TIMEOUT")),
            now("job limit 0", {"job_limit_ms": "0"}), fails("job step 1", "NO_JOB")),
        setting("driver", "",
            dict(command="end"), fails("read 0 1", "NOT_INITIALIZED"), now("bind"), dict(command="end"), now("init"),
            dict(command="recover"), dict(command="ready"), dict(command="forget chip"), fails("current 1", "INVALID_PARAM"), now("init")),
        *(setting(f"set {command}", f"{name}.", *(step for value in values for step in (
            now(f"{command} {value}", {f"{name}.0": value}), now("init", {f"{name}.1": value}), dict(command="stress 20", job=True, limit_ms=30000))))
          for command, (name, *values) in SETTINGS.items()),
        setting("set limits", "tx. rx. write_bytes read_bytes", *(step for tx, rx in ((pointer + 8, 8), (34, 32)) for step in (
            now(f"limits {tx} {rx}", {"tx.0": str(tx), "rx.0": str(rx)}), now("init", {"tx.1": str(tx), "rx.1": str(rx), "write_bytes": str(min(tx - pointer, page)), "read_bytes": str(rx)}),
            dict(command="crc 0 128", same="crc")))),
        setting("own layout", "model. id_page uid lock_state",
            now(layout, {"model.0": "custom"}), now("init", {"model.1": "custom", "id_page": "0", "uid": "0", "lock_state": "no"}), dict(command=f"crc 0 {size}", limit_ms=whole_ms, same="whole"),
            now(f"model {word}", {"model.0": part})),
        *(setting("no answer", "addr. offline.",
            now(f"addr 0x{x:02x}", {"addr.0": f"0x{x:02x}"}), now("offline 3", {"offline.0": "3"}), fails("init", "I2C_NACK_ADDR"), *[fails("read 0 1", "I2C_ERROR")] * 3,
            says("status", state="OFFLINE"), dict(command=f"addr {base}"), now("init", {"addr.0": base, "addr.1": base, "offline.1": "3"})) for x in nobody[:1]),
        dict(id="bus reset", kind="check", steps=[
            dict(command="busreset confirm", expect=dict(effect="changed")), fails("current 1", "INVALID_PARAM"), dict(command=f"crc 0 {size}", limit_ms=whole_ms, same="whole")]),

        # Finds firmware for another part before it does harm: a chip with more address bytes takes the one byte as address and writes
        # nothing, and a smaller chip has it at a second place too.
        dict(id="one byte", kind="check", own=["data.0"], range=[at, 32], restore=[data_back["data.0"]], steps=[
            step for value in ("5a", "a5") for step in (dict(command=f"wverify {at} {value} confirm", expect=dict(effect="changed")), *outside_is_same)]),
        dict(id="scratch", kind="write", field="data.0", range=[at, 64], test_values=[NOISE[:32].hex(), NOISE[32:].hex()]),
        writes("patterns", *(b.fill(value) for value in (0, 255, 0x55, 0xAA))),
        writes("write commands",
            b.fill(0), b.write("wverify {at} {hex}", NOISE[:57], 5), b.write("uverify {at} {hex}", NOISE[:57], 5), b.write("uverify {at} {hex}", NOISE[:20] + b"\0", 5),
            b.write("update {at} {hex}", NOISE[:20], 5), b.write("update {at} {hex}", b"\1", 7), b.fill(0x7E, "fill"),
            b.write("write {at} {hex}", b"ABC\0", 32), says(f"text {at + 32} 3", text="ABC"), b.write("write once {at} {hex}", b"D", 35),
            dict(command=f"verify {at + 31} 7e414243447e"), dict(command=f"verify once {at + 32} {b'ABCD'[:bank - (at + 32) % bank].hex()}"),        # one transfer ends at the bank
            fails(f"verify {at + 31} 7e414240447e", "VERIFY_MISMATCH", at=str(at + 34), expected=str(0x40), actual=str(0x43)),
            fails(f"write {at} 00", "CONFIRM_MISSING"), fails(f"write {at} 0 confirm", "BAD_ARGUMENT"), fails(f"write {at} confirm", "BAD_ARGUMENT"), dict(fails("restore confirm", "NO_SAVE"), place="scratch"),
            dict(command="settings", after=b.after())),
        # The driver does not split this one at the end of a page, and its first number is no memory address.
        writes("raw write", b.fill(0), b.write(f"raw write 0x{first | at // bank << shift:02x} {at % bank} {{hex}}", NOISE[:min(4, first_page)], verified="yes"), place="scratch"),
        writes("typed values", b.fill(0), *(step for i, (name, (value, data)) in enumerate(TYPES.items()) for step in (
            b.write(f"put {name} {{at}} {value}", bytes.fromhex(data), 5 * i % 56, verified="yes"), says(f"get {name} {at + 5 * i % 56}", value=value)))),
        writes("jobs that write", b.fill(0),
            *b.job("job write verify {at} {hex}", NOISE[:20], WRITING_STEP, GO, offset=3), *b.job("job update plain {at} {hex}", NOISE[:19] + b"\0", GO, offset=3),
            *by_hand(f"job verify {at + 3} {NOISE[:19].hex()}", GO), *b.job("job fill verify {at} 16 64", bytes([16]) * 64, GO),
            *b.job("job fill plain {at} 17 64", bytes([17]) * first_page, WRITING_STEP, dict(command="job end cancel"), code="DRIVER_CANCELLED"),
            *b.job("job fill plain {at} 18 64", bytes([18]) * first_page, WRITING_STEP, dict(command="job end timeout"), code="TIMEOUT"),
            dict(command="stats", save="stats", wait_ms=100), dict(command="stats", same="stats", after=b.after())),
        {**setting("small transfers, no polling", "tx. rx. write_bytes read_bytes ackpoll. writecycle_ms. data.",
            now(f"limits {pointer + 3} 3", {"tx.0": str(pointer + 3), "rx.0": "3"}), now("ackpoll off", {"ackpoll.0": "off"}), now("writecycle 10", {"writecycle_ms.0": "10"}),
            now("init", {"tx.1": str(pointer + 3), "rx.1": "3", "write_bytes": "3", "read_bytes": "3", "ackpoll.1": "off", "writecycle_ms.1": "10"}), dict(command="stats reset"),
            dict(b.write("fillverify {at} 197 64", bytes([197]) * 64, most=3), writes=-(-min(page, 64) // 3)), says("stats", probes="0")), "restore": [*back, *data_back.values()], "range": [at, 64]},
        dict(id="noise", kind="test", command=f"test write {at} 64 3 confirm", limit_ms=60000, range=[at, 64], writes=4),
        dict(id="soak read", kind="soak", cycles=5, cycle_ms=2500 + size, cycle=[
            dict(command="stress 100", job=True, limit_ms=70000, expect=dict(fields=dict(ok="100", failed="0")), measured=["max_read_ms"]), dict(selftest, judge=is_whole)]),
        dict(id="soak write", kind="soak", cycles=5, cycle_ms=2500 + size, range=[at, 64], own=["data."], cycle=[
            b.write("wverify {at} {hex}", NOISE), b.write("wverify {at} {hex}", bytes(x ^ 255 for x in NOISE)),
            dict(command=f"test write {at} 64 1 confirm", job=True, limit_ms=60000, writes=2, expect=dict(effect="changed", fields=dict(restored="yes", ok="1", failed="0"))),
            says("status", state="READY", failed_in_row="0", to_restore="0")]),
        dict(id="outside", kind="check", steps=[*outside_is_same, says("status", state="READY", to_restore="0", writing="no")]),
    ]
    not_tested = [(f"command {name}", why) for name, why in {**NOT_SENT, "page write, page wverify, test page, job page...": "--plan id_page, for a part with an Identification Page"}.items()]
    not_tested += [] if nobody else [("no answer", "every address from 0x50 to 0x57 is in use")]
    return dict(PLAN, page=page, cases=cases, not_tested=not_tested, config=dict(read=[f"read {at} 64"], set=data_back))


def id_page(bench):
    """Writes the first 32 bytes of the Identification Page and puts them back. The rest of the page and the memory must stay as they are."""
    part = bench["probe"]["model"]
    _, size, _, _, _, page = PARTS[part]
    if not page:
        raise KeyError("a part with an Identification Page")
    name = "data.0" if page > 32 else "data"
    b, has_uid, shows_lock = Bytes(0, [name], page), part == "Zetta ZD24C32A", part == "ST M24M01-D"
    memory, place = dict(command=f"crc 0 {size}", limit_ms=5000 + size // 2), dict(own=[name], place="Identification Page")
    cases = [
        dict(id="start", kind="check", place="Identification Page", steps=[
            dict(memory, save="memory"), dict(command="page read 0 32", save="page"), *by_hand("job pageread 0 32", GO, judge=same_data("page")),
            *([dict(command="uid", save="uid"), *by_hand("job uid", GO, judge=lambda answer, saved: None if data_of(answer) == saved["uid"]["uid"] else "another uid")] if has_uid else [fails("job uid", "UNSUPPORTED")]),
            *([says("page state", lock="UNLOCKED"), *by_hand("job state", GO, expect=dict(fields=dict(lock="UNLOCKED")))] if shows_lock else [fails("job state", "UNSUPPORTED")]),
            *(fails(command, "ADDRESS_OUT_OF_RANGE") for command in (f"page read {page - 1} 2", f"page write {page - 1} 0000 confirm", f"test page {page - 1} 2 1 confirm")),
            fails("page write 0 00", "CONFIRM_MISSING"), fails("page write 0 0 confirm", "BAD_ARGUMENT")]),
        dict(id="write", kind="write", field=name, test_values=[NOISE[:32].hex(), NOISE[32:].hex()], place="Identification Page"),
        dict(place, id="write commands", kind="check", steps=[
            b.write("page wverify {at} {hex}", bytes(32)), b.write("page write {at} {hex}", NOISE[:16], 5),
            *b.job("job pagewrite verify {at} {hex}", NOISE[:20], WRITING_STEP, GO, offset=12), *b.job("job pagewrite plain {at} {hex}", NOISE[20:25], GO)]),
        dict(id="noise", kind="test", command="test page 0 32 3 confirm", limit_ms=60000, place="Identification Page", writes=4),
        dict(id="end", kind="check", steps=[dict(memory, same="memory"), says("status", state="READY", to_restore="0")]),
    ]
    return dict(PLAN, cases=cases, not_tested=[("all other commands", "--plan normal")],
                config=dict(read=[f"page read 0 {page}"], set={name: f"page wverify 0 {{{name}}} confirm"}))


if __name__ == "__main__":
    sys.exit(main(dict(normal=normal, id_page=id_page), __file__))
