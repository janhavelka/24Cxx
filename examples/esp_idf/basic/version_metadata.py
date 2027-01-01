"""PlatformIO pre: script for this example's build metadata.

In a repository checkout it runs the library's scripts/generate_version.py,
which syncs Version.h and adds the build time and Git commit to the project
sources only. ESP-IDF projects need just the pre: phase. Package copies omit
scripts/, so the example then builds without that metadata and the console
reports the commit and build time as "unknown".
"""
from pathlib import Path

Import("env")  # noqa: F821  PlatformIO/SCons built-in

_script = Path(env["PROJECT_DIR"]).resolve().parents[2] / "scripts" / "generate_version.py"  # noqa: F821
if _script.is_file():
    env.SConscript(str(_script), exports="env")  # noqa: F821
