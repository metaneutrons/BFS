#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Platform properties of native AROS x86_64 that the integration test does not reach.

Memory and disk addresses above 4 GiB, a 64-bit MaxTransfer, the default
handler stack, a keyboard reset and a floppy change. The cases run the
integration test, tests/amiga/aros_platform_probe.c or both in the guest.
"""
from concurrent.futures import ThreadPoolExecutor
import importlib.util
from pathlib import Path
import subprocess  # nosec B404
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent


def load(name, filename):
    spec = importlib.util.spec_from_file_location(name, HERE / filename)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


sys.path.insert(0, str(HERE))
AROS = load("aros_ci_test", "aros-ci-test.py")
RESET = load("reset_test", "reset-test.py")
GIB4 = 1 << 32
FAR_MIB = 5 * 1024
FLOPPY_BYTES = 1440 * 1024
RESET_RECORDS = 500
# The largest part of the default stack that the integration test may use.
STACK_LIMIT = 0.5


def with_options(args, **options):
    return type(args)(**{**vars(args), **options})


def require_clean(args, image):
    AROS.run_checked([args.bfs, "check", image], stdout=subprocess.DEVNULL)


class Probe:
    """One boot that runs platform-probe; its reports arrive on the serial port."""

    def __init__(self, args, mode, disk=None, qemu=()):
        runtime = ROOT / "build/emulator"
        runtime.mkdir(parents=True, exist_ok=True)
        self.directory = Path(tempfile.mkdtemp(prefix="run.aros-", dir=runtime))
        self.disk = AROS.prepare_disk(args, self.directory)
        self.serial = self.directory / "serial.log"
        iso = AROS.build_iso(args, self.directory, disk or self.disk,
                             f"C:platform-probe {mode}", args.probe)
        command = AROS.qemu_command(with_options(args, monitor="cont"), self.disk, iso, self.serial)
        self.log = (self.directory / "qemu.log").open("wb")
        # nosemgrep: python.lang.security.audit.dangerous-subprocess-use-audit.dangerous-subprocess-use-audit
        self.process = subprocess.Popen([*command, *map(str, qemu)], stdin=subprocess.PIPE,  # nosec B603
                                        stdout=self.log, stderr=subprocess.STDOUT, shell=False,
                                        start_new_session=True)
        self.deadline = time.monotonic() + args.timeout
        self.monitor("cont")

    def __enter__(self):
        return self

    def __exit__(self, *_exception):
        AROS.stop_process_group(self.process)
        self.log.close()
        (self.directory / "bfs-test.iso").unlink(missing_ok=True)

    def monitor(self, command):
        self.process.stdin.write(f"{command}\n".encode("ascii"))
        self.process.stdin.flush()

    def reports(self):
        data = self.serial.read_bytes() if self.serial.exists() else b""
        return [line.partition(b"PROBE\t")[2].decode("ascii").rstrip("\r")
                for line in data.split(b"\n")[:-1] if b"PROBE\t" in line]

    def wait(self, done):
        """Wait for a report that satisfies done and return all reports."""
        while not any(done(report) for report in self.reports()):
            if self.process.poll() is not None or time.monotonic() >= self.deadline:
                raise ValueError(f"no expected report, see {self.directory}: {self.reports()[-3:]}")
            time.sleep(0.1)
        return self.reports()


def high_memory(args):
    """Buffers above 4 GiB reach the disk, directly and with a 31-bit mask."""
    def check(variant):
        controller, entries = variant
        options = with_options(args, controller=controller, memory=6144, mount_entry=entries)
        with Probe(options, "memory") as probe:
            report = probe.wait(lambda line: line.startswith("end"))[0].split()
        addresses = [int(value, 16) for value in report[1:3]]
        if report[3] != "ok" or min(addresses) < GIB4:
            raise ValueError(f"{controller} {entries}: {report}")
        require_clean(args, probe.disk)
        print(f"{controller} {entries}: buffers at {report[1]} and {report[2]}", flush=True)
        AROS.run_guest(options)

    with ThreadPoolExecutor(3) as pool:
        list(pool.map(check, (("ahci", []), ("ahci", ["Mask = 0x7FFFFFFE"]),
                              ("ata", ["Mask = 0x7FFFFFFE"]))))


def far_partition(args):
    """A volume beyond 4 GiB works and nothing is written outside of it."""
    def check(controller):
        disk = AROS.run_guest(with_options(args, controller=controller, offset_mib=FAR_MIB)) / "bfs.img"
        with disk.open("rb") as stream:
            for start in (0, FAR_MIB * AROS.MIB - GIB4):
                stream.seek(start)
                if any(stream.read(AROS.DISK_MIB * AROS.MIB)):
                    raise ValueError(f"{controller}: data at byte {start}, outside the volume")
            stream.seek(FAR_MIB * AROS.MIB)
            volume = disk.with_name("volume.bfs")
            volume.write_bytes(stream.read())
        require_clean(args, volume)
        disk.unlink()

    with ThreadPoolExecutor(2) as pool:
        list(pool.map(check, ("ahci", "ata")))


def wide_max_transfer(args):
    """A MaxTransfer that needs more than 32 bits is a limit, not zero."""
    AROS.run_guest(with_options(args, filter="basic_01+large_02",
                                mount_entry=["MaxTransfer = 0x100000000"]))


def default_stack(args):
    """The stack a mountlist without Stacksize gives is ample for the integration test."""
    with Probe(with_options(args, mount_entry=["Stacksize = 8192"]), "stack") as probe:
        report = probe.wait(lambda line: line.startswith("end"))[0].split()
    size, used, result = map(int, report[1:])
    print(f"handler stack: {used} of {size} bytes used", flush=True)
    if result or not 0 < used <= size * STACK_LIMIT:
        raise ValueError(f"stack report {report}")


def keyboard_reset(args):
    """Ctrl-Amiga-Amiga commits what the delayed-commit timer still holds."""
    with Probe(args, "reset") as probe:
        probe.wait(lambda line: line == RESET.record(RESET_RECORDS).decode("ascii").strip())
        probe.monitor("sendkey ctrl-meta_l-meta_r 500")
        # QEMU runs with -no-reboot: it exits when the guest resets.
        probe.process.wait(timeout=60)
        last = int(probe.reports()[-1].split()[1], 16)
    RESET.check_image(probe.disk, last)


def floppy(args, directory, label):
    image = directory / f"{label}.bfs"
    with image.open("wb") as stream:
        stream.truncate(FLOPPY_BYTES)
    AROS.run_checked([args.bfs, "format", image, "--label", label, "--block-size", "1024"],
                     stdout=subprocess.DEVNULL)
    return image


def media_change(args):
    """trackdisk.device reports a removed and an inserted floppy; the volume follows."""
    with tempfile.TemporaryDirectory(prefix="bfs-aros-media-") as name:
        first, second = (floppy(args, Path(name), label) for label in ("FloppyA", "FloppyB"))
        before = second.read_bytes()
        options = with_options(args, controller="ata", mount_entry=[
            "Device = trackdisk.device", "Surfaces = 2", "BlocksPerTrack = 18",
            "HighCyl = 79", "BufMemType = 513", "Mask = 0x7FFFFFFE"])
        with Probe(options, "media", qemu=(
                "-drive", f"if=floppy,format=raw,id=floppy,file={first}")) as probe:
            probe.wait(lambda line: line == "volume FloppyA")
            probe.monitor("eject floppy")
            probe.wait(lambda line: line == "volume -")
            probe.monitor(f"change floppy {second} raw")
            probe.wait(lambda line: line == "volume FloppyB")
        require_clean(args, first)
        if second.read_bytes() != before:
            raise ValueError("the inserted floppy was written")


CASES = (high_memory, far_partition, wide_max_transfer, default_stack, keyboard_reset, media_change)


def main():
    parser = AROS.build_parser(__doc__)
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--jobs", type=int, default=3, help="cases to run at the same time")
    parser.add_argument("--case", action="append", choices=[case.__name__ for case in CASES])
    args = parser.parse_args()
    AROS.check_inputs(parser, args)
    if not args.probe.is_file():
        parser.error(f"not found: {args.probe}")
    selected = args.case or [case.__name__ for case in CASES]

    def passes(case):
        try:
            case(args)
            print(f"PASS {case.__name__}: {case.__doc__}", flush=True)
            return True
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            print(f"FAIL {case.__name__}: {error}", flush=True)
            return False

    cases = [case for case in CASES if case.__name__ in selected]
    with ThreadPoolExecutor(args.jobs) as pool:
        failed = [case.__name__ for case, passed in zip(cases, pool.map(passes, cases)) if not passed]
    print(f"AROS platform cases failed: {', '.join(failed)}" if failed else "AROS platform cases passed.")
    return bool(failed)


if __name__ == "__main__":
    sys.exit(main())
