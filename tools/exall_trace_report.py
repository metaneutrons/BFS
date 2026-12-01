# SPDX-License-Identifier: MPL-2.0
"""The text report and the JSON of tools/exall_trace.py classify."""
from exall_trace_analysis import (DIRECTORY_LEVEL_SHARE, LOCK_OWNED_SHARE, MIN_ENTRIES,
                                  MIN_STARTS, percent, table)
from exall_trace_classify import CLASS_TEXT, CLASSES, KINDS


def print_table(result, test, scope, title, out):
    t = table(result, test, scope)
    total = sum(e for kind in KINDS for _, e in t[kind].values())
    print(title, file=out)
    print(f"  {'class':18} {'ExAll starts':>12} {'ExAll entries':>14} {'ExNext starts':>14} "
          f"{'ExNext entries':>15} {'of ExAll':>9} {'of ExNext':>10}", file=out)
    for cls in CLASSES:
        (sa, ea), (sn, en) = t["exall"][cls], t["exnext"][cls]
        print(f"  {cls + ' ' + CLASS_TEXT[cls]:18} {sa:12d} {ea:14d} {sn:14d} {en:15d} "
              f"{percent(ea, total):8.1f}% {percent(en, total):9.1f}%", file=out)
    print(file=out)


def _print_counts(result, reading, out):
    print(f"Entries listed: {reading['entries']} (ExAll {reading['exall_entries']}, ExNext "
          f"{reading['exnext_entries']}), starts: {reading['starts']}", file=out)
    print(f"Calls: ExAll {result.calls['exall']}, ExNext {result.calls['exnext']}; passes with a "
          f"pattern: {result.pattern_starts}", file=out)
    print("Passes complete/abandoned/volume changed during the pass: "
          + ", ".join(f"{kind} {result.passes_complete[kind]}/{result.passes_abandoned[kind]}/"
                      f"{result.passes_changed[kind]}" for kind in KINDS)
          + f"; entries of calls without a start: {sum(result.orphan_entries.values())}", file=out)
    print(f"Volume-change packets: {sum(result.volume_packets.values())} "
          f"(counter {result.volume_changes})", file=out)
    print(file=out)


def _print_rule(reading, out):
    print("Decision rule (thresholds of the plan, accepted by Fabian on 23 October 2026, fixed)",
          file=out)
    print(f"  Enough data (at least {MIN_ENTRIES} entries and {MIN_STARTS} starts): "
          f"{'yes' if reading['enough_data'] else 'NO'}", file=out)
    print(f"  Rule 2, cache owned by the lock: ExAll entries of class B = "
          f"{reading['b_share']:.1f} % of all entries (threshold {LOCK_OWNED_SHARE:.0f} %)", file=out)
    print(f"  Rule 3, cache that survives UnLock: B and C = {reading['bc_share']:.1f} % "
          f"(threshold {DIRECTORY_LEVEL_SHARE:.0f} %)", file=out)
    print(f"  Class D = {reading['d_share_of_exall']:.1f} % of the ExAll entries, ExNext = "
          f"{reading['exnext_share']:.1f} % of all entries", file=out)
    print(f"  Result: {reading['result']}", file=out)
    for note in reading["notes"]:
        print(f"  Note: {note}", file=out)
    print(file=out)


def _print_simulation(simulations, out):
    print("Simulated result cache (ExAll only; listings held, least recently used out first)",
          file=out)
    print(f"  {'model':26} {'listings':>9} {'hit starts':>11} {'hit entries':>12} "
          f"{'of ExAll':>9} {'of all':>8} {'evictions':>10}", file=out)
    for capacity, models in simulations.items():
        for model, label in (("lock", "owned by the lock"), ("directory", "survives UnLock")):
            m = models[model]
            size = "unbounded" if capacity == 0 else str(capacity)
            print(f"  {label:26} {size:>9} {m['hit_starts']:>5}/{m['starts']:<5} "
                  f"{m['hit_entries']:>12d} {m['share_of_exall']:8.1f}% "
                  f"{m['share_of_all']:7.1f}% {m['evictions']:>10d}", file=out)
    print(file=out)


def report(trace, result, reading, simulations, out):
    print("ExAll and ExNext hit rate from the event trace", file=out)
    print("=" * 60, file=out)
    print(f"{len(trace.records)} records, {len(result.passes)} passes, "
          f"{result.directories} directories with a complete pass, {result.remounts} remounts",
          file=out)
    print_table(result, "stamps", "kind", "Primary count (tree stamps decide, latest complete "
                "pass of the same kind):", out)
    _print_counts(result, reading, out)
    _print_rule(reading, out)
    print_table(result, "stamps", "any", "For comparison: tree stamps, latest complete pass of "
                "either kind (a cache that ExNext also fills):", out)
    print_table(result, "counter", "kind", "For comparison: the packet counter of the bound as the "
                "validity test (coarser: every close of a file counts):", out)
    print_table(result, "counter", "any", "For comparison: packet counter, either kind:", out)
    if simulations:
        _print_simulation(simulations, out)
    print("The numbers show one use of one emulated machine. They count entries, not time. A "
          "scripted run checks the tool and is not evidence of real use.", file=out)


def _flat(counter):
    return {"|".join(map(str, key)): value for key, value in sorted(counter.items())}


def _pass_json(p):
    return {"kind": p.kind, "lock": p.lock, "dir": p.dir, "seq": p.start_seq,
            "entries": p.entries, "calls": p.calls, "complete": p.complete,
            "abandoned": p.abandoned, "pattern": p.pattern, "classes": p.letters(),
            "stamps_unchanged": p.stamps_unchanged, "counter_unchanged": p.counter_unchanged}


def result_json(trace, result, reading, simulations):
    return {"records": len(trace.records),
            "passes": [_pass_json(p) for p in result.passes],
            "starts": _flat(result.starts), "entries": _flat(result.entries),
            "calls": dict(result.calls), "entries_returned": dict(result.entries_returned),
            "passes_complete": dict(result.passes_complete),
            "passes_abandoned": dict(result.passes_abandoned),
            "passes_changed": dict(result.passes_changed),
            "orphan_entries": dict(result.orphan_entries),
            "pattern_starts": result.pattern_starts, "directories": result.directories,
            "volume_packets": {str(k): v for k, v in sorted(result.volume_packets.items())},
            "lock_events": {f"{k[0]}|{k[1]}": v for k, v in sorted(result.lock_events.items())},
            "remounts": result.remounts, "open_passes": result.open_passes,
            "reading": reading,
            "simulation": {str(c): m for c, m in simulations.items()}}
