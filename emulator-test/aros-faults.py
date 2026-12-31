#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Device faults, damaged superblocks and power cuts on native AROS x86_64.

Each case boots AROS in QEMU on a copy of one prepared volume. QEMU's blkdebug
injects the device errors. For the power cuts QEMU's blklogwrites records every
write and cache flush of a workload; the host then builds the disks that a
power loss at any point may leave and checks each of them.

The disk is on the IDE controller by default: after a failed request
ahci.device also fails some requests for intact sectors, with or without BFS,
so the injected errors would not be the only ones.
"""
from concurrent.futures import ThreadPoolExecutor
import importlib.util
import json
from pathlib import Path
import random
import shutil
import struct
import subprocess  # nosec B404
import sys
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent


def load(name, filename):
    spec = importlib.util.spec_from_file_location(name, HERE / filename)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


sys.path.insert(0, str(HERE))
AROS = load("aros_ci_test", "aros-ci-test.py")
COMPAT = load("compatibility_test", "compatibility-test.py")

IMAGE_MIB = 8
BLOCK = 4096
EIO = 5
LOG_MAGIC = 0x6A736677736872
LOG_FLUSH, LOG_DISCARD = 1, 4
# With COMMIT=SYNC every close and metadata operation of these tests commits.
WORKLOAD = "basic_01+rename+truncate+overwrite+snap+append"
FAULT_SEED = 0x7002
LEAST_CUTS = 100


def seeded(size, seed):
    data, state = bytearray(), seed
    for _ in range(size):
        state = (state ^ (state << 13)) & 0xFFFFFFFF
        state ^= state >> 17
        state = (state ^ (state << 5)) & 0xFFFFFFFF
        data.append(state & 0xFF)
    return bytes(data)


def guest(args, image, test, **options):
    """Run one image test on a copy of image; return the disk it left."""
    values = {**vars(args), "image": image, "filter": test, **options}
    return AROS.run_guest(type(args)(**values)) / "bfs.img"


def host_check(args, image, *options):
    return AROS.subprocess.run([str(args.bfs), "check", str(image), *options], capture_output=True,  # nosec B603
                               text=True, check=False, shell=False)


def require_clean(args, image):
    checked = host_check(args, image)
    if checked.returncode:
        raise ValueError(f"{image}: bfs check: {checked.stdout}{checked.stderr}")


def oracle(image):
    completed = AROS.subprocess.run(  # nosec B603
        [sys.executable, str(ROOT / "tools/bfs-format-oracle.py"), str(image)],
        capture_output=True, text=True, check=False, shell=False)
    if completed.returncode:
        raise ValueError(f"{image}: the oracle rejects the volume: {completed.stdout}")
    return json.loads(completed.stdout)


def fault_files(view):
    return {item["path"]: item["sha256"] for item in view["namespace"]
            if item["path"] in ("/fault-good", "/fault-bad")}


# ── Device errors and damaged superblocks ───────────────────


def read_error(args, base, _work):
    """An unreadable data block costs its file only."""
    sector = base.read_bytes().index(seeded(BLOCK, FAULT_SEED)) // 512
    left = guest(args, base, "faultread_72", blkdebug={"inject-error": [
        {"event": "none", "iotype": "read", "errno": EIO, "sector": sector, "once": False}]})
    require_clean(args, left)


def write_error(args, base, _work):
    """No write reaches the disk; the flush says so and the volume is unchanged."""
    left = guest(args, base, "faultcommit_73", blkdebug={"inject-error": [
        {"event": "none", "iotype": "write", "errno": EIO, "once": False}]})
    if left.read_bytes() != base.read_bytes():
        raise ValueError("the disk changed although every write failed")
    guest(args, left, "faultkept_71")


def flush_error(args, base, _work):
    """The first commit's metadata flush succeeds, every later flush fails."""
    left = guest(args, base, "faultcommit_73", blkdebug={
        "set-state": [{"event": "flush_to_disk", "state": 1, "new_state": 2}],
        "inject-error": [{"event": "flush_to_disk", "state": 2, "errno": EIO, "once": False}]})
    require_clean(args, guest(args, left, "faultkept_71"))


def mount_flush_error(args, base, _work):
    """The mount barrier fails; the volume must stay unmounted and unchanged."""
    # QEMU passes a flush on only if something was written before it, so
    # rewrite the last sector, which holds zeros, before the machine starts.
    data = base.read_bytes()
    if any(data[-512:]):
        raise ValueError("the last sector of the volume is in use")
    left = guest(args, base, "faultnomount_74", blkdebug={"inject-error": [
        {"event": "flush_to_disk", "errno": EIO, "once": False}]},
        monitor=f'qemu-io -d bfsdrive "write -P 0 {len(data) - 512} 512"\ncont\n')
    if left.read_bytes() != base.read_bytes():
        raise ValueError("the disk changed although the volume was not mounted")


def damaged(base, work, slots):
    image = work / f"damaged-{'-'.join(map(str, slots))}.bfs"
    shutil.copyfile(base, image)
    for slot in slots:
        COMPAT.alter_copy(image, slot, damaged=True)
    return image


def first_superblock(args, base, work):
    """The volume mounts from the second superblock."""
    require_clean(args, guest(args, damaged(base, work, [0]), "faultkept_71"))


def second_superblock(args, base, work):
    """The volume mounts from the first superblock."""
    require_clean(args, guest(args, damaged(base, work, [1]), "faultkept_71"))


def both_superblocks(args, base, work):
    """Without a valid superblock nothing mounts and nothing is written."""
    image = damaged(base, work, [0, 1])
    if guest(args, image, "faultnomount_74").read_bytes() != image.read_bytes():
        raise ValueError("the disk changed although the volume was not mounted")


# ── Power cuts ──────────────────────────────────────────────


def read_log(path):
    """Yield (offset, data or None for a flush) from a blklogwrites log."""
    log = path.read_bytes()
    magic, version, count, sector = struct.unpack_from("<QQQI", log)
    if magic != LOG_MAGIC or version != 1:
        raise ValueError("unknown write log format")
    position = sector
    for _ in range(count):
        target, sectors, flags, _length = struct.unpack_from("<QQQQ", log, position)
        position += sector
        if flags & LOG_DISCARD:
            raise ValueError("unexpected discard in the write log")
        if flags & LOG_FLUSH:
            yield 0, None
        if sectors:
            yield target * sector, log[position:position + sectors * sector]
            position += sectors * sector


def split_epochs(entries):
    """Group the writes between two flushes; their order on disk is free."""
    epochs = [[]]
    for offset, data in entries:
        if data is None:
            epochs.append([])
        else:
            epochs[-1].append((offset, data))
    return epochs


def cut_choices(writes, rng):
    """Which writes of an epoch reached the disk when the power failed."""
    if not writes:
        return
    cut = rng.randrange(len(writes) + 1)
    yield "prefix", writes[:cut]
    yield "last only", writes[-1:]
    yield "random", [write for write in writes if rng.random() < 0.5]


def power_cut_disks(base, epochs, rng):
    disk = bytearray(base.read_bytes())
    for number, writes in enumerate(epochs):
        for kind, landed in cut_choices(writes, rng):
            torn = bytearray(disk)
            for offset, data in landed:
                torn[offset:offset + len(data)] = data
            yield f"epoch {number}, {kind} ({len(landed)}/{len(writes)} writes)", bytes(torn)
        for offset, data in writes:
            disk[offset:offset + len(data)] = data


def check_cut(args, work, expected, case):
    """Return what a power loss cost: nothing, unreachable blocks or an unfinished deletion.

    A deletion of a snapshot spans several commits. The next writable mount
    completes it; until then a read-only check reports its reference counts as
    errors. `bfs check --repair` mounts writable.
    """
    index, (label, data) = case
    image = work / f"cut-{index}.bfs"
    image.write_bytes(data)
    if fault_files(oracle(image)) != expected:
        raise ValueError(f"{label}: files of an earlier commit changed")
    state = ("intact", "unreachable blocks", "unfinished deletion")[
        min(host_check(args, image).returncode, 2)]
    recovered = host_check(args, image, "--repair")
    if recovered.returncode not in (0, 1) or "Errors: 0" not in recovered.stdout:
        raise ValueError(f"{label}: bfs check: {recovered.stdout}{recovered.stderr}")
    require_clean(args, image)
    if fault_files(oracle(image)) != expected:
        raise ValueError(f"{label}: the recovery changed files of an earlier commit")
    image.unlink()
    return state


def recorded_workload(args, base, work):
    """Run the workload once; return the writes between its flushes."""
    log = work / "writes.log"
    left = guest(args, base, WORKLOAD, write_log=log, control="LONGNAMES COMMIT=SYNC")
    epochs = split_epochs(read_log(log))
    replayed = bytearray(base.read_bytes())
    for offset, data in (write for writes in epochs for write in writes):
        replayed[offset:offset + len(data)] = data
    if bytes(replayed) != left.read_bytes():
        raise ValueError("the write log does not reproduce the disk")
    return epochs


def power_cut(args, base, work):
    """Every disk that a power loss may leave holds a valid committed state."""
    epochs = recorded_workload(args, base, work)
    cases = list(power_cut_disks(base, epochs, random.Random(43)))  # nosec B311
    if len(cases) < LEAST_CUTS:
        raise ValueError(f"only {len(cases)} cuts; the workload commits too rarely")
    expected = fault_files(oracle(base))
    with ThreadPoolExecutor(6) as pool:
        states = list(pool.map(lambda case: check_cut(args, work, expected, case),
                               enumerate(cases)))
    counts = {state: states.count(state) for state in sorted(set(states))}
    print(f"power cut: {len(epochs) - 1} flushes, {len(cases)} disks checked: {counts}", flush=True)
    for state in counts:
        label, data = cases[states.index(state)]
        image = work / "boot.bfs"
        image.write_bytes(data)
        print(f"booting {label}: {state}", flush=True)
        guest(args, image, "faultkept_71")


CASES = (read_error, write_error, flush_error, mount_flush_error, first_superblock,
         second_superblock, both_superblocks, power_cut)


def main():
    parser = AROS.build_parser(__doc__)
    parser.add_argument("--case", action="append", choices=[case.__name__ for case in CASES])
    parser.set_defaults(controller="ata")
    args = parser.parse_args()
    AROS.check_inputs(parser, args)
    selected = args.case
    del args.case
    failed = []
    with tempfile.TemporaryDirectory(prefix="bfs-aros-faults-") as directory:
        work = Path(directory)
        blank = work / "blank.bfs"
        with blank.open("wb") as stream:
            stream.truncate(IMAGE_MIB * 1024 * 1024)
        AROS.run_checked([args.bfs, "format", blank, "--label", "Faults",
                          "--block-size", str(BLOCK)], stdout=subprocess.DEVNULL)
        base = guest(args, blank, "faultmake_70")
        for case in CASES:
            if selected and case.__name__ not in selected:
                continue
            try:
                case(args, base, work)
                print(f"PASS {case.__name__}: {case.__doc__}", flush=True)
            except (OSError, ValueError) as error:
                failed.append(case.__name__)
                print(f"FAIL {case.__name__}: {error}", flush=True)
    print(f"AROS fault cases failed: {', '.join(failed)}" if failed else "AROS fault cases passed.")
    return bool(failed)


if __name__ == "__main__":
    sys.exit(main())
