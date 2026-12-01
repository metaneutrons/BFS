# SPDX-License-Identifier: MPL-2.0
"""Golden traces of tools/exall_trace.py.

Every expectation below is derived by hand from the definitions in
docs/plans/bfs-exall-result-cache-v1.md, section "Hit-rate measurement", not
computed by the classifier. A pass is written as the calls the handler would
record for it; the stamps are small numbers that change when the volume
changes. The letters of a pass are the classes under: stamps and same-kind
scope, stamps and either-kind scope, packet counter and same-kind scope, packet
counter and either-kind scope.
"""
import importlib
import io
import json
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))  # exall_trace imports its exall_trace_* siblings
et = importlib.import_module("exall_trace")

NO_MORE = et.ERROR_NO_MORE_ENTRIES
FIXTURES = Path(__file__).parent / "exall-trace"


class Builder:
    """Writes a trace the way the handler would: one record per event."""

    def __init__(self):
        self.records = []
        self.stamp = 1       # the volume state, a small number for all seven words
        self.changes = 0     # the packet counter
        self.next_lock = 1

    def add(self, event, **fields):
        fields.setdefault("changes", self.changes)
        self.records.append(et.Record(seq=len(self.records), event=event,
                                      flags=frozenset(fields.pop("flags", ())), **fields))

    def lock(self, directory, packet=1005):
        number = self.next_lock
        self.next_lock += 1
        self.add("lock_new", packet=packet, lock=number, dir=directory, flags=("dir",))
        return number

    def free(self, lock, directory):
        self.add("lock_free", packet=15, lock=lock, dir=directory, flags=("dir",))

    def change_volume(self, packet=1004):
        """A packet that changes the volume: the counter and the stamps move."""
        self.changes += 1
        self.stamp += 1
        self.add("volume", packet=packet, repeat=1, post=(self.stamp,) * 7)

    def read_only_open_close(self):
        """A file opened and closed to read it: ACTION_END raises the counter only."""
        self.changes += 1
        self.add("volume", packet=1007, repeat=1, post=(self.stamp,) * 7)

    def call(self, kind, lock, directory, entries, start=False, done=False, pattern=False):
        """One ExAll or ExNext call; the stamps it records are those of the volume now."""
        flags = [name for name, on in (("start", start), ("done", done), ("pattern", pattern))
                 if on]
        self.add(kind, packet=1033 if kind == "exall" else 1018, lock=lock, dir=directory,
                 entries=entries, error=NO_MORE if done else 0, flags=flags,
                 pre=(self.stamp,) * 7, post=(self.stamp,) * 7)

    def exall(self, lock, directory, entries, calls=1, pattern=False):
        for index in range(calls):
            last = index == calls - 1
            self.call("exall", lock, directory, entries if last else 0 if not index else 0,
                      start=index == 0, done=last, pattern=pattern)
            if not last:
                self.records[-1] = et.Record(**{**self.records[-1].__dict__, "entries": 1})

    def exnext(self, lock, directory, entries):
        for index in range(entries):
            self.call("exnext", lock, directory, 1, start=index == 0)
        self.call("exnext", lock, directory, 0, start=entries == 0, done=True)

    def trace(self):
        return et.Trace(list(self.records))


def passes(trace):
    return [(p.kind, p.entries, p.complete, p.letters()) for p in et.classify(trace).passes]


class HitRateFixture(unittest.TestCase):
    """The thirteen passes of the scripted run of the hit-rate counter (hitrate-check.c)."""

    def build(self):
        b = Builder()
        hrt, hrt2 = 10, 11
        l1 = b.lock(hrt)
        b.exall(l1, hrt, 12)                      # P1  first listing
        b.exall(l1, hrt, 12)                      # P2  same lock, volume as it was
        b.free(l1, hrt)
        l2 = b.lock(hrt)
        b.exall(l2, hrt, 12)                      # P3  second lock
        b.change_volume()                         # a file is added and committed
        b.exall(l2, hrt, 13)                      # P4  changed
        b.exall(l2, hrt, 13)                      # P5  same lock again
        b.call("exall", l2, hrt, 5, start=True)   # P6  abandoned after one call
        b.add("exall_end", packet=1034, lock=l2, dir=hrt)
        b.exall(l2, hrt, 13)                      # P7
        b.exnext(l2, hrt, 13)                     # E1
        b.exnext(l2, hrt, 13)                     # E2
        l3 = b.lock(hrt)
        b.exnext(l3, hrt, 13)                     # E3
        b.read_only_open_close()                  # a read: counter moves, stamps do not
        b.exall(l2, hrt, 13)                      # P8
        l4 = b.lock(hrt2)
        b.exall(l4, hrt2, 5)                      # P9  another directory
        b.exall(l2, hrt, 9, pattern=True)         # P10 with a pattern
        for lock, directory in ((l4, hrt2), (l3, hrt), (l2, hrt)):
            b.free(lock, directory)
        return b.trace()

    def test_classes_of_every_pass(self):
        # Letters: stamps/kind, stamps/any, counter/kind, counter/any.
        expected = [
            ("exall", 12, True, "AAAA"),    # P1
            ("exall", 12, True, "BBBB"),    # P2
            ("exall", 12, True, "CCCC"),    # P3  the lock changed
            ("exall", 13, True, "DDDD"),    # P4
            ("exall", 13, True, "BBBB"),    # P5
            ("exall", 5, False, "BBBB"),    # P6  abandoned, entries of its one call
            ("exall", 13, True, "BBBB"),    # P7  the abandoned pass left no record
            ("exnext", 13, True, "ABAB"),   # E1  no ExNext pass yet, ExAll pass by the same lock
            ("exnext", 13, True, "BBBB"),   # E2
            ("exnext", 13, True, "CCCC"),   # E3
            ("exall", 13, True, "BCDD"),    # P8  stamps unchanged, counter raised by a read
            ("exall", 5, True, "AAAA"),     # P9
            ("exall", 9, True, "BBBB"),     # P10
        ]
        self.assertEqual(passes(self.build()), expected)

    def test_counters(self):
        result = et.classify(self.build())
        self.assertEqual(result.passes_abandoned["exall"], 1)
        self.assertEqual(result.passes_abandoned["exnext"], 0)
        self.assertEqual(result.pattern_starts, 1)
        self.assertEqual(result.directories, 2)
        self.assertEqual(result.passes_complete["exall"], 9)  # P6 was abandoned
        self.assertEqual(result.passes_complete["exnext"], 3)
        self.assertEqual(result.orphan_entries["exall"], 0)
        self.assertEqual(result.volume_packets[1004], 1)
        self.assertEqual(result.volume_packets[1007], 1)
        # ExAll entries of class B under the primary count: P2, P5, P6, P7, P8, P10.
        primary = et.table(result)
        self.assertEqual(primary["exall"]["B"], (6, 12 + 13 + 5 + 13 + 13 + 9))
        self.assertEqual(primary["exall"]["A"], (2, 12 + 5))
        self.assertEqual(primary["exall"]["C"], (1, 12))  # P3 only; P8 is C in the either-kind scope
        self.assertEqual(primary["exall"]["D"], (1, 13))

    def test_every_start_is_counted_under_every_test_and_scope(self):
        result = et.classify(self.build())
        for test in et.TESTS:
            for scope in et.SCOPES:
                counted = {kind: sum(s for s, _ in et.table(result, test, scope)[kind].values())
                           for kind in et.KINDS}
                self.assertEqual(counted, {"exall": 10, "exnext": 3})


class Cases(unittest.TestCase):
    def test_a_pass_during_which_the_volume_changes_fills_nothing(self):
        b = Builder()
        lock, directory = b.lock(7), 7
        b.call("exall", lock, directory, 3, start=True)
        b.change_volume()
        b.call("exall", lock, directory, 3, done=True)
        b.exall(lock, directory, 6)  # the stamps differ from the record, but there is none
        got = passes(b.trace())
        self.assertEqual(got[0][3], "AAAA")
        # The first pass completed over a changed volume and left no record: the second is new.
        self.assertEqual(got[1][3], "AAAA")
        self.assertEqual(et.classify(b.trace()).passes_changed["exall"], 1)

    def test_a_change_after_a_complete_pass_is_class_d_even_for_the_same_lock(self):
        b = Builder()
        lock, directory = b.lock(7), 7
        b.exall(lock, directory, 4)
        b.change_volume()
        b.exall(lock, directory, 4)
        self.assertEqual([p[3] for p in passes(b.trace())], ["AAAA", "DDDD"])

    def test_restart_abandons_the_pass_and_counts_it(self):
        b = Builder()
        lock, directory = b.lock(7), 7
        b.call("exall", lock, directory, 2, start=True)
        b.exall(lock, directory, 4)   # a new start on the same lock
        result = et.classify(b.trace())
        self.assertEqual(result.passes_abandoned["exall"], 1)
        self.assertEqual([(p.complete, p.abandoned) for p in result.passes],
                         [(False, True), (True, False)])

    def test_unlock_of_an_active_pass_abandons_it(self):
        b = Builder()
        lock, directory = b.lock(7), 7
        b.call("exnext", lock, directory, 1, start=True)
        b.free(lock, directory)
        result = et.classify(b.trace())
        self.assertEqual(result.passes_abandoned["exnext"], 1)
        self.assertEqual(result.open_passes, 0)

    def test_a_pass_still_open_at_the_end_is_reported_not_counted_as_abandoned(self):
        b = Builder()
        lock, directory = b.lock(7), 7
        b.call("exall", lock, directory, 2, start=True)
        result = et.classify(b.trace())
        self.assertEqual(result.open_passes, 1)
        self.assertEqual(result.passes_abandoned["exall"], 0)

    def test_calls_without_a_start_are_orphans(self):
        b = Builder()
        lock, directory = b.lock(7), 7
        b.call("exall", lock, directory, 5)  # a pass that began before the trace
        result = et.classify(b.trace())
        self.assertEqual(result.orphan_entries["exall"], 5)
        self.assertEqual(result.passes, [])

    def test_a_remount_starts_the_table_again(self):
        b = Builder()
        lock, directory = b.lock(7), 7
        b.exall(lock, directory, 4)
        b.free(lock, directory)
        b.add("remount", changes=b.changes + 1)
        b.changes += 1
        b.stamp += 1
        lock = b.lock(7)
        b.exall(lock, directory, 4)
        self.assertEqual([p[3] for p in passes(b.trace())], ["AAAA", "AAAA"])

    def test_either_kind_scope_sees_the_other_kind(self):
        b = Builder()
        lock, directory = b.lock(7), 7
        b.exnext(lock, directory, 3)
        b.exall(lock, directory, 3)
        self.assertEqual([p[3] for p in passes(b.trace())], ["AAAA", "ABAB"])

    def test_the_two_validity_tests_part_ways_on_a_read(self):
        b = Builder()
        lock, directory = b.lock(7), 7
        b.exall(lock, directory, 3)
        b.read_only_open_close()
        b.exall(lock, directory, 3)
        self.assertEqual([p[3] for p in passes(b.trace())], ["AAAA", "BBDD"])

    def test_each_start_of_a_multi_call_pass_counts_entries_of_every_call(self):
        b = Builder()
        lock, directory = b.lock(7), 7
        b.exall(lock, directory, 3, calls=4)  # three calls with one entry, the last with 3
        result = et.classify(b.trace())
        self.assertEqual(result.passes[0].calls, 4)
        self.assertEqual(result.passes[0].entries, 3 + 3)
        self.assertEqual(result.calls["exall"], 4)
        self.assertEqual(result.entries_returned["exall"], 6)


class DecisionRule(unittest.TestCase):
    """The thresholds are those the plan fixed; these tests pin their edges."""

    def synthetic(self, exall_b, exall_a, exnext, starts=None):
        """A trace with the given entries of ExAll class B and class A and of ExNext."""
        b = Builder()
        lock = b.lock(1)
        count = starts if starts is not None else 120
        for _ in range(count):
            b.exall(lock, 1, 0)  # complete empty passes: class A, then B, no entries
        records = b.records
        # Replace entries on chosen passes: first pass is A, the others are B.
        records[1] = et.Record(**{**records[1].__dict__, "entries": exall_a})
        records[2] = et.Record(**{**records[2].__dict__, "entries": exall_b})
        if exnext:
            b.exnext(lock, 1, exnext)
        return b.trace()

    def test_thresholds_are_the_plans(self):
        self.assertEqual((et.MIN_ENTRIES, et.MIN_STARTS), (2000, 100))
        self.assertEqual((et.LOCK_OWNED_SHARE, et.DIRECTORY_LEVEL_SHARE), (25.0, 40.0))
        self.assertEqual((et.CHANGED_SHARE_OF_EXALL, et.EXNEXT_SHARE), (30.0, 60.0))

    def test_not_enough_entries_is_no_decision(self):
        reading = et.evaluate(et.classify(self.synthetic(900, 50, 0)))
        self.assertFalse(reading["enough_data"])
        self.assertIn("no decision", reading["result"])

    def test_not_enough_starts_is_no_decision(self):
        reading = et.evaluate(et.classify(self.synthetic(2500, 0, 0, starts=50)))
        self.assertFalse(reading["enough_data"])

    def test_exactly_25_percent_continues_to_the_lock_owned_cache(self):
        # B = 500 of 2000 entries listed in all.
        reading = et.evaluate(et.classify(self.synthetic(500, 500, 1000)))
        self.assertEqual((reading["entries"], reading["b_share"]), (2000, 25.0))
        self.assertTrue(reading["enough_data"])
        self.assertIn("owned by the lock", reading["result"])

    def test_just_under_25_percent_falls_to_the_directory_rule(self):
        reading = et.evaluate(et.classify(self.synthetic(499, 501, 1000)))
        self.assertLess(reading["b_share"], 25.0)
        self.assertNotIn("owned by the lock", reading["result"])

    def test_below_both_thresholds_stops(self):
        reading = et.evaluate(et.classify(self.synthetic(100, 900, 1000)))
        self.assertTrue(reading["result"].startswith("stop"))

    def test_exnext_dominance_is_reported_not_decided(self):
        reading = et.evaluate(et.classify(self.synthetic(100, 100, 1800)))
        self.assertGreaterEqual(reading["exnext_share"], 60.0)
        self.assertTrue(any("ExNext" in note for note in reading["notes"]))
        self.assertTrue(reading["result"].startswith("stop"))

    def test_no_exall_call_at_all_is_called_out(self):
        b = Builder()
        lock = b.lock(1)
        for _ in range(120):
            b.exnext(lock, 1, 20)
        reading = et.evaluate(et.classify(b.trace()))
        self.assertTrue(any("No program called ExAll" in note for note in reading["notes"]))


class Simulation(unittest.TestCase):
    def listing_trace(self):
        """Three directories listed twice each through one lock, then again through
        a new lock, volume unchanged."""
        b = Builder()
        first = [b.lock(d) for d in (1, 2, 3)]
        for _ in range(2):
            for lock, d in zip(first, (1, 2, 3)):
                b.exall(lock, d, 10)
        for lock, d in zip(first, (1, 2, 3)):
            b.free(lock, d)
        second = [b.lock(d) for d in (1, 2, 3)]
        for lock, d in zip(second, (1, 2, 3)):
            b.exall(lock, d, 10)
        return b.trace()

    def test_lock_owned_and_directory_level_models(self):
        sim = et.simulate(self.listing_trace(), 0)
        # Seven passes; the lock-owned cache hits on the second pass of each lock only,
        # the directory-level cache also on the three passes through the new locks.
        self.assertEqual(sim["lock"]["hit_starts"], 3)
        self.assertEqual(sim["lock"]["hit_entries"], 30)
        self.assertEqual(sim["directory"]["hit_starts"], 6)
        self.assertEqual(sim["directory"]["hit_entries"], 60)
        self.assertEqual(sim["directory"]["exall_entries"], 90)

    def test_directory_model_agrees_with_classes_b_and_c_when_unbounded(self):
        trace = self.listing_trace()
        primary = et.table(et.classify(trace))["exall"]
        sim = et.simulate(trace, 0)["directory"]
        self.assertEqual(sim["hit_entries"], primary["B"][1] + primary["C"][1])

    def test_capacity_one_thrashes_between_three_directories(self):
        sim = et.simulate(self.listing_trace(), 1)
        self.assertEqual(sim["directory"]["hit_starts"], 0)
        self.assertGreater(sim["directory"]["evictions"], 0)

    def test_capacity_does_not_matter_when_it_is_large_enough(self):
        trace = self.listing_trace()
        self.assertEqual(et.simulate(trace, 3), et.simulate(trace, 0))

    def test_a_volume_change_empties_the_cache_in_effect(self):
        b = Builder()
        lock = b.lock(1)
        b.exall(lock, 1, 5)
        b.change_volume()
        b.exall(lock, 1, 5)
        b.exall(lock, 1, 5)
        sim = et.simulate(b.trace(), 0)["lock"]
        self.assertEqual((sim["hit_starts"], sim["hit_entries"]), (1, 5))

    def test_a_pattern_pass_hits_but_does_not_fill(self):
        b = Builder()
        lock = b.lock(1)
        b.exall(lock, 1, 3, pattern=True)
        b.exall(lock, 1, 6)
        sim = et.simulate(b.trace(), 0)["lock"]
        self.assertEqual(sim["hit_starts"], 0)


class TraceFormat(unittest.TestCase):
    def test_binary_round_trip_and_text_round_trip(self):
        trace = HitRateFixture().build()
        binary = et.encode_binary(trace.records)
        decoded = et.decode_binary(binary)
        self.assertTrue(decoded.valid)
        self.assertEqual(decoded.records, trace.records)
        parsed = et.parse_text(et.format_text(decoded))
        self.assertEqual(parsed.records, trace.records)

    def test_a_gap_makes_the_trace_invalid_and_classify_refuses_it(self):
        records = HitRateFixture().build().records
        gapped = records[:5] + records[6:]
        decoded = et.decode_binary(et.encode_binary(gapped))
        self.assertFalse(decoded.valid)
        self.assertTrue(any("sequence" in p for p in decoded.problems))
        with self.assertRaises(et.TraceError):
            et.classify(decoded)

    def test_a_gap_between_chunks_is_found(self):
        records = HitRateFixture().build().records
        data = et.encode_binary(records[:4]) + et.encode_binary(records[6:10])
        self.assertTrue(any("gap" in p for p in et.decode_binary(data).problems))

    def test_contiguous_chunks_are_one_trace(self):
        records = HitRateFixture().build().records
        data = et.encode_binary(records[:4]) + et.encode_binary(records[4:])
        self.assertTrue(et.decode_binary(data).valid)

    def test_a_loss_reported_by_the_handler_makes_the_trace_invalid(self):
        records = HitRateFixture().build().records
        chunk = bytearray(et.encode_binary(records))
        chunk[24:28] = (3).to_bytes(4, "big")  # header.lost
        self.assertFalse(et.decode_binary(bytes(chunk)).valid)

    def test_records_left_unread_make_the_trace_invalid(self):
        records = HitRateFixture().build().records
        chunk = bytearray(et.encode_binary(records))
        chunk[28:32] = (2).to_bytes(4, "big")  # header.pending
        self.assertFalse(et.decode_binary(bytes(chunk)).valid)

    def test_a_truncated_file_is_invalid(self):
        data = et.encode_binary(HitRateFixture().build().records)
        self.assertFalse(et.decode_binary(data[:-40]).valid)

    def test_an_empty_file_is_invalid(self):
        self.assertFalse(et.decode_binary(b"").valid)

    def test_a_text_trace_keeps_the_invalid_mark(self):
        text = et.format_text(et.Trace([], ["gap before sequence 9"]))
        self.assertFalse(et.parse_text(text).valid)

    def test_stamp_shorthand_in_hand_written_text(self):
        text = "# bfs-exall-trace 1\nev=exall flags=start,done lock=1 dir=2 entries=3 pre=5 post=5\n"
        record = et.parse_text(text).records[0]
        self.assertEqual(record.pre, (5,) * 7)
        self.assertEqual(record.seq, 0)

    def test_unknown_event_and_field_are_errors(self):
        for body in ("ev=bogus", "ev=exall bogus=1", "ev=exall flags=nope"):
            with self.assertRaises(et.TraceError):
                et.parse_text("# bfs-exall-trace 1\n" + body + "\n")

    def test_a_word_without_equals_names_its_line_instead_of_crashing(self):
        text = "# bfs-exall-trace 1\nev=exall lock=1\nev=exall oops\n"
        with self.assertRaisesRegex(et.TraceError, "line 3: not a key=value field: oops"):
            et.parse_text(text)

    def test_a_record_without_an_event_names_its_line(self):
        with self.assertRaisesRegex(et.TraceError, "line 2"):
            et.parse_text("# bfs-exall-trace 1\nlock=1\n")


class Expectations(unittest.TestCase):
    def test_check_reports_a_wrong_class_and_accepts_the_right_one(self):
        result = et.classify(HitRateFixture().build())
        good = {"passes": [{"kind": "exall", "entries": 12, "complete": True, "classes": "AAAA"}] +
                          [{}] * 12, "abandoned": {"exall": 1}, "pattern_starts": 1}
        self.assertEqual(et.check_expectation(result, good), [])
        bad = json.loads(json.dumps(good))
        bad["passes"][0]["classes"] = "BBBB"
        bad["abandoned"]["exall"] = 2
        problems = et.check_expectation(result, bad)
        self.assertEqual(len(problems), 2)

    def test_check_notices_a_missing_pass(self):
        result = et.classify(HitRateFixture().build())
        self.assertTrue(et.check_expectation(result, {"passes": [{}] * 14}))


class CompareRuns(unittest.TestCase):
    def write(self, directory, trace, name="scenario"):
        directory.mkdir(exist_ok=True)
        (directory / f"{name}.trace").write_text(et.format_text(trace), encoding="ascii")

    def setUp(self):
        import tempfile
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.a, self.b = Path(self.tmp.name) / "a", Path(self.tmp.name) / "b"

    def test_identical_traces_compare_identical(self):
        trace = HitRateFixture().build()
        self.write(self.a, trace)
        self.write(self.b, trace)
        compared, failures, findings = et.compare_dirs(self.a, self.b)
        self.assertEqual((compared, failures, findings), (1, [], []))

    def test_other_packets_are_a_finding_not_a_failure(self):
        trace = HitRateFixture().build()
        records = [et.Record(**{**r.__dict__, "packet": 19}) if r.event == "lock_new" else r
                   for r in trace.records]
        self.write(self.a, trace)
        self.write(self.b, et.Trace(records))
        compared, failures, findings = et.compare_dirs(self.a, self.b, ("aros", "kickstart"))
        self.assertEqual(failures, [])
        self.assertTrue(any("lock events" in f and "aros" in f for f in findings))

    def test_other_classes_are_a_failure(self):
        trace = HitRateFixture().build()
        # The volume stamps before the fourth pass equal the earlier ones: P4 is B, not D.
        records = list(trace.records)
        fourth = [i for i, r in enumerate(records) if r.event == "exall" and "start" in r.flags][3]
        records[fourth] = et.Record(**{**records[fourth].__dict__, "pre": (1,) * 7})
        self.write(self.a, trace)
        self.write(self.b, et.Trace(records))
        compared, failures, findings = et.compare_dirs(self.a, self.b)
        self.assertTrue(any("pass 4" in f for f in failures), failures)

    def test_a_scenario_in_only_one_directory_is_a_failure(self):
        self.write(self.a, HitRateFixture().build(), "one")
        self.write(self.b, HitRateFixture().build(), "two")
        compared, failures, _ = et.compare_dirs(self.a, self.b)
        self.assertEqual(compared, 0)
        self.assertEqual(len(failures), 2)


class CommandLine(unittest.TestCase):
    def setUp(self):
        import contextlib
        import tempfile
        self.contextlib = contextlib
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.dir = Path(self.tmp.name)
        self.bin = self.dir / "session.bin"
        self.bin.write_bytes(et.encode_binary(HitRateFixture().build().records))

    def run_main(self, *args):
        out, err = io.StringIO(), io.StringIO()
        with self.contextlib.redirect_stdout(out), self.contextlib.redirect_stderr(err):
            code = et.main([str(a) for a in args])
        return code, out.getvalue(), err.getvalue()

    def test_decode_classify_and_check_run_on_a_valid_trace(self):
        text = self.dir / "session.trace"
        self.assertEqual(self.run_main("decode", self.bin, "-o", text)[0], 0)
        code, out, _ = self.run_main("classify", text, "--json", self.dir / "r.json")
        self.assertEqual(code, 0)
        self.assertIn("Decision rule", out)
        self.assertEqual(json.loads((self.dir / "r.json").read_text())["passes"][0]["classes"], "AAAA")
        expected = self.dir / "expected.json"
        expected.write_text(json.dumps({"x": {"passes": [{"classes": "AAAA"}] + [{}] * 12}}))
        self.assertEqual(self.run_main("check", text, expected, "--scenario", "x")[0], 0)
        self.assertEqual(self.run_main("check", text, expected, "--scenario", "absent")[0], 2)

    def test_a_marked_trace_decodes_with_exit_3_and_is_then_refused(self):
        text = self.dir / "marked.trace"
        code, _, err = self.run_main("decode", self.bin, "--mark-invalid", "no final drain", "-o", text)
        self.assertEqual(code, 3)
        self.assertIn("INVALID: no final drain", err)
        self.assertIn("# INVALID: no final drain", text.read_text())
        self.assertEqual(self.run_main("classify", text)[0], 2)
        self.assertEqual(self.run_main("check", text, self.dir / "x.json")[0], 2)

    def test_a_trace_with_a_gap_is_refused_by_classify(self):
        records = HitRateFixture().build().records
        self.bin.write_bytes(et.encode_binary(records[:3] + records[4:]))
        code, _, err = self.run_main("classify", self.bin)
        self.assertEqual(code, 2)
        self.assertIn("invalid", err)

    def test_compare_prints_findings(self):
        a, b = self.dir / "a", self.dir / "b"
        for d in (a, b):
            d.mkdir()
            (d / "s.trace").write_text(et.format_text(HitRateFixture().build()), encoding="ascii")
        code, out, _ = self.run_main("compare", a, b, "--labels", "aros", "kickstart")
        self.assertEqual(code, 0)
        self.assertIn("identical classes and identical packet use", out)

    def test_not_a_trace_file_is_an_error(self):
        junk = self.dir / "junk"
        junk.write_bytes(b"this is not a trace at all, only some bytes")
        self.assertEqual(self.run_main("classify", junk)[0], 2)


class Report(unittest.TestCase):
    def test_report_and_json_run_on_the_fixture(self):
        trace = HitRateFixture().build()
        result = et.classify(trace)
        reading = et.evaluate(result)
        simulations = {c: et.simulate(trace, c) for c in et.DEFAULT_CAPACITIES}
        out = io.StringIO()
        et.report(trace, result, reading, simulations, out)
        text = out.getvalue()
        self.assertIn("Decision rule", text)
        self.assertIn("unbounded", text)
        self.assertTrue(json.dumps(et.result_json(trace, result, reading, simulations)))


if __name__ == "__main__":
    unittest.main()
