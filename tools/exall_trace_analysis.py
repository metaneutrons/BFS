# SPDX-License-Identifier: MPL-2.0
"""What the classes say: the plan's decision rule and the cache simulation.

Part of tools/exall_trace.py. evaluate() applies the rule of the plan's hit-rate
measurement with its fixed thresholds. simulate() replays a trace against a
simulated result cache of several sizes, which the plan does not ask for and the
rule does not use.
"""
from collections import Counter, OrderedDict

from exall_trace_classify import CLASSES, KINDS
from exall_trace_format import TraceError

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


def table(result, test="stamps", scope="kind"):
    """starts and entries by kind and class for one validity test and scope."""
    return {kind: {cls: (result.starts[(kind, test, scope, cls)],
                         result.entries[(kind, test, scope, cls)]) for cls in CLASSES}
            for kind in KINDS}


def percent(part, whole):
    return 100.0 * part / whole if whole else 0.0


def _reading(result):
    """The numbers of the rule: the primary count (stamp test, same-kind scope)."""
    primary = table(result)
    exall_entries = sum(e for _, e in primary["exall"].values())
    exnext_entries = sum(e for _, e in primary["exnext"].values())
    all_entries = exall_entries + exnext_entries
    starts = sum(s for kind in KINDS for s, _ in primary[kind].values())
    b = primary["exall"]["B"][1]
    c = primary["exall"]["C"][1]
    d = primary["exall"]["D"][1]
    return {"entries": all_entries, "exall_entries": exall_entries,
            "exnext_entries": exnext_entries, "starts": starts,
            "enough_data": all_entries >= MIN_ENTRIES and starts >= MIN_STARTS,
            "b_share": percent(b, all_entries), "bc_share": percent(b + c, all_entries),
            "d_share_of_exall": percent(d, exall_entries),
            "exnext_share": percent(exnext_entries, all_entries)}


def _verdict(reading):
    if not reading["enough_data"]:
        return "no decision: not enough data"
    if reading["b_share"] >= LOCK_OWNED_SHARE:
        return "continue: second plan, cache owned by the lock"
    if reading["bc_share"] >= DIRECTORY_LEVEL_SHARE:
        return "continue: plan a directory-level cache that survives UnLock"
    return "stop: a result cache is not worth it in this use"


def _notes(result, reading):
    notes = []
    if result.calls["exall"] == 0:
        notes.append("No program called ExAll in this trace. The rule says nothing about "
                     "an ExAll cache, whatever result it prints: there was nothing to count.")
    if reading["enough_data"] and reading["d_share_of_exall"] >= CHANGED_SHARE_OF_EXALL:
        notes.append(f"Class D holds at least {CHANGED_SHARE_OF_EXALL:.0f} % of the ExAll "
                     "entries: the volume-wide stamps end the validity often, look at a "
                     "counter per directory (open question 2) before the result is final.")
    if reading["enough_data"] and reading["exnext_share"] >= EXNEXT_SHARE:
        notes.append(f"ExNext lists at least {EXNEXT_SHARE:.0f} % of all entries: an "
                     "ExAll cache serves the minority, ExNext is where to look.")
    return notes


def evaluate(result):
    """The plan's decision rule, with its fixed thresholds, on the primary count
    (stamp test, same-kind scope)."""
    reading = _reading(result)
    reading["result"] = _verdict(reading)
    reading["notes"] = _notes(result, reading)
    return reading


# ── Cache simulation ─────────────────────────────────────────────────────────


class _CacheModel:
    """One cache model: the cache belongs to a lock (it is dropped when the lock is
    released, a lock holds one) or it is keyed by directory and survives UnLock."""

    def __init__(self, per_lock, capacity):
        self.per_lock = per_lock
        self.capacity = capacity
        self.cache = OrderedDict()  # key -> (dir, stamp)
        self.active = {}            # lock -> [hit, stamp, pattern]
        self.count = Counter()

    def feed(self, r):
        if r.event == "remount":
            self.cache.clear()
            self.active.clear()
        elif r.event == "lock_free":
            self.active.pop(r.lock, None)
            if self.per_lock:
                self.cache.pop(r.lock, None)
        elif r.event == "exall_end":
            self.active.pop(r.lock, None)
        elif r.event == "exnext":
            self.count["all_entries"] += r.entries
        elif r.event == "exall":
            self._exall(r)

    def _exall(self, r):
        self.count["all_entries"] += r.entries
        self.count["exall_entries"] += r.entries
        key = r.lock if self.per_lock else r.dir
        if "start" in r.flags:
            self._start(r, key)
        state = self.active.get(r.lock)
        if state is None:
            return
        if state[0]:
            self.count["hit_entries"] += r.entries
        if "done" in r.flags:
            del self.active[r.lock]
            if state[1] == r.post and not state[2]:
                self._fill(key, (r.dir, state[1]))

    def _start(self, r, key):
        self.count["starts"] += 1
        held = self.cache.get(key)
        hit = held is not None and held == (r.dir, r.pre)
        if hit:
            self.count["hit_starts"] += 1
            self.cache.move_to_end(key)
        self.active[r.lock] = [hit, r.pre, "pattern" in r.flags]

    def _fill(self, key, listing):
        """A pass that completed without a change of the volume, and without a match
        pattern (it saw only part of the directory), fills the cache."""
        if key not in self.cache:
            self.count["fills"] += 1
            while self.capacity and len(self.cache) >= self.capacity:
                self.cache.popitem(last=False)
                self.count["evictions"] += 1
        self.cache[key] = listing
        self.cache.move_to_end(key)
        self.count["peak_listings"] = max(self.count["peak_listings"], len(self.cache))

    def summary(self):
        c = self.count
        return {"starts": c["starts"], "hit_starts": c["hit_starts"],
                "exall_entries": c["exall_entries"], "hit_entries": c["hit_entries"],
                "all_entries": c["all_entries"],
                "share_of_exall": percent(c["hit_entries"], c["exall_entries"]),
                "share_of_all": percent(c["hit_entries"], c["all_entries"]),
                "fills": c["fills"], "evictions": c["evictions"],
                "peak_listings": c["peak_listings"]}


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
        cache = _CacheModel(model == "lock", capacity)
        for r in trace.records:
            cache.feed(r)
        out[model] = cache.summary()
    return out
