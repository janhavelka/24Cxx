"""Offline esptool command construction checks; esptool is never started."""
from __future__ import annotations

import contextlib
import io
from pathlib import Path
import sys
import tempfile
import unittest

import hil_flash as flash


class FlashTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.image = Path(directory.name) / "firmware.factory.bin"
        self.image.write_bytes(b"\xe9" + bytes(15))

    def parse(self, *extra):
        return flash.parse_args([str(self.image), "--port", "COM5", "--chip", "esp32s3", *extra])

    def rejects(self, *argv):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            flash.parse_args(list(argv))

    def test_default_command_uses_current_interpreter_and_esptool_default_reset(self):
        command = flash.build_command(self.parse())
        self.assertEqual(command, [sys.executable, "-m", "esptool", "--chip", "esp32s3", "--port", "COM5",
                                   "--baud", "921600", "--after", "hard_reset", "write_flash", "0x0", str(self.image)])

    def test_watchdog_reset_and_launchers_are_explicit(self):
        args = self.parse("--after", "watchdog_reset", "--python", "py", "--esptool", "tools/esptool.py",
                          "--offset", "0x10000", "--baud", "460800")
        command = flash.build_command(args)
        self.assertEqual(command[:2], ["py", "tools/esptool.py"])
        self.assertEqual(command[command.index("--after") + 1], "watchdog_reset")
        self.assertEqual(command[-2:], ["0x10000", str(self.image)])
        self.assertEqual(flash.build_command(self.parse("--esptool", "esptool.exe"))[0], "esptool.exe")

    def test_invalid_arguments_are_rejected(self):
        image = str(self.image)
        self.rejects(image, "--chip", "esp32s3")
        self.rejects(image, "--port", "COM5")
        self.rejects(image, "--port", "COM5", "--chip", "stm32")
        self.rejects(image, "--port", " ", "--chip", "esp32s3")
        self.rejects(image, "--port", "COM5", "--chip", "esp32s3", "--offset", "0x100")
        self.rejects(image, "--port", "COM5", "--chip", "esp32s3", "--offset", "-1")
        self.rejects(image, "--port", "COM5", "--chip", "esp32s3", "--baud", "300")
        self.rejects(image, "--port", "COM5", "--chip", "esp32s3", "--after", "reset")
        self.rejects(image + ".missing", "--port", "COM5", "--chip", "esp32s3")

    def test_dry_run_starts_nothing_and_exit_status_passes_through(self):
        calls = []

        class Result:
            returncode = 3

        def runner(command, check, env):
            calls.append((command, check, env))
            return Result()
        argv = [str(self.image), "--port", "COM5", "--chip", "esp32s3"]
        with contextlib.redirect_stdout(io.StringIO()) as output:
            self.assertEqual(flash.main(argv + ["--dry-run"], runner=runner), 0)
            self.assertEqual(calls, [])
            self.assertEqual(flash.main(argv, runner=runner), 3)
        self.assertEqual(len(calls), 1)
        self.assertFalse(calls[0][1])
        self.assertEqual(calls[0][2]["PYTHONIOENCODING"], "utf-8")
        self.assertIn("write_flash", output.getvalue())

    def test_launch_failure_is_reported(self):
        def runner(command, check, env):
            raise FileNotFoundError("esptool")
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()) as errors:
            self.assertEqual(flash.main([str(self.image), "--port", "COM5", "--chip", "esp32s3"], runner=runner), 2)
        self.assertIn("could not start esptool", errors.getvalue())


if __name__ == "__main__":
    unittest.main()
