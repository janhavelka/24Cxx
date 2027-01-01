"""Checks the stored results of a library, docs/hil/<run_id>.json (H18). For its CI.
Use: python tools/testkit/check_results.py [folder]. Exit code 0, or 1 with a list of what is wrong."""
import json
import re
import sys
from pathlib import Path

if __package__:
    from . import verdict
else:                                       # run as a script
    import verdict


def problems(path):
    """[what is wrong with this file]. A file of an older runner with its own form is left alone."""
    try:
        result = json.loads(path.read_text(encoding="utf-8"))
        if result.get("format") != "hil-result":
            return []
        wrong = [] if result["hardware"] == "RUN" else [f"hardware is {result['hardware']}, only a run on a real board counts"]
        wrong += [] if result["run_id"] == path.stem else [f"run_id is {result['run_id']}"]
        wrong += [] if result["verdict"] == verdict.verdict(result["causes"]) else [f"verdict {result['verdict']} does not fit to the causes {result['causes']}"]
        wrong += [] if re.fullmatch("[0-9a-f]{40}", result["identity"]["expected"]["commit"]) else ["the commit of the firmware is not known"]
        wrong += [] if result["exit_code"] == verdict.EXIT_CODES[result["verdict"]] else [f"exit_code {result['exit_code']} does not fit to the verdict {result['verdict']}"]
        wrong += [] if re.fullmatch("[0-9a-f]{64}", result["raw"]["sha256"]) else ["the hash of the raw file is missing"]
        cases, restore = {case["result"] for case in result["cases"]}, result["restore"]["result"]
        good = result["verdict"] != verdict.PASS or cases == {verdict.PASS} and restore in ("equal", "not_needed")
        return wrong + ([] if good else [f"PASS with the case results {sorted(cases)} and restore {restore}"])
    except (ValueError, KeyError, TypeError, AttributeError) as problem:
        return [f"cannot be read: {type(problem).__name__} {problem}"]


if __name__ == "__main__":
    folder = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[2] / "docs" / "hil"
    paths = sorted(path for path in folder.glob("*.json") if not path.name.startswith("bench"))
    wrong = [f"{path.name}: {text}" for path in paths for text in problems(path)]
    print("\n".join(wrong) or f"{len(paths)} results, good")
    sys.exit(bool(wrong))
