# SPDX-License-Identifier: MPL-2.0
"""The classes of every ExAll and ExNext pass of a trace.

Part of tools/exall_trace.py. The classes are those of the plan's hit-rate
measurement, section "Hit-rate measurement" of docs/plans/bfs-exall-result-cache-v1.md:
A (new), B (same lock), C (other lock) and D (changed), under both validity tests
and both scopes. classify() is a pure function of the records.
"""
from collections import Counter
from dataclasses import dataclass, field

from exall_trace_format import TraceError

KINDS = ("exall", "exnext")
TESTS = ("stamps", "counter")
SCOPES = ("kind", "any")
CLASSES = "ABCD"  # new, same lock, other lock, changed
CLASS_TEXT = {"A": "new", "B": "same lock", "C": "other lock", "D": "volume changed"}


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
    passes: list = field(default_factory=list)
    starts: Counter = field(default_factory=Counter)
    entries: Counter = field(default_factory=Counter)
    calls: Counter = field(default_factory=Counter)
    entries_returned: Counter = field(default_factory=Counter)
    passes_complete: Counter = field(default_factory=Counter)
    passes_abandoned: Counter = field(default_factory=Counter)
    passes_changed: Counter = field(default_factory=Counter)
    orphan_entries: Counter = field(default_factory=Counter)
    pattern_starts: int = 0
    directories: int = 0
    volume_packets: Counter = field(default_factory=Counter)
    volume_changes: int = 0
    lock_events: Counter = field(default_factory=Counter)
    remounts: int = 0
    open_passes: int = 0


def class_of(last, test, now_stamp, now_counter, lock):
    """The class of a pass that starts now, given the latest complete pass of the
    directory under this test and scope: (value, owning lock) or None."""
    if last is None:
        return "A"
    value, owner = last
    if value != (now_stamp if test == "stamps" else now_counter):
        return "D"
    return "B" if owner == lock else "C"


class _Classifier:
    """The state of one walk over the records."""

    def __init__(self):
        self.result = Result()
        self.dirs = {}    # inode -> slot ('exall', 'exnext', 'any') -> test -> (value, lock)
        self.active = {}  # (lock, kind) -> Pass

    def feed(self, r):
        result = self.result
        result.volume_changes = max(result.volume_changes, r.changes)
        if r.event == "lock_new":
            result.lock_events[("new", r.packet)] += 1
        elif r.event == "lock_free":
            self._lock_free(r)
        elif r.event == "volume":
            result.volume_packets[r.packet] += max(r.repeat, 1)
        elif r.event == "remount":
            result.remounts += 1
            self.dirs.clear()
            self.active.clear()
        elif r.event == "exall_end":
            self._abandon(self.active.pop((r.lock, "exall"), None), "exall")
        else:  # a call
            self._call(r)

    def finish(self):
        self.result.directories = len(self.dirs)
        self.result.open_passes = len(self.active)
        return self.result

    def _abandon(self, abandoned, kind):
        if abandoned:
            abandoned.abandoned = True
            self.result.passes_abandoned[kind] += 1

    def _last_record(self, inode, slot, test):
        return self.dirs.get(inode, {}).get(slot, {}).get(test)

    def _lock_free(self, r):
        self.result.lock_events[("free", r.packet)] += 1
        for kind in KINDS:
            self._abandon(self.active.pop((r.lock, kind), None), kind)
        for slots in self.dirs.values():
            for tests in slots.values():
                for test, (value, owner) in list(tests.items()):
                    if owner == r.lock:
                        tests[test] = (value, None)

    def _start_pass(self, r, key):
        result = self.result
        self._abandon(self.active.pop(key, None), r.event)
        cls = {}
        for test in TESTS:
            for scope in SCOPES:
                slot = r.event if scope == "kind" else "any"
                cls[(test, scope)] = class_of(self._last_record(r.dir, slot, test), test,
                                              r.pre, r.changes, r.lock)
        p = Pass(r.event, r.lock, r.dir, r.seq, r.pre, r.changes, "pattern" in r.flags, cls)
        result.passes.append(p)
        self.active[key] = p
        for (test, scope), letter in cls.items():
            result.starts[(r.event, test, scope, letter)] += 1
        if p.pattern:
            result.pattern_starts += 1

    def _call(self, r):
        result = self.result
        kind = r.event
        key = (r.lock, kind)
        if "start" in r.flags:
            self._start_pass(r, key)
        result.calls[kind] += 1
        result.entries_returned[kind] += r.entries
        p = self.active.get(key)
        if p is None:
            result.orphan_entries[kind] += r.entries
            return
        p.entries += r.entries
        p.calls += 1
        for (test, scope), letter in p.cls.items():
            result.entries[(kind, test, scope, letter)] += r.entries
        if "done" in r.flags:
            self._complete(r, key, p)

    def _complete(self, r, key, p):
        """The pass ends: it becomes the latest complete pass of its directory, for the
        tests under which the volume did not change during it."""
        del self.active[key]
        p.complete = True
        self.result.passes_complete[p.kind] += 1
        p.stamps_unchanged = p.stamp == r.post
        p.counter_unchanged = p.counter == r.changes
        if not p.stamps_unchanged:
            self.result.passes_changed[p.kind] += 1
        slots = self.dirs.setdefault(r.dir, {})
        for slot in (p.kind, "any"):
            tests = slots.setdefault(slot, {})
            if p.stamps_unchanged:
                tests["stamps"] = (p.stamp, r.lock)
            if p.counter_unchanged:
                tests["counter"] = (p.counter, r.lock)


def classify(trace):
    """The classes of every pass: a pure function of the records."""
    if not trace.valid:
        raise TraceError("the trace is invalid, refusing to classify it: " +
                         "; ".join(trace.problems))
    classifier = _Classifier()
    for r in trace.records:
        classifier.feed(r)
    return classifier.finish()
