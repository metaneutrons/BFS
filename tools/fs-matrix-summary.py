#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Summarize runs of emulator-test/fs-matrix.sh as times relative to one filesystem.

Usage: fs-matrix-summary.py [--ref pfs3] LABEL

Each build/benchmark/LABEL-* run counts only when every filesystem's output
ends in PASS. Per phase the table gives, for each filesystem, the median over
runs of its time divided by the reference filesystem's time in the same run
(1.00 = as fast as the reference, below 1 = faster), and the reference's
mean time in milliseconds. The last rows give the geometric mean of these
ratios over all phases and over the phases without ExAll listings.
"""

import argparse
import math
from pathlib import Path
import statistics

ROOT = Path(__file__).resolve().parent.parent
ORDER = ["bfs", "pfs3", "sfs", "ffs", "fat"]


def load(path):
    values = {}
    for line in path.read_text(encoding="ascii", errors="replace").splitlines():
        name, _, value = line.partition("\t")
        values[name] = value
    return values


def runs(label):
    found = []
    for run_dir in sorted((ROOT / "build/benchmark").glob(f"{label}-*")):
        results = run_dir / "system/Results"
        outputs = {path.stem: load(path) for path in results.glob("*.tsv")}
        if outputs and all(values.get("PASS") == "1" for values in outputs.values()):
            found.append(outputs)
    return found


def geomean(values):
    return math.exp(statistics.mean(math.log(value) for value in values))


def phase_medians(rows, names, ref, phase):
    """Median ratio to the reference per filesystem; NaN when no run measured it.

    A phase faster than the timer resolution can read 0 µs; such a run gives
    no ratio for that phase.
    """
    medians = {}
    for fs in names:
        ratios = [int(run[fs][phase]) / int(run[ref][phase]) for run in rows
                  if int(run[ref][phase]) > 0 and int(run[fs][phase]) > 0]
        medians[fs] = statistics.median(ratios) if ratios else float("nan")
    return medians


def measured(values):
    return [value for value in values if not math.isnan(value)]


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--ref", default="pfs3", help="reference filesystem (default pfs3)")
    parser.add_argument("label")
    args = parser.parse_args()

    rows = runs(args.label)
    print(f"== {args.label}: {len(rows)} valid runs, reference {args.ref}")
    if not rows:
        return
    present = set(rows[0])
    if args.ref not in present:
        raise SystemExit(f"reference {args.ref} not in runs")
    names = [fs for fs in ORDER if fs in present] + sorted(present - set(ORDER))
    print_table(rows, names, args.ref)


def print_table(rows, names, ref):
    phases = [name for name in rows[0][ref] if name.endswith("_US")]
    width = max(len(phase[:-3]) for phase in phases)
    print(f"{'phase':<{width}} {ref + ' ms':>9} " + " ".join(f"{fs:>6}" for fs in names))
    medians = {phase: phase_medians(rows, names, ref, phase) for phase in phases}
    for phase in phases:
        reference = statistics.mean(int(run[ref][phase]) for run in rows) / 1000
        cells = " ".join(f"{medians[phase][fs]:6.2f}" for fs in names)
        print(f"{phase[:-3]:<{width}} {reference:9.1f} {cells}")
    without_exall = [phase for phase in phases if "EXALL" not in phase]
    for title, selected in (("GEOMEAN_ALL", phases), ("GEOMEAN_NO_EXALL", without_exall)):
        cells = " ".join(f"{geomean(measured(medians[p][fs] for p in selected)):6.2f}"
                         for fs in names)
        print(f"{title:<{width}} {'':>9} {cells}")


if __name__ == "__main__":
    main()
