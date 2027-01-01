"""The commit and state a build reports: only what Git really said."""
import importlib.util
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("generate_version", ROOT / "scripts" / "generate_version.py")
script = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(script)
COMMIT = "0123456789abcdef0123456789abcdef01234567"


class BuildIdentityTests(unittest.TestCase):
    def values(self, commit=(0, COMMIT + "\n"), status=(0, ""), has_git=True):
        def run(arguments, **_):
            code, text = commit if arguments[1] == "rev-parse" else status
            if code is None:
                raise subprocess.TimeoutExpired(arguments, 1)
            return subprocess.CompletedProcess(arguments, code, text if "--short" not in arguments else text[:7], "")

        with mock.patch.object(script.subprocess, "run", run), mock.patch.object(Path, "exists", lambda _: has_git):
            values = dict(script._build_metadata_values("EEPROM24Cxx", ROOT))
        return tuple(values.get("EEPROM24CXX_GIT_" + name) for name in ("COMMIT_FULL", "COMMIT", "STATUS"))

    def test_what_git_says(self):
        self.assertEqual(self.values(), (COMMIT, COMMIT[:7], "clean"))
        self.assertEqual(self.values(status=(0, " M src/a.cpp\n")), (COMMIT, COMMIT[:7], "dirty"))

    def test_no_answer_is_not_a_clean_tree(self):
        for failed in ((128, ""), (None, "")):
            self.assertEqual(self.values(status=failed), (COMMIT, COMMIT[:7], "unknown"))
            self.assertEqual(self.values(commit=failed), ("unknown", "unknown", "clean"))

    def test_a_package_in_another_repository_has_no_commit(self):
        self.assertEqual(self.values(has_git=False), ("unknown", "unknown", "unknown"))

    def test_header_for_esp_idf_is_written_only_when_it_changes(self):
        with tempfile.TemporaryDirectory() as folder, mock.patch.object(script, "_get_git_info", return_value=(COMMIT, "clean")):
            path = Path(folder) / "git_info.h"
            script._write_git_header(path, "EEPROM24Cxx", ROOT)
            self.assertIn(f'#define EEPROM24CXX_GIT_COMMIT_FULL "{COMMIT}"\n', path.read_text(encoding="utf-8"))
            with mock.patch.object(script, "_write_text") as write:
                script._write_git_header(path, "EEPROM24Cxx", ROOT)
            write.assert_not_called()


if __name__ == "__main__":
    unittest.main()
