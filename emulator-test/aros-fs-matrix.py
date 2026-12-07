#!/usr/bin/env python3
"""Relative benchmark of BFS, PFS3, SFS, FFS and FAT on native AROS x86_64 in QEMU.

Usage: aros-fs-matrix.py --iso AROS.iso --handler bfshandler --bench fs-compare-bench
                         --bfs HOST-BFS [--mode durable] [--test bfs-test] [--serial]
                         LABEL COUNT

Each run boots the AROS boot ISO, extended by the BFS handler, the benchmark
program, one Mountlist per filesystem and an S:User-Startup, with one empty
256 MiB raw disk per filesystem on the q35 AHCI ports. PFS3, SFS, FFS
(afs-handler) and FAT (fat-handler) are the handlers of the ISO;
SYS:System/Format formats them in the guest, BFS is formatted on the host.
The unchanged checked compare workload (tools/fs-compare-bench.c) runs on
every volume; run i starts with filesystem (i - 1) mod N. The guest then
copies its outputs to BFS0:fsm-results and powers off; the host reads them
through `bfs mount` (FUSE) into build/benchmark/LABEL-I/system/Results, the
layout of emulator-test/fs-matrix.sh, so tools/fs-matrix-summary.py
summarizes them.

--mode durable makes every timed phase include the commit of its writes
(fs-compare-bench durable), so a filesystem that defers writes past Close no
longer looks faster. --test runs the given bfs-test build on BFS0: before the
benchmarks; its log lands next to the results as bfs-test.log. --serial adds
debug=serial to the AROS command line and writes COM1 to LABEL-I/serial.log.
"""
import argparse
import hashlib
import shutil
import subprocess  # nosec B404
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ci_runner import stop_process_group  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
DISK_MIB = 256
SECTORS_PER_TRACK = 32
# AHCI ports of the q35 machine; QEMU puts -cdrom on port 2.
PORTS = (0, 1, 3, 4, 5)
FILESYSTEMS = {
    # name: (device, handler path in the guest, DosType, Format arguments or None)
    "bfs": ("BFS0", "L:bfshandler", "0x42465300", None),
    "pfs3": ("PFS0", "L:pfs3-handler", "0x50465303", "NAME PFSTest"),
    "sfs": ("SFS0", "L:sfs-handler", "0x53465300", "NAME SFSTest"),
    "ffs": ("FFS0", "L:afs-handler", "0x444F5303", "NAME FFSTest FFS INTL"),
    "fat": ("FAT0", "L:fat-handler", "0x46415400", "NAME FATTEST"),
}
RESULTS_DIR = "fsm-results"


def run_checked(argv, **kwargs):
    # Trusted local argv, resolved executables and no shell.
    # nosemgrep: python.lang.security.audit.dangerous-subprocess-use-tainted-env-args.dangerous-subprocess-use-tainted-env-args, python.lang.security.audit.dangerous-subprocess-use-audit.dangerous-subprocess-use-audit
    return subprocess.run([str(value) for value in argv], check=True, shell=False, **kwargs)  # nosec B603


def mountlist(handler, dostype, unit):
    return (f"FileSystem = {handler}\nStacksize = 65536\nPriority = 5\nGlobVec = -1\n"
            f"Device = ahci.device\nUnit = {unit}\nSurfaces = 1\n"
            f"BlocksPerTrack = {SECTORS_PER_TRACK}\nBlockSize = 512\nLowCyl = 0\n"
            f"HighCyl = {DISK_MIB * 2048 // SECTORS_PER_TRACK - 1}\nBuffers = 50\n"
            f"BufMemType = 0\nDosType = {dostype}\nActivate = 1\n")


def user_startup(names, start, mode="normal", test=False):
    lines = ["; Relative filesystem benchmark, written by emulator-test/aros-fs-matrix.py",
             "Stack 65536", "Version >RAM:info.txt"]
    if test:
        lines.append("C:bfs-test BFS0: LOG=RAM:bfs-test.log >RAM:bfs-test.txt")
    for name in names:
        device, _, _, options = FILESYSTEMS[name]
        if options:
            lines.append(f"SYS:System/Format DRIVE {device}: {options} NOICONS QUICK "
                         f"<S:return >RAM:format-{name}.txt")
    lines.append("Info >RAM:info-after-format.txt")
    for k in range(len(names)):
        name = names[(start + k) % len(names)]
        suffix = " durable" if mode == "durable" else ""
        lines.append(f"C:fs-compare-bench {FILESYSTEMS[name][0]}:{suffix} >RAM:{name}.tsv")
    # The BFS handler commits after a second without packets.
    lines += [f"MakeDir BFS0:{RESULTS_DIR}", f"List RAM: >RAM:ram-list.txt",
              f"Copy RAM:#? TO BFS0:{RESULTS_DIR} QUIET",
              f"Echo done >BFS0:{RESULTS_DIR}/complete.txt", "Wait 5", "C:Shutdown"]
    return "\n".join(lines) + "\n"


def patch_grub(text, serial=False):
    """Boot the first GRUB entry without waiting for the menu.

    AROS reads the debug option only as " debug=serial" with a leading space
    (arch/all-native/bootconsole/common.c); the default port is COM1."""
    entry = "multiboot2 /boot/pc/bootstrap.xz ATA=32bit $bootstrap_flags"
    if "set timeout=5" not in text or entry not in text:
        raise ValueError("unexpected grub.cfg layout in the AROS ISO")
    text = text.replace("set timeout=5", "set timeout=0", 1)
    if serial:
        text = text.replace(entry, entry + " debug=serial", 1)
    return text


def build_iso(args, run_dir, names, start):
    staging = run_dir / "staging"
    staging.mkdir()
    # The CD file system takes the protection bits from the Rock Ridge modes;
    # without the execute bits AROS refuses to run the program.
    programs = [(args.handler, "bfshandler", "/L/"), (args.bench, "fs-compare-bench", "/C/")]
    if args.test:
        programs.append((args.test, "bfs-test", "/C/"))
    maps = []
    for source, name, directory in programs:
        shutil.copyfile(source, staging / name)
        (staging / name).chmod(0o755)
        maps += ["-map", staging / name, directory + name]
    for name, port in zip(names, PORTS):
        device, handler, dostype, _ = FILESYSTEMS[name]
        (staging / device).write_text(mountlist(handler, dostype, port), encoding="ascii")
        maps += ["-map", staging / device, f"/Devs/DOSDrivers/{device}"]
    grub = staging / "grub.cfg"
    run_checked([shutil.which("xorriso"), "-osirrox", "on", "-indev", args.iso,
                 "-extract", "/boot/grub/grub.cfg", grub],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    grub.chmod(0o644)
    grub.write_text(patch_grub(grub.read_text(encoding="ascii"), args.serial), encoding="ascii")
    (staging / "return").write_text("\n", encoding="ascii")
    (staging / "User-Startup").write_text(user_startup(names, start, args.mode, bool(args.test)),
                                          encoding="ascii")
    maps += ["-map", grub, "/boot/grub/grub.cfg", "-map", staging / "return", "/S/return",
             "-map", staging / "User-Startup", "/S/User-Startup"]
    iso = run_dir / "bench.iso"
    # The vanilla ISO is a GPT hybrid whose partitions xorriso cannot replay;
    # QEMU needs only the BIOS El Torito image, rebuilt with GRUB's boot info.
    run_checked([shutil.which("xorriso"), "-indev", args.iso, "-outdev", iso, *maps,
                 "-boot_image", "any", "discard",
                 "-boot_image", "any", "cat_path=/boot.catalog",
                 "-boot_image", "grub", "bin_path=/boot/grub/i386-pc/eltorito.img",
                 "-boot_image", "any", "emul_type=no_emulation",
                 "-boot_image", "any", "load_size=2048",
                 "-boot_image", "any", "boot_info_table=on",
                 "-boot_image", "grub", "grub2_boot_info=on"],
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return iso


def make_disks(args, run_dir, names):
    disks = []
    for name in names:
        disk = run_dir / f"{name}.img"
        with disk.open("wb") as image:
            image.truncate(DISK_MIB * 1024 * 1024)
        if name == "bfs":
            run_checked([args.bfs, "format", disk, "--label", "BFSTest", "--block-size", "4096"],
                        stdout=subprocess.DEVNULL)
        disks.append(disk)
    return disks


def run_qemu(args, run_dir, iso, disks):
    """Boot until the guest powers off; False when the timeout stopped it."""
    command = [shutil.which("qemu-system-x86_64"), "-machine", "q35",
               "-smp", "1", "-m", str(args.memory)]
    command += ["-enable-kvm", "-cpu", "host"] if args.kvm else ["-cpu", "qemu64"]
    for disk, port in zip(disks, PORTS):
        command += ["-drive", f"file={disk},format=raw,if=ide,index={port},media=disk"]
    command += ["-cdrom", str(iso), "-boot", "d", "-display", "none",
                "-monitor", "none", "-no-reboot",
                "-serial", f"file:{run_dir / 'serial.log'}" if args.serial else "none"]
    with (run_dir / "qemu.log").open("wb") as output:
        # nosemgrep: python.lang.security.audit.dangerous-subprocess-use-tainted-env-args.dangerous-subprocess-use-tainted-env-args, python.lang.security.audit.dangerous-subprocess-use-audit.dangerous-subprocess-use-audit
        process = subprocess.Popen([str(value) for value in command], stdout=output,  # nosec B603
                                   stderr=subprocess.STDOUT, shell=False, start_new_session=True)
        try:
            process.wait(timeout=args.timeout)
            return True
        except subprocess.TimeoutExpired:
            return False
        finally:
            stop_process_group(process)


def collect(args, disk, results):
    """Copy BFS0:fsm-results from the BFS image through a read-only FUSE mount."""
    results.mkdir(parents=True)
    with tempfile.TemporaryDirectory(prefix="fsm-mount-") as mount:
        # nosemgrep: python.lang.security.audit.dangerous-subprocess-use-tainted-env-args.dangerous-subprocess-use-tainted-env-args, python.lang.security.audit.dangerous-subprocess-use-audit.dangerous-subprocess-use-audit
        process = subprocess.Popen([str(args.bfs), "mount", str(disk), mount],  # nosec B603
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                   shell=False, start_new_session=True)
        try:
            source = Path(mount) / RESULTS_DIR
            for _ in range(50):
                if source.is_dir() or process.poll() is not None:
                    break
                time.sleep(0.1)
            if source.is_dir():
                for path in source.iterdir():
                    shutil.copyfile(path, results / path.name)
        finally:
            run_checked([shutil.which("fusermount3") or shutil.which("fusermount"), "-u", mount],
                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            process.wait(timeout=10)
    return (results / "complete.txt").is_file()


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--iso", type=Path, required=True)
    parser.add_argument("--handler", type=Path, required=True)
    parser.add_argument("--bench", type=Path, required=True)
    parser.add_argument("--bfs", type=Path, required=True, help="host bfs command with FUSE")
    parser.add_argument("--filesystems", default="bfs pfs3 sfs ffs fat",
                        help="bfs and up to four of pfs3 sfs ffs fat; BFS carries the results")
    parser.add_argument("--timeout", type=int, default=900)
    parser.add_argument("--memory", type=int, default=1024)
    parser.add_argument("--no-kvm", dest="kvm", action="store_false")
    parser.add_argument("--mode", choices=("normal", "durable"), default="normal")
    parser.add_argument("--test", type=Path, help="bfs-test build to run on BFS0: first")
    parser.add_argument("--serial", action="store_true", help="log the AROS debug output")
    parser.add_argument("label")
    parser.add_argument("count", type=int)
    args = parser.parse_args()
    names = args.filesystems.split()
    if ("bfs" not in names or len(names) > len(PORTS) or len(set(names)) != len(names)
            or any(n not in FILESYSTEMS for n in names)):
        parser.error(f"--filesystems: bfs and up to four of {' '.join(FILESYSTEMS)}")
    missing = [tool for tool in ("qemu-system-x86_64", "xorriso") if not shutil.which(tool)]
    if not (shutil.which("fusermount3") or shutil.which("fusermount")):
        missing.append("fusermount3")
    if missing:
        parser.error(f"required: {' '.join(missing)}")
    for path in (args.iso, args.handler, args.bench, args.bfs, args.test):
        if path and not path.is_file():
            parser.error(f"not found: {path}")
    return args, names


def passed(output):
    return output.is_file() and "PASS\t1\n" in output.read_text(encoding="ascii", errors="replace")


def test_passed(log):
    """bfs-test logs "# SUMMARY<TAB>passed<TAB>run<TAB>failed" at the end."""
    text = log.read_text(encoding="ascii", errors="replace") if log.is_file() else ""
    for line in text.splitlines():
        fields = line.split("\t")
        if fields[0] == "# SUMMARY" and len(fields) == 4:
            return fields[3] == "0" and fields[1] == fields[2] != "0"
    return False


def run_once(args, names, index):
    run_dir = ROOT / "build/benchmark" / f"{args.label}-{index}"
    run_dir.mkdir(parents=True)
    iso = build_iso(args, run_dir, names, (index - 1) % len(names))
    disks = make_disks(args, run_dir, names)
    powered_off = run_qemu(args, run_dir, iso, disks)
    results = run_dir / "system/Results"
    complete = collect(args, disks[names.index("bfs")], results)
    if args.test and not test_passed(results / "bfs-test.log"):
        print(f"FAIL {run_dir}: bfs-test did not pass", flush=True)
    for name in names:
        if not passed(results / f"{name}.tsv"):
            print(f"FAIL {run_dir}: {name} did not pass", flush=True)
    if not (powered_off and complete):
        print(f"FAIL {run_dir}: guest did not finish (timeout or no results)", flush=True)
    for disk in disks:
        disk.unlink()
    iso.unlink()


def main():
    args, names = parse_args()
    for path in (args.iso, args.handler, args.bench, args.test):
        if path:
            print(f"{digest(path)}  {path}", flush=True)
    for index in range(1, args.count + 1):
        run_once(args, names, index)
    print(f"Series {args.label} complete.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
