#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Summarize verified compare runs from emulator-test/bench-series.sh.

Usage: bench-summary.py [--suffix tsv] SERIES-NAME [SERIES-NAME...]
Each argument selects exactly the run directories
build/benchmark/SERIES-NAME-I-bfs-first and SERIES-NAME-I-pfs3-first, so a
series named "base" never takes in the runs of "base-2". A run counts only
when emulator-test/verify-bench-results.sh accepts it; rejected runs are
listed. The header gives the valid runs per filesystem order. Per phase the table
gives the mean BFS and PFS3 times in microseconds, their coefficients of
variation, the ratio of means, the per-run ratio range and median, and how
many runs exceed five times PFS3.
"""

import argparse
from pathlib import Path
import re
import statistics
import subprocess  # nosec B404 - runs the repository's fixed verifier script

ROOT = Path(__file__).resolve().parent.parent
LIMIT = 5.0
VERIFIER = ROOT / "emulator-test/verify-bench-results.sh"
MODES = {"tsv": "compare", "durable.tsv": "durable-compare"}
ORDERS = ("bfs-first", "pfs3-first")


def load(path):
    values = {}
    for line in path.read_text(encoding="ascii").splitlines():
        name, _, value = line.partition("\t")
        values[name] = value
    return values


def series_runs(prefix):
    """Return the run directories of exactly this series, in run order."""
    pattern = re.compile(rf"^{re.escape(prefix)}-([0-9]+)-({'|'.join(ORDERS)})$")
    matches = []
    for run_dir in (ROOT / "build/benchmark").glob(f"{prefix}-*"):
        match = pattern.match(run_dir.name)
        if match and run_dir.is_dir():
            matches.append((int(match.group(1)), match.group(2), run_dir))
    return sorted(matches)


def verified(run_dir, mode):
    # nosemgrep: python.lang.security.audit.dangerous-subprocess-use-tainted-env-args.dangerous-subprocess-use-tainted-env-args, python.lang.security.audit.dangerous-subprocess-use-audit.dangerous-subprocess-use-audit
    completed = subprocess.run(["bash", str(VERIFIER), str(run_dir), mode],  # nosec B603 B607
                               capture_output=True, text=True, check=False, shell=False)
    return completed.returncode == 0


def runs(prefix, suffix):
    mode = MODES[suffix]
    found, counts, rejected = [], {order: 0 for order in ORDERS}, []
    for _, order, run_dir in series_runs(prefix):
        results = run_dir / "system/Results"
        if not verified(run_dir, mode):
            rejected.append(run_dir.name)
            continue
        found.append((load(results / f"bfs.{suffix}"), load(results / f"pfs3.{suffix}")))
        counts[order] += 1
    return found, counts, rejected


def variation(values):
    return statistics.stdev(values) / statistics.mean(values) * 100 if len(values) > 1 else 0.0


def summarize(prefix, suffix):
    rows, counts, rejected = runs(prefix, suffix)
    orders = ", ".join(f"{counts[order]} {order}" for order in ORDERS)
    print(f"== {prefix}: {len(rows)} valid runs ({orders})")
    if rejected:
        print(f"rejected by the verifier: {' '.join(rejected)}")
    if not rows:
        return
    # Every run of a series must have the phase; a series that mixes guest
    # schemas reports only the phases they share.
    phases = [name for name in rows[0][0] if name.endswith("_US") and
              all(name in bfs and name in pfs3 for bfs, pfs3 in rows)]
    phase_width = max((len(name[:-3]) for name in phases), default=len("phase"))
    print(f"{'phase':<{phase_width}} {'BFS mean':>10} {'cv%':>5} {'PFS3 mean':>10} {'cv%':>5} "
          f"{'ratio':>6} {'range':>12} {'median':>6} {'>5x':>4}")
    for phase in phases:
        bfs = [int(b[phase]) for b, _ in rows]
        pfs3 = [int(p[phase]) for _, p in rows]
        # A phase faster than the timer resolution can read 0 µs; such a run
        # gives no ratio for that phase.
        ratios = [b / p for b, p in zip(bfs, pfs3) if p > 0] or [float("nan")]
        over = sum(ratio > LIMIT for ratio in ratios)
        print(f"{phase[:-3]:<{phase_width}} {statistics.mean(bfs):10.0f} {variation(bfs):5.1f} "
              f"{statistics.mean(pfs3):10.0f} {variation(pfs3):5.1f} "
              f"{statistics.mean(bfs) / max(statistics.mean(pfs3), 1):6.2f} "
              f"{min(ratios):5.2f}-{max(ratios):<6.2f} {statistics.median(ratios):6.2f} "
              f"{over:>2}/{len(rows)}")


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--suffix", default="tsv", choices=sorted(MODES),
                        help="output suffix: tsv (compare) or durable.tsv (durable-compare)")
    parser.add_argument("series", nargs="+")
    args = parser.parse_args()
    for prefix in args.series:
        summarize(prefix, args.suffix)


if __name__ == "__main__":
    main()
