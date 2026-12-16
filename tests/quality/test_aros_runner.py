# SPDX-License-Identifier: MPL-2.0
"""Exercise the upstream AROS CD and serial log formats without QEMU."""
import importlib.util
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("aros_runner", ROOT / "emulator-test/aros-ci-test.py")
RUNNER = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(RUNNER)
from aros_iso import patch_grub  # noqa: E402


class ArosRunnerTests(unittest.TestCase):
    def test_upstream_boot_entries(self):
        for target in ("pc", "pc-smp"):
            cfg = f"set timeout=5\n    multiboot2 /boot/{target}/bootstrap.xz ATA=32bit\n"
            patched = patch_grub(cfg + cfg, serial=True)
            self.assertIn("set timeout=0", patched)
            self.assertIn("ATA=32bit debug=serial", patched)
            self.assertTrue(patched.endswith(cfg))
            self.assertNotIn("debug=serial", patch_grub(cfg))
            self.assertEqual(patch_grub(patch_grub(cfg, True), True), patch_grub(cfg, True))

    def test_reject_unknown_boot_layout(self):
        with self.assertRaises(ValueError):
            patch_grub("set timeout=5\nchainloader +1\n")

    def test_serial_formats(self):
        for prefix in (b"", b"0000000a35297b80 0x0000000005cec770 | 000 | "):
            data = prefix + b"BFS-LOG\tPASS\tbasic_01\r\n" + prefix + b"BFS-DONE\tOK\n"
            self.assertEqual(list(RUNNER.guest_lines(data)),
                             ["BFS-LOG\tPASS\tbasic_01", "BFS-DONE\tOK"])

    def test_noise_and_incomplete_marker(self):
        data = b"unrelated BFS-LOG\tPASS\tx\nBFS-DONE\tBFS-TEST-COMPLETE\t1"
        self.assertEqual(list(RUNNER.guest_lines(data)), [])

    def test_duplicate_completion(self):
        with tempfile.TemporaryDirectory() as tmp:
            serial = Path(tmp) / "serial"
            serial.write_bytes(b"BFS-DONE\tBFS-TEST-COMPLETE\t1\n" * 2)
            with self.assertRaises(ValueError):
                RUNNER.extract_result(serial, Path(tmp) / "result")
