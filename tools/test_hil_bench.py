"""Offline bench-tool regressions; no serial port or hardware is used.

Unit tests cover argument validation, the programming guard, host-copy updates,
write evidence, record parsers and stop-on-failure reporting. The flow tests at
the end run only when EEPROM24CXX_CLI_HOST names a built eeprom24cxx_cli_host
executable; they drive the real CLI against its modeled EEPROM through pipes
and are not hardware evidence.
"""
from __future__ import annotations

import contextlib
import io
import json
import os
from pathlib import Path
import subprocess
import tempfile
import threading
import unittest

import hil_bench as bench
import hil_runner as hil
from test_hil_runner import Clock, FakeSerial, dump, frame, transfer


BASE = ["--port", "COM5", "--model", "zetta", "--address", "0x54", "--out", "out"]

FILL_OK = (
    "[I] OK detail=0: OK\n"
    "CLI accepted: command=fillverify session=30\n"
    "Queued; one physical transaction maximum per tick.\n"
    "[I] OK detail=0: OK\n"
    "Transfer: kind=VERIFIED_FILL state=SUCCEEDED address=0x00000 requested=8 accepted=8 completed=8 verified=8 "
    "commit=VERIFIED last-chunk-commit=ACCEPTED status=OK detail=0 request-id=2147487673\n"
    "Write: status=OK detail=0\n"
    "Verification: status=OK detail=0 match=yes\n"
    "CLI result: command=fillverify session=30 outcome=SUCCESS status=OK code=0 detail=0\n")

UVERIFY_EQUAL = (
    "CLI accepted: command=uverify session=42\n"
    "Transfer: kind=VERIFIED_UPDATE state=SUCCEEDED address=0x00005 requested=2 accepted=0 completed=2 verified=2 "
    "commit=VERIFIED last-chunk-commit=NOT_APPLICABLE status=OK detail=0 request-id=2147487685\n"
    "Write: status=OK detail=0\n"
    "Update comparison: status=OK detail=0 compared=2 skipped=2\n"
    "Verification: status=OK detail=0 match=yes\n"
    "CLI result: command=uverify session=42 outcome=SUCCESS status=OK code=0 detail=0\n")

WVERIFY_MISMATCH = (
    "CLI accepted: command=wverify session=9\n"
    "[E] VERIFY_MISMATCH detail=3: Readback differs; check WP, geometry and ownership\n"
    "Transfer: kind=VERIFIED_WRITE state=FAILED address=0x00000 requested=4 accepted=4 completed=4 verified=3 "
    "commit=INDETERMINATE last-chunk-commit=ACCEPTED status=VERIFY_MISMATCH detail=3 request-id=5\n"
    "CLI result: command=wverify session=9 outcome=FAILED status=VERIFY_MISMATCH code=16 detail=3\n")

SETTINGS = (
    "Staged: model=zetta address=0x54 timeout=50 ms tx=32 rx=32 offline-threshold=0\n"
    "Staged protocol: ack-polling=yes write-cycle-override=0 ms adapter-tx=32 adapter-rx=32 cli-deadline=0 ms\n"
    "Staged geometry: capacity=256 page=8 word-address=1 bank-bits=0 bank-shift=0 write-cycle=5 ms\n"
    "Active: bound=yes model=zetta address=0x54 capacity=256 page=8 word-address=1 bank-bits=0 bank-shift=0 write-cycle=5 ms\n"
    "Active transport: timeout=50 ms tx=32 rx=32 write-payload=8 read-chunk=32 clock=yes ack-polling=yes offline-threshold=0\n"
    "Current pointer: supported=yes known=yes address=0x00081; reset-settling=no\n")

HEALTH = (
    "Health: state=READY bound=yes consec=0 ok=4259 fail=0\n"
    "  Success rate: 100.0%\n"
    "Last: ok=15148 ms error=0 ms OK detail=0: OK\n"
    "EEPROM: write-busy-polls=32 write-cycle-pending=no ready-at=15143 ms transfer-active=no result-pending=no\n")


def parse(*argv):
    return bench.parse_args(list(argv))


def rejects(test, *argv):
    with contextlib.redirect_stderr(io.StringIO()), test.assertRaises(SystemExit):
        parse(*argv)


class FakeSession:
    """Session stand-in returning canned replies (a list replies in order); records every command."""

    def __init__(self, replies=None):
        self.replies = replies or {}
        self.commands = []
        self.framing_lost = False

    def command(self, command, *, asynchronous=None, timeout=None, allow_startup=False):
        self.commands.append(command)
        reply = self.replies.get(command, "")
        return reply.pop(0) if isinstance(reply, list) else reply


def make_run(directory, *, window=None, replies=None, baseline=bytes(range(8)) * 32, mode="bench", extra=()):
    argv = [mode, *BASE[:-1], str(directory), *extra]
    if window:
        argv += ["--allow-write", "--scratch-address", str(window[0]), "--scratch-length", str(window[1])]
    args = parse(*argv)
    report = {"checks": [], "metrics": {}}
    run = bench.Run(FakeSession(replies), args, Path(directory), report, echo=lambda *_: None)
    run.baseline, run.shadow = bytes(baseline), bytearray(baseline)
    hil.durable_write(Path(directory) / "array-before.bin", run.baseline)
    return run


class ArgumentTests(unittest.TestCase):
    def test_read_only_bench_needs_explicit_target_and_never_writes_by_default(self):
        args = parse("bench", *BASE)
        self.assertFalse(args.allow_write)
        self.assertIsNone(args.scratch_address)
        for index in (0, 2, 4, 6):
            rejects(self, "bench", *(BASE[:index] + BASE[index + 2:]))

    def test_write_opt_in_matches_runner_semantics(self):
        rejects(self, "bench", *BASE, "--scratch-address", "0", "--scratch-length", "8")
        rejects(self, "bench", *BASE, "--allow-write")
        rejects(self, "bench", *BASE, "--allow-write", "--scratch-address", "0")
        for address, length in (("0", "0"), ("0", "257"), ("0xF0", "32"), ("256", "1")):
            rejects(self, "bench", *BASE, "--allow-write", "--scratch-address", address, "--scratch-length", length)
        args = parse("bench", *BASE, "--allow-write", "--scratch-address", "0xE0", "--scratch-length", "32")
        self.assertEqual((args.scratch_address, args.scratch_length), (0xE0, 32))

    def test_soak_always_needs_write_opt_in_and_a_duration(self):
        window = ["--allow-write", "--scratch-address", "0", "--scratch-length", "64"]
        rejects(self, "soak", *BASE, "--seconds", "60")
        rejects(self, "soak", *BASE, *window)
        rejects(self, "soak", *BASE, *window, "--seconds", "0")
        rejects(self, "soak", *BASE, *window, "--seconds", "1", "--hours", "1")
        args = parse("soak", *BASE, *window, "--hours", "0.5")
        self.assertEqual(args.seconds, 1800)
        self.assertTrue(0 <= args.seed < 2 ** 32)
        self.assertEqual(parse("soak", *BASE, *window, "--seconds", "5", "--seed", "24").seed, 24)

    def test_addresses_and_expected_acks(self):
        rejects(self, "bench", *BASE[:4], "0x4F", *BASE[6:])
        rejects(self, "bench", "--port", "COM5", "--model", "24c04", "--address", "0x51", "--out", "out")
        args = parse("bench", *BASE, "--expect-acks", "0x2A, 0x54,0x3C")
        self.assertEqual(args.expect_acks, [0x2A, 0x3C, 0x54])
        for value in ("0x2A", "0x54,0x54", "0x54,0x80", "0x54,x"):
            rejects(self, "bench", *BASE, "--expect-acks", value)

    def test_procedure_options_are_validated_against_the_target(self):
        self.assertEqual(parse("procedures", *BASE, "--absent-address", "0x55").absent_address, 0x55)
        rejects(self, "procedures", *BASE, "--absent-address", "0x54")
        rejects(self, "procedures", *BASE, "--absent-address", "0x48")
        rejects(self, "procedures", *BASE, "--expect-acks", "0x54,0x55", "--absent-address", "0x55")
        rejects(self, "procedures", "--port", "COM5", "--model", "24c04", "--address", "0x54", "--out", "o",
                "--absent-address", "0x55")
        self.assertEqual(parse("procedures", *BASE, "--alt-model", "24c02").alt_model, "24c02")
        for model in ("zetta", "24c04", "24c01"):
            rejects(self, "procedures", *BASE, "--alt-model", model)
        rejects(self, "procedures", *BASE, "--tight-timeout-ms", "0")
        rejects(self, "procedures", *BASE, "--tight-timeout-ms", "1001")

    def test_timeout_sweep_list(self):
        self.assertEqual(parse("timeouts", *BASE).timeouts, [1, 2, 3, 5])
        self.assertEqual(parse("timeouts", *BASE, "--timeouts", "5, 50").timeouts, [5, 50])
        for value in ("0", "1,1", "a", "1001", ""):
            rejects(self, "timeouts", *BASE, "--timeouts", value)


class GuardTests(unittest.TestCase):
    PROGRAMMING = ("write 0 1", "writebyte 0 1", "wverify 0 1", "fill 0 1 4", "fillverify 0 0 4", "update 0 1",
                   "uverify 0 1", "rw_suite 0 8 confirm", "xfer_demo 0 8 confirm", "stress_mix 0 8 1 confirm",
                   "randbench 0 8 1 confirm", "typed_demo 0 confirm", "restore confirm")
    READ_ONLY = ("read 0 256", "verify 0 1", "crc 0 256", "selftest", "scan", "current 1", "stress 10 1",
                 "readbyte 0", "text 0 4", "strings 0 256 3", "watch 0 8 5 20", "job step 1", "begin")

    def test_read_only_runs_refuse_every_programming_command(self):
        for command in self.PROGRAMMING:
            with self.subTest(command=command), self.assertRaises(bench.ProgrammingBlocked):
                bench.guard_programming(command, None)
        for command in self.READ_ONLY:
            bench.guard_programming(command, None)

    def test_programming_is_confined_to_the_scratch_window(self):
        window = (8, 16)
        for command in ("wverify 8 1", "fill 20 0 4", "rw_suite 8 16 confirm", "write 0x17 1", "restore confirm"):
            bench.guard_programming(command, window)
        for command in ("wverify 7 1 2", "fill 20 0 5", "typed_demo 8 confirm", "rw_suite 8 17 confirm",
                        "write 0x18 1", "fill 8", "fillverify 8 0 0"):
            with self.subTest(command=command), self.assertRaises(bench.ProgrammingBlocked):
                bench.guard_programming(command, window)

    def test_run_refuses_on_the_host_before_any_serial_traffic(self):
        with tempfile.TemporaryDirectory() as directory:
            run = make_run(directory)
            with self.assertRaises(bench.ProgrammingBlocked):
                run.send("fillverify 0 0x00 4")
            self.assertEqual(run.session.commands, [])
            self.assertFalse(run.programmed)

    def test_programming_requires_the_saved_preimage(self):
        with tempfile.TemporaryDirectory() as directory:
            run = make_run(directory, window=(0, 8), replies={"fillverify 0x0 0x55 8": FILL_OK})
            (Path(directory) / "array-before.bin").write_bytes(b"changed")
            with self.assertRaises(hil.EvidenceError):
                run.write("fillverify 0x0 0x55 8")
            self.assertEqual(run.session.commands, [])


class HostCopyTests(unittest.TestCase):
    def test_written_bytes_and_data_commands(self):
        self.assertEqual(bench.written_bytes("fillverify 0x10 0x5A 3"), (0x10, b"ZZZ"))
        self.assertEqual(bench.written_bytes("fill 4 255 2"), (4, b"\xff\xff"))
        self.assertEqual(bench.written_bytes("wverify 0x05 0x30 0x37"), (5, b"07"))
        self.assertEqual(bench.written_bytes("writebyte 0x90 0x41"), (0x90, b"A"))
        self.assertEqual(bench.written_bytes("uverify 1 2 3"), (1, b"\x02\x03"))
        self.assertEqual(bench.data_command("wverify", 0x91, b"BC"), "wverify 0x91 0x42 0x43")
        for data in (b"", bytes(33)):
            with self.assertRaises(ValueError):
                bench.data_command("write", 0, data)
        with self.assertRaises(ValueError):
            bench.written_bytes("rw_suite 0 8 confirm")

    def test_restore_commands_cover_the_window_exactly_with_verified_updates(self):
        data = bytes(range(70))
        commands = bench.restore_commands(0x10, data)
        self.assertEqual([command.split()[:2] for command in commands],
                         [["uverify", "0x10"], ["uverify", "0x30"], ["uverify", "0x50"]])
        rebuilt = bytearray(0x10 + len(data))
        for command in commands:
            address, values = bench.written_bytes(command)
            rebuilt[address:address + len(values)] = values
        self.assertEqual(bytes(rebuilt[0x10:]), data)

    def test_write_chunks_split_at_pages_and_payload(self):
        self.assertEqual(bench.write_chunks(0, 64, 8, 3), 24)
        self.assertEqual(bench.write_chunks(5, 32, 8, 8), 5)
        self.assertEqual(bench.write_chunks(0, 256, 8, 8), 32)
        self.assertEqual(bench.write_chunks(7, 1, 8, 8), 1)
        self.assertEqual(bench.write_chunks(0, 256, 128, 128), 2)

    def test_seed_selection_reports_when_data_cannot_prove_the_pointer(self):
        self.assertEqual(bench.choose_seed(bytes([0xFF]) * 256, 4), (128, False))
        seed, distinct = bench.choose_seed(bytes(range(256)), 4)
        self.assertTrue(distinct)
        self.assertEqual(seed, 128)
        data = bytes([0x5A] * 128 + [1, 2, 3, 4, 5, 6] + [0x5A] * 122)
        seed, distinct = bench.choose_seed(data, 4)
        self.assertTrue(distinct)
        target = data[seed + 1:seed + 5]
        self.assertNotIn(target, (data[seed:seed + 4], data[seed + 2:seed + 6], data[0:4]))

    def test_page_crossing_inside_the_window(self):
        self.assertEqual(bench.first_page_crossing(0, 64, 8), 6)
        self.assertEqual(bench.first_page_crossing(0x40, 64, 16), 0x4E)
        self.assertIsNone(bench.first_page_crossing(0, 4, 8))
        self.assertIsNone(bench.first_page_crossing(6, 3, 8))

    def test_host_copy_changes_only_after_complete_write_evidence(self):
        with tempfile.TemporaryDirectory() as directory:
            run = make_run(directory, window=(0, 8), replies={"fillverify 0x0 0x55 8": FILL_OK,
                                                              "wverify 0x0 0x01 0x02 0x03 0x04": WVERIFY_MISMATCH})
            run.write("fillverify 0x0 0x55 8")
            self.assertEqual(bytes(run.shadow[:8]), b"U" * 8)
            self.assertTrue(run.programmed)
            with self.assertRaises(hil.EvidenceError):
                run.write("wverify 0x0 0x01 0x02 0x03 0x04")
            self.assertEqual(bytes(run.shadow[:8]), b"U" * 8)

    def test_compare_records_the_first_differing_offsets_and_stops(self):
        with tempfile.TemporaryDirectory() as directory:
            run = make_run(directory)
            got = bytearray(run.shadow)
            got[3] ^= 1
            got[200] ^= 1
            with self.assertRaises(hil.EvidenceError):
                run.compare("array", bytes(got))
            self.assertEqual(run.report["checks"][-1]["outcome"], "FAIL")
            self.assertIn("2 bytes differ", run.report["checks"][-1]["detail"])
            self.assertIn("0xc8", run.report["checks"][-1]["detail"])
            run.compare("quiet", bytes(run.shadow), record=False)
            self.assertEqual(len(run.report["checks"]), 1)


class EvidenceTests(unittest.TestCase):
    def test_write_evidence_accepts_complete_success(self):
        evidence = bench.write_evidence("fillverify 0x0 0x55 8", FILL_OK)
        self.assertEqual(evidence["transfer"]["kind"], "VERIFIED_FILL")
        bench.write_evidence("uverify 0x05 0x30 0x37", UVERIFY_EQUAL)

    def test_write_evidence_rejects_failure_mismatch_or_reset(self):
        cases = (("fillverify 0x0 0x55 16", FILL_OK), ("fillverify 0x8 0x55 8", FILL_OK),
                 ("fill 0x0 0x55 8", FILL_OK), ("wverify 0x0 0x01 0x02 0x03 0x04", WVERIFY_MISMATCH),
                 ("fillverify 0x0 0x55 8", FILL_OK.replace("match=yes", "match=no")),
                 ("fillverify 0x0 0x55 8", "ESP-ROM:esp32s3\n" + FILL_OK),
                 ("fillverify 0x0 0x55 8", FILL_OK.replace("CLI result", "CLI rezult")))
        for command, text in cases:
            with self.subTest(command=command, text=text[:40]), self.assertRaises(hil.EvidenceError):
                bench.write_evidence(command, text)


class ParserTests(unittest.TestCase):
    def test_settings_pointer_and_counters(self):
        self.assertEqual(bench.staged_settings(SETTINGS), {
            "timeout": 50, "tx": 32, "rx": 32, "offline": 0, "ackpoll": True, "writecycle": 0,
            "write_cycle_ms": 5, "word_address": 1})
        self.assertEqual(bench.current_pointer(SETTINGS), (True, 0x81))
        self.assertEqual(bench.current_pointer(SETTINGS.replace("known=yes", "known=no")), (False, 0x81))
        self.assertEqual(bench.timing_ms("CLI job: active=0\nCLI timing: deadline-ms=0 elapsed-ms=105\n"), 105)
        self.assertEqual(bench.transfer_counts("Transfers: attempts=4 read=1 write=2 probe=1 ok=3 fail=1\n"),
                         {"attempts": 4, "read": 1, "write": 2, "probe": 1, "ok": 3, "fail": 1})
        self.assertEqual(bench.busy_polls(HEALTH), 32)
        with self.assertRaises(hil.EvidenceError):
            bench.timing_ms("CLI timing: elapsed-ms=1\nCLI timing: elapsed-ms=2\n")

    def test_terminal_admission_and_status_lines(self):
        text = frame("read", session=82)
        self.assertEqual(bench.accepted_session(text, "read"), 82)
        self.assertEqual(bench.terminal_record(text, "read", 82)["outcome"], "SUCCESS")
        self.assertIsNone(bench.terminal_record(text, "read", 81))
        self.assertIsNone(bench.terminal_record(text, "stress"))
        with self.assertRaises(hil.EvidenceError):
            bench.terminal_record(text + text, "read")
        self.assertTrue(bench.ok_status("[I] OK detail=0: OK\n"))
        self.assertFalse(bench.ok_status("[I] OK detail=0: OK\n[E] BUSY detail=0: work active\n"))
        self.assertEqual(bench.error_names("[E] INVALID_PARAM detail=0: x\n> [E] BUSY detail=0: y\n"),
                         ["INVALID_PARAM", "BUSY"])

    def test_core_error_logs_are_counted_but_cli_errors_are_not(self):
        text = ("[ 84840][E][esp32-hal-i2c-ng.c:372] i2cWriteReadNonStop(): failed: [259] ESP_ERR_INVALID_STATE\n"
                "[ 84851][E][Wire.cpp:532] requestFrom(): i2cWriteReadNonStop returned Error 259\n"
                "[E] I2C_ERROR detail=0: I2C transaction failed\n")
        self.assertEqual(bench.core_error_logs(text), 2)
        self.assertEqual(bench.error_names(text), ["I2C_ERROR"])

    def test_summary(self):
        self.assertEqual(bench.summary_ms([11, 12, 13]), {"count": 3, "min": 11, "max": 13, "mean": 12.0})
        self.assertEqual(bench.summary_ms([]), {"count": 0})


class ClosableSerial(FakeSerial):
    def close(self):
        self.closed = True


class AbsentTargetTests(unittest.TestCase):
    STAGED = "Staged: model=zetta address=0x55 timeout=50 ms tx=32 rx=32 offline-threshold=3\n"
    FAILED_READ = ("CLI accepted: command=read session=110\n[E] I2C_ERROR detail=0: I2C transaction failed\n"
                   "Transfer: kind=READ state=FAILED address=0x00000 requested=1 accepted=0 completed=0 verified=0 "
                   "commit=NOT_APPLICABLE last-chunk-commit=NOT_APPLICABLE status=I2C_ERROR detail=0 request-id=9\n"
                   "CLI result: command=read session=110 outcome=FAILED status=I2C_ERROR code=3 detail=0\n")

    def replies(self, begin_reply, offline_health):
        baseline = bytes(range(8)) * 32
        return {
            "end": "Driver released; bus unchanged.\n", "addr 0x55": self.STAGED, "offline 3": self.STAGED,
            "addr 0x54": self.STAGED, "offline 0": self.STAGED, "begin": [begin_reply, "[I] OK detail=0: OK\n"],
            "read 0 1": self.FAILED_READ,
            "health": [HEALTH.replace("state=READY", offline_health).replace("fail=0", "fail=5"), HEALTH],
            "read 0 256": frame("read", dump(baseline) + transfer(256)),
        }

    def procedure(self, replies):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        run = make_run(directory.name, replies=replies, mode="procedures", extra=("--absent-address", "0x55"))
        run.first_scan, run.staged = {0x54}, {"offline": 0}
        return run

    def test_nack_reads_and_offline_health_then_rebind(self):
        run = self.procedure(self.replies("[E] I2C_NACK_ADDR detail=2: I2C transaction failed\n", "state=OFFLINE"))
        bench.proc_absent(run)
        self.assertEqual(run.session.commands.count("read 0 1"), 4)
        self.assertEqual(run.session.commands[-6:], ["end", "addr 0x54", "offline 0", "begin", "health", "read 0 256"])
        self.assertTrue(all(row["outcome"] == "PASS" for row in run.report["checks"]))

    def test_unexpected_begin_or_health_stops_before_rebinding(self):
        for begin, health in (("[I] OK detail=0: OK\n", "state=OFFLINE"),
                              ("[E] I2C_NACK_ADDR detail=2: x\n", "state=DEGRADED")):
            run = self.procedure(self.replies(begin, health))
            with self.subTest(begin=begin, health=health), self.assertRaises(hil.EvidenceError):
                bench.proc_absent(run)
            self.assertNotIn("addr 0x54", run.session.commands)

    def test_absent_address_that_acknowledged_is_refused(self):
        run = self.procedure({})
        run.first_scan = {0x54, 0x55}
        with self.assertRaises(hil.EvidenceError):
            bench.proc_absent(run)
        self.assertEqual(run.session.commands, [])


class ReportTests(unittest.TestCase):
    def execute(self, mode_function, responses, *extra):
        serial = ClosableSerial(responses, Clock())
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        args = parse("bench", *BASE[:-1], directory.name, *extra)
        original = bench.MODES["bench"]
        bench.MODES["bench"] = mode_function
        try:
            report, path = bench.execute(args, ["bench"], serial_factory=lambda _: serial, echo=lambda *_: None)
        finally:
            bench.MODES["bench"] = original
        self.assertEqual(json.loads((path / "report.json").read_text(encoding="utf-8")), report)
        return report, serial

    def test_first_failed_check_stops_without_restoration(self):
        def mode(run):
            run.baseline, run.shadow = bytes(8), bytearray(8)
            hil.durable_write(run.directory / "array-before.bin", run.baseline)
            run.write("fillverify 0x0 0x55 8")
            run.check("readback", False, "mismatch")
            run.send("health")  # Never reached.
        report, serial = self.execute(mode, {"fillverify 0x0 0x55 8": FILL_OK},
                                      "--allow-write", "--scratch-address", "0", "--scratch-length", "8")
        self.assertEqual(report["outcome"], "FAIL")
        self.assertTrue(report["finalized"])
        self.assertTrue(report["programming_sent"])
        self.assertEqual(report["restoration"]["outcome"], "NOT_SENT")
        self.assertIn("array-before.bin", report["note"])
        self.assertNotIn("health", serial.commands)
        self.assertFalse(any(command.startswith("uverify") for command in serial.commands))

    def test_host_refusal_is_inconclusive_and_sends_nothing(self):
        report, serial = self.execute(lambda run: run.send("wverify 0 1"), {})
        self.assertEqual(report["outcome"], "INCONCLUSIVE")
        self.assertIn("--allow-write", report["failure"]["reason"])
        self.assertEqual([command for command in serial.commands if not command.startswith("hilmark")], [])
        self.assertFalse(report["programming_sent"])

    def test_measured_failures_fail_without_stopping(self):
        def mode(run):
            run.soft("timeout 1 ms", False, "selftest 29/30")
            run.soft("timeout 2 ms", True)
        report, _ = self.execute(mode, {})
        self.assertEqual(report["outcome"], "FAIL")
        self.assertEqual([row["outcome"] for row in report["checks"]], ["FAIL", "PASS"])


# ---------------------------------------------------------------- host-CLI flows

class PipeSerial:
    """pyserial-like adapter over the host CLI's stdin/stdout pipes."""

    def __init__(self, executable):
        self.process = subprocess.Popen([executable], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.DEVNULL)
        self.buffer = bytearray()
        self.condition = threading.Condition()
        self.closed = False
        self.timeout = 0.05
        self.write_timeout = 2
        self.commands = []
        self.reader = threading.Thread(target=self._pump, daemon=True)
        self.reader.start()

    def _pump(self):
        while True:
            chunk = self.process.stdout.read1(4096)
            with self.condition:
                if not chunk:
                    self.closed = True
                    self.condition.notify_all()
                    return
                self.buffer.extend(chunk)
                self.condition.notify_all()

    @property
    def in_waiting(self):
        with self.condition:
            return len(self.buffer)

    def read(self, count):
        with self.condition:
            if not self.buffer and not self.closed:
                self.condition.wait(self.timeout)
            data = bytes(self.buffer[:count])
            del self.buffer[:count]
            return data

    def write(self, payload):
        self.commands.append(payload.decode().strip())
        self.process.stdin.write(payload)
        self.process.stdin.flush()
        return len(payload)

    def close(self):
        self.process.stdin.close()
        self.process.wait(timeout=30)
        self.reader.join(timeout=30)
        self.process.stdout.close()


HOST = os.environ.get("EEPROM24CXX_CLI_HOST")
HOST_MEMORY = bytes(index ^ 0x63 for index in range(256))


@unittest.skipUnless(HOST and Path(HOST).is_file(), "set EEPROM24CXX_CLI_HOST to a built eeprom24cxx_cli_host")
class HostCliFlowTests(unittest.TestCase):
    def run_mode(self, mode, *extra):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        argv = [mode, "--port", "host", "--model", "zetta", "--address", "0x50", "--out", directory.name, *extra]
        ports = []

        def factory(_args):
            ports.append(PipeSerial(HOST))
            return ports[0]
        report, path = bench.execute(bench.parse_args(argv), argv, serial_factory=factory, echo=lambda *_: None)
        self.assertEqual(report["outcome"], "PASS", json.dumps(report.get("failure"), indent=1) +
                         json.dumps([row for row in report["checks"] if row["outcome"] == "FAIL"]))
        self.assertTrue(report["finalized"])
        self.assertEqual((path / "array-before.bin").read_bytes(), HOST_MEMORY)
        return report, path, ports[0].commands

    def assert_restored(self, report, commands):
        self.assertTrue(report["programming_sent"])
        self.assertEqual(report["restoration"]["outcome"], "VERIFIED")
        self.assertIn("[final] scratch window restored from array-before.bin",
                      [row["name"] for row in report["checks"] if row["outcome"] == "PASS"])

    def test_read_only_bench_sends_no_programming_command(self):
        report, _, commands = self.run_mode("bench", "--scans", "1", "--reads", "2", "--selftests", "1",
                                            "--stress", "50")
        self.assertFalse(report["programming_sent"])
        self.assertFalse(any(bench.head(command) in bench.PROGRAMMING for command in commands))
        self.assertIn("SKIPPED", {row["outcome"] for row in report["checks"]})

    def test_bench_with_whole_array_window_restores_it(self):
        report, _, commands = self.run_mode("bench", "--scans", "1", "--reads", "1", "--selftests", "1",
                                            "--stress", "50", "--scratch-rounds", "2", "--allow-write",
                                            "--scratch-address", "0", "--scratch-length", "256")
        self.assert_restored(report, commands)
        names = [row["name"] for row in report["checks"] if row["outcome"] == "PASS"]
        self.assertIn("current read wraps from the last byte to 0x0", names)
        self.assertEqual(len(report["metrics"]["fillverify"]), 5)

    def test_procedures_with_window_alternative_profile_and_tight_timeout(self):
        report, _, commands = self.run_mode("procedures", "--allow-write", "--scratch-address", "0x40",
                                            "--scratch-length", "64", "--alt-model", "24c02",
                                            "--tight-timeout-ms", "1")
        self.assert_restored(report, commands)
        skipped = [row["name"] for row in report["checks"] if row["outcome"] == "SKIPPED"]
        self.assertEqual(skipped, ["[P9 absent target] procedure"])
        self.assertTrue(all(bench.guard_programming(command, (0x40, 64)) is None for command in commands))

    def test_read_only_procedures(self):
        report, _, commands = self.run_mode("procedures")
        self.assertFalse(report["programming_sent"])
        self.assertFalse(any(bench.head(command) in bench.PROGRAMMING for command in commands))

    def test_short_mixed_soak(self):
        report, path, commands = self.run_mode("soak", "--seconds", "2", "--scan-interval", "1", "--seed", "7",
                                               "--allow-write", "--scratch-address", "0x20", "--scratch-length", "64")
        self.assert_restored(report, commands)
        self.assertGreater(report["soak"]["cycles"], 0)
        self.assertTrue(report["soak"]["duration_met"])
        events = (path / "soak-events.jsonl").read_text(encoding="utf-8").splitlines()
        self.assertEqual(json.loads(events[0])["kind"], "start")
        self.assertEqual(json.loads(events[-1])["kind"], "end")

    def test_timeout_sweep_restores_the_original_timeout(self):
        report, _, commands = self.run_mode("timeouts", "--timeouts", "1,5", "--selftests", "2", "--stress", "50",
                                            "--allow-write", "--scratch-address", "0", "--scratch-length", "16")
        self.assert_restored(report, commands)
        self.assertEqual([row["timeout_ms"] for row in report["metrics"]["timeouts"]], [1, 5])
        self.assertIn("timeout 50", commands)


if __name__ == "__main__":
    unittest.main()
