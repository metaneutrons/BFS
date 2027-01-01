# SPDX-License-Identifier: MPL-2.0
"""Exercise the write log reader and the power-cut model without QEMU."""
import argparse
import importlib.util
from pathlib import Path
import random
import struct
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("aros_faults", ROOT / "emulator-test/aros-faults.py")
FAULTS = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(FAULTS)
SECTOR = 512


def entry(sector, data, flags=0):
    header = struct.pack("<QQQQ", sector, len(data) // SECTOR, flags, len(data))
    return header.ljust(SECTOR, b"\0") + data


def log_file(entries, magic=FAULTS.LOG_MAGIC):
    header = struct.pack("<QQQI", magic, 1, len(entries), SECTOR)
    return header.ljust(SECTOR, b"\0") + b"".join(entries)


class ArosFaultTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.path = Path(temporary.name) / "file"

    def read(self, data):
        self.path.write_bytes(data)
        return list(FAULTS.read_log(self.path))

    def test_write_log(self):
        one, two = b"1" * SECTOR, b"2" * 2 * SECTOR
        entries = self.read(log_file([entry(3, one), entry(0, b"", FAULTS.LOG_FLUSH), entry(5, two)]))
        self.assertEqual(entries, [(3 * SECTOR, one), (0, None), (5 * SECTOR, two)])
        self.assertEqual(FAULTS.split_epochs(entries), [[(3 * SECTOR, one)], [(5 * SECTOR, two)]])

    def test_write_log_counterprobes(self):
        with self.assertRaisesRegex(ValueError, "unknown write log"):
            self.read(log_file([], magic=1))
        with self.assertRaisesRegex(ValueError, "discard"):
            self.read(log_file([entry(0, b"", FAULTS.LOG_DISCARD)]))

    def test_cuts_never_lose_flushed_writes(self):
        self.path.write_bytes(bytes(4 * SECTOR))
        epochs = [[(0, b"a" * SECTOR), (SECTOR, b"b" * SECTOR)], [(2 * SECTOR, b"c" * SECTOR)]]
        disks = list(FAULTS.power_cut_disks(self.path, epochs, random.Random(1)))  # nosec B311
        self.assertEqual(len(disks), 6)
        for label, disk in disks:
            self.assertEqual(len(disk), 4 * SECTOR)
            if label.startswith("epoch 1"):
                self.assertEqual(disk[:2 * SECTOR], b"a" * SECTOR + b"b" * SECTOR)
        self.assertEqual(disks[1][1][:2 * SECTOR], bytes(SECTOR) + b"b" * SECTOR)

    def mountlist(self, **options):
        args = argparse.Namespace(controller="ata", control="LONGNAMES", offset_mib=0,
                                  mount_entry=[])
        vars(args).update(options)
        return FAULTS.AROS.mountlist(args, self.path)

    def test_mountlist_follows_the_image(self):
        self.path.write_bytes(bytes(2 * 1024 * 1024))
        text = self.mountlist()
        self.assertIn("Device    = ata.device\n", text)
        self.assertIn("LowCyl    = 0\n", text)
        self.assertIn("HighCyl   = 127\n", text)
        self.path.write_bytes(bytes(1000))
        with self.assertRaises(ValueError):
            self.mountlist()

    def test_mountlist_offset_and_replaced_entry(self):
        self.path.write_bytes(bytes(2 * 1024 * 1024))
        text = self.mountlist(offset_mib=1, mount_entry=["MaxTransfer = 0x100000000"])
        self.assertIn("LowCyl    = 64\n", text)
        self.assertEqual(text.count("MaxTransfer"), 1)
        self.assertIn("MaxTransfer = 0x100000000\n", text)


if __name__ == "__main__":
    unittest.main()
