#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Map the samples of tools/fs-pc-profile.c to handler functions.

Usage: pc-profile-report.py SYMBOLS SAMPLES.bin [TOP]

SYMBOLS is a link map from emulator-test/pc-profile-build.sh (static functions
included), an unstripped handler (global symbols only) or - for none.

The symbols describe the handler that ran in the guest (its code hunk is the
first segment of the handler's seglist). Samples outside the
handler are grouped as "ROM" (Kickstart) or "other RAM" (libraries, other
code the handler called). The output is a flat profile: samples and share
per function, sorted by samples.
"""
import bisect
import collections
import os
import shutil
import struct
import subprocess  # nosec B404 - fixed toolchain binary, no shell
import sys


def symbols(handler):
    nm = shutil.which("m68k-amigaos-nm")
    if not nm:
        sys.exit("m68k-amigaos-nm not found")
    # nosemgrep: python.lang.security.audit.dangerous-subprocess-use-tainted-env-args.dangerous-subprocess-use-tainted-env-args, python.lang.security.audit.dangerous-subprocess-use-audit.dangerous-subprocess-use-audit
    out = subprocess.run([nm, "-n", handler], capture_output=True, text=True,  # nosec B603
                         check=True).stdout
    table = []
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[1] in "tT":
            table.append((int(parts[0], 16), parts[2].lstrip("_")))
    table.sort()
    if not table:
        sys.exit(f"{handler} has no code symbols; it is stripped. Use the link map "
                 "from emulator-test/pc-profile-build.sh or an unstripped build.")
    return table


def code_sections(asm_path):
    """Map each function label of a gcc .s file to its code section ordinal.

    The hunk object keeps one code hunk per section (.text, .text.unlikely)
    in order of first use, but its symbol table does not say which hunk a
    symbol belongs to.
    """
    order = []
    current = ".text"
    sections = {}
    with open(asm_path, encoding="utf-8") as stream:
        for line in stream:
            words = line.split()
            if not words:
                continue
            if words[0] == ".text":
                current = ".text"
            elif words[0] == ".section" and len(words) > 1:
                current = words[1].rstrip(",")
            elif words[0] in (".data", ".bss"):
                current = words[0]
            elif line[0] not in " \t." and line.rstrip().endswith(":"):
                if current.startswith(".text"):
                    if current not in order:
                        order.append(current)
                    sections[line.strip()[:-1]] = order.index(current)
    return sections


def map_symbols(map_path):
    """Symbols from a link map plus the local symbols of each linked object.

    The hunk output drops static functions, so the map gives the base of each
    code section of an object and the object's own symbol table (with the
    assembly that pc-profile-build.sh keeps beside it) gives its functions.
    """
    objdump = shutil.which("m68k-amigaos-objdump")
    if not objdump:
        sys.exit("m68k-amigaos-objdump not found")
    table = []
    bases = {}
    in_text = False
    with open(map_path, encoding="utf-8") as stream:
        for line in stream:
            if line.startswith(".text"):
                in_text = True
                continue
            if in_text and line.startswith(".") and not line.startswith(" "):
                break
            parts = line.split()
            if not in_text or len(parts) < 2:
                continue
            if parts[0] == ".text" and len(parts) >= 4:
                base, obj = int(parts[1], 16), parts[3]
                label = obj.rsplit("/", 1)[-1]
                number = len(bases.setdefault(obj, []))
                bases[obj].append(base)
                table.append((base, f"[{label}]" if number == 0 else f"[{label} #{number}]"))
            elif len(parts) == 2 and parts[0].startswith("0x"):
                table.append((int(parts[0], 16), parts[1].lstrip("_")))
    for obj, starts in bases.items():
        if not obj.endswith(".o"):
            continue
        label = obj.rsplit("/", 1)[-1]
        asm = obj[:-2] + ".s"
        sections = code_sections(asm) if os.path.exists(asm) else {}
        # nosemgrep: python.lang.security.audit.dangerous-subprocess-use-tainted-env-args.dangerous-subprocess-use-tainted-env-args, python.lang.security.audit.dangerous-subprocess-use-audit.dangerous-subprocess-use-audit
        out = subprocess.run([objdump, "-t", obj], capture_output=True,  # nosec B603
                             text=True, check=True).stdout
        for sym in out.splitlines():
            fields = sym.split()
            if len(fields) >= 4 and ".text" in fields:
                number = sections.get(fields[-1], 0)
                if len(starts) > 1 and fields[-1] not in sections:
                    continue  # section unknown: leave it to the [object] marker
                base = starts[min(number, len(starts) - 1)]
                table.append((base + int(fields[0], 16),
                              f"{fields[-1].lstrip('_')} ({label})"))
    table.sort()
    return table


MAX_SAMPLES = 256 * 1024  # buffer of tools/fs-pc-profile.c


def load(path):
    with open(path, "rb") as stream:
        data = stream.read()
    if data[:8] != b"BFSPCP01":
        sys.exit("not a profile file")
    workload = data[8:24].split(b"\0")[0].decode("ascii")
    samples, interrupts, segments, ticks = struct.unpack(">4I", data[24:40])
    offset = 40
    segs = []
    for _ in range(segments):
        segs.append(struct.unpack(">2I", data[offset:offset + 8]))
        offset += 8
    pcs = struct.unpack(f">{samples}I", data[offset:offset + 4 * samples])
    return workload, interrupts, ticks, segs, pcs


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    if sys.argv[1] == "-":
        table = []
    elif sys.argv[1].endswith(".map"):
        table = map_symbols(sys.argv[1])
    else:
        table = symbols(sys.argv[1])
    top = int(sys.argv[3]) if len(sys.argv) > 3 else 40
    workload, interrupts, ticks, segs, pcs = load(sys.argv[2])
    addresses = [address for address, _ in table]
    counts = collections.Counter()
    for pc in pcs:
        name = None
        if segs:
            start, size = segs[0]
            if start <= pc < start + size:
                offset = pc - start
                index = bisect.bisect_right(addresses, offset) - 1
                name = table[index][1] if index >= 0 else "handler"
        if name is None:
            for number, (start, size) in enumerate(segs[1:], 1):
                if start <= pc < start + size:
                    name = f"?segment{number}"
        if name is None:
            name = "ROM" if 0xF80000 <= pc < 0x1000000 else "other RAM"
        counts[name] += 1
    total = len(pcs)
    print(f"workload {workload}: {total} samples in the handler task, "
          f"{interrupts} interrupts in sampled windows, timer {ticks} E-clock ticks, "
          f"{len(segs)} segments")
    if not segs:
        print("WARNING: no handler segments recorded; no sample counts as handler code")
    if total >= MAX_SAMPLES:
        print("WARNING: the sample buffer filled; later windows were not sampled")
    in_handler = sum(n for name, n in counts.items() if name not in ("ROM", "other RAM"))
    print(f"handler code {100 * in_handler / max(total, 1):.1f} %, "
          f"ROM {100 * counts['ROM'] / max(total, 1):.1f} %, "
          f"other RAM {100 * counts['other RAM'] / max(total, 1):.1f} %")
    for name, number in counts.most_common(top):
        print(f"{number:8d} {100 * number / max(total, 1):6.2f} %  {name}")


if __name__ == "__main__":
    main()
