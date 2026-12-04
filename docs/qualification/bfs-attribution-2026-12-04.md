# BFS attribution on main, 4 December 2026

This is a diagnosis. It measures what the handler of `main` (`aabb2212`) does
per operation in the phases that are still slower than PFS3 and compares the
counts with what the semantics of each operation require. It changes no
production code and designs no lever. Appends, small-file creation, deletion
and reading, and ExNext are covered. ExAll is out of scope by decision.

## Result

Counts are exact and do not depend on the host. Times on this host are used
only as ratios (below), because the host is a shared virtual machine.

| Phase | Gap to PFS3 (this host) | What the counts show |
| --- | ---: | --- |
| Small create 40 | 2.00 | 4 inode reads and 2 inode-tree writes per file; the semantics need at most 1 and 1 |
| Small read 40 | 1.38 | 6 inode reads per file; 1 is needed |
| Small delete 40 | 1.55 | 2 inode reads and 5 directory searches per file; 1 and 2 are needed, but most of the packet time is in code without a scope |
| Append 4 KiB × 256 | 1.41 | 256 single-block allocations and 256 extent mappings; the inode work of October is gone |
| Append 1 KiB × 256 | 1.80 | 256 device writes and 64 device reads for 64 blocks; 64 writes and no read are needed |
| ExNext | 1.67–2.40 | At the minimum in tree and device work (1.00 inode read and 0.05 device reads per entry); the inode read is 57–68 % of the packet in the warm passes and in the 1,000-entry first pass |

The levers per phase, with their counts and the earlier work they touch, are
in the sections below. Two findings change the picture of October:

- The append excess of the 9 October profile (256 writes, 515 inode reads, 257
  inode writes, 256 allocations) has shrunk to 259 inode reads (answered from
  the pending-inode table; the phase has five B-tree searches in all), 2
  inode writes and the 256 allocations. What is left per 4 KiB write is one allocation, one
  extent mapping and one data write.
- For creation, reading and deletion the surplus is inode reads, not
  allocation or commit work. A commit of one phase costs 4 node writes, 3
  `CMD_UPDATE` and 5 device writes, 1.8–2.2 ms against 31 ms of work for 40
  creates.

## What ran

The [scope](evidence/bfs-attribution-2026-12-04/PILOT_SCOPE.md) was committed
before measuring and says what was read from which part. Everything ran in a
Lima VM `bfs-bench` (Ubuntu 24.04 arm64, 8 CPUs) on the Mac, because Cachy was
unreachable. FS-UAE 3.1.66 ran there with `JIT=0`; Cachy uses 3.2.35. Handlers
and guests were built on the Mac from `aabb2212`: the release handler
`release040` (`e2e274bb…`, the v0.3.0 bytes, reproduced), and the probe
handlers of `make amiga-perf-probe-handler` and `make
amiga-write-perf-probe-handler`.

| Part | Mode | Handler | Starts used | Source |
| --- | --- | --- | ---: | --- |
| `rel` | `compare` | release040 | 8 | run 1 |
| `deep` | `deep-compare` | probe | 4 | run 1 |
| `split` | `split-write-compare` | write probe | 4 | run 2 |
| `splitd` | `split-write-durable-compare` | write probe | 4 | run 2 |

All 20 evaluated starts pass `emulator-test/verify-bench-results.sh`;
`summarize.py` runs it on each, and it exits with status 1 on the three
rejected starts. BFS first and PFS3 first alternate, with two starts per order
in every part except `rel` (four).

**Run 1** planned 20 starts. 14 ran and passed (`rel` 1–8, `deep` 1–4, `split`
1–2). Start 15 (`split`, round 3) was rejected by the verifier: a commit fell
into the read-only phase `SEQ_READ_8M`. The scope stops the series at a failed
start, so run 1 ended there; `splitd` never ran. **Run 2**, whose scope
amendment was committed before it started (`ecbb7ec9`), repeated `split` and
`splitd` with a bounded re-attempt rule (at most three attempts per slot, every
rejected start kept). Slot 2 of `split` needed three attempts. The three
rejected starts all show one commit (`TXN_COMMITS` 1, 4 node writes, 3
`CMD_UPDATE`) inside `SEQ_READ_8M` and read times of 380–398 ms. The accepted
`split` starts of run 2 have 394, 344, 336 and 318 ms, those of run 1 197 and
235 ms, so the placement of the delayed commit is timing dependent and is not
explained by the read time alone.
The commit counts of the non-durable parts are therefore placement dependent;
`splitd` forces the commit at the end of every phase and has stable ones. Starts
13 and 14 of run 1 are kept as a record and not pooled.

Host speed varied in this window: a fixed CPU workload timed before and after
each attempt of run 2 took 0.22–0.69 s (21 measurements). Other work on the Mac
(a Xcode build service and several Gowin synthesis processes were at about 100
% CPU when looked at after the failure of start 15) is the likely reason. The
raw record, including the rejected starts, is in
[`evidence/bfs-attribution-2026-12-04`](evidence/bfs-attribution-2026-12-04/README.md).

## Times

BFS / PFS3, median of the eight `rel` starts and the median per order, next to
the v0.3.0 report. The per-start ratio spreads widely on this host (the range
column), and BFS first or PFS3 first changes it by a factor of up to three: the
file system that runs first in a fresh emulator is slower. These values are not
comparable with Cachy and not with October. They are shown to check that the
phases behave alike, not as a measurement of the gap.

| Phase | v0.3.0 (Cachy) | This run, median | Range of 8 | BFS first | PFS3 first | BFS / PFS3 µs per operation |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Lookup 400 | 0.89 | 0.92 | 0.60–3.78 | 1.20 | 0.69 | 135 / 161 |
| Sequential write 8 MiB | 0.71 | 0.71 | 0.45–5.54 | 1.32 | 0.49 |  |
| Sequential read 8 MiB | 1.01 | 1.09 | 0.83–3.44 | 1.41 | 0.87 |  |
| Append read 1,280 KiB | 1.05 | 1.10 | 0.53–1.81 | 1.34 | 1.08 |  |
| Small read 40 | 1.26 | 1.38 | 0.77–11.78 | 2.09 | 0.95 | 438 / 402 |
| Small create 40 | 1.78 | 2.00 | 0.96–11.00 | 3.59 | 1.23 | 767 / 449 |
| Small delete 40 | 1.72 | 1.55 | 1.08–3.00 | 1.88 | 1.37 | 302 / 238 |
| Append 4 KiB × 256 | 1.59 | 1.41 | 1.03–3.07 | 2.40 | 1.18 | 218 / 196 |
| Append 1 KiB × 256 | 1.83 | 1.80 | 0.58–2.88 | 2.26 | 1.80 | 226 / 126 |
| ExNext 40, first pass | – | 2.21 | 1.49–3.20 | 2.46 | 2.08 | 82 / 35 |
| ExNext 400 × 10 | 1.52 | 1.68 | 1.12–2.00 | 1.85 | 1.45 | 35 / 25 |
| ExNext 1,000, first pass | 2.07 | 2.40 | 1.70–2.87 | 2.51 | 2.32 | 60 / 27 |
| ExNext 1,000 × 10 | 1.56 | 1.67 | 1.15–1.91 | 1.79 | 1.57 | 37 / 24 |

The medians lie close to the v0.3.0 values in most phases and differ in the
direction of the spread in the others (small create 2.00 against 1.78, small
read 1.38 against 1.26, ExNext first pass 2.40 against 2.07); no difference was
corrected. The PFS3 times of the probe parts lie within a factor of two of the
`rel` medians, with no trend. The BFS times of the probe parts are inflated by
the probe and are not used. Two numbers help to read the append rows: BFS needs
226 µs per write for 1 KiB and 218 µs for 4 KiB, PFS3 needs 126 and 196. BFS
pays the same per write whatever the size, PFS3 does not.

## How the minimum is defined

"Needed" means what the operation requires with the current on-disk format and
without a change to its semantics. It is derived from the code read for this
step (`handler.c`, `namespace.c`, `file.c`, `alloc.c`) and from the plans in
`docs/plans`. It is not a prediction of a speedup. Sampled scopes are inclusive
and nested; each one is shown beside the packet scope and none is added to
another. Absolute microseconds differ between the parts by up to 40 % (probe
configuration and host speed); shares are compared inside one part only. No
scope covers a device request, so the weight of device reads and writes is not
measured. PFS3 has no counters here, so the minimum comes from BFS semantics
and the comparison with PFS3 rests on the times.

Settled by the data: the guest calls `Flush(handle)` after every created file
and every append (`tools/fs-compare-bench.c:520`, `697`, `746`), and no
`ACTION_FLUSH` reached the handler in any non-durable phase (the packets of the
create phase are 40 opens, 40 writes and 40 ends), so that call does not
commit per file.

## Small create, 40 files

Per file, identical in all three modes (ranges are zero):

| Count | Measured | Needed |
| --- | ---: | ---: |
| Packets (open, write, end) | 3 | 3 |
| Inode reads (all tree searches) | 4 | ≤ 1 |
| Inode-tree writes | 2 | 1 |
| Directory searches (path component, name) | 2 | 2 |
| Allocations, extent maps, data writes | 1, 1, 1 | 1, 1, 1 |
| Node writes inside the phase | 0 | 0 |

The commit of the phase costs 4 node writes, 3 `CMD_UPDATE` and 5 device
writes once per 40 files. The four reads are `CheckProtection` and
`bfs_file_open` in the open packet (`handler.c:2867`, `2870`), the parent
directory in the create (`namespace.c:225`) and the refresh in the first write.
The inode is created in the same packet: `namespace.c:240` writes it empty to
the tree and the write publishes it again.

Sampled, per file (`splitd`, stride 1 for the sidecar scopes): packet 640 µs,
open 371, write 263, `CORE_CREATE` 203, inode reads 92 (23 µs each), inode
writes 84 (42 µs each), `FREESPACE_ALLOC` 60.

1. **Inode reads, 4 against at most 1.** 160 reads in the phase, 92 µs per
   file, 14 % of the packet. If the three extra reads became pending-slot hits
   (7–9 µs in the append phases) the saving would be about 42–66 µs per file,
   if they vanished 69–87 µs (23–29 µs per read, depending on the scope).
2. **Inode writes, 2 against 1.** 80 writes in the phase, 84 µs per file, 13 %
   of the packet. A created inode that enters the pending table (a first
   publication that the table does not see today) would be written to the tree
   once, and its three re-reads would hit the table, which merges levers 1 and
   2.
3. **No third lever has count evidence.** The remaining counts are at the
   minimum; the allocation is the largest other sampled item (60 µs, 9 %).
   Whatever else the packet spends is in code without a scope.

Earlier work: the inode write-back table is retained
([pilot](bfs-inode-write-back-pilot-2026-10-10.md)) and the write protection
check lost one read per Write packet
([pilot](bfs-write-guard-pilot-2026-10-09.md)). Both left the create path alone,
so levers 1 and 2 extend retained work and repeat nothing rejected. The
October counts agree: inode writes for 40 creates were 80 after the stamp
coalescing ([report](bfs-inode-stamp-performance-2026-10-01.md)) and are 80
today.

## Small read, 40 files

Per file: 4 packets (open, two reads, end), 6 inode reads, 2 directory
searches, 1 device read (cache miss), no allocation, no node write, no commit.
Needed: the same packets, 1 inode read (the open validates the handle), 2
directory searches, 1 device read. The six reads are the protection check and
the open in the open packet and the protection check plus the refresh in each
of the two reads (`handler.c:2867`, `2870`, `2911`; `file.c:806`). The second
read is the guest's 1-byte read at the end of the file.

Sampled, per file (`deep`): packet 388 µs, `PACKET_READ` 248 (two per file),
open 132, inode reads 136 (23 µs each, 35 %).

1. **Inode reads, 6 against 1.** 240 reads, 136 µs per file; the five extra
   cost 113 µs per file, 29 % of the packet. This is the largest identified
   item and the only one with a count above the minimum.
2. **The end-of-file read** is 40 of the 160 packets and carries two of the
   six reads. It is the case of lever 1 where the handle already knows the
   size; the packet itself cannot be saved because the guest sends it.
3. **No third lever.** The device read is at the minimum; the part of the read
   packets outside the inode reads (157 µs per file) holds the cache miss, the
   transfer and the copy, which have no scope.

The gap on this host is 36 µs per file (438 against 402 µs). The five surplus
reads are sampled at more than that, with the caveat that probe and host times
are on different scales.

Earlier work: same as for creation. Nothing rejected concerns the read path.

## Small delete, 40 files

Per file: 1 packet, 2 inode reads, 5 directory searches (200 in the phase), 0
node writes and 0 allocations inside the phase (the block goes to the
pending-free list), 1 block queued. The commit of
the phase has 4 node writes, 3 `CMD_UPDATE` and returns the 40 blocks.
Needed: 1 packet, 1 inode read, 2 directory searches. The handler checks
protection (`handler.c:3052`) and the core reads the inode again; derived from
the code, the name is looked up in the handler (`3047`), in the delete and
twice in the removal, which with the path component gives the five searches.

Sampled, per file (`splitd`): packet 309 µs, `CORE_DELETE` 198, inode reads 49
(24 µs each, 16 %), directory binary search 27 (240 calls, 9 %).

1. **The second inode read**, 24 µs per file, 8 % of the packet.
2. **Repeated name lookups**, 5 searches against 2 and 6 binary searches per
   file, 27 µs per file, 9 % of the packet. Most are answered by the leaf hint
   without a node view (`BTREE_LEAF_HINT_HITS` 161 of 273 searches).
3. **The mutation itself is not decomposed.** `CORE_DELETE` is 64 % of the
   packet, and its sampled sub-scopes (one inode read, 24 µs, and the binary
   searches, at most 27 µs) cover at most a quarter of it; 111 µs of the packet
   lie outside the core. The counts show no excess in the mutation (no node
   write, no allocation in the phase), so the time is probably in the B-tree
   deletes, the in-place leaf edit and the pending-free queue, none of which
   has a scope. A scope around these is the next step for this phase.

Earlier work: the reserve and reclaim work of 29 September to 1 October
touched the commit side of deletion, which these levers do not. Of it, the
mixed reserve in every post-publication pass is rejected
([report](bfs-mixed-reserve-performance-2026-09-30.md)). Nothing in the reports
concerns the inode reads or name lookups of the delete packet.

## Append 4 KiB × 256

Per write: 1 packet, 1 inode read (a table hit; the phase has 5 B-tree search
calls altogether), 1 allocation, 1 extent mapping, 1 data write. Inode-tree writes:
2 per phase. Node writes inside the phase: 0 in `splitd`. The commit of the
phase has 4 node writes and 3 `CMD_UPDATE`. October's count for the same
phase was 515 reads and 257 inode writes
([profile](bfs-write-path-profile-2026-10-09.md)); the write protection check
and the write-back table account for the difference.

Needed: 1 data write per block; allocation in runs (the multi-block path of
`file.c` is not used because a single write is one block); inode state held by
the handle.

Sampled, per write (`splitd`): packet 203 µs, `CORE_FILE_WRITE` 194,
`FREESPACE_ALLOC` 50 (of which the goal search 43, 26 % of `CORE_FILE_WRITE`),
extent mapping 12 (6 %), inode read 7. These three sibling scopes cover 36 % of
`CORE_FILE_WRITE`.

1. **One allocation per block, 256 calls at 50 µs.** If blocks were taken in
   runs of 16 the calls would drop to 16. This is the largest scoped item.
2. **One extent mapping per write, 256 calls at 12 µs.** After a contiguous
   allocation the mapping only lengthens the inline extent; it would follow
   the run in lever 1.
3. **The data path, 64 % of `CORE_FILE_WRITE`, has no scope.** A new block is
   zero-filled in full and then overwritten in full by the 4 KiB copy
   (`file.c:600`, `619`), and the device write follows. 256 zero-fills of 4,096
   bytes are redundant for a full-block write. Whether they matter is not
   measured; the counters cannot separate them from the device write.

Earlier work: lever 1 aims at the cost that the floor-resident and the
goal-root pilots tried to make cheaper
([floor-resident](bfs-floor-resident-pilot-2026-10-09.md),
[goal-root](bfs-goal-root-pilot-2026-10-09.md)); both are rejected. They
shortened each call, this lever removes calls. The batched aligned append is
retained but applies only to writes of at least two blocks
([report](bfs-batched-append-performance-2026-09-29.md)). The metadata-stock,
withdrawal and single-extent variants concern the metadata reserve and not the
data allocation. Zero-fill is not covered by any report.

## Append 1 KiB × 256

Per write: 1 packet, 1 inode read (table hit), 0.25 allocations and extent
mappings (64 in the phase), 1 data write. Per phase: 256 device writes, 64
device reads, 199 cache reads of which 64 are misses. Needed: 64 block writes
and no read, because the block was written a moment before. Per block, the
first partial write zero-fills and writes the block, the second reads it back
(the miss, which admits it), and the third and fourth hit the cache; every
write rewrites the whole block.

Sampled, per write (`splitd`): packet 169 µs, `CORE_FILE_WRITE` 157,
`FREESPACE_ALLOC` 14, inode read 6. About 137 µs per write are not scoped.

1. **Device writes, 256 against 64.** Coalescing the four writes of a block
   removes 192 writes. The October plan says dirty coalescing needs a
   separate reviewed design (`docs/plans/bfs-metadata-listing-performance-v1.md`
   lines 107–109 and 225); it is not rejected, no design exists.
2. **Device reads, 64 against 0.** Admitting the block at the first write
   removes them. The October 8 report names this as a bounded experiment of
   lower priority and rejects only an extra general tail cache
   ([report](bfs-metadata-listing-performance-2026-10-08.md)). The counts
   (192 cache reads, 128 hits, 64 misses) are the same as then.
3. **Allocation per block, 64 calls at 52 µs**, the 4 KiB lever at a quarter
   of the weight (14 µs per write).

By count, lever 1 removes 192 requests per phase, lever 2 64 reads and lever
3 48 allocations. Their relative weight is unknown because no scope covers a
device request. The host times fit the picture: BFS pays the same per write for
1 KiB and 4 KiB, PFS3 does not.

## ExNext

Per entry, `deep`:

| Pass | Packets | Inode reads | Device reads | Non-resident views (dir + inode) | Packet µs per call | Inode read µs per call |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 40, first | 1.10 | 1.03 | 0.075 | 2 + 3 per 40 | 73 | 16 |
| 400, first | 1.01 | 1.00 | 0.053 | 9 + 12 per 400 | 57 | 19 |
| 1,000, first | 1.00 | 1.00 | 0.051 | 20 + 31 per 1,000 | 57 | 39 |
| 400 × 10 | 1.01 | 1.00 | 0 | 0 | 30 | 20 |
| 1,000 × 10 | 1.00 | 1.00 | 0 | 0 | 30 | 17 |

Needed: one packet and one inode record per entry (the format holds no copy of
the listing fields in the directory entry; that was declined in October) and
each node of the listing once. The measured counts are at that minimum. Every
non-resident view is one device read (51 for 1,000 entries), so the first pass
reads each node about once.

1. **The inode read per entry** is 57–68 % of the packet in the warm passes
   (17–20 µs) and in the 1,000-entry first pass (39 µs); in the smaller first
   passes it is 22–33 %, where node validation weighs more. In the warm passes
   it is a sorted tree search each time (the leaf hint answers 2,072 of 10,011
   searches). The one record per entry is needed, the search for it in every
   pass is not.
2. **Node views on the first touch**, 20 µs per entry (35 % of the 57 µs
   packet) in the 1,000-entry pass: directory views 11, inode views 9, with
   structure validation at 224 µs per leaf in the 400-entry pass. The nodes
   are at the minimum, the cost per node is CRC, structure check and device
   read, which the scopes do not separate.
3. **The rest of the packet** (warm 13 µs, cold 18 µs: batch handling, `FillFib`)
   has no scope and no counter. It would be the next scope to add.

Earlier work: the lever 1 mechanism is the ExAll result cache owned by the
lock, which is still open (bound 0.437 for ExAll, nothing in `src/`; see
[report](bfs-exall-result-cache-bound-2026-10-22.md)); it has not been measured
for ExNext. The read-ahead and the inode batch of ExNext are retained
([read-ahead](bfs-exnext-read-ahead-pilot-2026-10-10.md),
[batch](bfs-append-split-exnext-pilot-2026-10-10.md)). For lever 2 the
validation rework and the node-cache floor with batched inode reads are
retained
([validation](bfs-directory-validation-pilot-2026-10-10.md),
[floor](bfs-listing-cache-batch-pilot-2026-10-10.md)), the sparse key CRC is
provisionally retained
([report](bfs-sparse-key-crc-performance-2026-10-09.md)), and the scan-leaf
demotion and admission variants are rejected
([demotion](bfs-scan-cache-performance-2026-10-09.md),
[admission](bfs-scan-admission-performance-2026-10-09.md)). The append split
that would have halved the leaf count of large directories was reverted at
1.101 against a bound of 1.10 (batch pilot).

## Which levers repeat rejected work

| Lever | Closest earlier work | Status | Relation |
| --- | --- | --- | --- |
| Create: inode born in the pending table | Inode write-back, write protection check | retained | extends them |
| Read, delete: one inode read per operation | Write protection check | retained | extends it |
| Delete: fewer name lookups | none found in `docs` | | new |
| Append: allocation in runs | Floor-resident, goal-root | rejected | same target, different mechanism (fewer calls, not cheaper calls) |
| Append: allocation in runs | Batched aligned append | retained | the same idea for writes of one block |
| 1 KiB: dirty tail coalescing | Plan of 8 October | not rejected | needs a design |
| 1 KiB: first-write admission | Report of 8 October | not rejected | named there as a bounded experiment |
| 4 KiB: zero-fill of full blocks | none found in `docs` | | new |
| ExNext: inode read per pass | ExAll result cache | open | same mechanism |
| ExNext: first-touch cost | Sparse CRC (provisionally), validation rework | retained | the remaining share is not decomposed |

## Open points

- **The probe handlers do not build on today's NDK.** `make
  amiga-perf-probe-handler` fails with `-Werror=pointer-sign` at
  `src/amiga/perf_probe.c:142` (`TIMERNAME` against `CONST_STRPTR`). The series
  built them with `-Wno-pointer-sign` on the make command line and no source
  change. The fix belongs in a separate, small change.
- **The guest is not October's.** `fs-compare-bench` (`87acabf9…`) is built
  from today's source, which has the split modes of #87; the pinned October
  guest is `eb641e32…`. Nothing is pooled with October.
- **Times are weak evidence.** The host is a shared VM, FS-UAE differs from
  Cachy (3.1.66, `JIT=0`), the host speed varied threefold, and the order of
  the file systems changes the ratio by up to a factor of three. A Cachy series
  would give the times that the v0.3.0 report can be compared with. The counts
  need no repetition.
- **Scopes missing for the next step:** a device request (read and write), the
  B-tree delete and the pending-free queue, the zero-fill and copy of a data
  block, and `ExNextEntry` with `FillFib`. They are the unscoped shares named
  above (64 % of the 4 KiB append write, about two thirds of the delete
  packet, 13–18 µs of the ExNext packet, the 1 KiB device requests).
- **The packet class `other` is not split.** It holds locks, examine, the
  parent lookup and the ExNext packets. The report reads ExNext from the call
  sequence of the guest, which is derived.
- **PFS3 has no counters.** The needed minima come from BFS semantics. What
  PFS3 does per operation is not measured.
- **Delayed commits move between phases** in the non-durable parts: three
  starts were rejected for a commit inside the read phase. The counts of
  `splitd` and of the phases that do not depend on a commit (create, read,
  lookup, ExNext) are stable; the in-phase commit fields of `deep` and
  `split` are not and are flagged in `tables.md`.
- **The design decisions are not made here.** Which lever to build first, and
  whether coalescing, admission or a pending-table create is acceptable, stay
  with the main session.
