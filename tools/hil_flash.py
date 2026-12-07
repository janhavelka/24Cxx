#!/usr/bin/env python3
"""Flash an ESP32 example image with esptool write_flash on an explicit port.

The tool builds and runs one esptool command and returns esptool's exit status.
It never chooses a port and never changes esptool's reset mode on its own:
--after defaults to esptool's hard_reset. Pass --after watchdog_reset only for
a board whose USB reset leaves it in ROM download mode (see
docs/hardware-validation.md). esptool runs from the current interpreter
(python -m esptool) unless --esptool names a script or executable.

esptool runs with PYTHONIOENCODING=utf-8: esptool 5.x prints a Unicode
progress bar, and on Windows a piped or redirected cp1252 output made it crash
after erasing, leaving the flash blank.
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys


AFTER = ("hard_reset", "soft_reset", "no_reset", "no_reset_stub", "watchdog_reset")


def unsigned(text: str) -> int:
    if not re.fullmatch(r"(?:0[xX][0-9a-fA-F]+|[0-9]+)", text):
        raise argparse.ArgumentTypeError("expected unsigned decimal or 0x hexadecimal integer")
    return int(text, 0)


def parse_args(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("image", type=Path, help="Image to write, e.g. .pio/build/esp32s3dev/firmware.factory.bin")
    parser.add_argument("--port", required=True, help="Serial port; never guessed")
    parser.add_argument("--chip", required=True, help="esptool chip name, e.g. esp32s3")
    parser.add_argument("--offset", type=unsigned, default=0, help="Flash offset; 0x0 for a factory image (default)")
    parser.add_argument("--baud", type=unsigned, default=921600, help="esptool transfer baud rate (default 921600)")
    parser.add_argument("--after", choices=AFTER, default="hard_reset", help="esptool reset after flashing (default hard_reset)")
    parser.add_argument("--python", default=sys.executable, help="Interpreter for python -m esptool or an esptool.py script")
    parser.add_argument("--esptool", help="esptool.py script or esptool executable; default: python -m esptool")
    parser.add_argument("--dry-run", action="store_true", help="Print the command without running it")
    args = parser.parse_args(argv)
    if not re.fullmatch(r"esp32[a-z0-9]*", args.chip):
        parser.error("--chip must be an esptool ESP32 chip name, e.g. esp32s3")
    if not args.port.strip():
        parser.error("--port must not be empty")
    if not 9600 <= args.baud <= 10000000:
        parser.error("--baud must be 9600..10000000")
    if args.offset > 0xFFFFFFFF or args.offset % 0x1000:
        parser.error("--offset must be a 4 KiB-aligned 32-bit flash address")
    if not args.image.is_file():
        parser.error(f"image not found: {args.image}")
    return args


def build_command(args) -> list[str]:
    if args.esptool is None:
        launcher = [args.python, "-m", "esptool"]
    elif args.esptool.lower().endswith(".py"):
        launcher = [args.python, args.esptool]
    else:
        launcher = [args.esptool]
    return launcher + ["--chip", args.chip, "--port", args.port, "--baud", str(args.baud),
                       "--after", args.after, "write_flash", f"0x{args.offset:X}", str(args.image)]


def main(argv=None, *, runner=subprocess.run) -> int:
    args = parse_args(argv)
    command = build_command(args)
    print(subprocess.list2cmdline(command), flush=True)
    if args.dry_run:
        return 0
    environment = dict(os.environ, PYTHONIOENCODING="utf-8")
    try:
        return runner(command, check=False, env=environment).returncode
    except OSError as error:
        print(f"could not start esptool: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
