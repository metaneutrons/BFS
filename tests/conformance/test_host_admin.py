"""Command-line contract of the POSIX administration command build/host/bfs."""

from pathlib import Path
import subprocess  # nosec B404 - the local test executable is invoked without a shell
import tempfile
import unittest
import zlib


ROOT = Path(__file__).resolve().parents[2]
BFS = ROOT / "build" / "host" / "bfs"
IMAGE_BYTES = 16 * 1024 * 1024
SUPERBLOCK_CRC_OFFSET = 236


def run(*arguments):
    return subprocess.run([str(BFS), *arguments], capture_output=True, text=True,
                          check=False)  # nosec B603


def set_superblock_version(image, version):
    """Rewrite every intact superblock copy with another format version."""
    data = bytearray(image.read_bytes())
    magic = data[0:4]
    patched = 0
    for offset in range(0, len(data), 1024):
        copy = data[offset:offset + SUPERBLOCK_CRC_OFFSET + 4]
        if copy[0:4] != magic:
            continue
        stored = int.from_bytes(copy[SUPERBLOCK_CRC_OFFSET:], "big")
        if stored != zlib.crc32(copy[:SUPERBLOCK_CRC_OFFSET]) & 0xffffffff:
            continue
        data[offset + 4:offset + 8] = version.to_bytes(4, "big")
        crc = zlib.crc32(data[offset:offset + SUPERBLOCK_CRC_OFFSET]) & 0xffffffff
        data[offset + SUPERBLOCK_CRC_OFFSET:offset + SUPERBLOCK_CRC_OFFSET + 4] = \
            crc.to_bytes(4, "big")
        patched += 1
    image.write_bytes(data)
    return patched


class HostFormatTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.image = Path(self.directory.name) / "work.bfs"
        with self.image.open("wb") as output:
            output.truncate(IMAGE_BYTES)

    def tearDown(self):
        self.directory.cleanup()

    def format(self, *extra, label="Work"):
        return run("format", str(self.image), "--label", label, *extra)

    def current_version(self):
        return int.from_bytes(self.image.read_bytes()[4:8], "big")

    def test_formats_an_empty_image(self):
        completed = self.format()
        self.assertEqual(completed.returncode, 0, completed.stderr)
        self.assertIn("Volume: Work", run("info", str(self.image)).stdout)

    def test_refuses_to_replace_a_bfs_volume_without_force(self):
        self.assertEqual(self.format().returncode, 0)
        self.assertEqual(run("snapshot", "create", str(self.image), "keep").returncode, 0)
        before = self.image.read_bytes()
        completed = self.format(label="Other")
        self.assertEqual(completed.returncode, 1)
        self.assertIn('already holds the BFS volume "Work"', completed.stderr)
        self.assertIn("--force", completed.stderr)
        self.assertEqual(self.image.read_bytes(), before)

    def test_force_replaces_a_bfs_volume_of_another_block_size(self):
        self.assertEqual(self.format("--block-size", "4096").returncode, 0)
        completed = self.format("--block-size", "1024", "--force", label="Other")
        self.assertEqual(completed.returncode, 0, completed.stderr)
        info = run("info", str(self.image)).stdout
        self.assertIn("Volume: Other", info)
        self.assertIn("Block size: 1024", info)

    def test_older_format_needs_force(self):
        self.assertEqual(self.format().returncode, 0)
        self.assertGreaterEqual(set_superblock_version(self.image, self.current_version() - 1), 2)
        refused = self.format(label="Other")
        self.assertEqual(refused.returncode, 1)
        self.assertIn("--force", refused.stderr)
        completed = self.format("--force", label="Other")
        self.assertEqual(completed.returncode, 0, completed.stderr)

    def test_newer_format_is_never_replaced(self):
        self.assertEqual(self.format().returncode, 0)
        self.assertGreaterEqual(set_superblock_version(self.image, self.current_version() + 1), 2)
        before = self.image.read_bytes()
        completed = self.format("--force", label="Other")
        self.assertEqual(completed.returncode, 1)
        self.assertNotIn("--force", completed.stderr)
        self.assertEqual(self.image.read_bytes(), before)

    def test_usage_errors_exit_with_two(self):
        for arguments in (("--block-size", "1000"), ("--force", "--force"),
                          ("--label", "Again"), ("--colour",)):
            with self.subTest(arguments=arguments):
                self.assertEqual(self.format(*arguments).returncode, 2)


class HostMessagesTest(unittest.TestCase):
    def test_errors_are_reported_as_text(self):
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / "work.bfs"
            with image.open("wb") as output:
                output.truncate(IMAGE_BYTES)
            self.assertEqual(run("format", str(image), "--label", "Work").returncode, 0)
            self.assertEqual(run("snapshot", "create", str(image), "one").returncode, 0)
            duplicate = run("snapshot", "create", str(image), "one")
            invalid = run("snapshot", "create", str(image), "a/b")
            missing = run("snapshot", "delete", str(image), "none")
        self.assertEqual(duplicate.returncode, 1)
        self.assertIn("already exists", duplicate.stderr)
        self.assertIn("no '/'", invalid.stderr)
        self.assertIn("not found", missing.stderr)
        for completed in (duplicate, invalid, missing):
            self.assertNotIn("error -", completed.stderr)


if __name__ == "__main__":
    unittest.main()
