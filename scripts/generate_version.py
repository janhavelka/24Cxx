#!/usr/bin/env python3
"""Synchronize release metadata from library.json and expose build metadata via macros.

The generated outputs are Version.h and the version fields in idf_component.yml
and Doxyfile when those files are present.

Default behavior:
- as a PlatformIO ``pre:`` extra script: sync release metadata if needed
- as a PlatformIO ``post:`` extra script: add the build metadata defines (date,
  time, git commit and status) to the project-source environment only. The
  framework and libraries keep identical flags, so PlatformIO reuses their
  objects instead of recompiling them for every new timestamp. List the script
  in both phases:
      extra_scripts = pre:scripts/generate_version.py, post:scripts/generate_version.py
  Without the ``post:`` entry, the ``pre:`` run falls back to the global
  environment, which works but recompiles the framework on every build.
  ESP-IDF projects compile their sources in the framework builder's own
  environment, which takes ``build_src_flags`` but never sees ``projenv``; for
  them the ``pre:`` run adds the metadata to ``build_src_flags`` instead.
- when run standalone without arguments: sync release metadata if needed

Standalone commands:
  sync
      Update only files whose release metadata is out of date.
  check
      Exit with code 1 when release metadata is out of date.
  bump patch|minor|major
      Update library.json, then sync release metadata.
  set X.Y.Z
      Set an explicit semantic version, then sync release metadata.
  header FILE
      Write the build metadata as macros, for a build without PlatformIO.
"""

from __future__ import annotations

import json
import re
import shlex
import subprocess
import sys
from datetime import datetime
from pathlib import Path
from typing import Dict, List, Tuple

ENV = None
PROJENV = None
try:
    Import("env")  # type: ignore[name-defined]  # PlatformIO / SCons built-in
    ENV = env  # type: ignore[name-defined]
except NameError:
    ENV = None

if ENV is not None:
    try:
        # PlatformIO exports projenv once the project builder exists, so only
        # post: scripts see it. SCons raises UserError before that.
        Import("projenv")  # type: ignore[name-defined]
        PROJENV = projenv  # type: ignore[name-defined]
    except Exception:  # pylint: disable=broad-except
        PROJENV = None

SEMVER_RE = re.compile(r"^(\d+)\.(\d+)\.(\d+)$")


def _find_project_root() -> Path:
    if ENV is not None:
        # Example projects (examples/esp_idf/basic) build from a subfolder;
        # the library root is the nearest folder with library.json.
        start = Path(ENV["PROJECT_DIR"]).resolve()
        for candidate in (start, *start.parents):
            if (candidate / "library.json").is_file():
                return candidate
        return start
    return Path(__file__).resolve().parent.parent


def _read_text(path: Path) -> str:
    with open(path, "r", encoding="utf-8") as handle:
        return handle.read()


def _write_text(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(content)


def _load_library_json(path: Path) -> Dict[str, object]:
    with open(path, "r", encoding="utf-8") as handle:
        return json.load(handle)


def _write_library_json(path: Path, data: Dict[str, object]) -> None:
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        json.dump(data, handle, indent=2)
        handle.write("\n")


def _parse_semver(version: str) -> Tuple[int, int, int]:
    match = SEMVER_RE.match(version)
    if not match:
        raise ValueError(f"Invalid semantic version: {version}")
    return tuple(int(part) for part in match.groups())


def _bump_semver(version: str, part: str) -> str:
    major, minor, patch = _parse_semver(version)
    if part == "major":
        return f"{major + 1}.0.0"
    if part == "minor":
        return f"{major}.{minor + 1}.0"
    if part == "patch":
        return f"{major}.{minor}.{patch + 1}"
    raise ValueError(f"Unknown bump target: {part}")


def _resolve_namespace_dir(project_root: Path) -> Path:
    # The public header in library.json is authoritative; do not guess from
    # stale generated headers left by an earlier device-family implementation.
    metadata = _load_library_json(project_root / "library.json")
    header = project_root / "include" / metadata["headers"][0]
    if not header.is_file():
        raise FileNotFoundError(f"Missing declared public header: {header}")
    return header.parent


def _macro_prefix(namespace: str) -> str:
    return "".join(ch if ch.isalnum() else "_" for ch in namespace).upper()


def _git(project_root: Path, *args: str) -> str:
    """Output of one Git command, or "unknown" when Git gives no answer."""
    try:
        result = subprocess.run(
            ["git", *args], cwd=project_root, capture_output=True, text=True, timeout=10, check=False
        )
    except (OSError, subprocess.SubprocessError):
        return "unknown"
    return result.stdout.strip() if result.returncode == 0 else "unknown"


def _get_git_info(project_root: Path) -> Tuple[str, str]:
    """Commit with all its digits and "clean", "dirty" or "unknown"."""
    # A folder without its own Git data must not get the state of a repository around it.
    if not (project_root / ".git").exists():
        return "unknown", "unknown"
    changes = _git(project_root, "status", "--porcelain", "--untracked-files=no")
    return (
        _git(project_root, "rev-parse", "HEAD"),
        changes if changes == "unknown" else "dirty" if changes else "clean",
    )


def _cpp_string_literal(value: str) -> str:
    escaped = value.replace("\\", "\\\\").replace('"', '\\"')
    return f'\\"{escaped}\\"'


def _post_phase_configured() -> bool:
    if ENV is None:
        return False
    scripts = ENV.GetProjectOption("extra_scripts", [])
    if isinstance(scripts, str):
        scripts = [scripts]
    for entry in scripts:
        entry = str(entry).strip().replace("\\", "/")
        if entry.startswith("post:") and entry.endswith("/generate_version.py"):
            return True
    return False


def _build_metadata_values(namespace: str, project_root: Path) -> List[Tuple[str, str]]:
    now = datetime.now()
    build_date = now.strftime("%Y-%m-%d")
    build_time = now.strftime("%H:%M:%S")
    git_commit, git_status = _get_git_info(project_root)
    prefix = _macro_prefix(namespace)
    return [
        (f"{prefix}_BUILD_DATE", build_date),
        (f"{prefix}_BUILD_TIME", build_time),
        (f"{prefix}_BUILD_TIMESTAMP", f"{build_date} {build_time}"),
        (f"{prefix}_GIT_COMMIT", git_commit if git_commit == "unknown" else git_commit[:7]),
        (f"{prefix}_GIT_COMMIT_FULL", git_commit),
        (f"{prefix}_GIT_STATUS", git_status),
    ]


def _append_build_metadata_defines(target_env, namespace: str, project_root: Path) -> None:
    target_env.Append(CPPDEFINES=[
        (name, _cpp_string_literal(value))
        for name, value in _build_metadata_values(namespace, project_root)
    ])


def _append_build_metadata_src_flags(target_env, namespace: str, project_root: Path) -> None:
    # PlatformIO parses build_src_flags like build_flags (shlex split, then it
    # escapes the quotes itself), so pass plain "value" string literals.
    target_env.Append(SRC_BUILD_FLAGS=[
        shlex.quote(f'-D{name}="{value}"')
        for name, value in _build_metadata_values(namespace, project_root)
    ])


def _write_git_header(path: Path, namespace: str, project_root: Path) -> None:
    content = "".join(
        f'#define {name} "{value}"\n' for name, value in _build_metadata_values(namespace, project_root) if "_GIT_" in name
    )
    # The same text must not compile anything again.
    if not path.exists() or _read_text(path) != content:
        _write_text(path, content)


def _is_espidf_project() -> bool:
    if ENV is None:
        return False
    frameworks = ENV.get("PIOFRAMEWORK", [])
    if isinstance(frameworks, str):
        frameworks = [frameworks]
    names = {str(name).strip().lower() for name in frameworks}
    return "espidf" in names and "arduino" not in names


def _render_version_header(namespace: str, version: str) -> str:
    major, minor, patch = _parse_semver(version)
    version_code = major * 10000 + minor * 100 + patch
    prefix = _macro_prefix(namespace)

    return f'''/**
 * @file Version.h
 * @brief Version information for {namespace}.
 *
 * This file is AUTO-GENERATED by scripts/generate_version.py from library.json.
 * DO NOT EDIT MANUALLY. Update version metadata via library.json or
 * scripts/generate_version.py bump/set commands.
 */

#pragma once

#include <stdint.h>

#ifndef {prefix}_VERSION_STRING
/// @brief Semantic version string generated from library.json.
#define {prefix}_VERSION_STRING "{version}"
#endif

#ifndef {prefix}_BUILD_DATE
/// @brief Build date (YYYY-MM-DD) injected by the PlatformIO build script, else "unknown".
#define {prefix}_BUILD_DATE "unknown"
#endif

#ifndef {prefix}_BUILD_TIME
/// @brief Build time (HH:MM:SS) injected by the PlatformIO build script, else "unknown".
#define {prefix}_BUILD_TIME "unknown"
#endif

#ifndef {prefix}_BUILD_TIMESTAMP
/// @brief Build date and time injected by the PlatformIO build script, else "unknown".
#define {prefix}_BUILD_TIMESTAMP "unknown"
#endif

#ifndef {prefix}_GIT_COMMIT
/// @brief Short Git commit injected by the PlatformIO build script, else "unknown".
#define {prefix}_GIT_COMMIT "unknown"
#endif

#ifndef {prefix}_GIT_STATUS
/// @brief Git working-tree status ("clean" or "dirty") injected by the build script, else "unknown".
#define {prefix}_GIT_STATUS "unknown"
#endif

#ifndef {prefix}_VERSION_FULL
/// @brief Version with Git commit, build timestamp and working-tree status.
#define {prefix}_VERSION_FULL {prefix}_VERSION_STRING " (" {prefix}_GIT_COMMIT ", " {prefix}_BUILD_TIMESTAMP ", " {prefix}_GIT_STATUS ")"
#endif

namespace {namespace} {{

/// @brief Major version (breaking changes).
static constexpr uint16_t VERSION_MAJOR = {major};

/// @brief Minor version (backward-compatible features).
static constexpr uint16_t VERSION_MINOR = {minor};

/// @brief Patch version (backward-compatible fixes).
static constexpr uint16_t VERSION_PATCH = {patch};

/// @brief Full semantic version string.
static constexpr const char* VERSION = {prefix}_VERSION_STRING;

/// @brief Encoded version for numeric comparison: MAJOR*10000 + MINOR*100 + PATCH.
static constexpr uint32_t VERSION_CODE = {version_code};

/// @brief Backward-compatible alias used by older repositories.
static constexpr int VERSION_INT = {version_code};

/// @brief Build date string.
static constexpr const char* BUILD_DATE = {prefix}_BUILD_DATE;

/// @brief Build time string.
static constexpr const char* BUILD_TIME = {prefix}_BUILD_TIME;

/// @brief Build timestamp string.
static constexpr const char* BUILD_TIMESTAMP = {prefix}_BUILD_TIMESTAMP;

/// @brief Git commit string.
static constexpr const char* GIT_COMMIT = {prefix}_GIT_COMMIT;

/// @brief Git working tree status string.
static constexpr const char* GIT_STATUS = {prefix}_GIT_STATUS;

/// @brief Full version string with build metadata.
static constexpr const char* VERSION_FULL = {prefix}_VERSION_FULL;

}}  // namespace {namespace}
'''


def _expected_outputs(project_root: Path) -> Dict[Path, str]:
    library_json = project_root / "library.json"
    library_data = _load_library_json(library_json)
    version = str(library_data.get("version", "0.0.0"))
    namespace_dir = _resolve_namespace_dir(project_root)
    namespace = namespace_dir.name

    outputs = {
        namespace_dir / "Version.h": _render_version_header(namespace, version),
    }

    def replace_required(path: Path, pattern: str, replacement: str) -> str:
        updated, count = re.subn(
            pattern,
            replacement,
            _read_text(path),
            count=1,
            flags=re.MULTILINE,
        )
        if count != 1:
            raise RuntimeError(f"Version metadata pattern missing from {path}")
        return updated

    idf_component = project_root / "idf_component.yml"
    if idf_component.exists():
        outputs[idf_component] = replace_required(
            idf_component,
            r'^version:\s*"[^"]+"\s*$',
            f'version: "{version}"',
        )

    doxyfile = project_root / "Doxyfile"
    if doxyfile.exists():
        outputs[doxyfile] = replace_required(
            doxyfile,
            r'^PROJECT_NUMBER\s*=\s*"[^"]+"\s*$',
            f'PROJECT_NUMBER         = "{version}"',
        )

    return outputs


def _sync_outputs(project_root: Path, check_only: bool, quiet: bool) -> bool:
    outputs = _expected_outputs(project_root)
    clean = True

    for path, expected in outputs.items():
        current = _read_text(path) if path.exists() else None
        if current == expected:
            if not quiet:
                print(f"Up to date: {path}")
            continue

        clean = False
        if check_only:
            print(f"Out of date: {path}")
            continue

        _write_text(path, expected)
        print(f"Updated: {path}")

    return clean


def _set_version(project_root: Path, new_version: str) -> str:
    _parse_semver(new_version)
    library_json = project_root / "library.json"
    data = _load_library_json(library_json)
    data["version"] = new_version
    _write_library_json(library_json, data)
    return new_version


def _usage() -> str:
    return (
        "Usage:\n"
        "  scripts/generate_version.py sync\n"
        "  scripts/generate_version.py check\n"
        "  scripts/generate_version.py bump patch|minor|major\n"
        "  scripts/generate_version.py set X.Y.Z\n"
        "  scripts/generate_version.py header FILE"
    )


def main(args: List[str]) -> int:
    project_root = _find_project_root()
    # Validate the declared public header before bump/set write library.json.
    _resolve_namespace_dir(project_root)

    if not args:
        _sync_outputs(project_root, check_only=False, quiet=True)
        return 0

    command = args[0]
    if command == "sync":
        _sync_outputs(project_root, check_only=False, quiet=False)
        return 0
    if command == "check":
        return 0 if _sync_outputs(project_root, check_only=True, quiet=False) else 1
    if command == "bump":
        if len(args) != 2:
            print(_usage(), file=sys.stderr)
            return 2
        current_version = str(_load_library_json(project_root / "library.json").get("version", "0.0.0"))
        new_version = _bump_semver(current_version, args[1])
        _set_version(project_root, new_version)
        _sync_outputs(project_root, check_only=False, quiet=False)
        print(f"Version bumped: {current_version} -> {new_version}")
        return 0
    if command == "set":
        if len(args) != 2:
            print(_usage(), file=sys.stderr)
            return 2
        new_version = _set_version(project_root, args[1])
        _sync_outputs(project_root, check_only=False, quiet=False)
        print(f"Version set: {new_version}")
        return 0
    if command == "header" and len(args) == 2:
        _write_git_header(Path(args[1]), _resolve_namespace_dir(project_root).name, project_root)
        return 0

    print(_usage(), file=sys.stderr)
    return 2


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))

if ENV is not None:
    _root = _find_project_root()
    _namespace = _resolve_namespace_dir(_root).name
    if PROJENV is not None:
        if not _is_espidf_project():
            _append_build_metadata_defines(PROJENV, _namespace, _root)
    else:
        result = main([])
        if result != 0:
            raise SystemExit(result)
        if _is_espidf_project():
            _append_build_metadata_src_flags(ENV, _namespace, _root)
        elif not _post_phase_configured():
            print(
                "generate_version.py: no post: entry in extra_scripts; build "
                "metadata goes to the global environment and forces framework "
                "rebuilds",
                file=sys.stderr,
            )
            _append_build_metadata_defines(ENV, _namespace, _root)
