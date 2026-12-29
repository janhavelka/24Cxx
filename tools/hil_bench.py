#!/usr/bin/env python3
"""Bench tools for the shared EEPROM CLI: benchmark, procedures, mixed soak, timeout sweep.

Each mode drives the Arduino/native-IDF example CLI over one serial port, using
hil_runner's marker framing and evidence checks. Programming requires
--allow-write and a scratch window; without it no programming command is sent.
The timeout sweep records failed selftests and read stress and continues.
Other failed checks stop the run without retries or automatic restoration.
After programming, a completed run restores changed data with verified updates
and compares the whole array with the saved preimage. These serial checks do
not measure electrical behavior, retention or endurance.
"""
from __future__ import annotations

import argparse
from collections import Counter
import datetime as dt
import hashlib
import json
import math
from pathlib import Path
import random
import re
import secrets
import sys
import time
import zlib

import hil_runner as hil
from hil_artifacts import collect_provenance


SCHEMA_VERSION = 1
WRITE_KINDS = {"write": "WRITE", "writebyte": "WRITE", "wverify": "VERIFIED_WRITE", "fill": "FILL",
               "fillverify": "VERIFIED_FILL", "update": "UPDATE", "uverify": "VERIFIED_UPDATE"}
PROGRAMMING = frozenset(WRITE_KINDS) | hil.SCRATCH | {"restore"}
ASYNC_EXTRA = frozenset(WRITE_KINDS) | {"readbyte", "text", "strings", "verify", "restore"}
MAX_DATA_BYTES = 32
FILL_PATTERNS = (0x00, 0xFF, 0x55, 0xAA, 0x5A)
SOAK_OPS = ("fill", "wverify", "write", "uverify", "randbench", "stress_mix", "stress",
            "selftest", "rw_suite", "read", "fill", "wverify")
CORE_LOG = re.compile(r"\[E\]\[[^\]\s]+\]")
RESTORED = "Original scratch bytes observed by readback after restoration."
FAILURE_NOTE = ("Nothing was retried or restored after the failure. Inspect job, deadline, settings, scratch "
                "and the scratch window before further work; array-before.bin holds the original array.")


class ProgrammingBlocked(RuntimeError):
    """The host refused a programming command before sending any byte."""


# ---------------------------------------------------------------- pure helpers

def head(command: str) -> str:
    token = command.split()[0]
    return hil.ALIASES.get(token, token)


def is_async(command: str) -> bool:
    return hil.async_command(command) or head(command) in ASYNC_EXTRA


def programming_range(command: str) -> tuple[int, int] | None:
    """Return the (address, length) a programming command may change."""
    tokens = command.split()
    name = head(command)
    if name in ("fill", "fillverify"):
        return hil.number(tokens[1]), hil.number(tokens[3])
    if name in WRITE_KINDS:
        return hil.number(tokens[1]), len(tokens) - 2
    if name == "typed_demo":
        return hil.number(tokens[1]), 28
    if name in hil.SCRATCH:
        return hil.number(tokens[1]), hil.number(tokens[2])
    return None


def guard_programming(command: str, window: tuple[int, int] | None) -> None:
    """Refuse programming without --allow-write, or outside the scratch window."""
    name = head(command)
    if name not in PROGRAMMING:
        return
    if window is None:
        raise ProgrammingBlocked(f"refused {command!r}: programming requires --allow-write and a scratch window")
    if name == "restore":
        return  # Restores only a retained backup taken by a suite inside the window.
    try:
        start, length = programming_range(command)
    except (IndexError, ValueError) as error:
        raise ProgrammingBlocked(f"refused malformed programming command {command!r}") from error
    low, size = window
    if length < 1 or start < low or start + length > low + size:
        raise ProgrammingBlocked(f"refused {command!r}: outside scratch window 0x{low:X}..0x{low + size - 1:X}")


def written_bytes(command: str) -> tuple[int, bytes]:
    """Contents a successful direct programming command leaves in memory."""
    tokens = command.split()
    name = head(command)
    if name in ("fill", "fillverify"):
        return hil.number(tokens[1]), bytes([hil.number(tokens[2])]) * hil.number(tokens[3])
    if name in WRITE_KINDS:
        return hil.number(tokens[1]), bytes(hil.number(token) for token in tokens[2:])
    raise ValueError(f"not a direct programming command: {command}")


def data_command(name: str, address: int, data: bytes) -> str:
    if not 1 <= len(data) <= MAX_DATA_BYTES:
        raise ValueError("CLI data commands take 1..32 bytes")
    return f"{name} 0x{address:X} " + " ".join(f"0x{value:02X}" for value in data)


def restore_commands(address: int, data: bytes) -> list[str]:
    """Verified compare-before-write commands that put `data` back at `address`."""
    return [data_command("uverify", address + offset, data[offset:offset + MAX_DATA_BYTES])
            for offset in range(0, len(data), MAX_DATA_BYTES)]


def write_evidence(command: str, output: str) -> dict:
    """Require a correlated SUCCESS and a complete typed transfer for a programming command."""
    clean = hil.plain(output)
    hil.require(hil.REBOOT.search(clean) is None, "firmware reset/exception during command")
    hil.require(not error_names(clean), f"CLI reported {error_names(clean)}")
    address, data = written_bytes(command)
    terminal = hil.terminal_evidence(command, clean)
    transfer = hil.transfer_evidence(clean, len(data), WRITE_KINDS[head(command)], address)
    return {"terminal": terminal, "transfer": transfer}


def write_chunks(address: int, length: int, page: int, payload: int) -> int:
    """Physical write transactions for a range split at page and payload limits."""
    count, offset, end = 0, address, address + length
    while offset < end:
        offset += min(payload, (offset // page + 1) * page - offset, end - offset)
        count += 1
    return count


def choose_seed(data: bytes, span: int) -> tuple[int, bool]:
    """Pick an addressed-read seed whose next `span` bytes identify the pointer position.

    A pointer that did not advance, advanced twice or reset to zero would read
    different bytes. Uniform data cannot distinguish these; the flag says so.
    """
    limit = len(data) - span - 2
    middle = max(0, min(len(data) // 2, limit))
    for seed in list(range(middle, limit + 1)) + list(range(0, middle)):
        target = data[seed + 1:seed + 1 + span]
        if target not in (data[seed:seed + span], data[seed + 2:seed + 2 + span], data[0:span]):
            return seed, True
    return middle, False


def first_page_crossing(low: int, size: int, page: int, span: int = 4) -> int | None:
    """Start of a `span`-byte range inside the window that crosses a page boundary."""
    boundary = (low // page + 1) * page
    start = boundary - span // 2
    if start >= low and start + span <= low + size:
        return start
    return None


def timing_ms(text: str) -> int:
    return hil.number(hil.fields(hil.one_line(text, "CLI timing:"))["elapsed-ms"])


def transfer_counts(text: str) -> dict[str, int]:
    return {key: hil.number(value) for key, value in hil.fields(hil.one_line(text, "Transfers:")).items()}


def busy_polls(text: str) -> int:
    return hil.number(hil.fields(hil.one_line(text, "EEPROM:"))["write-busy-polls"])


def staged_settings(text: str) -> dict:
    staged = hil.fields(hil.one_line(text, "Staged:"))
    protocol = hil.fields(hil.one_line(text, "Staged protocol:"))
    geometry = hil.fields(hil.one_line(text, "Staged geometry:"))
    return {"timeout": hil.number(staged["timeout"]), "tx": hil.number(staged["tx"]),
            "rx": hil.number(staged["rx"]), "offline": hil.number(staged["offline-threshold"]),
            "ackpoll": protocol["ack-polling"] == "yes",
            "writecycle": hil.number(protocol["write-cycle-override"]),
            "write_cycle_ms": hil.number(geometry["write-cycle"]),
            "word_address": hil.number(geometry["word-address"])}


def current_pointer(text: str) -> tuple[bool, int]:
    record = hil.fields(hil.one_line(text, "Current pointer:"))
    return record.get("known") == "yes", hil.number(record.get("address", "0").rstrip(";"))


def terminal_record(text: str, command: str, session: int | None = None) -> dict | None:
    """The single terminal result for `command` (and session), or None."""
    rows = [match for match in hil.TERMINAL.finditer(text)
            if match[1] == command and (session is None or int(match[2]) == session)]
    hil.require(len(rows) <= 1, f"duplicate {command} terminal results")
    if not rows:
        return None
    match = rows[0]
    return {"command": match[1], "session": int(match[2]), "outcome": match[3], "status": match[4]}


def accepted_session(text: str, command: str) -> int | None:
    rows = [int(match[2]) for match in hil.ACCEPTED.finditer(text) if match[1] == command]
    hil.require(len(rows) <= 1, f"duplicate {command} admissions")
    return rows[0] if rows else None


def error_names(text: str) -> list[str]:
    return [match[1] for match in hil.ERROR.finditer(text)]


def ok_status(text: str) -> bool:
    return re.search(r"^\[I\] OK detail=0\b", text, re.M) is not None and not error_names(text)


def core_error_logs(text: str) -> int:
    """Count framework core error logs such as `[E][esp32-hal-i2c-ng.c:372]`."""
    return len(CORE_LOG.findall(text))


def summary_ms(values: list[int]) -> dict:
    return {"count": len(values), "min": min(values), "max": max(values),
            "mean": round(sum(values) / len(values), 2)} if values else {"count": 0}


def address_list(text: str) -> list[int]:
    try:
        values = [hil.integer(item.strip()) for item in text.split(",") if item.strip()]
    except argparse.ArgumentTypeError as error:
        raise argparse.ArgumentTypeError("expected comma-separated addresses, e.g. 0x2A,0x54") from error
    if not values or len(set(values)) != len(values) or not all(0x08 <= value <= 0x77 for value in values):
        raise argparse.ArgumentTypeError("addresses must be unique 7-bit values 0x08..0x77")
    return sorted(values)


def millisecond_list(text: str) -> list[int]:
    try:
        values = [int(item.strip(), 10) for item in text.split(",") if item.strip()]
    except ValueError as error:
        raise argparse.ArgumentTypeError("expected comma-separated decimal milliseconds, e.g. 1,2,3,5") from error
    if not 1 <= len(values) <= 16 or len(set(values)) != len(values) or not all(1 <= value <= 1000 for value in values):
        raise argparse.ArgumentTypeError("timeouts must be 1..16 unique values of 1..1000 ms")
    return values


def hex_set(values) -> str:
    return ",".join(f"0x{value:02X}" for value in sorted(values))


# ---------------------------------------------------------------- serial run

class Run:
    """One serial owner plus the host copy of the configured array."""

    def __init__(self, session, args, directory: Path, report: dict, *, clock=time.monotonic,
                 sleep=time.sleep, echo=print):
        self.session, self.args, self.directory, self.report = session, args, directory, report
        self.clock, self.sleep, self.echo = clock, sleep, echo
        self.window = (args.scratch_address, args.scratch_length) if args.allow_write else None
        self.capacity = hil.MODELS[args.model]
        self.page = hil.profile_page_size(args.model)
        self.context = {"model": args.model, "address": args.address, "capacity": self.capacity,
                        "bus_hz": args.bus_hz}
        self.metrics = report["metrics"]
        self.text = ""
        self.last_command = None
        self.section = ""
        self.baseline: bytes | None = None
        self.shadow: bytearray | None = None
        self.programmed = False
        self.soft_failures = 0
        self.first_scan: set[int] | None = None
        self.scan_absent = 0
        self.staged: dict = {}
        self.transport: dict = {}
        self.current_supported = False
        self.health_fail = 0
        self.start_counts: dict | None = None
        self.start_record: dict | None = None
        self.start_polls = 0
        self.console = None
        self.latency: dict[str, dict] = {}
        self.saved_at = clock()

    # -- recording
    def save(self) -> None:
        self.report["latency_s"] = {name: dict(row, mean=round(row["total"] / row["count"], 4))
                                    for name, row in sorted(self.latency.items())}
        hil.write_json_report(self.directory, self.report)
        self.saved_at = self.clock()

    def _record(self, name: str, outcome: str, detail="") -> None:
        label = f"[{self.section}] {name}" if self.section else name
        row = {"name": label, "outcome": outcome}
        if detail != "":
            detail = row["detail"] = " / ".join(str(detail).split("\n")).strip(" /")[:600]
        self.report["checks"].append(row)
        self.echo(f"{outcome} {label}" + (f" ({detail})" if detail != "" else ""))
        if self.clock() - self.saved_at >= 5:
            self.save()

    def check(self, name: str, ok, detail="") -> None:
        self._record(name, "PASS" if ok else "FAIL", detail)
        if not ok:
            raise hil.EvidenceError(f"{name}" + (f": {detail}" if detail != "" else ""))

    def soft(self, name: str, ok, detail="") -> None:
        """Record a measured failure without stopping (read-only timeout sweep only)."""
        self._record(name, "PASS" if ok else "FAIL", detail)
        self.soft_failures += 0 if ok else 1

    def skip(self, name: str, reason: str) -> None:
        self._record(name, "SKIPPED", reason)

    # -- serial exchanges
    def admit(self, command: str) -> None:
        """Host-side gate run before any command leaves the host."""
        guard_programming(command, self.window)
        if head(command) in PROGRAMMING and not self.programmed:
            self.require_backup()
            self.programmed = True  # Contents may change once the command leaves the host.
        self.last_command = command

    def send(self, command: str, *, asynchronous: bool | None = None, timeout: float | None = None) -> str:
        self.admit(command)
        asynchronous = is_async(command) if asynchronous is None else asynchronous
        limit = timeout or (self.args.long_timeout if asynchronous else self.args.timeout)
        started = self.clock()
        output = self.session.command(command, asynchronous=asynchronous, timeout=limit)
        elapsed = max(0.0, self.clock() - started)
        row = self.latency.setdefault(command.split()[0], {"count": 0, "total": 0.0, "min": elapsed, "max": 0.0})
        row.update(count=row["count"] + 1, total=row["total"] + elapsed,
                   min=min(row["min"], elapsed), max=max(row["max"], elapsed))
        self.text = hil.plain(output)
        return self.text

    def send_settled(self, command: str, settle: float, follow: str | None = None) -> str:
        """Send without a marker, wait `settle` seconds, then synchronize with `follow` (default a marker).

        Output that the owner tick prints after admission (a deadline expiry or
        stress progress) then belongs to this one reply instead of arriving
        after a synchronization marker.
        """
        self.admit(command)
        self.session.framing_lost = True
        self.session.write(command, self.clock() + self.args.timeout)
        self.sleep(settle)
        if follow is not None:
            return self.send(follow, asynchronous=False)
        self.text = hil.plain(self.session.command("hilmark " + secrets.token_hex(8), asynchronous=False,
                                                   timeout=self.args.timeout))
        return self.text

    def validated(self, command: str, **context) -> dict:
        text = self.send(command)
        return hil.validate_output(command, text, context={**self.context, **context})

    def expect(self, command: str, pattern: str) -> str:
        text = self.send(command)
        hil.require(not error_names(text) and re.search(pattern, text, re.M) is not None,
                    f"unexpected reply to {command!r}: {text.strip()[-200:]!r}")
        return text

    def expect_ok(self, command: str) -> str:
        text = self.send(command)
        hil.require(ok_status(text), f"{command!r} did not report OK: {text.strip()[-200:]!r}")
        return text

    # -- array and counters
    def require_backup(self) -> None:
        path = self.directory / "array-before.bin"
        hil.require(self.baseline is not None and path.is_file() and path.read_bytes() == self.baseline,
                    "intact durable array-before.bin required before programming")

    def read_array(self) -> bytes:
        return self.validated(f"read 0 {self.capacity}")["payload"]

    def compare(self, name: str, got: bytes, *, record: bool = True) -> None:
        differ = [index for index in range(len(got)) if got[index] != self.shadow[index]]
        detail = f"{len(differ)} bytes differ, first offsets {[hex(i) for i in differ[:8]]}" if differ else ""
        if record or differ:
            self.check(name, not differ, detail)

    def write(self, command: str) -> dict:
        """Send one direct programming command; update the host copy only after full success."""
        evidence = write_evidence(command, self.send(command))
        address, data = written_bytes(command)
        self.shadow[address:address + len(data)] = data
        return evidence

    def counts(self) -> dict[str, int]:
        self.validated("xfer_stats")
        return transfer_counts(self.text)

    def health(self) -> dict:
        evidence = self.validated("health", health_fail=self.health_fail)
        return dict(evidence["health"], **{"write-busy-polls": busy_polls(self.text)})

    def capture_health(self) -> None:
        """Health counters restart on every bind; take a new reference."""
        self.health_fail = hil.number(self.validated("health")["health"]["fail"])

    def elapsed_ms(self) -> int:
        return timing_ms(self.send("progress"))

    def settings(self, **context) -> dict:
        evidence = self.validated("settings", **context)
        self.current_supported = evidence["current_supported"]
        self.transport = evidence["transport"]
        return evidence

    def job_auto(self, value: int) -> None:
        self.send(f"job auto {value}")
        hil.require(hil.fields(hil.one_line(self.text, "CLI job:")).get("auto") == str(value),
                    f"job auto {value} was not applied")

    def rebind(self, *, model: str | None = None, address: int | None = None, timeout: int | None = None,
               offline: int | None = None) -> None:
        """End, stage the given settings and begin; begin performs one tracked presence check."""
        self.expect("end", r"^Driver released")
        for name, value in (("model", model), ("addr", None if address is None else f"0x{address:02X}"),
                            ("timeout", timeout), ("offline", offline)):
            if value is not None:
                self.expect(f"{name} {value}", r"^Staged:")
        self.expect_ok("begin")
        self.capture_health()

    def idle(self) -> None:
        """Every procedure must leave polling automatic, no deadline and no retained backup."""
        for command in ("job", "deadline", "scratch"):
            self.validated(command)

    def scan(self, name: str) -> set[int]:
        addresses = set(self.validated("scan")["addresses"])
        self.scan_absent += hil.number(hil.fields(hil.one_line(self.text, "Detection summary:"))["absent"])
        expected = set(self.args.expect_acks) if self.args.expect_acks else self.first_scan
        if self.first_scan is None:
            self.first_scan = addresses
        detail = f"ACK {hex_set(addresses)}" + (f", expected {hex_set(expected)}" if expected is not None else "")
        self.check(name, expected is None or addresses == expected, detail)
        return addresses

    # -- phases shared by every mode
    def preflight(self) -> None:
        self.validated("color off")
        self.report["firmware_identity"] = self.validated("version")["identity"]
        self.idle()  # Before --bind: 'end' would cancel work that may belong to another owner.
        if self.args.bind:
            self.rebind(model=self.args.model, address=self.args.address)
        bus = self.validated("bus")["bus"]
        try:
            self.settings()
        except hil.EvidenceError as error:
            raise hil.EvidenceError(f"{error}; configure the CLI for --model/--address or pass --bind") from error
        self.staged = staged_settings(self.text)
        self.capture_health()
        self.start_polls = busy_polls(self.text)
        self.start_record = self.validated("xfer_stats")["transfers"]
        self.start_counts = transfer_counts(self.text)
        console = self.validated("console")
        self.console = console.get("console")
        heap = self.validated("heap")
        self.metrics["heap_start"] = heap.get("heap", "unsupported")
        self.check("preflight", True, f"model={self.args.model} address=0x{self.args.address:02X} "
                   f"capacity={self.capacity} bus frequency-hz={bus['frequency-hz']}")

    def capture_baseline(self) -> None:
        data = self.read_array()
        self.baseline, self.shadow = bytes(data), bytearray(data)
        hil.durable_write(self.directory / "array-before.bin", self.baseline)
        self.report["baseline"] = {"filename": "array-before.bin", "length": len(data),
                                   "sha256": hashlib.sha256(data).hexdigest(), "crc32": f"0x{zlib.crc32(data):08X}"}
        self.check("baseline full read saved", True, f"crc32=0x{zlib.crc32(data):08X}")

    def finish(self) -> None:
        """Restore the window after a completed run, then require idle, healthy final state."""
        self.section = "final"
        if self.programmed:
            low, size = self.window
            original = self.baseline[low:low + size]
            if bytes(self.shadow[low:low + size]) != original:
                for command in restore_commands(low, original):
                    self.write(command)
            self.compare("scratch window restored from array-before.bin", self.read_array())
            self.report["restoration"] = {"outcome": "VERIFIED", "window": [low, size]}
        self.idle()
        self.health()
        self.validated("xfer_stats", transfers_previous=self.start_record, read_only=not self.programmed)
        self.check("final health and transfer counters", True,
                   "no physical writes during a read-only run" if not self.programmed else "")
        if self.console is not None:
            self.validated("console", console_previous=self.console)
        heap = self.validated("heap")
        self.metrics["heap_end"] = heap.get("heap", "unsupported")

    def transport_metrics(self) -> None:
        """Transport failures not explained by ACK polls or empty scan addresses (bench and soak)."""
        end = self.counts()
        polls = self.health()["write-busy-polls"]
        delta = {key: end[key] - self.start_counts[key] for key in end}
        self.metrics["transfers"] = delta
        self.metrics["busy_polls"] = polls - self.start_polls
        self.metrics["scan_absent"] = self.scan_absent
        self.metrics["unexplained_transport_failures"] = (delta["fail"] - self.metrics["busy_polls"] - self.scan_absent)


# ---------------------------------------------------------------- bench mode

def run_bench(run: Run) -> None:
    args = run.args
    run.preflight()
    run.capture_baseline()
    for index in range(args.scans):
        run.scan(f"scan {index + 1}")
    times = []
    for index in range(args.reads):
        run.compare(f"full read {index + 1}", run.read_array())
        times.append(run.elapsed_ms())
    run.metrics["full_read_ms"] = summary_ms(times)
    crc, times = zlib.crc32(run.shadow), []
    for index in range(args.selftests):
        run.validated("selftest", crc=crc)
        times.append(run.elapsed_ms())
        run.check(f"selftest {index + 1}", True, f"crc=0x{crc:08X}")
    run.metrics["selftest_ms"] = summary_ms(times)
    if run.current_supported:
        seed, distinct = choose_seed(run.shadow, 4)
        run.validated(f"read {seed} 1", payload=bytes(run.shadow[seed:seed + 1]))
        run.validated("current 4", current_address=seed + 1, payload=bytes(run.shadow[seed + 1:seed + 5]))
        run.check("current read continues after an addressed seed", True,
                  f"seed=0x{seed:X}; " + ("data identifies the position" if distinct else
                                          "uniform data does not identify the position"))
    else:
        run.skip("current read", "adapter reports current-address reads unsupported")
    evidence = run.validated(f"stress {args.stress} 1")
    run.metrics["stress"] = {key: hil.number(evidence["metrics"][key]) for key in
                             ("completed", "ok", "fail", "bytes", "elapsed-ms", "min-ms", "max-ms")}
    run.check(f"stress {args.stress}", True, f"elapsed-ms={evidence['metrics']['elapsed-ms']}")
    if run.window:
        bench_programming(run)
    else:
        run.skip("programming checks", "--allow-write not given")
    run.transport_metrics()
    run.finish()


def bench_programming(run: Run) -> None:
    args = run.args
    low, size = run.window
    fills = run.metrics["fillverify"] = {}
    for pattern in FILL_PATTERNS:
        before, polls = run.counts(), run.health()["write-busy-polls"]
        run.write(f"fillverify 0x{low:X} 0x{pattern:02X} {size}")
        elapsed = run.elapsed_ms()
        after, polls_after = run.counts(), run.health()["write-busy-polls"]
        fills[f"0x{pattern:02X}"] = {"ms": elapsed, "writes": after["write"] - before["write"],
                                     "busy_polls": polls_after - polls}
        run.compare(f"fillverify 0x{pattern:02X}", run.read_array())
    offset = min(5, size - 1)
    length = min(MAX_DATA_BYTES, size - offset)
    payload = bytes((0x30 + index * 7) & 0xFF for index in range(length))
    run.write(data_command("wverify", low + offset, payload))
    pages = write_chunks(low + offset, length, run.page, run.page)
    run.compare(f"wverify {length} B at 0x{low + offset:X} across {pages} pages, neighbours unchanged",
                run.read_array())
    before = run.counts()
    run.write(data_command("uverify", low + offset, payload))
    writes = run.counts()["write"] - before["write"]
    run.check("equal uverify programs nothing", writes == 0, f"{writes} page writes")
    changed = bytearray(payload)
    changed[length // 2] ^= 0xFF
    before = run.counts()
    run.write(data_command("uverify", low + offset, changed))
    writes = run.counts()["write"] - before["write"]
    run.check("uverify with one changed byte programs one chunk", writes == 1, f"{writes} page writes")
    run.compare("array after uverify", run.read_array())
    if args.model == "zetta" and (low, size) == (0, run.capacity) and run.current_supported:
        last = run.capacity - 1
        run.write(data_command("wverify", 0, bytes([0x3C])))
        run.write(data_command("wverify", last, bytes([0xC3])))
        run.validated(f"read {last} 1", payload=bytes(run.shadow[last:]))
        run.validated("current 2", current_address=0, payload=bytes(run.shadow[0:2]))
        run.check("current read wraps from the last byte to 0x0", True,
                  f"0x{last:X}=0xC3, then 0x{run.shadow[0]:02X} 0x{run.shadow[1]:02X}")
    else:
        run.skip("current read wrap", "needs model zetta, a whole-array window and current-read support")
    suites = [f"rw_suite 0x{low:X} {size} confirm", f"xfer_demo 0x{low:X} {size} confirm",
              f"stress_mix 0x{low:X} {size} {args.scratch_rounds} confirm",
              f"randbench 0x{low:X} {size} {args.scratch_rounds} confirm"]
    if size >= 28:
        suites.extend(f"typed_demo 0x{start:X} confirm" for start in sorted({low, low + size - 28}))
    else:
        run.skip("typed_demo", "needs a scratch window of at least 28 bytes")
    for command in suites:
        started = run.clock()
        evidence = run.validated(command)
        seconds = run.clock() - started
        primary = re.search(r"^Scratch metrics: .*?\bprimary-ms=([0-9]+)", run.text, re.M)
        run.metrics[command.split()[0] + "_" + command.split()[1]] = {
            "checks": hil.number(evidence["suite"]["checks"]), "primary_ms": int(primary[1]) if primary else None,
            "host_s": round(seconds, 3)}
        run.compare(f"{command} restored its window", run.read_array())


# ---------------------------------------------------------------- procedures mode

def run_procedures(run: Run) -> None:
    run.preflight()
    run.capture_baseline()
    run.scan("scan before procedures")
    for procedure in (proc_stepping, proc_cancel, proc_deadline, proc_timed, proc_update, proc_coverage,
                      proc_stop, proc_recovery, proc_absent, proc_tight_timeout, proc_alt_model):
        procedure(run)
        run.idle()
        run.section = ""
    run.finish()


def step_until_writes(run: Run, target: int, base: int, limit: int) -> tuple[int, int]:
    writes = 0
    for step in range(1, limit + 1):
        run.send("job step 1")
        writes = run.counts()["write"] - base
        if writes >= target:
            return step, writes
    return limit, writes


def check_retained(run: Run, text: str, session: int, outcome: str) -> None:
    result = terminal_record(text, "rw_suite", session)
    run.check(f"suite ends as {outcome}", result is not None and result["outcome"] == outcome, result)
    scratch = hil.fields(hil.one_line(run.send("scratch"), "Scratch:"))
    run.check("backup retained and restoration required",
              scratch.get("backup") == "retained" and scratch.get("restore-required") == "yes",
              f"backup={scratch.get('backup')} restore-required={scratch.get('restore-required')}")
    low = run.window[0]
    text = run.send(f"writebyte 0x{low:X} 0x{run.baseline[low]:02X}")
    run.check("other writes refused while the backup is retained", "BUSY" in error_names(text) and
              accepted_session(text, "writebyte") is None, text.strip()[-160:])


def restore_retained(run: Run) -> None:
    text = run.send("restore confirm")
    hil.terminal_evidence("restore confirm", text)
    scratch = hil.fields(hil.one_line(text, "Scratch:"))
    run.check("restore confirm verifies the original bytes", RESTORED in text and scratch.get("backup") == "none"
              and scratch.get("restore") == "OK", f"restore={scratch.get('restore')}")
    run.compare("array equals the host copy after restore", run.read_array())


def proc_stepping(run: Run) -> None:
    run.section = "P1 admission and stepping"
    length = min(run.capacity, 256)
    chunk = hil.number(run.transport["read-chunk"])
    run.job_auto(0)
    base = run.counts()["attempts"]
    text = run.send(f"read 0 {length}", asynchronous=False)
    session = accepted_session(text, "read")
    run.check("read admitted with automatic polling off", session is not None and
              terminal_record(text, "read") is None, f"session={session}")
    run.check("admission issued no transfer", ok_status(run.send(f"xfer_assert {base}")))
    run.send("job step 0")
    run.check("zero-budget step issued no transfer", ok_status(run.send(f"xfer_assert {base}")))
    outputs, issued, result, step = [], base, None, 0
    for step in range(1, math.ceil(length / chunk) + 5):
        outputs.append(run.send("job step 1"))
        result = terminal_record(outputs[-1], "read", session)
        attempts = run.counts()["attempts"]
        if attempts - issued > 1:
            run.check(f"step {step} issued at most one transfer", False, f"{attempts - issued} transfers")
        issued = attempts
        if result:
            break
    run.check("each positive step issued at most one transfer", True, f"{step} steps, {issued - base} transfers")
    run.check("read completed by stepping", result is not None and result["outcome"] == "SUCCESS", result)
    payload = hil.parse_payload("".join(outputs), 0, length)
    run.check("stepped read matches the host copy", payload == bytes(run.shadow[:length]))
    job = hil.fields(hil.one_line(run.send("job"), "CLI job:"))
    run.check("final job session matches admission", job.get("active") == "0" and job.get("command") == "read"
              and job.get("session") == str(session), job)
    run.job_auto(1)


def proc_cancel(run: Run) -> None:
    run.section = "P2 cancel after the first page write"
    if not run.window:
        return run.skip("procedure", "--allow-write not given")
    low, size = run.window
    limit = 4 * math.ceil(size / hil.number(run.transport["read-chunk"])) + 16
    run.job_auto(0)
    base = run.counts()["write"]
    text = run.send(f"rw_suite 0x{low:X} {size} confirm", asynchronous=False)
    session = accepted_session(text, "rw_suite")
    run.check("scratch suite admitted", session is not None, f"session={session}")
    steps, writes = step_until_writes(run, 1, base, limit)
    run.check("stepped to the first page write", writes == 1, f"{steps} steps, {writes} page writes")
    text = run.send("job cancel")
    transfer = hil.fields(hil.one_line(text, "Transfer:"))
    after = run.counts()["write"]
    check_retained(run, text, session, "CANCELLED")
    for _ in range(10):
        run.send("job step 1")
    writes = run.counts()["write"] - after
    run.check("no programming after cancel", writes == 0,
              f"{writes} page writes; cancelled transfer accepted={transfer.get('accepted')} commit={transfer.get('commit')}")
    run.job_auto(1)
    restore_retained(run)


def proc_deadline(run: Run) -> None:
    run.section = "P3 deadline and owner timeout"
    length = min(run.capacity, 256)
    run.job_auto(0)
    run.expect("deadline 1", r"^Deadline: ms=1\b")
    text = run.send_settled(f"read 0 {length}", 0.2)
    session = accepted_session(text, "read")
    result = terminal_record(text, "read", session)
    run.check("whole-command deadline ends the read as TIMED_OUT", session is not None and result is not None
              and result["outcome"] == "TIMED_OUT", result)
    transfer = hil.fields(hil.one_line(text, "Transfer:"))
    run.check("timed-out read reports its physical progress", transfer.get("state") == "TIMED_OUT",
              f"completed={transfer.get('completed')} of {transfer.get('requested')}")
    run.expect("deadline 0", r"^Deadline: ms=0\b")
    if not run.window:
        run.job_auto(1)
        return run.skip("job timeout during programming", "--allow-write not given")
    low, size = run.window
    limit = 8 * math.ceil(size / hil.number(run.transport["read-chunk"])) + 32
    base = run.counts()["write"]
    text = run.send(f"rw_suite 0x{low:X} {size} confirm", asynchronous=False)
    session = accepted_session(text, "rw_suite")
    steps, writes = step_until_writes(run, 2, base, limit)
    run.check("stepped into scratch programming", session is not None and writes == 2,
              f"{steps} steps, {writes} page writes")
    text = run.send("job timeout")
    check_retained(run, text, session, "TIMED_OUT")
    run.job_auto(1)
    restore_retained(run)


def proc_timed(run: Run) -> None:
    run.section = "P4 timed write wait and chunk limits"
    if not run.window:
        return run.skip("procedure", "--allow-write not given")
    low, size = run.window
    staged = run.staged
    preset = staged["write_cycle_ms"]
    run.expect("end", r"^Driver released")
    if staged["writecycle"] == 0 and preset >= 2:
        text = run.send(f"writecycle {preset - 1}")
        run.check("write-cycle override shorter than the preset is rejected", "INVALID_PARAM" in error_names(text))
    else:
        run.skip("short write-cycle override", "preset unknown while an override is staged")
    tx, rx, cycle = staged["word_address"] + 3, 3, 2 * preset
    for command in ("ackpoll 0", f"limits {tx} {rx}", f"writecycle {cycle}"):
        run.expect(command, r"^Staged:")
    run.expect_ok("begin")
    run.capture_health()
    run.settings()
    payload = hil.number(run.transport["write-payload"])
    run.check("timed mode and small limits active", run.transport.get("ack-polling") == "no" and
              run.transport.get("tx") == str(tx) and run.transport.get("rx") == str(rx), run.transport)
    expected = write_chunks(low, size, run.page, payload)
    before = run.counts()
    run.write(f"fillverify 0x{low:X} 0xC5 {size}")
    elapsed = run.elapsed_ms()
    after = run.counts()
    writes, probes = after["write"] - before["write"], after["probe"] - before["probe"]
    run.check("fill split at page and payload limits", writes == expected,
              f"{writes} writes of at most {payload} bytes, expected {expected}")
    run.check("timed mode sends no ACK-poll probes", probes == 0, f"{probes} probes")
    run.check("job time covers every timed write cycle", elapsed >= writes * cycle,
              f"firmware elapsed {elapsed} ms for {writes} x {cycle} ms")
    run.compare("array after timed fill", run.read_array())
    run.validated(f"rw_suite 0x{low:X} {size} confirm")
    run.compare("rw_suite under small limits restored its window", run.read_array())
    run.expect("end", r"^Driver released")
    for command in (f"ackpoll {int(staged['ackpoll'])}", f"limits {staged['tx']} {staged['rx']}",
                    f"writecycle {staged['writecycle']}"):
        run.expect(command, r"^Staged:")
    run.expect_ok("begin")
    run.capture_health()
    run.settings()
    run.check("protocol settings restored", staged_settings(run.text) == staged, run.transport)


def proc_update(run: Run) -> None:
    run.section = "P5 equal update"
    if not run.window:
        return run.skip("procedure", "--allow-write not given")
    low, size = run.window
    data = bytes(run.shadow[low:low + min(16, size)])
    before = run.counts()
    run.write(data_command("update", low, data))
    writes = run.counts()["write"] - before["write"]
    run.check("equal update programs nothing", writes == 0, f"{writes} page writes")
    changed = bytearray(data)
    changed[len(data) // 2] ^= 0xFF
    before = run.counts()
    run.write(data_command("uverify", low, changed))
    writes = run.counts()["write"] - before["write"]
    run.check("one changed chunk programs once", writes == 1, f"{writes} page writes")
    run.compare("array after update", run.read_array())


def proc_coverage(run: Run) -> None:
    run.section = "P6 command coverage"
    address = 0
    text = run.send(f"readbyte 0x{address:X}")
    hil.terminal_evidence(f"readbyte {address}", text)
    run.check("readbyte", hil.parse_payload(text, address, 1) == bytes(run.shadow[address:address + 1]))
    expected = bytes(run.shadow[address:address + 4])
    text = run.send(data_command("verify", address, expected))
    hil.terminal_evidence("verify", text)
    hil.transfer_evidence(text, 4, "VERIFY", address)
    run.check("verify reports a match", True)
    wrong = expected[:3] + bytes([expected[3] ^ 0x01])
    text = run.send(data_command("verify", address, wrong))
    result = terminal_record(text, "verify")
    run.check("verify reports a mismatch at the changed offset", result is not None and result["outcome"] == "FAILED"
              and result["status"] == "VERIFY_MISMATCH" and re.search(r"^Mismatch: offset=3\b", text, re.M), result)
    run.validated(f"crc 0 {run.capacity}", crc=zlib.crc32(run.shadow))
    run.check("crc equals the host CRC32", True)
    length = min(8, run.capacity)
    run.validated(f"watch 0 {length} 5 20", array_payload=bytes(run.shadow))
    run.check("watch samples match the host copy", True)
    for address in sorted({run.page - 1, run.capacity - 1}):
        run.validated(f"page {address}")
    run.check("page encodings match the selected geometry", True)
    text = run.send("wp")
    state = re.search(r"^WP pin: (protected|writable)\b", text, re.M)
    run.check("wp reports a pin state or UNSUPPORTED", state or error_names(text) == ["UNSUPPORTED"],
              state[1] if state else "UNSUPPORTED")
    text = run.send("variants")
    run.check("variants lists the selected model", re.search(rf"^  {re.escape(run.args.model)} ", text, re.M))
    if not run.window or run.window[1] < 8:
        return run.skip("write commands", "needs --allow-write and a window of at least 8 bytes")
    low, size = run.window
    run.write(data_command("writebyte", low, b"A"))
    run.write(data_command("write", low + 1, b"BCD\x00"))
    count = min(20, size - 5)
    run.write(f"fill 0x{low + 5:X} 0x7E {count}")
    text = run.send(f"readbyte 0x{low:X}")
    run.check("readbyte after writebyte", hil.parse_payload(text, low, 1) == b"A")
    text = run.send(f"text 0x{low:X} 4")
    hil.terminal_evidence("text", text)
    run.check("text shows ABCD", re.search(rf'^{low:05X}: "ABCD"$', text, re.M))
    text = run.send(f"strings 0 {run.capacity} 3")
    hil.terminal_evidence("strings", text)
    run.check("strings finds ABCD", "ABCD" in text)
    run.compare("array after write, writebyte and fill", run.read_array())


def proc_stop(run: Run) -> None:
    run.section = "P7 stop"
    text = run.send_settled("stress 10000 10", 0.5, follow="stop")
    session = accepted_session(text, "stress")
    run.check("long stress admitted", session is not None, f"session={session}")
    result = terminal_record(text, "stress", session)
    stopped = re.search(r"^Stress stopped: ok=([0-9]+) fail=([0-9]+)$", text, re.M)
    run.check("stop ends the stress before its target", result is not None and result["outcome"] == "CANCELLED"
              and stopped is not None and int(stopped[1]) < 10000 and stopped[2] == "0",
              stopped[0] if stopped else result)
    first = run.counts()["attempts"]
    run.sleep(0.3)
    second = run.counts()["attempts"]
    run.check("no transfers after stop", second == first, f"{first} -> {second}")


def proc_recovery(run: Run) -> None:
    run.section = "P8 recovery"
    seed, _ = choose_seed(run.shadow, 1)
    run.validated(f"read {seed} 1", payload=bytes(run.shadow[seed:seed + 1]))
    run.expect_ok("recover")
    run.capture_health()
    known, pointer = current_pointer(run.send("settings"))
    if known:
        run.validated("current 1", current_address=pointer, payload=bytes(run.shadow[pointer:pointer + 1]))
        run.check("current read after recover matches the reported pointer", True, f"pointer=0x{pointer:X}")
    else:
        run.check("current read refused after recover cleared the pointer",
                  "INVALID_PARAM" in error_names(run.send("current 1")))
    text = run.send("iface_reset")
    if error_names(text) == ["UNSUPPORTED"]:
        run.skip("iface_reset", "application has no bus recovery adapter")
    else:
        settle = re.search(r"^Bus recovery settling for ([0-9]+) ms", text, re.M)
        run.check("iface_reset on the idle bus", ok_status(text) and settle is not None, text.strip()[-160:])
        run.sleep(int(settle[1]) / 1000 + 0.05)
        known, _ = current_pointer(run.send("settings"))
        refused = "INVALID_PARAM" in error_names(run.send("current 1"))
        run.check("iface_reset invalidates the current pointer", not known and refused)
        run.capture_health()
    run.compare("array unchanged after recovery", run.read_array())
    run.scan("scan after recovery")


def proc_absent(run: Run) -> None:
    run.section = "P9 absent target"
    absent = run.args.absent_address
    if absent is None:
        return run.skip("procedure", "--absent-address not given")
    run.check("absent address did not ACK the scan", absent not in run.first_scan, f"0x{absent:02X}")
    run.expect("end", r"^Driver released")
    run.expect(f"addr 0x{absent:02X}", r"^Staged:")
    run.expect("offline 3", r"^Staged:")
    text = run.send("begin")
    run.check("begin at the absent address reports an address NACK", "I2C_NACK_ADDR" in error_names(text),
              error_names(text))
    statuses = []
    for _ in range(4):
        result = terminal_record(run.send("read 0 1"), "read")
        hil.require(result is not None and result["outcome"] == "FAILED", f"read at an absent address returned {result}")
        statuses.append(result["status"])
    health = hil.fields(hil.one_line(run.send("health"), "Health:"))
    run.check("health goes OFFLINE after the failure threshold", health.get("state") == "OFFLINE",
              f"state={health.get('state')} consec={health.get('consec')} read statuses={statuses}")
    run.rebind(address=run.args.address, offline=run.staged["offline"])
    run.compare("array unchanged after rebind", run.read_array())


def proc_tight_timeout(run: Run) -> None:
    run.section = "P10 tight transaction timeout"
    value = run.args.tight_timeout_ms
    if value is None:
        return run.skip("procedure", "--tight-timeout-ms not given")
    run.rebind(timeout=value)
    run.validated("selftest", crc=zlib.crc32(run.shadow))
    run.check(f"selftest with a {value} ms timeout", True)
    if run.window:
        low, size = run.window
        run.write(f"fillverify 0x{low:X} 0x99 {min(run.page, size)}")
        run.check(f"verified fill with a {value} ms timeout", True)
    run.rebind(timeout=run.staged["timeout"])
    run.compare("array after the tight timeout", run.read_array())


def proc_alt_model(run: Run) -> None:
    run.section = "P11 alternative profile"
    model = run.args.alt_model
    if model is None:
        return run.skip("procedure", "--alt-model not given")
    run.rebind(model=model, address=run.args.address)
    run.settings(model=model)
    run.check(f"{model} bound at 0x{run.args.address:02X}", True)
    run.validated("selftest", crc=zlib.crc32(run.shadow), model=model)
    run.check(f"{model} selftest CRC equals the host copy", True)
    start = first_page_crossing(*run.window, hil.profile_page_size(model)) if run.window else None
    if start is not None:
        run.write(data_command("wverify", start, b"\x01\x02\x03\x04"))
        run.check(f"page-crossing wverify under {model}", True, f"0x{start:X}")
    else:
        run.skip("page-crossing wverify", "needs --allow-write and a window that crosses a page boundary")
    run.rebind(model=run.args.model, address=run.args.address)
    run.settings()
    run.compare(f"array after {model}", run.read_array())


# ---------------------------------------------------------------- soak mode

def run_soak(run: Run, events) -> None:
    args = run.args
    run.preflight()
    run.capture_baseline()
    low, size = run.window
    rnd = random.Random(args.seed)
    stats = Counter()
    soak = run.report["soak"] = {"requested_s": args.seconds, "seed": args.seed, "cycles": 0, "stats": stats}
    started = run.clock()
    next_checkpoint, next_progress, next_save, cycle = started, started + 60, started + 30, 0

    def event(**row):
        events.write(json.dumps(dict(t=round(run.clock() - started, 3), **row)) + "\n")
        events.flush()

    event(kind="start", crc=f"0x{zlib.crc32(run.shadow):08X}", seed=args.seed)
    try:
        while run.clock() - started < args.seconds:
            now = run.clock()
            if now >= next_checkpoint:
                next_checkpoint = now + args.scan_interval
                run.scan(f"checkpoint scan at {now - started:.0f} s")
                run.health()
                counts = run.counts()
                if run.console is not None:
                    run.console = run.validated("console", console_previous=run.console)["console"]
                event(kind="checkpoint", cycle=cycle, transfers=counts, stats=dict(stats))
            cycle += 1
            op = rnd.choice(SOAK_OPS)
            command = soak_step(run, rnd, op, stats, low, size)
            event(kind="cycle", cycle=cycle, op=op, command=command)
            stats[f"op_{op}"] += 1
            soak["cycles"] = cycle
            now = run.clock()
            if now >= next_progress:
                next_progress = now + 60
                run.echo(f"[{(now - started) / 60:5.1f} min] cycles={cycle} programmed={stats['bytes_programmed']} "
                         f"read={stats['bytes_read']} suite-checks={stats['suite_checks']}")
            if now >= next_save:
                next_save = now + 30
                soak["elapsed_s"] = round(now - started, 1)
                run.save()
    finally:
        soak["elapsed_s"] = round(run.clock() - started, 1)
        soak["duration_met"] = soak["elapsed_s"] >= args.seconds
        event(kind="end", cycles=cycle, stats=dict(stats))
    run.check("soak duration", soak["duration_met"], f"{soak['elapsed_s']} s, {cycle} cycles")
    run.transport_metrics()
    run.finish()


def soak_step(run: Run, rnd: random.Random, op: str, stats: Counter, low: int, size: int) -> str:
    end = low + size
    if op == "fill":
        start = rnd.randrange(low, end)
        count = rnd.randint(1, end - start)
        command = f"fillverify 0x{start:X} 0x{rnd.randrange(256):02X} {count}"
        run.write(command)
        stats["bytes_programmed"] += count
    elif op in ("wverify", "write", "uverify"):
        count = rnd.randint(1, min(MAX_DATA_BYTES, size))
        start = rnd.randrange(low, end - count + 1)
        if op == "uverify":
            data = bytearray(run.shadow[start:start + count])
            for _ in range(rnd.randint(0, 3)):
                data[rnd.randrange(count)] = rnd.randrange(256)
        else:
            data = bytes(rnd.randrange(256) for _ in range(count))
        command = data_command(op, start, bytes(data))
        run.write(command)
        stats["bytes_programmed" if op != "uverify" else "bytes_updated"] += count
    elif op in ("randbench", "stress_mix", "rw_suite"):
        count = rnd.choice([value for value in (8, 16, 32, 64, 128, 256) if value <= size] or [size])
        start = rnd.randrange(low, end - count + 1)
        rounds = {"randbench": rnd.randint(10, 200), "stress_mix": rnd.randint(1, 5), "rw_suite": None}[op]
        command = f"{op} 0x{start:X} {count}" + (f" {rounds}" if rounds else "") + " confirm"
        stats["suite_checks"] += hil.number(run.validated(command)["suite"]["checks"])
    elif op == "stress":
        rounds = rnd.randint(100, 1000)
        command = f"stress {rounds} 1"
        stats["stress_rounds"] += rounds
        stats["bytes_read"] += hil.number(run.validated(command)["metrics"]["bytes"])
        return command
    elif op == "selftest":
        command = "selftest"
        run.validated(command, crc=zlib.crc32(run.shadow))
        stats["bytes_read"] += run.capacity
        return command
    else:
        start = rnd.randrange(0, run.capacity)
        count = rnd.randint(1, min(256, run.capacity - start))
        command = f"read {start} {count}"
        run.validated(command, payload=bytes(run.shadow[start:start + count]))
        stats["bytes_read"] += count
        return command
    run.compare(f"array after {command}", run.read_array(), record=False)
    stats["bytes_read"] += run.capacity
    return command


# ---------------------------------------------------------------- timeout sweep

def run_timeouts(run: Run) -> None:
    args = run.args
    run.preflight()
    run.capture_baseline()
    original = run.staged["timeout"]
    rows = run.metrics["timeouts"] = []
    for value in args.timeouts:
        run.section = f"timeout {value} ms"
        run.rebind(timeout=value)
        before = run.counts()
        crc, logs, passed, reasons = zlib.crc32(run.shadow), 0, 0, Counter()
        for _ in range(args.selftests):
            text = run.send("selftest")
            logs += core_error_logs(text)
            try:
                hil.validate_output("selftest", text, context={**run.context, "crc": crc})
                passed += 1
            except hil.EvidenceError as error:
                reasons[(error_names(text) or [str(error)])[0]] += 1
        text = run.send(f"stress {args.stress} 1")
        logs += core_error_logs(text)
        stopped = re.search(r"^Stress stopped: ok=([0-9]+) fail=([0-9]+)$", text, re.M)
        try:
            hil.validate_output(f"stress {args.stress} 1", text, context=run.context)
            stress_ok = True
        except hil.EvidenceError:
            stress_ok = False
        row = {"timeout_ms": value, "selftest_pass": passed, "selftest_fail": args.selftests - passed,
               "selftest_errors": dict(reasons), "stress_ok": stress_ok,
               "stress": stopped[0] if stopped else None}
        if run.window:
            low, size = run.window
            run.write(f"fillverify 0x{low:X} 0x5A {size}")  # A failure here stops the sweep.
            run.compare("verified fill", run.read_array(), record=False)
            row["fillverify"] = "PASS"
        text = run.send("health")
        logs += core_error_logs(text)
        health = hil.fields(hil.one_line(text, "Health:"))
        after = run.counts()
        row.update(health_state=health.get("state"), health_fail=health.get("fail"),
                   transport_fail=after["fail"] - before["fail"], core_error_logs=logs)
        rows.append(row)
        run.soft("selftests and stress", row["selftest_fail"] == 0 and stress_ok,
                 f"selftest {passed}/{args.selftests}, stress {'PASS' if stress_ok else 'FAIL'}, "
                 f"health {row['health_state']}, core error logs {logs}")
    run.section = "restore timeout"
    run.rebind(timeout=original)
    run.settings()
    run.check("original timeout restored", staged_settings(run.text)["timeout"] == original, f"{original} ms")
    run.finish()


MODES = {"bench": run_bench, "procedures": run_procedures, "soak": run_soak, "timeouts": run_timeouts}


# ---------------------------------------------------------------- arguments and main

def soak_seconds(text: str) -> float:
    value = hil.soak_duration(text)
    if value <= 0:
        raise argparse.ArgumentTypeError("duration must be positive")
    return value


def parse_args(argv=None):
    common = argparse.ArgumentParser(add_help=False)
    target = common.add_argument_group("Target and serial session")
    target.add_argument("--port", required=True, help="Serial port; never guessed")
    target.add_argument("--model", required=True, choices=hil.MODELS, help="Configured profile; never autodetected")
    target.add_argument("--address", required=True, type=hil.integer, help="Strapped base address, 0x50..0x57")
    target.add_argument("--bind", action="store_true", help="Stage --model/--address and run begin first")
    target.add_argument("--bus-hz", type=hil.integer, help="Expected 'bus' frequency-hz (configuration, not a measurement)")
    target.add_argument("--expect-acks", type=address_list,
                        help="Exact full-scan ACK set, e.g. 0x2A,0x54; default: every scan equals the first")
    target.add_argument("--baud", type=hil.integer, default=115200)
    target.add_argument("--dtr", type=hil.integer, choices=(0, 1), default=0, help="1 for Arduino ESP32-S2 CDC; RTS stays 0")
    target.add_argument("--timeout", type=hil.positive_float, default=10.0, help="Synchronous command deadline, seconds")
    target.add_argument("--long-timeout", type=hil.positive_float, default=180.0, help="Asynchronous command deadline, seconds")
    scratch = common.add_argument_group("Explicit programming on disposable scratch memory")
    scratch.add_argument("--allow-write", action="store_true", help="Allow programming inside the scratch window only")
    scratch.add_argument("--scratch-address", type=hil.integer)
    scratch.add_argument("--scratch-length", type=hil.integer, help="1..256 bytes inside the configured array")
    output = common.add_argument_group("Reports")
    output.add_argument("--out", required=True, type=Path, help="Parent directory; each run creates a unique child")
    output.add_argument("--board", default="unspecified")
    output.add_argument("--chip", default="unspecified", help="Physical part marking")
    output.add_argument("--firmware", default="unspecified", help="Operator label for the flashed build")

    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    modes = parser.add_subparsers(dest="mode", required=True, metavar="MODE")
    defaults = argparse.ArgumentDefaultsHelpFormatter
    bench = modes.add_parser("bench", parents=[common], formatter_class=defaults,
                             help="Functional and speed benchmark; programming checks need --allow-write")
    bench.add_argument("--scans", type=hil.integer, default=3)
    bench.add_argument("--reads", type=hil.integer, default=20)
    bench.add_argument("--selftests", type=hil.integer, default=3)
    bench.add_argument("--stress", type=hil.integer, default=2000, help="Paired-read stress rounds")
    bench.add_argument("--scratch-rounds", type=hil.integer, default=3, help="stress_mix and randbench rounds")
    procedures = modes.add_parser("procedures", parents=[common], formatter_class=defaults,
                                  help="Scheduler, fault, configuration and command-coverage procedures")
    procedures.add_argument("--absent-address", type=hil.integer, help="EEPROM-range address with no device; enables P9")
    procedures.add_argument("--alt-model", choices=hil.MODELS, help="Same-capacity profile to bind; enables P11")
    procedures.add_argument("--tight-timeout-ms", type=hil.integer, help="Transaction timeout for P10, 1..1000")
    soak = modes.add_parser("soak", parents=[common], formatter_class=defaults,
                            help="Mixed write/read soak; requires --allow-write")
    duration = soak.add_mutually_exclusive_group(required=True)
    duration.add_argument("--seconds", type=soak_seconds)
    duration.add_argument("--hours", type=soak_seconds)
    soak.add_argument("--seed", type=hil.integer, help="Random seed; default: chosen and recorded")
    soak.add_argument("--scan-interval", type=hil.positive_float, default=300.0,
                      help="Seconds between scan/health/counter checkpoints")
    timeouts = modes.add_parser("timeouts", parents=[common], formatter_class=defaults,
                                help="Transaction-timeout sweep; verified fills need --allow-write")
    timeouts.add_argument("--timeouts", type=millisecond_list, default=[1, 2, 3, 5], help="Comma-separated ms")
    timeouts.add_argument("--selftests", type=hil.integer, default=30)
    timeouts.add_argument("--stress", type=hil.integer, default=1000)

    args = parser.parse_args(argv)
    capacity = hil.MODELS[args.model]
    banks = hil.BANK_MASKS.get(args.model, 0)
    if not 0x50 <= args.address <= 0x57 or args.address & banks:
        parser.error("--address must be 0x50..0x57 with the model's bank bits clear")
    if args.bus_hz is not None and not 1 <= args.bus_hz <= 10000000:
        parser.error("--bus-hz must be 1..10000000")
    if args.expect_acks and args.address not in args.expect_acks:
        parser.error("--expect-acks must include --address")
    if not 1 <= args.baud <= 10000000:
        parser.error("--baud is outside supported limits")
    supplied = args.scratch_address is not None or args.scratch_length is not None
    if supplied and not args.allow_write:
        parser.error("scratch arguments require --allow-write")
    if args.allow_write and (args.scratch_address is None or args.scratch_length is None):
        parser.error("--allow-write requires --scratch-address and --scratch-length")
    if args.allow_write and (not 1 <= args.scratch_length <= 256 or args.scratch_address + args.scratch_length > capacity):
        parser.error("scratch window must fit the model and contain 1..256 bytes")
    if args.mode == "bench" and not (0 <= args.scans <= 100 and 1 <= args.reads <= 1000 and 0 <= args.selftests <= 1000
                                     and 1 <= args.stress <= 10000 and 1 <= args.scratch_rounds <= 100):
        parser.error("bench counts are outside supported limits")
    if args.mode == "procedures":
        if args.absent_address is not None and (not 0x50 <= args.absent_address <= 0x57 or
                                                 args.absent_address & ~banks == args.address or
                                                 args.absent_address in (args.expect_acks or [])):
            parser.error("--absent-address must be 0x50..0x57, outside the target's banks and expected ACKs")
        if args.alt_model is not None and (args.alt_model == args.model or hil.MODELS[args.alt_model] != capacity
                                           or args.address & hil.BANK_MASKS.get(args.alt_model, 0)):
            parser.error("--alt-model must differ from --model, have the same capacity and accept --address")
        if args.tight_timeout_ms is not None and not 1 <= args.tight_timeout_ms <= 1000:
            parser.error("--tight-timeout-ms must be 1..1000")
    if args.mode == "soak":
        if not args.allow_write:
            parser.error("soak programs EEPROM; it requires --allow-write and a scratch window")
        args.seconds = args.seconds or args.hours * 3600
        if args.seed is None:
            args.seed = secrets.randbelow(2 ** 32)
    if args.mode == "timeouts" and not (0 <= args.selftests <= 1000 and 1 <= args.stress <= 10000):
        parser.error("timeout sweep counts are outside supported limits")
    return args


def open_serial(args):
    """Import pyserial only for a live run; control lines are set before opening."""
    import serial as pyserial  # type: ignore
    port = pyserial.Serial(port=None, baudrate=args.baud, timeout=0.05, write_timeout=2)
    port.dtr = bool(args.dtr)
    port.rts = False
    port.port = args.port
    port.open()
    return port


def new_report(args, argv) -> dict:
    provenance = collect_provenance(list(argv))
    try:
        provenance["sources"]["hil_bench.py"] = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()
    except OSError:
        provenance["sources"]["hil_bench.py"] = "unavailable"
    return {
        "schema_version": SCHEMA_VERSION, "tool": "hil_bench", "mode": args.mode, "outcome": "NOT_RUN",
        "finalized": False, "started_utc": dt.datetime.now(dt.timezone.utc).isoformat(),
        "model": args.model, "address": args.address, "port": args.port, "board": args.board, "chip": args.chip,
        "firmware": args.firmware, "allow_write": args.allow_write,
        "scratch_window": [args.scratch_address, args.scratch_length] if args.allow_write else None,
        "serial_executed": False, "programming_sent": False, "electrical_evidence": "NOT_RUN",
        "configuration": {key: str(value) if isinstance(value, Path) else value for key, value in vars(args).items()},
        "provenance": provenance, "checks": [], "metrics": {},
    }


def execute(args, argv, *, serial_factory=open_serial, clock=time.monotonic, sleep=time.sleep, echo=print):
    """Run one mode; return (report, directory). Exceptions become report outcomes."""
    stamp = dt.datetime.now(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    directory = args.out / f"bench-{args.mode}-{stamp}-{secrets.token_hex(4)}"
    directory.mkdir(parents=True, exist_ok=False)
    report = new_report(args, argv)
    started = clock()
    serial = run = None
    streams = []
    try:
        hil.write_json_report(directory, report)
        serial = serial_factory(args)
        if args.mode == "soak":
            transcript = hil.RotatingLog(directory / "soak-transcript.txt")
            events = hil.RotatingLog(directory / "soak-events.jsonl")
            streams.extend((transcript, events))
        else:
            transcript = (directory / "transcript.txt").open("x", encoding="utf-8", newline="\n")
            streams.append(transcript)
        session = hil.Session(serial, timeout=args.timeout, transcript=transcript)
        run = Run(session, args, directory, report, clock=clock, sleep=sleep, echo=echo)
        report.update(serial_executed=True, outcome="RUNNING")
        session.command("hilmark " + secrets.token_hex(12), asynchronous=False, allow_startup=True)
        if args.mode == "soak":
            run_soak(run, events)
        else:
            MODES[args.mode](run)
        report["outcome"] = "FAIL" if run.soft_failures else "PASS"
        if run.soft_failures:
            report["failure"] = {"command": None, "reason": f"{run.soft_failures} measured check(s) failed"}
    except hil.EvidenceError as error:
        report.update(outcome="FAIL", failure={"command": getattr(run, "last_command", None), "reason": str(error)})
    except (hil.CaptureError, ProgrammingBlocked, ImportError, OSError, KeyboardInterrupt) as error:
        report.update(outcome="INCONCLUSIVE", failure={"command": getattr(run, "last_command", None),
                                                       "reason": str(error) or "operator interrupted"})
    except Exception as error:  # noqa: BLE001 - recorded, never retried
        report.update(outcome="INCONCLUSIVE", failure={"command": getattr(run, "last_command", None),
                                                       "reason": f"unexpected tool error: {type(error).__name__}: {error}"})
    finally:
        for stream in streams:
            try:
                stream.close()
            except OSError as error:
                report.setdefault("capture_error", f"log close failed: {error}")
        if serial is not None:
            try:
                serial.close()
            except OSError as error:
                report.setdefault("capture_error", f"serial close failed: {error}")
        if run is not None:
            report["programming_sent"] = run.programmed
            if report["outcome"] != "PASS":
                report["note"] = FAILURE_NOTE
                if run.programmed and "restoration" not in report:
                    report["restoration"] = {"outcome": "NOT_SENT", "window": [args.scratch_address, args.scratch_length],
                                             "reason": "no automatic restoration after a failure"}
            try:
                run.save()
            except OSError as error:
                report.setdefault("capture_error", f"report write failed: {error}")
        report.update(finalized=True, finished_utc=dt.datetime.now(dt.timezone.utc).isoformat(),
                      duration_s=round(max(0.0, clock() - started), 3))
        try:
            hil.write_json_report(directory, report)
        except OSError as error:
            report.setdefault("capture_error", f"report write failed: {error}")
    return report, directory


def main(argv=None) -> int:
    argv = list(sys.argv[1:] if argv is None else argv)
    args = parse_args(argv)
    report, directory = execute(args, argv)
    print(f"{report['outcome']}: {directory}")
    if report.get("failure"):
        print(f"{report['failure']['command']}: {report['failure']['reason']}", file=sys.stderr)
    return {"PASS": 0, "FAIL": 1}.get(report["outcome"], 2)


if __name__ == "__main__":
    raise SystemExit(main())
