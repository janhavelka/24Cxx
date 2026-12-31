#!/usr/bin/env python3
"""Check release metadata and the framework/ownership boundary."""
import json
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]


def read(path):
    return (ROOT / path).read_text(encoding="utf-8")


def bodies(source, owner):
    """Map each method name of a class to its text, up to the next definition."""
    parts = re.split(rf"^\S.*?\b{owner}::(\w+)\(", source, flags=re.M)
    found = {}
    for name, body in zip(parts[1::2], parts[2::2]):
        found[name] = found.get(name, "") + body
    return found


def table_calls(text, start, end):
    """Return the call names in the first column of a table."""
    rows = re.findall(r"^\s*(?:///\s*)?\|\s*([^|]+?)\s*\|", text[text.index(start):text.index(end)], re.M)
    return {name for row in rows for name in re.findall(r"\b[a-z]+[A-Z]\w*", row)}


def check_writing_calls(errors):
    """The driver header lists exactly the calls that write to the chip."""
    source = read("src/EEPROM24Cxx.cpp")
    kinds = set(re.findall(r"TransferKind::(\w+)", source[source.index("bool writing("):source.index("bool filling(")]))
    calls = {name for name, body in bodies(source, "EEPROM24Cxx").items()
             if name not in ("admit", "request", "poll") and kinds & set(re.findall(r"TransferKind::(\w+)", body))}
    listed = table_calls(read("include/EEPROM24Cxx/EEPROM24Cxx.h"), "Calls that write to the chip.", "/// Limits:")
    if not calls or calls != listed:
        errors.append(f"table of writing calls in EEPROM24Cxx.h differs: {sorted(calls ^ listed)}")
    for name, body in bodies(read("src/BlockingMemory.cpp"), "BlockingMemory").items():
        if calls & set(re.findall(r"_driver\.(\w+)", body)) and not re.match(r"write|fill|update", name):
            errors.append(f"BlockingMemory::{name} writes, but its name does not say so")


def check_constants(errors):
    """Every protocol constant has its data-sheet value in the test table."""
    constants = set(re.findall(r"^constexpr \w+ (\w+)", read("include/EEPROM24Cxx/CommandTable.h"), re.M))
    tested = set(re.findall(r"CONSTANT\(cmd::(\w+),", read("test/test_datasheet/test_datasheet.cpp")))
    if not constants or constants != tested:
        errors.append(f"constants without a row in test_datasheet.cpp: {sorted(constants ^ tested)}")


def main():
    errors = []
    check_writing_calls(errors)
    check_constants(errors)
    for folder in ("include", "src"):
        for path in (ROOT / folder).rglob("*"):
            if path.suffix not in (".h", ".cpp"):
                continue
            text = path.read_text(encoding="utf-8")
            if re.search(r"^\s*#\s*include\s*[<\"](?:Arduino|Wire|esp_|driver/|freertos/)", text, re.M):
                errors.append(f"framework include in {path.relative_to(ROOT)}")
            code = re.sub(r"/\*.*?\*/|//[^\n]*", "", text, flags=re.S)
            if re.search(r"\b(?:delay|malloc|calloc|realloc|printf)\s*\(|\bnew\s+\w|\b(?:Serial|Wire)\s*[.]", code):
                errors.append(f"allocation/logging/framework call in {path.relative_to(ROOT)}")
    metadata = json.loads((ROOT / "library.json").read_text())
    assert metadata["name"] == "EEPROM24Cxx"
    result = subprocess.run([sys.executable, str(ROOT / "scripts/generate_version.py"), "check"], cwd=ROOT)
    if result.returncode:
        errors.append("generated release metadata mismatch")
    idf = ROOT / "examples/esp_idf/basic/main/main.cpp"
    if idf.exists() and re.search(r'#include\s*[<"](?:Arduino|Wire)|\b(?:Serial|TwoWire|String)\b', idf.read_text()):
        errors.append("Arduino dependency in native IDF example")
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    print("Release and framework boundary contracts passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
