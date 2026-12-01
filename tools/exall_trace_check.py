# SPDX-License-Identifier: MPL-2.0
"""Comparisons of tools/exall_trace.py: a trace against the hand-written expectations
of a scenario, and the decoded traces of two runs against each other."""
from pathlib import Path

from exall_trace_classify import classify
from exall_trace_format import load


def _expected_passes(expected):
    want = []
    for entry in expected["passes"]:
        want.extend([entry] * entry.get("times", 1))
    return want


def _pass_differences(result, want):
    problems = []
    if len(result.passes) != len(want):
        problems.append(f"{len(result.passes)} passes, expected {len(want)}")
    for index, (got, exp) in enumerate(zip(result.passes, want), 1):
        label = exp.get("name", f"pass {index}")
        for key, actual in (("kind", got.kind), ("entries", got.entries),
                            ("complete", got.complete), ("classes", got.letters())):
            if key in exp and exp[key] != actual:
                problems.append(f"{label}: {key} {actual!r}, expected {exp[key]!r}")
    return problems


def _total_differences(result, expected):
    problems = []
    for key, actual in (("abandoned", dict(result.passes_abandoned)),
                        ("passes_changed", dict(result.passes_changed)),
                        ("calls", dict(result.calls))):
        for name, value in expected.get(key, {}).items():
            if actual.get(name, 0) != value:
                problems.append(f"{key}.{name} is {actual.get(name, 0)}, expected {value}")
    for key, actual in (("pattern_starts", result.pattern_starts),
                        ("directories", result.directories), ("remounts", result.remounts),
                        ("open_passes", result.open_passes)):
        if key in expected and expected[key] != actual:
            problems.append(f"{key} is {actual}, expected {expected[key]}")
    return problems


def check_expectation(result, expected):
    """Compare the passes of a trace with hand-written expectations; returns the
    list of differences, empty when the trace is as expected. An expected pass
    gives kind, entries, complete and the four classes as a string (stamps/kind,
    stamps/any, counter/kind, counter/any, letters A to D)."""
    return (_pass_differences(result, _expected_passes(expected)) +
            _total_differences(result, expected))


# ── Comparing two runs of the scenarios ──────────────────────────────────────


def _pass_failures(name, shape, labels):
    failures = []
    for index, (a, b) in enumerate(zip(*shape), 1):
        if a != b:
            failures.append(f"{name}: pass {index} is {a} on {labels[0]}, {b} on {labels[1]}")
    if len(shape[0]) != len(shape[1]):
        failures.append(f"{name}: {len(shape[0])} passes on {labels[0]}, "
                        f"{len(shape[1])} on {labels[1]}")
    return failures


def _packet_findings(name, results, labels):
    findings = []
    for what, getter in (("lock events (new/free, packet)", lambda r: r.lock_events),
                         ("volume-change packets", lambda r: r.volume_packets),
                         ("calls", lambda r: r.calls),
                         ("entries returned", lambda r: r.entries_returned)):
        a, b = getter(results[0]), getter(results[1])
        for key in sorted(set(a) | set(b), key=str):
            if a.get(key, 0) != b.get(key, 0):
                findings.append(f"{name}: {what} {key}: {labels[0]} {a.get(key, 0)}, "
                                f"{labels[1]} {b.get(key, 0)}")
    return findings


def compare_dirs(first, second, labels=("first", "second")):
    """Compare the decoded traces (NAME.trace) of two directories scenario by scenario.
    The classes must be equal: that is a failure. Differences in the packets that
    created locks, in the packets that changed the volume and in the number of calls
    are findings, reported and not failed: they are a property of the ROM's dos.library."""
    failures, findings, compared = [], [], 0
    names = sorted(p.stem for p in Path(first).glob("*.trace") if (Path(second) / p.name).exists())
    missing = sorted({p.stem for p in Path(first).glob("*.trace")} ^
                     {p.stem for p in Path(second).glob("*.trace")})
    for name in missing:
        failures.append(f"{name}: present in only one of the two directories")
    for name in names:
        results = [classify(load(Path(d) / f"{name}.trace")) for d in (first, second)]
        compared += 1
        shape = [[(p.kind, p.entries, p.complete, p.abandoned, p.letters()) for p in r.passes]
                 for r in results]
        if shape[0] != shape[1]:
            failures.extend(_pass_failures(name, shape, labels))
        findings.extend(_packet_findings(name, results, labels))
    return compared, failures, findings
