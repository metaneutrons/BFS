# The ExAll and ExNext event trace

This is the instrument for the hit-rate measurement of
[the ExAll result cache plan](plans/bfs-exall-result-cache-v1.md). It replaces
the in-handler counter of the first measurement kit
(`docs/qualification/evidence/bfs-exall-hit-rate-2026-10-23/`), which delivered
sums and nothing that could be recomputed. The decision rule and its thresholds
are those of the plan, accepted on 23 October 2026 and unchanged.

The handler records events. The host classifies them. Nothing is decided in
the handler, so a trace answers every question the plan asks and any question
it did not think of: a different validity test, another cache size, a
rule that is read again.

## What is built, and what stays out of releases

`BFS_TRACE` is a compile-time flag. Without it no line of the trace is compiled
and the handler is byte-identical to a build of the same source without the
patch (the release identity check is in the report of this change). `make
amiga-trace-handler` builds the instrumented handler with the flags of `make
amiga`; it is never a release artifact. `BFS_TRACE` and `BFS_PERF_PROBE`
cannot be combined, because both wrap `HandlePacket`.

| File | Role |
| --- | --- |
| `src/amiga/trace.h` | record and answer layout, packet numbers, ring interface |
| `src/amiga/trace.c` | the ring; plain C, no OS calls, tested on the host (`tests/test_trace_ring.c`) |
| `src/amiga/handler.c` | the hooks, all under `#ifdef BFS_TRACE` |
| `tools/exall_trace.py` | the command line (`decode`, `classify`, `check`, `compare`) and the one module that tests and scripts import |
| `tools/exall_trace_format.py`, `_classify.py`, `_analysis.py`, `_report.py`, `_check.py` | the trace format with decoder and text form, the classes of every pass, the decision rule and the cache simulation, the report, the expectation check and the comparison of two runs |
| `tools/bfs-trace-image.c` | fills the scenario image through the core API, no clock |
| `tools/bfs-test.c` and `tools/bfs-test-cases.def` | the scenarios (`BFS_TRACE_TEST`), in the guest built with `BFS_TRACE_SCENARIOS` |
| `emulator-test/trace-scenarios.sh` | runs them in FS-UAE and checks the traces |
| `emulator-test/trace-expectations.json` | the hand-derived expectations |

## The records

One fixed-size record of 96 bytes per event, in a ring of 4,096 records. All
fields are 32-bit words in the byte order of the writer (big-endian on the
Amiga). There is no clock: the order is the sequence number. There are no
names and no addresses: directories are inode numbers, locks are small
integers from a counter that never reuses a number.

| Event | Written when |
| --- | --- |
| `exall`, `exnext` | at the reply of every ExAll or ExNext call on a directory lock: lock, directory, entries returned, the reply code, flags `start` (`eac_LastKey` or `fib_DiskKey` was 0), `done` (no entries remain), `pattern` (ExAll with a match string), the tree stamps before and after the call |
| `exall_end` | ExAllEnd: the pass of that lock is abandoned |
| `lock_new` | every lock the handler makes (`Lock`, `DupLock`, `ParentDir`, `CreateDir`, and the locks of file handles), with the packet type and the lock the packet named |
| `lock_free` | every lock released |
| `volume` | every packet that can change the volume, as the bound counted them (the packets a snapshot refuses, a close, inhibit, die, the 64-bit resize), with the packet counter and the stamps after it. Equal packets in a row merge into one record with a repeat count, so a long copy does not fill the ring |
| `remount` | the volume was mounted again |

The stamps are the ones the ExNext read-ahead compares (`ExNextBatchCurrent`,
`ExNextInode`): root and generation of the directory tree, the recovery
generation (two words), root and generation of the inode tree and the
pending-inode version. The packet counter is the bound's: it rises with every
packet that can change the volume, including every close of a file.

## Reading the trace

Two packets read and reset the ring. Both are read-only: they are neither
traced nor counted as volume changes.

| Packet | Number | Effect |
| --- | --- | --- |
| `BFS_ACTION_TRACE_READ` | 3030 | `dp_Arg1` buffer, `dp_Arg2` its size in bytes; answers a 32-byte header and as many unread records as fit |
| `BFS_ACTION_TRACE_RESET` | 3031 | empties the ring and restarts the sequence at 0 |

The header carries `first_seq`, `next_seq`, the number of records lost and the
number still pending. A trace file is the answers one after the other.

**A trace is never silently wrong.** If the reader falls more than 4,096
records behind, the oldest records are overwritten and the header says how many
were lost. The decoder also checks that sequence numbers are contiguous across
and within answers, that nothing was left unread and that the file ends where
the handler said it was. Any of these makes the trace invalid. `decode` still
writes the text form with an `# INVALID:` line per problem and exits with 3;
`classify` and `check` refuse an invalid trace. What happened after the last
drain cannot be seen: the guest releases every lock before the final drain for
that reason.

The ring is allocated by the first event, 4,096 records of 96 bytes (384 KiB).
If that allocation fails nothing is traced and the read packet answers
`ERROR_NO_FREE_STORE`.

## The text form

Binary traces are not committed (the repository audit forbids binaries). The
text form is lossless: one event per line, `key=value` fields, the stamps as
seven dotted numbers. `exall_trace.py decode` writes it and every command reads
it.

```text
# bfs-exall-trace 1
seq=0 ev=lock_new flags=dir packet=1005 lock=1 dir=5 changes=3
seq=1 ev=exall flags=start,done packet=1033 lock=1 dir=5 entries=12 error=232 changes=3 pre=… post=…
```

Hand-written traces may give a stamp as one number, which stands for seven
equal words. The golden traces of `tests/quality/test_exall_trace.py` are built
that way.

## The classifier

`tools/exall_trace.py classify TRACE` is a pure function of the records. It
implements the definitions of the plan's section "Hit-rate measurement" and
nothing else:

- A pass starts at a call with the `start` flag. It is complete when a call has
  the `done` flag. A restart on the same lock, `exall_end`, and the release of
  the lock abandon it.
- A start is classed **A** (no complete pass of the directory in this mount),
  **B** (the latest complete pass left the volume as it is now and used this
  lock), **C** (the volume is as it was but the latest complete pass used
  another lock) or **D** (the volume changed since).
- Each start is classed under both validity tests (the tree stamps, which
  decide, and the packet counter of the bound) and both scopes (the latest
  complete pass of the same kind, which decides, and of either kind).
- A pass during which the volume changed fills nothing.
- Entries are counted per class for ExAll and ExNext separately, from the
  entries of every call of the pass.

`evaluate` is the decision rule with its thresholds as named constants. The
tests pin their edges (25 % exactly continues; 24.9 % does not).

`classify` also prints a **cache simulation** that the plan does not ask for
and the rule does not use: the trace is replayed against a result cache that
holds 64 or 512 directory listings or any number, least recently used out
first, in two models (a cache owned by the lock and dropped with it; a cache
keyed by directory that survives `UnLock`). A pass fills the cache when it
completes without a change of the volume, unless it had a match string (it saw
part of the directory). A pass hits when the cache holds the directory under
the stamps the pass starts with. The simulation is exact for its model where
the classes are conservative: lock A lists a directory, lock B lists it, then
lock A lists it again; the class of the third pass is C, but a cache owned by
lock A still holds it. One real trace therefore answers several cache sizes.

The classifier keeps no table of limited size. The first counter did (512
directories, with a count of evictions); this one counts a directory as new
only if it was never completed in the mount.

## Scenarios

`make trace-scenarios` builds the trace handler, the guest and the image tool
and runs `emulator-test/trace-scenarios.sh`. Eight scenarios run in one boot on
a fresh image. They exist only in the guest built with `BFS_TRACE_SCENARIOS`
and run only when a filter names them or says `traces`, so the ordinary
integration suite never runs them and the release `bfs-test` does not contain
them.

| Scenario | What it covers |
| --- | --- |
| `trace13_60` | the thirteen passes of the first counter's scripted run |
| `tracedeep_61` | fourteen levels of directories: first listing, other locks, same locks, ExNext, `ParentDir` up to the root |
| `traceflat_62` | one folder of 600 entries: many ExAll calls per pass, 600 ExNext calls |
| `tracemod_63` | a copy, a rename, a delete, a change in another folder, a change in the middle of a pass |
| `traceread_64` | files opened and closed only to read them: the counter rises, the stamps do not |
| `tracepat_65` | passes with a match string |
| `tracemix_67` | ExAll and ExNext on one directory at the same time through two locks |
| `traceabort_66` | a pass abandoned by `ExAllEnd`, by a restart, by `UnLock`, and an ExNext pass abandoned by `UnLock` |

The expectations are the classes of every pass as derived by hand from the
plan's definitions, in `emulator-test/trace-expectations.json`; they were
written before the first run. After every change of the volume the guest
flushes, so the delayed commit cannot move the stamps between two passes.

## Why the scenarios compare classes and not packet counts

Which packets dos.library sends for `DupLock`, `ParentDir` or `ExNext` is a
property of the ROM, not of BFS. The expectations fix only what the plan's
definitions fix. The lock and volume events of a trace let two ROMs be
compared (`classify --json` lists them by packet type), and a difference is a
finding, not a failure.

## Running

```bash
make trace-scenarios                         # AROS ROM, one run
bash emulator-test/trace-scenarios.sh --repeat 2   # twice, compare image and trace hashes
python3 tools/exall_trace.py classify build/trace-scenarios/aros/results/run1/…  # any trace
```

Results go to `build/trace-scenarios/<lane>/results/runN/`: the decoded
trace, the report, the JSON, `SHA256SUMS` and the guest's own log.

## Real-use capture

The scripted scenarios check the instrument. The plan's question, how often a result
cache would hit in real use, needs a person using an Amiga. `make exall-capture` boots
a Workbench on a Kickstart 3.2 in FS-UAE with a BFS volume mounted through the trace
handler, and a small guest program, `bfs-trace-capture`, drains the trace into a file every
three seconds. It is local only (the disks are licensed) and nothing is searched for: every
path is named.

```bash
export BFS_WORKBENCH_ISO=/path/to/AmigaOS3.2CD.iso     # or BFS_WORKBENCH_ADF_DIR=/folder/with/adfs
                                                         # or neither, with the asset bucket configured
export BFS_KICKSTART_ROM=/path/to/A1200.47.102.rom      # default: emulator-test/.assets/A1200.47.102.rom
make exall-capture                                       # opens the emulator window
make exall-capture CAPTURE_ARGS=--selftest               # headless proof that the route works
```

Use the machine, then press Return in the terminal. Do not close the window first: that ends the
machine before the capture program can drain the last records, and the session is then marked
invalid. After Return the program drains for the last time, the emulator is stopped, and the trace
is decoded and classified.

With neither variable set and the asset bucket configured (`BFS_ASSETS_S3_*`, see
`emulator-test/README.md`, "Licensed files"), the two disks are fetched from the bucket into
`build/capture/assets` and checked against the hashes in `tools/amiga-assets.pins`; they are the
files of the CD's `ADF/` folder, byte for byte.

The Workbench comes from two disks, which the ISO route extracts from the CD image's `ADF/`
folder: `Workbench3.2.adf`, unpacked with `xdftool` (amitools) into a folder, and from
`Install3.2.adf` the two files `Libs/icon.library` and `Libs/workbench.library`. The
second is needed because Workbench 3.2 keeps only stubs of these two libraries in the ROM: `LoadWB`
asks for them on disk ("Please insert a volume containing LIBS/workbench.library") and waits at a
requester for ever; the Workbench disk does not carry them. That was found by looking at the
emulator's own display inside a virtual X display, not by guessing. Three lines of the floppy's
startup sequence also cannot work from a folder and are left out of the copy (`AddBuffers` on an empty
DF0:, `CPU CHECKINSTALL`, `BindDrivers`); each made the boot wait at a requester. The original disks
and the unpacked tree are never written: every session boots a fresh copy.

The BFS volume is a copy of `BFS_CAPTURE_IMAGE` or, by default, a new image with a few folders. A
session is a directory `build/capture/<time>/`: `session.bin` (what the handler answered),
`session.trace` (the text form), `session.report.txt` and `session.json` (the classification),
`session.status` (what the capture program saw: the Workbench screen, whether the Workbench program
ran, every drain). A trace holds no names, so a session may be committed as evidence, one file per
session.

`--selftest` runs headless and does not read the screen. The guest lists a directory from the
shell (five entries), starts RexxMast and has the Workbench open a different drawer through its
ARexx port (`WINDOW 'TraceTest:hrt' OPEN`, what a double click does; twelve entries). The host
then ends the capture through the stop file, exactly as Return does, and requires that the
Workbench program ran, that the trace is valid and complete, and that it holds a complete pass over
twelve entries, which only the Workbench can have made.

**What the self-test showed.** The Workbench listed that drawer with `ExNext`, 12 entries and a final
call, and made no ExAll call at all; around the listing it made ten locks (`Lock` of the volume and the
drawer, two `ParentDir`) and released them. One drawer is not evidence of real
use, but it is the reason the plan's rule 4 (the ExNext share) is not a formality: if Workbench lists with
`ExNext`, an ExAll cache serves the programs that call ExAll and not the Workbench.
