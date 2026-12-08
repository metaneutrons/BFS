#!/usr/bin/env python3
"""Summarize the v0.4.0 release series: BFS/PFS3 medians and paired ratios.

Usage: summarize.py [results-directory]

Each start left ``rel-<handler>-<round>-<order>.bfs.tsv`` and ``.pfs3.tsv``.
The script prints a Markdown table with the BFS/PFS3 median per handler, the
median paired ratio v031/v030 and its range over the 16 rounds.
"""

import math
import statistics
import sys
from pathlib import Path

HANDLERS = ("v030", "v031")
ROUNDS = range(1, 17)


def load(path):
    """Return the key/value pairs of one result TSV."""
    values = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        key, _, value = line.partition("\t")
        values[key] = value
    return values


def load_runs(root):
    """Load the BFS and PFS3 results of every start."""
    runs = {}
    for handler in HANDLERS:
        for index in ROUNDS:
            order = "bfs-first" if index % 2 else "pfs3-first"
            stem = root / f"rel-{handler}-{index}-{order}"
            runs[(handler, index)] = (
                load(Path(f"{stem}.bfs.tsv")),
                load(Path(f"{stem}.pfs3.tsv")),
            )
    return runs


def geometric_mean(values):
    """Return the geometric mean of positive values."""
    return math.exp(sum(math.log(value) for value in values) / len(values))


def main():
    """Print the summary table."""
    root = Path(sys.argv[1] if len(sys.argv) > 1 else Path(__file__).parent / "results")
    runs = load_runs(root)
    phases = [key for key in runs[("v031", 1)][0] if key.endswith("_US")]
    paired_medians = []
    ratio_medians = {handler: [] for handler in HANDLERS}
    print("| Phase | v030 | v031 | v031 / v030 | range |")
    print("| --- | ---: | ---: | ---: | ---: |")
    for phase in phases:
        ratios = {}
        for handler in HANDLERS:
            ratios[handler] = statistics.median(
                int(runs[(handler, i)][0][phase]) / int(runs[(handler, i)][1][phase])
                for i in ROUNDS
            )
            ratio_medians[handler].append(ratios[handler])
        pair = [
            int(runs[("v031", i)][0][phase]) / int(runs[("v030", i)][0][phase])
            for i in ROUNDS
        ]
        paired_medians.append(statistics.median(pair))
        print(
            f"| {phase[:-3]} | {ratios['v030']:.2f} | {ratios['v031']:.2f} | "
            f"{statistics.median(pair):.3f} | {min(pair):.2f}–{max(pair):.2f} |"
        )
    print()
    print(f"Geometric mean of the paired medians: {geometric_mean(paired_medians):.3f}")
    for handler in HANDLERS:
        print(
            f"Geometric mean of the BFS / PFS3 medians, {handler}: "
            f"{geometric_mean(ratio_medians[handler]):.3f}"
        )


if __name__ == "__main__":
    main()
