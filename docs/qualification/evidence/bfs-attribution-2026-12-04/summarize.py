#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Verify and summarize the attribution run of 4 December 2026.

Applies the reading fixed in PILOT_SCOPE.md: parts `rel` and `deep` come from
results/ (run 1), parts `split` and `splitd` from results2/ (run 2, accepted
attempts only, see attempts.tsv). It runs the strict repository verifier on
every evaluated start, reads the times from part `rel`, the exact counts from
parts `deep`, `split` and `splitd`, and writes summary.json and tables.md.
Probe intervals are inclusive and nested. Nothing here adds or extrapolates
them; the largest sampled scopes are ranked, never summed.
"""
import csv
import json
import statistics
import subprocess  # nosec B404 - fixed repository verifier, no shell
import sys
from pathlib import Path

BUNDLE = Path(__file__).resolve().parent
ROOT = BUNDLE.parents[3]
VERIFIER = ROOT / "emulator-test/verify-bench-results.sh"
RESULTS = BUNDLE / "results"
RESULTS2 = BUNDLE / "results2"
PARTS = {
    "rel": ("compare", "tsv"),
    "deep": ("deep-compare", "deep-compare.tsv"),
    "split": ("split-write-compare", "split.tsv"),
    "splitd": ("split-write-durable-compare", "split.tsv"),
}
# Operations per phase, as the guest performs them (tools/fs-compare-bench.c).
OPERATIONS = {
    "SMALL_CREATE_40": (40, "file"),
    "LOOKUP_400": (400, "lookup"),
    "SMALL_READ_40": (40, "file"),
    "SMALL_DELETE_40": (40, "file"),
    "APPEND_4K_1M": (256, "write"),
    "APPEND_1K_256K": (256, "write"),
    "LIST_EXNEXT_40_ENTRIES_FIRST_PASS": (40, "entry"),
    "LIST_EXNEXT_40_ENTRIES_REPEAT10_TOTAL": (400, "entry"),
    "LIST_EXNEXT_400_ENTRIES_FIRST_PASS": (400, "entry"),
    "LIST_EXNEXT_400_ENTRIES_REPEAT10_TOTAL": (4000, "entry"),
    "LIST_EXNEXT_1000_ENTRIES_FIRST_PASS": (1000, "entry"),
    "LIST_EXNEXT_1000_ENTRIES_REPEAT10_TOTAL": (10000, "entry"),
}
TARGETS = tuple(OPERATIONS)
VARIATION_BOUND = 0.05
SCOPE_TOP = 16
# Counts that appear in the per-operation tables, in reading order.
COUNTS = (
    "PACKET_CALLS", "PACKET_OPEN_CALLS", "PACKET_READ_CALLS", "PACKET_WRITE_CALLS",
    "PACKET_END_CALLS", "PACKET_DELETE_CALLS", "PACKET_FLUSH_CALLS", "PACKET_OTHER_CALLS",
    "INODE_READ_CALLS", "WRITE_DETAIL_INODE_READ_CALLS", "WRITE_DETAIL_INODE_WRITE_CALLS",
    "BTREE_SEARCH_CALLS", "BTREE_INDEX_HINT_HITS", "BTREE_LEAF_HINT_HITS",
    "CACHE_READ_CALLS", "CACHE_READ_HITS", "CACHE_READ_MISSES",
    "FREE_TREE_NODE_VIEWS", "FREE_TREE_RESIDENT_VIEWS",
    "DIR_TREE_NODE_VIEWS", "DIR_TREE_RESIDENT_VIEWS",
    "DIR_TREE_LEAF_NODE_VIEWS", "DIR_TREE_LEAF_RESIDENT_VIEWS",
    "DIR_TREE_INTERNAL_NODE_VIEWS", "DIR_TREE_INTERNAL_RESIDENT_VIEWS",
    "INODE_TREE_NODE_VIEWS", "INODE_TREE_RESIDENT_VIEWS",
    "INODE_TREE_LEAF_NODE_VIEWS", "INODE_TREE_LEAF_RESIDENT_VIEWS",
    "INODE_TREE_INTERNAL_NODE_VIEWS", "INODE_TREE_INTERNAL_RESIDENT_VIEWS",
    "REFCOUNT_TREE_NODE_VIEWS", "REFCOUNT_TREE_RESIDENT_VIEWS",
    "OTHER_TREE_NODE_VIEWS", "OTHER_TREE_RESIDENT_VIEWS",
    "NODE_CRC_READ_CALLS", "NODE_CRC_WRITE_CALLS",
    "NODE_WRITES", "FREE_TREE_NODE_WRITES", "DIR_TREE_NODE_WRITES",
    "INODE_TREE_NODE_WRITES", "REFCOUNT_TREE_NODE_WRITES", "OTHER_TREE_NODE_WRITES",
    "FREE_TREE_ALLOCATION_BODY_NODE_WRITES", "FREE_TREE_RESERVE_REFILL_NODE_WRITES",
    "FREE_TREE_RESERVE_RETURN_NODE_WRITES", "FREE_TREE_POST_PUBLISH_PENDING_RECLAIM_NODE_WRITES",
    "FREE_TREE_OTHER_NODE_WRITES", "DEFERRED_NODE_WRITES",
    "FREESPACE_ALLOCS", "FREE_TREE_RESERVE_RETURN_CALLS", "FREE_TREE_RESERVE_RETURN_RUNS",
    "FREE_TREE_RESERVE_RETURN_BLOCKS", "IFACE_FREE_CALLS", "IFACE_ALLOC_CALLS",
    "BTREE_MALLOC_CALLS", "BTREE_FREE_CALLS",
    "TXN_COMMITS", "SEALED_COMMITS", "SEALED_METADATA_FENCES", "SUPERBLOCK_PUBLICATIONS",
    "POST_PUBLISH_RECLAIM_PASSES", "BIO_UPDATES", "BIO_READS", "BIO_WRITES",
    "DATA_READS", "DATA_WRITES", "EXTENT_MAPS",
)


def verify(run_dir, mode):
    """True if the strict repository verifier accepts the start."""
    # nosemgrep: python.lang.security.audit.dangerous-subprocess-use-audit.dangerous-subprocess-use-audit
    result = subprocess.run([str(VERIFIER), str(run_dir), mode],  # nosec B603
                            capture_output=True, text=True, check=False)
    return result.returncode == 0


def load(path):
    values = {}
    for line in path.read_text(encoding="ascii").splitlines():
        key, _, value = line.partition("\t")
        values[key] = int(value) if value.lstrip("-").isdigit() else value
    return values


def spread(values):
    return {"median": statistics.median(values), "min": min(values), "max": max(values),
            "values": values}


def is_tick_key(key):
    return key.endswith(("_TICKS", "_US"))


def scope_rows(values, phase, stage, hz):
    """Inclusive sampled scopes of one phase: calls, sampled us per call, estimated total."""
    prefix = f"{phase}_{stage}" if stage else phase
    rows = []
    for key in values:
        if not key.startswith(prefix + "_") or not key.endswith("_SAMPLE_TICKS"):
            continue
        scope = key[len(prefix) + 1:-len("_SAMPLE_TICKS")]
        calls = values.get(f"{prefix}_{scope}_CALLS", 0)
        samples = values.get(f"{prefix}_{scope}_SAMPLES", 0)
        ticks = values[key]
        if not samples:
            continue
        per_call = ticks / samples / hz * 1e6
        rows.append({"scope": scope, "calls": calls, "samples": samples,
                     "us_per_call": per_call, "estimated_total_us": per_call * calls})
    return rows


def read_tsv(path):
    with path.open(encoding="ascii") as stream:
        return list(csv.DictReader(stream, delimiter="\t"))


def load_schedule():
    """Evaluated starts: run 1 rows for rel and deep, accepted run 2 attempts for the rest."""
    rows = [dict(row, root=RESULTS) for row in read_tsv(RESULTS / "schedule.tsv")
            if row["part"] in ("rel", "deep")]
    slots = {row["slot"]: row for row in read_tsv(RESULTS2 / "schedule.tsv")}
    accepted = {row["slot"]: row for row in read_tsv(RESULTS2 / "attempts.tsv")
                if row["status"] == "accepted"}
    for slot, attempt in accepted.items():
        rows.append(dict(slots[slot], run_name=attempt["run_name"], root=RESULTS2))
    return rows


def part_runs(schedule, part):
    return [row for row in schedule if row["part"] == part]


def read_part(schedule, part):
    mode, suffix = PARTS[part]
    runs = []
    for row in part_runs(schedule, part):
        results = row["root"] / row["run_name"] / "system/Results"
        runs.append({"row": row, "bfs": load(results / f"bfs.{suffix}"),
                     "pfs3": load(results / f"pfs3.{suffix}")})
    return mode, runs


def times(runs, phases):
    """BFS and PFS3 time per phase: medians, per order, paired ratio, per operation."""
    table = {}
    for phase in phases:
        key = f"{phase}_US"
        bfs = [run["bfs"][key] for run in runs]
        pfs3 = [run["pfs3"][key] for run in runs]
        ratios = [b / p for b, p in zip(bfs, pfs3)]
        per_order = {}
        for order in ("bfs-first", "pfs3-first"):
            picked = [i for i, run in enumerate(runs) if run["row"]["order"] == order]
            per_order[order] = {"bfs": statistics.median(bfs[i] for i in picked),
                                "pfs3": statistics.median(pfs3[i] for i in picked),
                                "ratio": statistics.median(ratios[i] for i in picked)}
        entry = {"bfs_us": spread(bfs), "pfs3_us": spread(pfs3), "ratio": spread(ratios),
                 "per_order": per_order}
        if phase in OPERATIONS:
            count, unit = OPERATIONS[phase]
            entry["operations"] = count
            entry["unit"] = unit
            entry["bfs_us_per_op"] = statistics.median(bfs) / count
            entry["pfs3_us_per_op"] = statistics.median(pfs3) / count
        table[phase] = entry
    return table


def counts(runs, phases, stage):
    """Counts and sampled scopes of the BFS side: median over the starts, with range."""
    hz = runs[0]["bfs"]["CLOCK_HZ"]
    table = {}
    for phase in phases:
        prefix = f"{phase}_{stage}_" if stage else f"{phase}_"
        keys = [key for key in runs[0]["bfs"] if key.startswith(prefix)]
        fields = {}
        varying = []
        for key in keys:
            name = key[len(prefix):]
            values = [run["bfs"][key] for run in runs]
            fields[name] = spread(values)
            if not is_tick_key(name) and statistics.median(values) > 0 and \
                    (max(values) - min(values)) / statistics.median(values) > VARIATION_BOUND:
                varying.append(name)
        scopes = [max((row for row in scope_rows(run["bfs"], phase, stage, hz)
                       if row["scope"] == scope), key=lambda row: row["calls"])
                  for run in runs[:1]
                  for scope in {r["scope"] for r in scope_rows(run["bfs"], phase, stage, hz)}]
        medians = {}
        for scope in scopes:
            totals = []
            for run in runs:
                for row in scope_rows(run["bfs"], phase, stage, hz):
                    if row["scope"] == scope["scope"]:
                        totals.append(row)
            medians[scope["scope"]] = {
                "calls": statistics.median(row["calls"] for row in totals),
                "samples": statistics.median(row["samples"] for row in totals),
                "us_per_call": statistics.median(row["us_per_call"] for row in totals),
                "estimated_total_us": statistics.median(row["estimated_total_us"]
                                                        for row in totals)}
        ranked = sorted(medians.items(), key=lambda item: -item[1]["estimated_total_us"])
        table[phase] = {"fields": fields, "varying": sorted(varying),
                        "top_scopes": [{"scope": name, **data} for name, data in ranked[:SCOPE_TOP]]}
        if phase in OPERATIONS:
            table[phase]["operations"], table[phase]["unit"] = OPERATIONS[phase]
    return table, hz


def write_tables(summary):
    lines = ["# Attribution tables (generated by summarize.py)", ""]
    for part, source in (("deep", "deep-compare, probe handler"),
                         ("split", "split-write-compare, work stage"),
                         ("splitd", "split-write-durable-compare, work stage"),
                         ("splitd_flush", "split-write-durable-compare, volume-flush stage")):
        data = summary["counts"].get(part)
        if not data:
            continue
        lines += [f"## Counts per operation: {source}", ""]
        for phase in TARGETS:
            if phase not in data:
                continue
            phase_data = data[phase]
            ops, unit = phase_data["operations"], phase_data["unit"]
            lines += [f"### {phase} ({ops} {unit}s)", "",
                      f"| Count | Median | Range | Per {unit} |", "| --- | ---: | ---: | ---: |"]
            for name in COUNTS:
                field = phase_data["fields"].get(name)
                if field is None or field["max"] == 0:
                    continue
                flag = " *" if name in phase_data["varying"] else ""
                lines.append(f"| {name}{flag} | {field['median']:g} | "
                             f"{field['min']:g}–{field['max']:g} | {field['median'] / ops:.3g} |")
            lines += ["", f"Largest sampled scopes (inclusive, not additive), per {unit}:", "",
                      "| Scope | Calls | Sampled µs per call | Estimated µs per " + unit + " |",
                      "| --- | ---: | ---: | ---: |"]
            for row in phase_data["top_scopes"]:
                lines.append(f"| {row['scope']} | {row['calls']:g} | {row['us_per_call']:.0f} | "
                             f"{row['estimated_total_us'] / ops:.0f} |")
            lines.append("")
    lines += ["## Times (part rel, release040 against PFS3)", "",
              "| Phase | BFS µs | PFS3 µs | Ratio | BFS first | PFS3 first | BFS µs per op | PFS3 µs per op |",
              "| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |"]
    for phase, row in summary["times"].items():
        per_op_bfs = f"{row['bfs_us_per_op']:.0f}" if "bfs_us_per_op" in row else ""
        per_op_pfs3 = f"{row['pfs3_us_per_op']:.0f}" if "pfs3_us_per_op" in row else ""
        lines.append(f"| {phase} | {row['bfs_us']['median']:g} | {row['pfs3_us']['median']:g} | "
                     f"{row['ratio']['median']:.2f} | {row['per_order']['bfs-first']['ratio']:.2f} | "
                     f"{row['per_order']['pfs3-first']['ratio']:.2f} | {per_op_bfs} | {per_op_pfs3} |")
    (BUNDLE / "tables.md").write_text("\n".join(lines) + "\n", encoding="utf-8")


def main():
    skip_verify = "--no-verify" in sys.argv
    schedule = load_schedule()
    expected = {"rel": 8, "deep": 4, "split": 4, "splitd": 4}
    summary = {"verified": {}, "counts": {}, "times": {},
               "attempts": read_tsv(RESULTS2 / "attempts.tsv")}
    failed = []
    for part, number in expected.items():
        rows = part_runs(schedule, part)
        if len(rows) != number:
            failed.append(f"{part}: {len(rows)} starts, expected {number}")
            continue
        for row in rows:
            ok = skip_verify or verify(row["root"] / row["run_name"], PARTS[part][0])
            summary["verified"][row["run_name"]] = ok
            if not ok:
                failed.append(f"{row['run_name']}: verifier rejected")
    if failed:
        print("FAILED, nothing interpreted:\n  " + "\n  ".join(failed))
        (BUNDLE / "summary.json").write_text(json.dumps({"failed": failed}, indent=1) + "\n")
        return 1
    mode, runs = read_part(schedule, "rel")
    phases = [key[:-3] for key in runs[0]["bfs"] if key.endswith("_US")]
    summary["times"] = times(runs, phases)
    for part in ("deep", "split", "splitd"):
        mode, runs = read_part(schedule, part)
        stage = "" if part == "deep" else "WORK"
        summary["counts"][part], hz = counts(runs, TARGETS, stage)
        summary["clock_hz"] = hz
        summary.setdefault("pfs3_us", {})[part] = times(runs, TARGETS)
        if part == "splitd":
            summary["counts"]["splitd_flush"], _ = counts(runs, TARGETS, "VOLUME_FLUSH")
    (BUNDLE / "summary.json").write_text(json.dumps(summary, indent=1, sort_keys=True) + "\n",
                                         encoding="ascii")
    write_tables(summary)
    print(f"verified {len(summary['verified'])} starts; wrote summary.json and tables.md")
    return 0


if __name__ == "__main__":
    sys.exit(main())
