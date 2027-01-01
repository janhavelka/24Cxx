"""The hardware test on this PC: the plans of run_24cxx_hil.py against the shipped console with a model of the memory.
Usage: python tools/test_run_24cxx_hil.py <console of the ZD24C02B> <console of the M24M01-D>. CMake builds both and ctest runs this.

A good memory must give PASS, each fault of the memory, the board or the console must not."""
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from run_24cxx_hil import COMMANDS
from testkit.records import decode

ROOT = Path(__file__).resolve().parents[1]
EXAMPLE = ROOT / "docs" / "hil" / "bench.example.json"
PASS, FAIL, BLOCKED, INCONCLUSIVE = range(4)
SCRATCH = json.loads(EXAMPLE.read_text(encoding="utf-8"))["scratch"]

NEVER_SENT = {"command color <on|off>", "command wp on", "command wp off"}
# --fault of console_program.cpp: what is wrong with the memory, the bus or the line
FAULTS = ["dead byte", "write protect", "bus stays low", "larger chip", "smaller page", "slow write", "lost answer of a write", "one failed read", "one wrong bit",
          "one write changes byte 0", "power loss in a write", "wrong pointer", "chip gone", "restart", "silence", "late answer", "damaged line", "lost line"]
# What the console says, and what it says instead
LIES = [
    ("lost setting", "set=used model=Zetta%20ZD24C02B size=256 page=8 ptr=1 bits=0 shift=0 cycle_ms=5 addr=0x50 timeout_ms=1 ", "set=used model=Zetta%20ZD24C02B size=256 page=8 ptr=1 bits=0 shift=0 cycle_ms=5 addr=0x50 timeout_ms=50 "),
    ("setting that does not come back", "ackpoll=off", "ackpoll=on"),
    ("write without a read-back", " verified=yes", ""),
    ("write that says it did nothing", "cmd=wverify code=OK detail=0 effect=changed", "cmd=wverify code=OK detail=0 effect=none"),
    ("read that says it changed something", "cmd=crc code=OK detail=0 effect=none", "cmd=crc code=OK detail=0 effect=changed"),
    ("test that left its pattern", " restored=yes", " restored=no"),
    ("wrong value of a type", " value=-2", " value=2"),
    ("refusal with another reason", "code=ADDRESS_OUT_OF_RANGE", "code=INVALID_PARAM"),
    ("wrong argument accepted", "cmd=read code=BAD_ARGUMENT", "cmd=read code=OK"),
    ("failed samples", " ok=100 failed=0", " ok=99 failed=1"),
    ("driver not ready at the end", "state=READY", "state=DEGRADED"),
    ("cancel without effect", "code=CANCELLED", "code=OK"),
]


class HardwareTestOnPc(unittest.TestCase):
    program = page_program = None

    def run_plan(self, *options, program=None, fault=(), bench=EXAMPLE, allow=("--full",)):
        """(exit code, result, raw.log) of one run in its own home folder, where the runner keeps its claims"""
        with tempfile.TemporaryDirectory() as folder:
            done = subprocess.run([sys.executable, str(ROOT / "tools" / "run_24cxx_hil.py"), "--bench", str(bench), "--framework", "arduino", "--expect-commit", "0" * 40,
                                   "--out", folder, *allow, *options, "--program", program or self.program, *fault],
                                  env={**os.environ, "HOME": folder, "USERPROFILE": folder}, capture_output=True, text=True, timeout=600)
            found = next(Path(folder).glob("*/result.json"), None)
            self.assertIsNotNone(found, done.stdout + done.stderr)
            return done.returncode, json.loads(found.read_text(encoding="utf-8")), found.with_name("raw.log").read_text(encoding="utf-8")

    def page_bench(self):
        """A bench file for the second program. The scratch area lies on both sides of a bank border."""
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        bench = {**json.loads(EXAMPLE.read_text(encoding="utf-8")), "probe": {"addr": "0x52", "model": "ST M24M01-D"}, "scratch": {"address": 65504, "length": 64}}
        path = Path(folder.name, "bench.json")
        path.write_text(json.dumps(bench), encoding="utf-8")
        return path

    def assert_good(self, code, result):
        self.assertEqual((code, result["verdict"], result["hardware"], result["restore"]["result"]), (PASS, "PASS", "SIMULATED", "equal"),
                         [case for case in result["cases"] if case["result"] != "PASS"])

    def test_good_memory(self):
        """The memory is dead after a write outside of `scratch` or after more write cycles than the runner announced."""
        dry = subprocess.run([sys.executable, str(ROOT / "tools" / "run_24cxx_hil.py"), "--bench", str(EXAMPLE), "--dry-run", "--full"], capture_output=True, text=True, timeout=60)
        self.assertEqual(dry.returncode, PASS, dry.stderr)
        planned = re.search(r"stored writes for one place: (\d+) planned", dry.stdout)[1]
        code, result, log = self.run_plan(fault=("--only", str(SCRATCH["address"]), str(SCRATCH["length"]), planned))
        self.assert_good(code, result)
        rows = [record.keys for record in map(decode, (line[2:] for line in log.splitlines() if line.startswith("< @R1 "))) if record and record.type == "row" and record.cmd == "help"]
        self.assertEqual(sorted([row["name"], row["args"], row["class"], row["confirm"]] for row in rows[:len(COMMANDS)]), sorted(COMMANDS), "the plan must know each row of the console")

    def test_every_row_is_sent(self):
        """A new row of the console needs a case, or a place in NEVER_SENT and in not_tested."""
        big = self.page_bench()
        runs = [self.run_plan(), self.run_plan("--plan", "id_page", program=self.page_program, bench=big), self.run_plan(program=self.page_program, bench=big)]
        for code, result, _ in runs:
            self.assert_good(code, result)
        left = set.intersection(*({row["name"] for row in result["not_tested"] if row["reason"] == "not sent"} for _, result, _ in runs))
        self.assertEqual(left, NEVER_SENT)

    def test_without_options_nothing_is_written(self):
        code, result, _ = self.run_plan(fault=("--only", "0", "0", "0"), allow=())
        self.assertEqual((result["verdict"], result["stored_writes"]["sent"]), ("PASS", 0))

    def test_another_board_or_memory_is_not_tested(self):
        for old, new, cause in ((" clean=yes", " clean=no", "identity"), (" commit=0", " commit=1", "identity"), ("board=a1b2c3", "board=a1b2c4", "identity"), ("cmd=probe index=0 addr=0x50", "cmd=probe index=0 addr=0x51", "chip")):
            with self.subTest(new):
                code, result, _ = self.run_plan(fault=("--say", old, new))
                self.assertEqual((code, result["causes"]), (BLOCKED, [cause]))

    def test_faults(self):
        """None of them may end as PASS, and the runner must have looked at the memory before it says so."""
        runs = {name: dict(fault=("--fault", name)) for name in FAULTS} | {name: dict(fault=("--say", old, new)) for name, old, new in LIES}
        runs["page write changes the memory"] = dict(program=self.page_program, bench=self.page_bench(), options=("--plan", "id_page"), fault=("--fault", "page write changes the memory"))
        with ThreadPoolExecutor(4) as pool:
            for name, (code, result, _) in zip(runs, pool.map(lambda run: self.run_plan(*run.pop("options", ()), **run), runs.values())):
                bad = [case["id"] for case in result["cases"] if case["result"] not in ("PASS", "NOT_RUN")]
                print(f"{name}: {result['verdict']}, {', '.join(result['causes'])} in {', '.join(bad)}")
                with self.subTest(name):
                    self.assertIn(code, (FAIL, INCONCLUSIVE))
                    self.assertTrue(bad)


if __name__ == "__main__":
    HardwareTestOnPc.program, HardwareTestOnPc.page_program = (str(Path(path).resolve()) for path in sys.argv[1:3])
    unittest.main(argv=sys.argv[:1] + sys.argv[3:])
