# SPDX-License-Identifier: MPL-2.0
"""Run selection of tools/bench-summary.py in a temporary project tree."""

from pathlib import Path
import shutil
import subprocess  # nosec B404 - executes the repository script in a temporary project
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
SUMMARY = ROOT / "tools/bench-summary.py"

# Accepts every run except one that carries a REJECT marker, like a run the
# real verifier refuses after a failed mount, a 0 µs phase or a missing marker.
VERIFIER_STUB = """#!/usr/bin/env bash
[[ ! -e "$1/REJECT" ]]
"""


def write_run(project, name, bfs_us, pfs3_us, reject=False):
    results = project / "build/benchmark" / name / "system/Results"
    results.mkdir(parents=True)
    for filesystem, value in (("bfs", bfs_us), ("pfs3", pfs3_us)):
        (results / f"{filesystem}.tsv").write_text(
            f"FS_COMPARE_BENCH\t4\nSMALL_CREATE_40_US\t{value}\nPASS\t1\n", encoding="ascii")
    if reject:
        (results.parent.parent / "REJECT").write_text("", encoding="ascii")


class BenchSummaryTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.project = Path(self.directory.name)
        (self.project / "tools").mkdir()
        (self.project / "emulator-test").mkdir()
        shutil.copy(SUMMARY, self.project / "tools/bench-summary.py")
        (self.project / "emulator-test/verify-bench-results.sh").write_text(
            VERIFIER_STUB, encoding="ascii")

    def tearDown(self):
        self.directory.cleanup()

    def summarize(self, *series):
        # nosemgrep: python.lang.security.audit.dangerous-subprocess-use-tainted-env-args.dangerous-subprocess-use-tainted-env-args, python.lang.security.audit.dangerous-subprocess-use-audit.dangerous-subprocess-use-audit
        completed = subprocess.run(  # nosec B603 B607
            [sys.executable, str(self.project / "tools/bench-summary.py"), *series],
            capture_output=True, text=True, check=False, shell=False)
        self.assertEqual(completed.returncode, 0, completed.stderr)
        return completed.stdout

    def test_series_names_with_a_shared_prefix_stay_apart(self):
        write_run(self.project, "L-base-1-bfs-first", 100, 100)
        write_run(self.project, "L-base-2-pfs3-first", 100, 100)
        write_run(self.project, "L-base-2-1-bfs-first", 900, 100)
        output = self.summarize("L-base")
        self.assertIn("== L-base: 2 valid runs (1 bfs-first, 1 pfs3-first)", output)
        self.assertRegex(output, r"SMALL_CREATE_40\s+100 ")

    def test_runs_the_verifier_rejects_do_not_count(self):
        write_run(self.project, "L-a-1-bfs-first", 100, 100)
        write_run(self.project, "L-a-2-pfs3-first", 900, 100, reject=True)
        output = self.summarize("L-a")
        self.assertIn("== L-a: 1 valid runs (1 bfs-first, 0 pfs3-first)", output)
        self.assertIn("rejected by the verifier: L-a-2-pfs3-first", output)
        self.assertRegex(output, r"SMALL_CREATE_40\s+100 ")

    def test_unrelated_directories_are_ignored(self):
        write_run(self.project, "L-a-1-bfs-first", 100, 100)
        (self.project / "build/benchmark/L-a-notes").mkdir()
        self.assertIn("== L-a: 1 valid runs", self.summarize("L-a"))


if __name__ == "__main__":
    unittest.main()
