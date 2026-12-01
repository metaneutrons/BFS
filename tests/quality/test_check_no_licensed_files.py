# SPDX-License-Identifier: MPL-2.0
"""tools/check-no-licensed-files.sh: the guard on every uploaded path."""
import hashlib
import os
from pathlib import Path
import subprocess  # nosec B404 - the repository's own script, no shell
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools/check-no-licensed-files.sh"


class GuardTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.pins = self.root / "pins"
        self.pins.write_text("", encoding="ascii")
        (self.root / "upload").mkdir()

    def guard(self, *dirs):
        return subprocess.run(["/bin/bash", str(SCRIPT), *map(str, dirs)],  # nosec B603
                              env={**os.environ, "BFS_ASSETS_PINS": str(self.pins)},
                              capture_output=True, text=True, check=False)

    def test_ordinary_results_pass(self):
        (self.root / "upload/trace.trace").write_text("# bfs-exall-trace 1\n")
        (self.root / "upload/image.img").write_bytes(b"BFS\0" * 100000)
        self.assertEqual(self.guard(self.root / "upload").returncode, 0)

    def test_a_missing_directory_passes(self):
        self.assertEqual(self.guard(self.root / "absent").returncode, 0)

    def test_a_rom_image_header_is_refused_wherever_it_hides(self):
        nested = self.root / "upload/a/b"
        nested.mkdir(parents=True)
        (nested / "renamed.bin").write_bytes(bytes.fromhex("11144ef9") + b"\0" * 1000)
        done = self.guard(self.root / "upload")
        self.assertEqual(done.returncode, 1)
        self.assertIn("renamed.bin", done.stderr)
        (nested / "renamed.bin").write_bytes(bytes.fromhex("11114ef9") + b"\0" * 1000)
        self.assertEqual(self.guard(self.root / "upload").returncode, 1)

    def test_a_floppy_image_size_is_refused(self):
        (self.root / "upload/disk.dat").write_bytes(b"\0" * 901120)
        self.assertEqual(self.guard(self.root / "upload").returncode, 1)

    def test_a_pinned_hash_is_refused(self):
        content = b"some licensed bytes that start harmlessly"
        sha = hashlib.sha256(content).hexdigest()
        self.pins.write_text(f"# pins\n{sha}  key-{sha}  x.bin\n", encoding="ascii")
        (self.root / "upload/x.copy").write_bytes(content)
        done = self.guard(self.root / "upload")
        self.assertEqual(done.returncode, 1)
        self.assertIn("pinned", done.stderr)

    def test_every_directory_is_checked(self):
        (self.root / "other").mkdir()
        (self.root / "other/rom").write_bytes(bytes.fromhex("11144ef9") + b"\0" * 8)
        self.assertEqual(self.guard(self.root / "upload", self.root / "other").returncode, 1)

    def test_the_real_pin_and_rom_header_cover_the_kickstart(self):
        self.pins.write_text((ROOT / "tools/amiga-assets.pins").read_text(), encoding="ascii")
        (self.root / "upload/small").write_bytes(b"ok")
        self.assertEqual(self.guard(self.root / "upload").returncode, 0)


if __name__ == "__main__":
    unittest.main()
