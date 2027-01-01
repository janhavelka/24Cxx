"""Machine lines between runner and console: requests, records and their checksum (rules/README.md section 3)."""
import re
import zlib
from collections import Counter
from dataclasses import dataclass

REQUEST_BYTES = 224             # longest request without its line end
RECORD_BYTES = 512              # longest record with CR LF
FRAME_BYTES = 31                # what a request needs around its command: @<10 digits> <8> ... *<8>
LAST_NUMBER = 2**32 - 1

_VALUE = r"(?:[A-Za-z0-9_.:+\-/,]|%[0-9a-f]{2})+"
_RECORD = re.compile(
    r"@R1 boot=([0-9a-f]{8}) seq=(0|[1-9]\d*) req=(0|[1-9]\d*) type=(accepted|row|event|error|done) "
    rf"cmd=({_VALUE})((?: [a-z0-9_]+={_VALUE})*) \*([0-9a-f]{{8}})", re.ASCII)


@dataclass
class Record:
    """One valid record. The values in keys have no %hh any more."""
    boot: str
    seq: int
    req: int
    type: str
    cmd: str
    keys: dict


def crc(text):
    return f"{zlib.crc32(text.encode('ascii')) & 0xffffffff:08x}"


def request(number, boot, command):
    body = f"@{number} {boot} {command}"
    return f"{body} *{crc(body)}"


def unescape(text):
    return re.sub("%([0-9a-f]{2})", lambda m: chr(int(m[1], 16)), text)


def decode(line):
    """The record in this line, or None if it is damaged."""
    m = _RECORD.fullmatch(line)
    if not m or len(line) + 2 > RECORD_BYTES:
        return None
    if crc(line[:-10]) != m[7]:
        return None
    boot, req, kind = m[1], int(m[3]), m[4]
    pairs = [part.split("=", 1) for part in m[6].split()]
    keys = {name: unescape(value) for name, value in pairs}
    if boot == "00000000" or len(keys) != len(pairs) or keys.keys() & {"boot", "seq", "req", "type", "cmd"}:
        return None
    if not _complete(kind, keys) or (req == 0) != (kind in ("event", "error")):
        return None
    return Record(boot, int(m[2]), req, kind, unescape(m[5]), keys)


def _complete(kind, keys):
    """A record without a key of its type counts as damaged (H04)."""
    def number(name):
        return re.fullmatch(r"\d+", keys.get(name, ""), re.ASCII) is not None
    if kind == "done":
        return bool(keys.get("code")) and "detail" in keys and keys.get("effect") in ("none", "changed", "unknown") and number("rows")
    if kind == "row":
        return number("index")
    if kind == "accepted":
        return number("limit_ms")
    if kind == "error":
        needed = {"order": "last", "lost": "count"}.get(keys.get("reason"))
        return "reason" in keys and (needed is None or number(needed))
    return True


def merge(rows):
    """All values of an answer in one table. A key that stands in several rows gets the number of its row: data.0, data.1."""
    often = Counter(name for row in rows for name in row)
    return {name if often[name] == 1 else f"{name}.{i}": value
            for i, row in enumerate(rows) for name, value in row.items() if name not in ("index", "code", "detail")}
