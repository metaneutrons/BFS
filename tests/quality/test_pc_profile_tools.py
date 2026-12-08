# SPDX-License-Identifier: MPL-2.0
"""Failure reporting of the PC profiler's host scripts."""

from pathlib import Path
import struct
import subprocess  # nosec B404 - executes repository scripts with fixed arguments
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
REPORT = ROOT / "tools/pc-profile-report.py"
PROFILE = ROOT / "emulator-test/pc-profile.sh"
MAX_SAMPLES = 256 * 1024


def profile(path, pcs, segments):
    header = b"BFSPCP01" + b"create".ljust(16, b"\0")
    header += struct.pack(">4I", len(pcs), len(pcs), len(segments), 71)
    for start, size in segments:
        header += struct.pack(">2I", start, size)
    path.write_bytes(header + struct.pack(f">{len(pcs)}I", *pcs))


def run(*command, env=None):
    # nosemgrep: python.lang.security.audit.dangerous-subprocess-use-tainted-env-args.dangerous-subprocess-use-tainted-env-args, python.lang.security.audit.dangerous-subprocess-use-audit.dangerous-subprocess-use-audit
    return subprocess.run([str(part) for part in command], capture_output=True,  # nosec B603
                          text=True, check=False, env=env, shell=False)


class ReportTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.samples = Path(self.directory.name) / "samples.bin"

    def tearDown(self):
        self.directory.cleanup()

    def test_attributes_samples_to_the_handler_segment(self):
        profile(self.samples, [0x1000, 0x1004, 0xF80010], [(0x1000, 0x100)])
        completed = run(sys.executable, REPORT, "-", self.samples)
        self.assertEqual(completed.returncode, 0, completed.stderr)
        self.assertIn("handler code 66.7 %", completed.stdout)
        self.assertNotIn("WARNING", completed.stdout)

    def test_warns_without_segments(self):
        profile(self.samples, [0x1000], [])
        self.assertIn("no handler segments", run(sys.executable, REPORT, "-", self.samples).stdout)

    def test_warns_when_the_buffer_filled(self):
        profile(self.samples, [0x1000] * MAX_SAMPLES, [(0x1000, 0x100)])
        self.assertIn("buffer filled", run(sys.executable, REPORT, "-", self.samples).stdout)


class ProfileScriptTest(unittest.TestCase):
    def test_refuses_a_handler_without_symbols_before_booting(self):
        with tempfile.TemporaryDirectory() as directory:
            handler = Path(directory) / "bfshandler"
            handler.write_bytes(b"")
            env = {"PATH": "/usr/bin:/bin"}
            completed = run("bash", PROFILE, Path(directory) / "run", handler,
                            handler, "create", env=env)
            self.assertEqual(completed.returncode, 2)
            self.assertIn("BFS_PC_SYMBOLS", completed.stderr)
            self.assertFalse((Path(directory) / "run").exists())


if __name__ == "__main__":
    unittest.main()
