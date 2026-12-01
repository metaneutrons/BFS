#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Decode and classify the event trace of the BFS handler (BFS_TRACE).

The handler writes events and no verdicts (src/amiga/trace.h). This tool turns a
trace into the numbers of the plan's hit-rate measurement, section "Hit-rate
measurement" of docs/plans/bfs-exall-result-cache-v1.md: the classes A (new),
B (same lock), C (other lock) and D (changed) of every ExAll and ExNext pass,
under both validity tests and both scopes, and the plan's decision rule with
its fixed thresholds. It also replays a trace against a simulated result cache
of several sizes, which the plan does not ask for and the rule does not use.

    exall_trace.py decode TRACE.bin [-o TRACE.trace]
    exall_trace.py classify TRACE.bin|TRACE.trace [--json OUT] [--capacity N ...]
    exall_trace.py check TRACE.bin|TRACE.trace EXPECTED.json [--scenario NAME]
    exall_trace.py compare DIR_A DIR_B          the decoded traces of two runs, say two ROMs

A trace with a gap, a loss or a truncated answer is invalid. Decoding says so
and classifying refuses it, because a number computed from half a trace looks
like any other number.
"""
import argparse
from collections import Counter, OrderedDict
from dataclasses import dataclass, field
import json
from pathlib import Path
import struct
import sys

# ── Trace format (src/amiga/trace.h) ─────────────────────────────────────────

MAGIC = 0x54524345
VERSION = 1
HEADER = struct.Struct(">8I")
# seq, event, flags, packet, lock, lock2, dir, entries, error, changes, repeat, then
# the stamps before and after: dir root, dir generation, recovery generation (high,
# low), inode root, inode generation, pending-inode version.
RECORD = struct.Struct(">IHHiIIIIiII14I")
STAMP_WORDS = 7
assert HEADER.size == 32 and RECORD.size == 96

EVENTS = {1: "exall", 2: "exnext", 3: "exall_end", 4: "lock_new", 5: "lock_free",
          6: "volume", 7: "remount"}
EVENT_CODES = {name: code for code, name in EVENTS.items()}
CALL_FLAGS = {0x1: "start", 0x2: "done", 0x4: "pattern"}
LOCK_FLAGS = {0x1: "dir", 0x2: "excl"}
FLAG_BITS = {name: bit for table in (CALL_FLAGS, LOCK_FLAGS) for bit, name in table.items()}

ERROR_NO_MORE_ENTRIES = 232

KINDS = ("exall", "exnext")
TESTS = ("stamps", "counter")
SCOPES = ("kind", "any")
CLASSES = "ABCD"  # new, same lock, other lock, changed
CLASS_TEXT = {"A": "new", "B": "same lock", "C": "other lock", "D": "volume changed"}

# The plan's thresholds, accepted by Fabian on 23 October 2026 without change.
# They are fixed and are not changed once data exists. Shares are percent of all
# entries listed by ExAll and ExNext together, under the stamp test and the
# same-kind scope.
MIN_ENTRIES = 2000
MIN_STARTS = 100
LOCK_OWNED_SHARE = 25.0
DIRECTORY_LEVEL_SHARE = 40.0
CHANGED_SHARE_OF_EXALL = 30.0
EXNEXT_SHARE = 60.0

DEFAULT_CAPACITIES = (64, 512, 0)  # 0: unbounded


class TraceError(Exception):
    pass


@dataclass(frozen=True)
class Record:
    seq: int
    event: str
    flags: frozenset = frozenset()
    packet: int = 0
    lock: int = 0
    lock2: int = 0
    dir: int = 0
    entries: int = 0
    error: int = 0
    changes: int = 0
    repeat: int = 0
    pre: tuple = (0,) * STAMP_WORDS
    post: tuple = (0,) * STAMP_WORDS


@dataclass
class Trace:
    records: list
    problems: list = field(default_factory=list)

    @property
    def valid(self):
        return not self.problems


def flag_names(event, bits):
    table = LOCK_FLAGS if event.startswith("lock") else CALL_FLAGS
    names = {name for bit, name in table.items() if bits & bit}
    if bits & ~sum(table):
        raise TraceError(f"unknown flag bits {bits:#x} on a {event} record")
    return frozenset(names)


def decode_binary(data):
    """The chunks of BFS_ACTION_TRACE_READ answers, one after the other."""
    records, problems = [], []
    offset, expected_seq, chunks = 0, None, 0
    last = None
    while offset < len(data):
        if len(data) - offset < HEADER.size:
            problems.append(f"truncated header at byte {offset}")
            break
        magic, version, record_bytes, count, first_seq, next_seq, lost, pending = \
            HEADER.unpack_from(data, offset)
        if magic != MAGIC or version != VERSION or record_bytes != RECORD.size:
            raise TraceError(f"not a version {VERSION} trace chunk at byte {offset}")
        offset += HEADER.size
        chunks += 1
        truncated = len(data) - offset < count * RECORD.size
        if truncated:
            problems.append(f"truncated chunk {chunks}: {count} records announced")
            count = (len(data) - offset) // RECORD.size
        if lost:
            problems.append(f"the handler lost {lost} records before they were read "
                            f"(chunk {chunks})")
        if expected_seq is not None and first_seq != expected_seq:
            problems.append(f"gap before sequence {first_seq}: expected {expected_seq}")
        for index in range(count):
            fields = RECORD.unpack_from(data, offset + index * RECORD.size)
            seq, event, flags, packet, lock, lock2, directory, entries, error, changes, \
                repeat = fields[:11]
            if event not in EVENTS:
                raise TraceError(f"unknown event {event} at sequence {seq}")
            name = EVENTS[event]
            if seq != first_seq + index:
                problems.append(f"sequence {seq} where {first_seq + index} belongs")
            records.append(Record(seq, name, flag_names(name, flags), packet, lock, lock2,
                                  directory, entries, error, changes, repeat,
                                  tuple(fields[11:11 + STAMP_WORDS]),
                                  tuple(fields[11 + STAMP_WORDS:])))
        offset += count * RECORD.size
        expected_seq = first_seq + count
        last = (next_seq, pending)
        if truncated:
            break
    if not chunks:
        problems.append("the trace holds no answer of the handler at all")
    elif last[1]:
        problems.append(f"the last answer left {last[1]} records unread")
    if last is not None and expected_seq is not None and last[0] != expected_seq and not last[1]:
        problems.append(f"the handler is at sequence {last[0]} but the trace ends at "
                        f"{expected_seq}: records after the last drain are missing")
    return Trace(records, problems)


def encode_binary(records, next_seq=None):
    """One chunk for the records, the inverse of decode_binary (used by tests)."""
    first = records[0].seq if records else 0
    nxt = first + len(records) if next_seq is None else next_seq
    out = bytearray(HEADER.pack(MAGIC, VERSION, RECORD.size, len(records), first, nxt, 0, 0))
    for r in records:
        bits = sum(FLAG_BITS[name] for name in r.flags)
        out += RECORD.pack(r.seq, EVENT_CODES[r.event], bits, r.packet, r.lock, r.lock2, r.dir,
                           r.entries, r.error, r.changes, r.repeat, *r.pre, *r.post)
    return bytes(out)


# ── Text form: the interchange and evidence format ───────────────────────────
# One event per line, key=value fields; stamps as seven dotted numbers. Binary
# traces are not committed (the repository audit forbids binaries); this text is
# lossless and what the golden tests and the evidence files use.

TEXT_HEADER = "# bfs-exall-trace 1"


def stamp_text(stamp):
    return ".".join(str(word) for word in stamp)


def format_text(trace):
    lines = [TEXT_HEADER]
    for problem in trace.problems:
        lines.append(f"# INVALID: {problem}")
    for r in trace.records:
        parts = [f"seq={r.seq}", f"ev={r.event}"]
        if r.flags:
            parts.append("flags=" + ",".join(sorted(r.flags)))
        for key in ("packet", "lock", "lock2", "dir", "entries", "error", "changes", "repeat"):
            value = getattr(r, key)
            if value or key in ("lock", "dir"):
                parts.append(f"{key}={value}")
        if any(r.pre):
            parts.append("pre=" + stamp_text(r.pre))
        if any(r.post):
            parts.append("post=" + stamp_text(r.post))
        lines.append(" ".join(parts))
    return "\n".join(lines) + "\n"


def parse_stamp(text):
    if "." not in text:  # shorthand for hand-written traces: one number for every word
        return (int(text),) * STAMP_WORDS
    words = tuple(int(word) for word in text.split("."))
    if len(words) != STAMP_WORDS:
        raise TraceError(f"a stamp has {STAMP_WORDS} words: {text}")
    return words


def parse_text(text):
    records, problems = [], []
    lines = text.splitlines()
    if not lines or lines[0] != TEXT_HEADER:
        raise TraceError("not a bfs-exall-trace text, the first line must be " + TEXT_HEADER)
    for number, line in enumerate(lines[1:], 2):
        if not line.strip():
            continue
        if line.startswith("#"):
            if line.startswith("# INVALID: "):
                problems.append(line[len("# INVALID: "):])
            continue
        fields = dict(part.split("=", 1) for part in line.split())
        try:
            event = fields.pop("ev")
            if event not in EVENT_CODES:
                raise TraceError(f"unknown event {event}")
            values = {"seq": len(records), "event": event}
            if "seq" in fields:
                values["seq"] = int(fields.pop("seq"))
            names = fields.pop("flags", "")
            values["flags"] = frozenset(filter(None, names.split(",")))
            for name in values["flags"]:
                if name not in FLAG_BITS:
                    raise TraceError(f"unknown flag {name}")
            for key in ("packet", "lock", "lock2", "dir", "entries", "error", "changes",
                        "repeat"):
                if key in fields:
                    values[key] = int(fields.pop(key))
            for key in ("pre", "post"):
                if key in fields:
                    values[key] = parse_stamp(fields.pop(key))
            if fields:
                raise TraceError("unknown field " + ", ".join(sorted(fields)))
        except (KeyError, ValueError, TraceError) as error:
            raise TraceError(f"line {number}: {error}") from error
        records.append(Record(**values))
    return Trace(records, problems)


def load(path):
    data = Path(path).read_bytes()
    if data.startswith(TEXT_HEADER.encode("ascii")):
        return parse_text(data.decode("ascii"))
    return decode_binary(data)


# ── Classification ───────────────────────────────────────────────────────────


@dataclass
class Pass:
    kind: str
    lock: int
    dir: int
    start_seq: int
    stamp: tuple
    counter: int
    pattern: bool
    cls: dict  # (test, scope) -> class letter
    entries: int = 0
    calls: int = 0
    complete: bool = False
    abandoned: bool = False
    stamps_unchanged: bool = None
    counter_unchanged: bool = None

    def letters(self):
        return "".join(self.cls[(test, scope)] for test in TESTS for scope in SCOPES)


@dataclass
class Result:
    passes: list
    starts: Counter
    entries: Counter
    calls: Counter
    entries_returned: Counter
    passes_complete: Counter
    passes_abandoned: Counter
    passes_changed: Counter
    orphan_entries: Counter
    pattern_starts: int
    directories: int
    volume_packets: Counter
    volume_changes: int
    lock_events: Counter
    remounts: int
    open_passes: int


def classify(trace):
    """The classes of every pass: a pure function of the records."""
    if not trace.valid:
        raise TraceError("the trace is invalid, refusing to classify it: " +
                         "; ".join(trace.problems))
    dirs = {}      # inode -> slot ('exall', 'exnext', 'any') -> test -> (value, lock)
    active = {}    # (lock, kind) -> Pass
    passes = []
    starts, entries = Counter(), Counter()
    calls, returned = Counter(), Counter()
    complete, abandoned, changed, orphan = Counter(), Counter(), Counter(), Counter()
    volume_packets, lock_events = Counter(), Counter()
    pattern_starts = remounts = 0
    last_changes = 0

    def last_record(inode, slot, test):
        return dirs.get(inode, {}).get(slot, {}).get(test)

    def class_of(last, test, now_stamp, now_counter, lock):
        if last is None:
            return "A"
        value, owner = last
        same = value == (now_stamp if test == "stamps" else now_counter)
        if not same:
            return "D"
        return "B" if owner == lock else "C"

    for r in trace.records:
        last_changes = max(last_changes, r.changes)
        if r.event == "lock_new":
            lock_events[("new", r.packet)] += 1
        elif r.event == "lock_free":
            lock_events[("free", r.packet)] += 1
            for kind in KINDS:
                p = active.pop((r.lock, kind), None)
                if p:
                    p.abandoned = True
                    abandoned[kind] += 1
            for slots in dirs.values():
                for tests in slots.values():
                    for test, (value, owner) in list(tests.items()):
                        if owner == r.lock:
                            tests[test] = (value, None)
        elif r.event == "volume":
            volume_packets[r.packet] += max(r.repeat, 1)
        elif r.event == "remount":
            remounts += 1
            dirs.clear()
            active.clear()
        elif r.event == "exall_end":
            p = active.pop((r.lock, "exall"), None)
            if p:
                p.abandoned = True
                abandoned["exall"] += 1
        else:  # a call
            kind = r.event
            key = (r.lock, kind)
            if "start" in r.flags:
                old = active.pop(key, None)
                if old:
                    old.abandoned = True
                    abandoned[kind] += 1
                cls = {}
                for test in TESTS:
                    for scope in SCOPES:
                        slot = kind if scope == "kind" else "any"
                        cls[(test, scope)] = class_of(last_record(r.dir, slot, test), test,
                                                       r.pre, r.changes, r.lock)
                p = Pass(kind, r.lock, r.dir, r.seq, r.pre, r.changes, "pattern" in r.flags, cls)
                passes.append(p)
                active[key] = p
                for (test, scope), letter in cls.items():
                    starts[(kind, test, scope, letter)] += 1
                if p.pattern:
                    pattern_starts += 1
            calls[kind] += 1
            returned[kind] += r.entries
            p = active.get(key)
            if p is None:
                orphan[kind] += r.entries
                continue
            p.entries += r.entries
            p.calls += 1
            for (test, scope), letter in p.cls.items():
                entries[(kind, test, scope, letter)] += r.entries
            if "done" not in r.flags:
                continue
            del active[key]
            p.complete = True
            complete[kind] += 1
            p.stamps_unchanged = p.stamp == r.post
            p.counter_unchanged = p.counter == r.changes
            if not p.stamps_unchanged:
                changed[kind] += 1
            slots = dirs.setdefault(r.dir, {})
            for slot in (kind, "any"):
                tests = slots.setdefault(slot, {})
                if p.stamps_unchanged:
                    tests["stamps"] = (p.stamp, r.lock)
                if p.counter_unchanged:
                    tests["counter"] = (p.counter, r.lock)
    return Result(passes, starts, entries, calls, returned, complete, abandoned, changed,
                  orphan, pattern_starts, len(dirs), volume_packets, last_changes,
                  lock_events, remounts, len(active))


def table(result, test="stamps", scope="kind"):
    """starts and entries by kind and class for one validity test and scope."""
    return {kind: {cls: (result.starts[(kind, test, scope, cls)],
                         result.entries[(kind, test, scope, cls)]) for cls in CLASSES}
            for kind in KINDS}


def percent(part, whole):
    return 100.0 * part / whole if whole else 0.0


def evaluate(result):
    """The plan's decision rule, with its fixed thresholds, on the primary count
    (stamp test, same-kind scope)."""
    primary = table(result)
    exall_entries = sum(e for _, e in primary["exall"].values())
    exnext_entries = sum(e for _, e in primary["exnext"].values())
    all_entries = exall_entries + exnext_entries
    starts = sum(s for kind in KINDS for s, _ in primary[kind].values())
    b = primary["exall"]["B"][1]
    c = primary["exall"]["C"][1]
    d = primary["exall"]["D"][1]
    reading = {"entries": all_entries, "exall_entries": exall_entries,
               "exnext_entries": exnext_entries, "starts": starts,
               "enough_data": all_entries >= MIN_ENTRIES and starts >= MIN_STARTS,
               "b_share": percent(b, all_entries), "bc_share": percent(b + c, all_entries),
               "d_share_of_exall": percent(d, exall_entries),
               "exnext_share": percent(exnext_entries, all_entries)}
    if not reading["enough_data"]:
        reading["result"] = "no decision: not enough data"
    elif reading["b_share"] >= LOCK_OWNED_SHARE:
        reading["result"] = "continue: second plan, cache owned by the lock"
    elif reading["bc_share"] >= DIRECTORY_LEVEL_SHARE:
        reading["result"] = "continue: plan a directory-level cache that survives UnLock"
    else:
        reading["result"] = "stop: a result cache is not worth it in this use"
    reading["notes"] = []
    if result.calls["exall"] == 0:
        reading["notes"].append("No program called ExAll in this trace. The rule says nothing about "
                                "an ExAll cache, whatever result it prints: there was nothing to count.")
    if reading["enough_data"] and reading["d_share_of_exall"] >= CHANGED_SHARE_OF_EXALL:
        reading["notes"].append(f"Class D holds at least {CHANGED_SHARE_OF_EXALL:.0f} % of the ExAll "
                                "entries: the volume-wide stamps end the validity often, look at a "
                                "counter per directory (open question 2) before the result is final.")
    if reading["enough_data"] and reading["exnext_share"] >= EXNEXT_SHARE:
        reading["notes"].append(f"ExNext lists at least {EXNEXT_SHARE:.0f} % of all entries: an "
                                "ExAll cache serves the minority, ExNext is where to look.")
    return reading


# ── Cache simulation ─────────────────────────────────────────────────────────


def simulate(trace, capacity):
    """Replay the trace against a result cache holding at most capacity directory
    listings (0: unbounded), least recently used out first. Two models: a cache
    that belongs to a lock (it is dropped when the lock is released, a lock holds
    one) and a cache keyed by directory that survives UnLock. A pass fills the
    cache when it completes without a change of the volume, unless it had a match
    pattern (it saw only part of the directory); a pass hits when the cache holds
    the directory under the stamps the pass starts with. Only ExAll uses it."""
    if not trace.valid:
        raise TraceError("the trace is invalid, refusing to simulate it")
    out = {}
    for model in ("lock", "directory"):
        cache = OrderedDict()  # key -> (dir, stamp)
        active = {}            # lock -> [hit, stamp, pattern]
        hit_entries = hit_starts = starts = fills = evictions = exall_entries = peak = 0
        all_entries = 0
        for r in trace.records:
            if r.event == "remount":
                cache.clear()
                active.clear()
            elif r.event == "lock_free":
                active.pop(r.lock, None)
                if model == "lock":
                    cache.pop(r.lock, None)
            elif r.event == "exall_end":
                active.pop(r.lock, None)
            elif r.event == "exnext":
                all_entries += r.entries
            elif r.event == "exall":
                all_entries += r.entries
                exall_entries += r.entries
                key = r.lock if model == "lock" else r.dir
                if "start" in r.flags:
                    starts += 1
                    held = cache.get(key)
                    hit = held is not None and held == (r.dir, r.pre)
                    if hit:
                        hit_starts += 1
                        cache.move_to_end(key)
                    active[r.lock] = [hit, r.pre, "pattern" in r.flags]
                state = active.get(r.lock)
                if state is None:
                    continue
                if state[0]:
                    hit_entries += r.entries
                if "done" in r.flags:
                    del active[r.lock]
                    if state[1] == r.post and not state[2]:
                        if key not in cache:
                            fills += 1
                            while capacity and len(cache) >= capacity:
                                cache.popitem(last=False)
                                evictions += 1
                        cache[key] = (r.dir, state[1])
                        cache.move_to_end(key)
                        peak = max(peak, len(cache))
        out[model] = {"starts": starts, "hit_starts": hit_starts, "exall_entries": exall_entries,
                      "hit_entries": hit_entries, "all_entries": all_entries,
                      "share_of_exall": percent(hit_entries, exall_entries),
                      "share_of_all": percent(hit_entries, all_entries), "fills": fills,
                      "evictions": evictions, "peak_listings": peak}
    return out


# ── Reports ──────────────────────────────────────────────────────────────────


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


def report(trace, result, reading, simulations, out):
    print("ExAll and ExNext hit rate from the event trace", file=out)
    print("=" * 60, file=out)
    print(f"{len(trace.records)} records, {len(result.passes)} passes, "
          f"{result.directories} directories with a complete pass, {result.remounts} remounts",
          file=out)
    print_table(result, "stamps", "kind", "Primary count (tree stamps decide, latest complete "
                "pass of the same kind):", out)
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
    print_table(result, "stamps", "any", "For comparison: tree stamps, latest complete pass of "
                "either kind (a cache that ExNext also fills):", out)
    print_table(result, "counter", "kind", "For comparison: the packet counter of the bound as the "
                "validity test (coarser: every close of a file counts):", out)
    print_table(result, "counter", "any", "For comparison: packet counter, either kind:", out)
    if simulations:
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
    print("The numbers show one use of one emulated machine. They count entries, not time. A "
          "scripted run checks the tool and is not evidence of real use.", file=out)


def result_json(trace, result, reading, simulations):
    def flat(counter):
        return {"|".join(map(str, key)): value for key, value in sorted(counter.items())}
    return {"records": len(trace.records),
            "passes": [{"kind": p.kind, "lock": p.lock, "dir": p.dir, "seq": p.start_seq,
                        "entries": p.entries, "calls": p.calls, "complete": p.complete,
                        "abandoned": p.abandoned, "pattern": p.pattern, "classes": p.letters(),
                        "stamps_unchanged": p.stamps_unchanged,
                        "counter_unchanged": p.counter_unchanged} for p in result.passes],
            "starts": flat(result.starts), "entries": flat(result.entries),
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


# ── Expectations of the scenarios ────────────────────────────────────────────


def check_expectation(result, expected):
    """Compare the passes of a trace with hand-written expectations; returns the
    list of differences, empty when the trace is as expected. An expected pass
    gives kind, entries, complete and the four classes as a string (stamps/kind,
    stamps/any, counter/kind, counter/any, letters A to D)."""
    problems = []
    want = []
    for entry in expected["passes"]:
        want.extend([entry] * entry.get("times", 1))
    if len(result.passes) != len(want):
        problems.append(f"{len(result.passes)} passes, expected {len(want)}")
    for index, (got, exp) in enumerate(zip(result.passes, want), 1):
        label = exp.get("name", f"pass {index}")
        for key, actual in (("kind", got.kind), ("entries", got.entries),
                            ("complete", got.complete), ("classes", got.letters())):
            if key in exp and exp[key] != actual:
                problems.append(f"{label}: {key} {actual!r}, expected {exp[key]!r}")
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


# ── Comparing two runs of the scenarios ──────────────────────────────────────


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
            for index, (a, b) in enumerate(zip(*shape), 1):
                if a != b:
                    failures.append(f"{name}: pass {index} is {a} on {labels[0]}, {b} on {labels[1]}")
            if len(shape[0]) != len(shape[1]):
                failures.append(f"{name}: {len(shape[0])} passes on {labels[0]}, "
                                f"{len(shape[1])} on {labels[1]}")
        for what, getters in (("lock events (new/free, packet)", lambda r: r.lock_events),
                              ("volume-change packets", lambda r: r.volume_packets),
                              ("calls", lambda r: r.calls),
                              ("entries returned", lambda r: r.entries_returned)):
            a, b = getters(results[0]), getters(results[1])
            for key in sorted(set(a) | set(b), key=str):
                if a.get(key, 0) != b.get(key, 0):
                    findings.append(f"{name}: {what} {key}: {labels[0]} {a.get(key, 0)}, "
                                    f"{labels[1]} {b.get(key, 0)}")
    return compared, failures, findings


# ── Command line ─────────────────────────────────────────────────────────────


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="command", required=True)
    decode_parser = sub.add_parser("decode", help="binary trace to the text form")
    decode_parser.add_argument("trace")
    decode_parser.add_argument("-o", "--output")
    decode_parser.add_argument("--mark-invalid", action="append", default=[], metavar="REASON",
                               help="record a problem that the file itself cannot show, for "
                                    "example a capture that ended without its final drain")
    classify_parser = sub.add_parser("classify", help="classes, decision rule, cache simulation")
    classify_parser.add_argument("trace")
    classify_parser.add_argument("--json")
    classify_parser.add_argument("--capacity", type=int, action="append",
                                 help="simulated cache size in directory listings, 0 is "
                                      "unbounded (default: 64, 512, 0)")
    check_parser = sub.add_parser("check", help="compare a trace with hand-written expectations")
    check_parser.add_argument("trace")
    check_parser.add_argument("expected")
    check_parser.add_argument("--scenario", help="the entry of EXPECTED to compare with")
    compare_parser = sub.add_parser("compare", help="compare the decoded traces of two runs")
    compare_parser.add_argument("first")
    compare_parser.add_argument("second")
    compare_parser.add_argument("--labels", nargs=2, default=("first", "second"))
    args = parser.parse_args(argv)

    try:
        if args.command == "compare":
            compared, failures, findings = compare_dirs(args.first, args.second, tuple(args.labels))
            print(f"{compared} scenarios compared, {args.labels[0]} against {args.labels[1]}")
            for line in failures:
                print(f"CLASSES DIFFER: {line}")
            for line in findings:
                print(f"FINDING: {line}")
            if not failures and not findings:
                print("identical classes and identical packet use")
            elif not failures:
                print("identical classes; the packet use differs as listed")
            return 1 if failures or not compared else 0
        trace = load(args.trace)
        if args.command == "decode":
            trace.problems.extend(args.mark_invalid)
            text = format_text(trace)
            if args.output:
                Path(args.output).write_text(text, encoding="ascii")
            else:
                sys.stdout.write(text)
            for problem in trace.problems:
                print(f"INVALID: {problem}", file=sys.stderr)
            return 0 if trace.valid else 3
        result = classify(trace)
        if args.command == "check":
            expected = json.loads(Path(args.expected).read_text("utf-8"))
            if args.scenario:
                if args.scenario not in expected:
                    raise TraceError(f"no expectations for scenario {args.scenario}")
                expected = expected[args.scenario]
            problems = check_expectation(result, expected)
            for problem in problems:
                print(f"MISMATCH: {problem}", file=sys.stderr)
            print(f"{args.trace}: {'MISMATCH' if problems else 'as expected'} "
                  f"({len(result.passes)} passes)")
            return 1 if problems else 0
        reading = evaluate(result)
        capacities = args.capacity if args.capacity else DEFAULT_CAPACITIES
        simulations = {c: simulate(trace, c) for c in capacities}
        report(trace, result, reading, simulations, sys.stdout)
        if args.json:
            Path(args.json).write_text(json.dumps(result_json(trace, result, reading, simulations),
                                                  indent=1, sort_keys=True) + "\n", encoding="utf-8")
        return 0
    except (OSError, TraceError, json.JSONDecodeError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
