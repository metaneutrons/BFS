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
import json
from pathlib import Path
import sys

from exall_trace_analysis import (CHANGED_SHARE_OF_EXALL, DEFAULT_CAPACITIES,
                                  DIRECTORY_LEVEL_SHARE, EXNEXT_SHARE, LOCK_OWNED_SHARE,
                                  MIN_ENTRIES, MIN_STARTS, evaluate, percent, simulate, table)
from exall_trace_check import check_expectation, compare_dirs
from exall_trace_classify import (CLASS_TEXT, CLASSES, KINDS, SCOPES, TESTS, Pass, Result,
                                  classify)
from exall_trace_format import (ERROR_NO_MORE_ENTRIES, Record, Trace, TraceError, decode_binary,
                                encode_binary, format_text, load, parse_text)
from exall_trace_report import print_table, report, result_json

# The tool is split over exall_trace_*.py next to this file: the format of the trace,
# the classes, the rule and the cache simulation, the report, the comparisons. This
# file is the command line, and the one place that the tests and the scripts import.
__all__ = [
    "CHANGED_SHARE_OF_EXALL", "CLASSES", "CLASS_TEXT", "DEFAULT_CAPACITIES",
    "DIRECTORY_LEVEL_SHARE", "ERROR_NO_MORE_ENTRIES", "EXNEXT_SHARE", "KINDS",
    "LOCK_OWNED_SHARE", "MIN_ENTRIES", "MIN_STARTS", "SCOPES", "TESTS",
    "Pass", "Record", "Result", "Trace", "TraceError",
    "check_expectation", "classify", "compare_dirs", "decode_binary", "encode_binary",
    "evaluate", "format_text", "load", "main", "parse_text", "percent", "print_table",
    "report", "result_json", "simulate", "table",
]


def build_parser():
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
    return parser


def _command_compare(args):
    labels = tuple(args.labels)
    compared, failures, findings = compare_dirs(args.first, args.second, labels)
    print(f"{compared} scenarios compared, {labels[0]} against {labels[1]}")
    for line in failures:
        print(f"CLASSES DIFFER: {line}")
    for line in findings:
        print(f"FINDING: {line}")
    if not failures and not findings:
        print("identical classes and identical packet use")
    elif not failures:
        print("identical classes; the packet use differs as listed")
    return 1 if failures or not compared else 0


def _command_decode(args):
    trace = load(args.trace)
    trace.problems.extend(args.mark_invalid)
    text = format_text(trace)
    if args.output:
        Path(args.output).write_text(text, encoding="ascii")
    else:
        sys.stdout.write(text)
    for problem in trace.problems:
        print(f"INVALID: {problem}", file=sys.stderr)
    return 0 if trace.valid else 3


def _command_check(args):
    result = classify(load(args.trace))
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


def _command_classify(args):
    trace = load(args.trace)
    result = classify(trace)
    reading = evaluate(result)
    capacities = args.capacity if args.capacity else DEFAULT_CAPACITIES
    simulations = {c: simulate(trace, c) for c in capacities}
    report(trace, result, reading, simulations, sys.stdout)
    if args.json:
        Path(args.json).write_text(json.dumps(result_json(trace, result, reading, simulations),
                                              indent=1, sort_keys=True) + "\n", encoding="utf-8")
    return 0


COMMANDS = {"compare": _command_compare, "decode": _command_decode,
            "check": _command_check, "classify": _command_classify}


def main(argv=None):
    args = build_parser().parse_args(argv)
    try:
        return COMMANDS[args.command](args)
    except (OSError, TraceError, json.JSONDecodeError) as error:
        print(f"ERROR: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
