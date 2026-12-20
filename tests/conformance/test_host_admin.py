"""Command-line contract of the POSIX administration command build/host/bfs."""

from pathlib import Path
import fcntl
import os
import subprocess  # nosec B404 - the local test executable is invoked without a shell
import tempfile
import unittest
import zlib


ROOT = Path(__file__).resolve().parents[2]
BFS = Path(os.environ.get("BFS_TEST_EXECUTABLE", ROOT / "build" / "host" / "bfs"))
IMAGE_BYTES = 16 * 1024 * 1024
SUPERBLOCK_CRC_OFFSET = 236


def run(*arguments):
    return subprocess.run([str(BFS), *arguments], capture_output=True, text=True,
                          check=False)  # nosec B603


def run_with_unwritable_stdout(*arguments):
    with open(os.devnull, "rb", buffering=0) as output:
        return subprocess.run([str(BFS), *arguments], stdout=output, stderr=subprocess.PIPE,
                              text=True, check=False)  # nosec B603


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
        self.assertIn("neither '/' nor ':'", invalid.stderr)
        self.assertIn("not found", missing.stderr)
        for completed in (duplicate, invalid, missing):
            self.assertNotIn("error -", completed.stderr)

    def test_missing_image_reports_the_open_cause(self):
        with tempfile.TemporaryDirectory() as directory:
            for command in ("info", "check"):
                missing = run(command, str(Path(directory) / "missing.bfs"))
                self.assertNotEqual(missing.returncode, 0)
                self.assertIn("does not exist", missing.stderr)

    def test_locked_image_names_the_conflicting_use(self):
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / "locked.bfs"
            with image.open("wb") as output:
                output.truncate(IMAGE_BYTES)
            self.assertEqual(run("format", str(image), "--label", "Work").returncode, 0)
            with image.open("r+b") as held:
                fcntl.lockf(held, fcntl.LOCK_EX | fcntl.LOCK_NB)
                try:
                    locked = run("info", str(image))
                finally:
                    fcntl.lockf(held, fcntl.LOCK_UN)
        self.assertNotEqual(locked.returncode, 0)
        self.assertIn("locked by another process", locked.stderr)


class HostSnapshotTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.image = Path(self.directory.name) / "work.bfs"
        with self.image.open("wb") as output:
            output.truncate(IMAGE_BYTES)
        formatted = run("format", str(self.image), "--label", "Work")
        self.assertEqual(formatted.returncode, 0, formatted.stderr)

    def tearDown(self):
        self.directory.cleanup()

    def snapshot(self, operation, *extra):
        return run("snapshot", operation, str(self.image), *extra)

    def test_create_list_delete_round_trip(self):
        self.assertEqual(self.snapshot("list").stdout, "No snapshots.\n")
        for name in ("first", "second"):
            created = self.snapshot("create", name)
            self.assertEqual(created.returncode, 0, created.stderr)
        listed = self.snapshot("list")
        self.assertEqual(listed.returncode, 0, listed.stderr)
        self.assertEqual(listed.stdout, "1 first\n2 second\n")
        deleted = self.snapshot("delete", "first")
        self.assertEqual(deleted.returncode, 0, deleted.stderr)
        self.assertEqual(self.snapshot("list").stdout, "2 second\n")
        self.assertEqual(self.snapshot("delete", "second").returncode, 0)
        self.assertEqual(self.snapshot("list").stdout, "No snapshots.\n")

    def test_invalid_names_are_reported_without_mutation(self):
        before = self.image.read_bytes()
        for name in ("a/b", "a:b", ".deleting_1", "x" * 32):
            with self.subTest(name=name):
                result = self.snapshot("create", name)
                self.assertEqual(result.returncode, 1)
                self.assertIn("Snapshot names must", result.stderr)
                self.assertEqual(self.image.read_bytes(), before)

    def test_arguments_and_longest_valid_name(self):
        for args in (("create",), ("delete",), ("list", "extra"),
                     ("create", "name", "extra"), ("unknown",)):
            with self.subTest(args=args):
                self.assertEqual(self.snapshot(*args).returncode, 2)
        name = "x" * 31
        self.assertEqual(self.snapshot("create", name).returncode, 0)
        self.assertIn(name, self.snapshot("list").stdout)

    def test_read_only_stdout_failure_fails_read_commands(self):
        commands = (("info", str(self.image)), ("check", str(self.image)),
                    ("snapshot", "list", str(self.image)))
        for arguments in commands:
            with self.subTest(arguments=arguments):
                result = run_with_unwritable_stdout(*arguments)
                self.assertEqual(result.returncode, 3, result.stderr)
                self.assertIn("stdout", result.stderr)

    def test_broken_pipe_reports_the_completed_format(self):
        reader, writer = os.pipe()
        os.close(reader)
        with os.fdopen(writer, "wb") as output:
            result = subprocess.run([str(BFS), "format", str(self.image), "--label", "Pipe",
                                     "--force"], stdout=output, stderr=subprocess.PIPE,
                                    text=True, check=False)  # nosec B603
        self.assertEqual(result.returncode, 4, result.stderr)
        self.assertIn("Volume: Pipe", run("info", str(self.image)).stdout)

    def test_read_only_stdout_failure_identifies_a_completed_mutation(self):
        result = run_with_unwritable_stdout("format", str(self.image), "--label", "Changed",
                                            "--force")
        self.assertEqual(result.returncode, 4, result.stderr)
        self.assertIn("filesystem change completed", result.stderr)
        self.assertIn("before retrying", result.stderr)
        self.assertIn("Volume: Changed", run("info", str(self.image)).stdout)


if __name__ == "__main__":
    unittest.main()
