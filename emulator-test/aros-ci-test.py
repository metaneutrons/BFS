#!/usr/bin/env python3
"""Run the BFS integration test on native AROS x86_64 in QEMU.

Boot an upstream AROS CD with a temporary BFS disk on the first AHCI or IDE port.
The guest mirrors the test log to COM1 for the same checks as FS-UAE.
With --image the disk is a copy of a prepared image. --blkdebug makes QEMU
inject device errors, --write-log records every write and flush of the disk.
"""
import argparse
import hashlib
import json
import re
import shutil
import subprocess  # nosec B404
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from aros_iso import remaster  # noqa: E402
from ci_runner import stop_process_group, test_inventory, verify_result  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
LOG_PREFIX = "BFS-LOG\t"
DONE_PREFIX = "BFS-DONE\t"
# SMP debug output includes a timestamp, task address and CPU number.
SMP_PREFIX = re.compile(rb"^[0-9a-fA-F]+ 0x[0-9a-fA-F]+ \| [0-9]+ \| ")
MIB = 1024 * 1024
DISK_MIB = 32
SECTORS_PER_TRACK = 32
# The QEMU machine whose disk controller each AROS device drives.
MACHINES = {"ahci": "q35", "ata": "pc"}

MOUNTLIST = """FileSystem = L:bfshandler
Stacksize = 65536
Priority  = 5
GlobVec   = -1
Device    = {device}.device
Unit      = 0
Surfaces  = 1
BlocksPerTrack = {sectors_per_track}
BlockSize = 512
LowCyl    = {low_cylinder}
HighCyl   = {high_cylinder}
Buffers   = 50
BufMemType = 0
DosType   = 0x42465300
Control   = "{control}"
Activate  = 1
"""


def run_checked(argv, **kwargs):
    # Trusted local argv, resolved executables and no shell.
    # nosemgrep: python.lang.security.audit.dangerous-subprocess-use-tainted-env-args.dangerous-subprocess-use-tainted-env-args, python.lang.security.audit.dangerous-subprocess-use-audit.dangerous-subprocess-use-audit
    return subprocess.run([str(value) for value in argv], check=True, shell=False, **kwargs)  # nosec B603


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def mountlist(args, disk):
    """The BFS volume fills the disk from --offset-mib on; --mount-entry replaces entries."""
    track = SECTORS_PER_TRACK * 512
    size = disk.stat().st_size
    if not size or size % track:
        raise ValueError(f"{disk}: the size is not a multiple of {track} bytes")
    text = MOUNTLIST.format(device=args.controller, sectors_per_track=SECTORS_PER_TRACK,
                            low_cylinder=args.offset_mib * MIB // track,
                            high_cylinder=size // track - 1, control=args.control)
    for entry in args.mount_entry:
        name = entry.partition("=")[0].strip()
        text = re.sub(rf"(?m)^{re.escape(name)} *=.*\n", "", text) + f"{entry}\n"
    return text


def test_command(args):
    # BFS0: is mounted with LONGNAMES; the FS-UAE suite covers the default.
    arguments = ["BFS0:", "SERIAL", "LONGNAMES"]
    if args.filter:
        arguments.append(args.filter)
    if args.profile == "quick":
        arguments.append("QUICK")
    return f"C:bfs-test {' '.join(arguments)}"


def build_iso(args, run_dir, disk, command, *programs):
    """A boot CD that mounts BFS0: and runs command; programs also go to C:."""
    staging = run_dir / "staging"
    staging.mkdir()
    # The CD file system takes the protection bits from the Rock Ridge
    # modes; without the execute bits AROS refuses to run the program.
    maps = []
    for source, target in ((args.handler, "/L/bfshandler"), (args.test_binary, "/C/bfs-test"),
                           *((program, f"/C/{program.name}") for program in programs)):
        copy = staging / Path(target).name
        shutil.copyfile(source, copy)
        copy.chmod(0o755)
        maps += ["-map", copy, target]
    (staging / "BFS0").write_text(mountlist(args, disk), encoding="ascii")
    (staging / "User-Startup").write_text(
        "; BFS integration test, written by emulator-test/aros-ci-test.py\n"
        f"Stack 65536\n{command}\n", encoding="ascii")
    iso = run_dir / "bfs-test.iso"
    maps += ["-map", staging / "BFS0", "/Devs/DOSDrivers/BFS0",
             "-map", staging / "User-Startup", "/S/User-Startup"]
    remaster(run_checked, args.iso, iso, staging, maps, serial=True)
    return iso


def guest_lines(data):
    """Only accept complete records from plain or SMP serial output."""
    for raw in data.split(b"\n")[:-1]:
        line = SMP_PREFIX.sub(b"", raw, count=1).removesuffix(b"\r")
        if line.startswith((LOG_PREFIX.encode(), DONE_PREFIX.encode())):
            yield line.decode("ascii")


def wait_for_completion(command, serial, log, timeout, monitor=""):
    """Start QEMU, pass it the monitor commands and wait for the guest's completion record."""
    deadline = time.monotonic() + timeout
    with log.open("wb") as output:
        # nosemgrep: python.lang.security.audit.dangerous-subprocess-use-tainted-env-args.dangerous-subprocess-use-tainted-env-args, python.lang.security.audit.dangerous-subprocess-use-audit.dangerous-subprocess-use-audit
        process = subprocess.Popen(command, stdout=output, stderr=subprocess.STDOUT,  # nosec B603
                                   stdin=subprocess.PIPE, shell=False, start_new_session=True)
        try:
            process.stdin.write(monitor.encode("ascii"))
            process.stdin.flush()
            while True:
                if serial.exists() and any(line.startswith(DONE_PREFIX)
                                           for line in guest_lines(serial.read_bytes())):
                    return
                if process.poll() is not None:
                    raise ValueError("QEMU exited before the test completed")
                if time.monotonic() >= deadline:
                    raise ValueError("QEMU timed out before the test completed")
                time.sleep(0.5)
        finally:
            stop_process_group(process)


def extract_result(serial, result):
    """Write the mirrored result log and its completion record."""
    log_lines, done = [], None
    for line in guest_lines(serial.read_bytes()):
        if done is not None:
            raise ValueError("unexpected guest output after completion")
        if line.startswith(LOG_PREFIX):
            log_lines.append(line[len(LOG_PREFIX):])
        elif line.startswith(DONE_PREFIX):
            done = line[len(DONE_PREFIX):]
    result.write_text("".join(f"{line}\n" for line in log_lines), encoding="ascii")
    if done is not None:
        result.with_name(result.name + ".done").write_bytes(f"{done}\n".encode("ascii"))


def prepare_disk(args, run_dir):
    disk = run_dir / "bfs.img"
    if args.image:
        shutil.copyfile(args.image, disk)
        return disk
    with disk.open("wb") as image:
        image.truncate(DISK_MIB * MIB)
    run_checked([args.bfs, "format", disk, "--label", "BFSTest", "--block-size", "4096"],
                stdout=subprocess.DEVNULL)
    if args.offset_mib:
        volume = disk.read_bytes()
        with disk.open("wb") as image:
            image.seek(args.offset_mib * MIB)
            image.write(volume)
    return disk


def block_device(disk, blkdebug, write_log):
    """The QEMU block graph of the BFS disk: the image, below a fault or log filter."""
    node = {"driver": "file", "filename": str(disk)}
    if blkdebug:
        node = {"driver": "blkdebug", "image": node, **blkdebug}
    if write_log:
        write_log.write_bytes(b"")
        # The log's superblock counts the entries; keep it current, QEMU is killed.
        node = {"driver": "blklogwrites", "file": node, "log-super-update-interval": 1,
                "log": {"driver": "file", "filename": str(write_log)}}
    return {"driver": "raw", "node-name": "bfsdisk", "file": node}


def qemu_command(args, disk, iso, serial):
    device = block_device(disk, args.blkdebug, args.write_log)
    # With monitor commands the machine starts stopped; the last command continues it.
    monitor = ["-S", "-monitor", "stdio"] if args.monitor else ["-monitor", "none"]
    return [shutil.which("qemu-system-x86_64"), "-machine", MACHINES[args.controller],
            "-cpu", "qemu64",
            "-smp", str(args.cpus), "-m", str(args.memory),
            "-blockdev", json.dumps(device), "-device", "ide-hd,id=bfsdrive,drive=bfsdisk,bus=ide.0",
            "-cdrom", str(iso), "-boot", "d",
            "-serial", f"file:{serial}", "-display", "none",
            *monitor, "-no-reboot"]


def run_guest(args):
    """Boot once and check the guest's result; return the evidence directory."""
    runtime = ROOT / "build/emulator"
    runtime.mkdir(parents=True, exist_ok=True)
    run_dir = Path(tempfile.mkdtemp(prefix="run.aros-", dir=runtime))
    print(f"AROS x86_64 evidence directory: {run_dir}", flush=True)
    names = test_inventory(ROOT / "tools/bfs-test-cases.def", args.filter)
    for path in (args.iso, args.handler, args.test_binary):
        print(f"{digest(path)}  {path}", flush=True)
    disk = prepare_disk(args, run_dir)
    iso = build_iso(args, run_dir, disk, test_command(args))
    serial, result = run_dir / "serial.log", run_dir / "bfs-test.result"
    try:
        wait_for_completion(qemu_command(args, disk, iso, serial), serial,
                            run_dir / "qemu.log", args.timeout, args.monitor)
        extract_result(serial, result)
        print(verify_result(result, args.profile, names), end="")
    except (OSError, UnicodeError, ValueError):
        if serial.is_file():
            print(f"--- {serial} (tail) ---", file=sys.stderr)
            print(serial.read_bytes()[-8192:].decode("ascii", errors="replace"), file=sys.stderr)
        raise
    finally:
        iso.unlink(missing_ok=True)
    print(f"AROS x86_64 integration test passed ({len(names)} checks).", flush=True)
    return run_dir


def check_inputs(parser, args):
    for tool in ("qemu-system-x86_64", "xorriso"):
        if not shutil.which(tool):
            parser.error(f"{tool} is required")
    for path in (args.iso, args.handler, args.test_binary, args.bfs, args.image):
        if path and not path.is_file():
            parser.error(f"not found: {path}")


def build_parser(description=__doc__):
    parser = argparse.ArgumentParser(description=description)
    parser.add_argument("--iso", type=Path, required=True)
    parser.add_argument("--handler", type=Path, required=True)
    parser.add_argument("--test-binary", type=Path, required=True)
    parser.add_argument("--bfs", type=Path, required=True, help="host bfs command")
    parser.add_argument("--profile", choices=("full", "quick"), default="full")
    parser.add_argument("--filter", default="")
    parser.add_argument("--timeout", type=int, default=3600)
    parser.add_argument("--memory", type=int, default=512)
    parser.add_argument("--cpus", type=int, default=1, help="more than one needs an SMP ISO")
    parser.add_argument("--controller", choices=sorted(MACHINES), default="ahci")
    parser.add_argument("--control", default="LONGNAMES", help="Control entry of the mountlist")
    parser.add_argument("--offset-mib", type=int, default=0, help="where the volume starts on the disk")
    parser.add_argument("--mount-entry", action="append", default=[],
                        help="mountlist entry to add or replace, as NAME = VALUE")
    parser.add_argument("--image", type=Path, help="prepared BFS image; the test uses a copy")
    parser.add_argument("--blkdebug", type=json.loads, help="options of QEMU's blkdebug, as JSON")
    parser.add_argument("--write-log", type=Path, help="record writes and flushes here")
    parser.set_defaults(monitor="")
    return parser


def main():
    parser = build_parser()
    args = parser.parse_args()
    check_inputs(parser, args)
    try:
        run_guest(args)
    except (OSError, UnicodeError, ValueError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
