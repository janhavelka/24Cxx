"""The runner of the permanent lock on this PC, against the console of examples/permanent_lock with a model of the memory.
Usage: python tools/test_run_24cxx_permanent.py <console> [--proof FILE]. CMake builds the console and ctest runs this.

--proof is for CI only: it writes the file that a run with a real chip needs. It names the commit and the CI run."""
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from testkit.permanent import MODEL_FAULTS, write_model_proof

ROOT = Path(__file__).resolve().parents[1]
SERIAL = "c0c1c2c3c4c5c6c7"
PASS, FAIL, BLOCKED, INCONCLUSIVE = range(4)
FAULTS = (*MODEL_FAULTS, "lock did not arrive", "open after the power cycle", "other bytes after the power cycle", "other chip after the power cycle")


class PermanentLockOnPc(unittest.TestCase):
    program = proof = None

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.bench = self.folder / "bench.json"
        bench = json.loads((ROOT / "docs" / "hil" / "bench.example.json").read_text(encoding="utf-8"))
        self.bench.write_text(json.dumps({**bench, "probe": {"addr": "0x50", "model": "Zetta ZD24C32A"}}), encoding="utf-8")

    def go(self, chip="chip", fault="", script="run_24cxx_permanent.py", serial=SERIAL, sentence=f"LOCK PAGE OF {SERIAL} FOREVER"):
        """(exit code, result, is the page locked, lock commands the chip got)"""
        options, state = ["--chip-serial", serial, "--step", "page lock"] if script == "run_24cxx_permanent.py" else [], self.folder / chip
        done = subprocess.run([sys.executable, str(ROOT / "tools" / script), "--bench", str(self.bench), "--framework", "arduino", "--expect-commit", "0" * 40, "--out", str(self.folder / "out"),
                               *options, "--program", self.program, str(state), fault],
                              env={**os.environ, "HOME": str(self.folder), "USERPROFILE": str(self.folder)}, input=sentence + "\n", capture_output=True, text=True, timeout=120)
        results = sorted((self.folder / "out").glob("*/result.json"), key=lambda file: file.stat().st_mtime_ns)
        self.assertTrue(results, done.stdout + done.stderr)
        locked, commands = state.read_text(encoding="ascii").split()[:2]
        return done.returncode, json.loads(results[-1].read_text(encoding="utf-8")), locked == "1", int(commands)

    def test_lock_and_faults(self):
        code, result, is_locked, commands = self.go()
        self.assertEqual((code, result["permanent_now"], result["uncertain"], is_locked, commands), (PASS, ["page lock"], [], True, 1), result["causes"])
        seen = {"none": result["verdict"]}
        code, result, _, commands = self.go()
        self.assertEqual((code, result["causes"], commands), (BLOCKED, ["not_new"], 1), "a locked chip gets no second command")
        for fault in FAULTS:
            code, result, is_locked, commands = self.go(fault, fault)
            seen[fault] = result["verdict"]
            print(f"{fault}: {result['verdict']}, {', '.join(result['causes'])}, now {result['permanent_now']}, uncertain {result['uncertain']}")
            with self.subTest(fault):
                self.assertIn(code, (FAIL, INCONCLUSIVE))
                self.assertLessEqual(commands, 1)
                self.assertTrue(result["uncertain"] or bool(result["permanent_now"]) == is_locked, "the result must say what the chip is now")
        if self.proof:
            write_model_proof(self.proof, os.environ["GITHUB_SHA"], seen, os.environ["GITHUB_RUN_ID"])

    def test_nothing_is_sent(self):
        """Without a proven open page, the right chip and the sentence of a person"""
        for why, cause, options in (("the write protect pin is high", "not_new", dict(fault="write protect")), ("no proof possible with this chip", "not_new", dict(fault="write without Stop")),
                                    ("another chip", "chip", dict(serial="0011223344556677")), ("another sentence", "not_confirmed", dict(sentence="yes")),
                                    ("the normal runner", "help", dict(script="run_24cxx_hil.py"))):
            with self.subTest(why):
                code, result, is_locked, commands = self.go(why, **options)
                self.assertEqual((code, result["causes"], is_locked, commands), (BLOCKED, [cause], False, 0))


if __name__ == "__main__":
    PermanentLockOnPc.program = str(Path(sys.argv[1]).resolve())
    if "--proof" in sys.argv:
        PermanentLockOnPc.proof = sys.argv[sys.argv.index("--proof") + 1]
    unittest.main(argv=sys.argv[:1])
