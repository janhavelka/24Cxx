"""Checks that the copied testkit files of a library are complete and unchanged. Needs nothing but this library.
Use: python tools/testkit/check_copy.py. Exit code 0, or 1 with a list of what is wrong.

Never edit a copied file. A change is made in the shared repository and copied again."""
import hashlib
import json
import posixpath
import sys
from pathlib import Path

LOCK = "tools/testkit/testkit.lock.json"
FOLDERS = ("examples/common/testkit", "tools/testkit")


def sha256(path):
    """Over the content with LF, so a checkout with CRLF is the same file."""
    return hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).hexdigest()


def present(library):
    """All files in the copied folders without the lock file, as names with slashes. Python makes its __pycache__ there."""
    found = (path for folder in FOLDERS for path in (library / folder).rglob("*") if path.is_file() and "__pycache__" not in path.parts)
    return {path.relative_to(library).as_posix() for path in found} - {LOCK}


def check(library):
    """(the lock, [what is wrong])"""
    try:
        lock = json.loads((library / LOCK).read_text(encoding="ascii"))
        files = dict(lock["files"])
        if not files or not lock["version"] or not lock["commit"]:
            raise ValueError("empty")
        if any("\\" in name or posixpath.normpath(name) != name or not name.startswith(tuple(folder + "/" for folder in FOLDERS)) for name in files):
            raise ValueError("it names a file outside of the copied folders")
    except (OSError, ValueError, KeyError, TypeError) as problem:
        return {}, [f"{LOCK} is missing or damaged: {problem}"]
    here = present(library)
    wrong = [f"missing: {name}" for name in sorted(set(files) - here)]
    wrong += [f"not from the testkit: {name}" for name in sorted(here - set(files))]
    wrong += [f"changed: {name}" for name in sorted(here & set(files)) if sha256(library / name) != files[name]]
    return lock, wrong


if __name__ == "__main__":
    lock, wrong = check(Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[2])
    if lock.get("commit") == "unknown":             # sync.py takes such a copy, so not in check()
        wrong.append("commit unknown: this is a --draft copy, only for a trial")
    print("\n".join(wrong) or f"testkit {lock['version']}, commit {lock['commit']}, {len(lock['files'])} files, unchanged")
    sys.exit(bool(wrong))
