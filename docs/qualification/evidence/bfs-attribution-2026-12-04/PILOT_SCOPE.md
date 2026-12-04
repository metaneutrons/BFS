# Attribution scope

Fixed before execution, 4 December 2026.

The main session wants to close as much of the gap to PFS3 as possible without
a format change and without ExAll. The gaps are those of the
[v0.3.0 report](../../bfs-v0.3.0-performance-2026-10-12.md): appends 1.6–1.8,
small-file creation and deletion 1.7–1.8, small reads 1.26 and ExNext
1.5–2.1 times the PFS3 time. Lookups and large transfers are at or below 1.05
and must not get worse. This step is the diagnosis: it measures what the
handler does per operation on today's `main` and changes no production code.
Counts that date from before #83, #87 and #88 are not reused.

## Handlers and guests

Commit `aabb2212` (`main`). Built on the Mac with m68k-amigaos-gcc 6.5.0b:

| Name | Build | SHA-256 |
| --- | --- | --- |
| `release040` | `make release`, `build/release/bfshandler.040` | `e2e274bb…`, the v0.3.0 bytes, reproduced |
| `probe` | `make amiga-perf-probe-handler` | `5b2ea46e…` |
| `write-probe` | `make amiga-write-perf-probe-handler` | `0dc9de90…` |

| Guest | Build | SHA-256 |
| --- | --- | --- |
| `fs-compare-bench` | `make amiga-fs-compare-bench` | `87acabf9…` |
| `fs-compare-write-bench` | `make amiga-write-fs-compare-bench` | `20e751e8…` |

The probe handlers do not build on today's NDK headers: `-Werror=pointer-sign`
stops at `src/amiga/perf_probe.c:142` (`TIMERNAME` against `CONST_STRPTR`).
They are built with `make AMIGA_STRICT_WARNINGS='-Wall -Wextra -Werror
-Wframe-larger-than=16384 -Wno-pointer-sign'`, which changes diagnostics and
no source line. The probe handlers serve counts. Their times are not used.

`fs-compare-bench` is not the pinned guest `eb641e32…` of the October series.
#87 added the split modes to the same source file; the phases of `compare` and
`deep-compare` run the same code as before. The release part therefore uses
today's guest, and its medians are compared with the 12 October report as a
plausibility check, not pooled with it.

PFS3 (`bc72fac…`), ROM (`68f9d3a…`), formatter (`a34639e…`, from the v0.3.0
workspace, format v3 unchanged) and RDB Buffers = 30 are those of the earlier
series. The emulator scripts, `tools/verify-split-bench.py` and the headers
they read are those of `aabb2212`.

## Emulator run

Exactly 20 fresh Cachy starts, in this order, each part with alternating
order (rounds 1 and 3 BFS first, rounds 2 and 4 PFS3 first; for part `rel`
rounds 1, 3, 5, 7 BFS first):

| Part | Mode | Handler | Guest | Starts |
| --- | --- | --- | --- | ---: |
| `rel` | `compare` | `release040` | `fs-compare-bench` | 8 |
| `deep` | `deep-compare` | `probe` | `fs-compare-bench` | 4 |
| `split` | `split-write-compare` | `write-probe` | `fs-compare-write-bench` | 4 |
| `splitd` | `split-write-durable-compare` | `write-probe` | `fs-compare-write-bench` | 4 |

The launch script stops `snapdog-runner` and Coffin for the series, refuses
to run while a CI worker is active and restores both on exit; it is
byte-identical to the one of the earlier pilots. No retries, exclusions or
extensions; no pooling with earlier runs. If a start fails, the series stops
there and everything is reported as failed, with the raw record kept.

## Reading

A part is interpreted only if all its starts pass
`emulator-test/verify-bench-results.sh` for its mode.

- **Counts** come from the BFS side of parts `deep`, `split` and `splitd`:
  the median over the starts of the part and the range. A count field whose
  starts differ by more than 5 % is named as varying. Per operation means the
  phase count divided by the operations of the guest: per file for
  `SMALL_CREATE_40`, `SMALL_READ_40` and `SMALL_DELETE_40` (40), per lookup for
  `LOOKUP_400` (400), per write for `APPEND_4K_1M` and `APPEND_1K_256K` (256),
  per entry for the ExNext phases (40, 400 and 1,000 for the first pass, ten
  times that for the repeated passes).
- **Counters:** packets in the seven classes of the probe (open, read, write,
  end, delete, flush, other), inode reads (`INODE_READ_CALLS`, and the write
  sidecar's `INODE_READ` and `INODE_WRITE`), B-tree searches and hint hits,
  node views and resident views per tree (and per level for the directory and
  inode trees), node CRC calls for read and write, node writes per tree
  (and the free tree by phase), allocations (`FREESPACE_ALLOCS`) and the
  reserve returns that stand for frees, commits (`TXN_COMMITS`, sealed
  commits, superblock publications), `CMD_UPDATE` (`BIO_UPDATES`), device reads
  and writes (`BIO_READS`, `BIO_WRITES`). The packet classes do not split the
  class `other` (locks, examine, parent and the like). Where its content
  matters, the report derives it from the call sequence of the guest and marks
  it as derived. Parts `split` and `splitd` give the work and the volume-flush
  stage of every phase separately.
- **Sampled scopes** (packet, core, inode, directory, node view, search,
  buffer, CRC, heap, free-space) are inclusive and nested. They are not added
  up and not extrapolated into a speedup. Ticks become microseconds with the
  reported `CLOCK_HZ`. The report names the largest sampled scopes per phase,
  with their sample stride.
- **Times** come from part `rel` only: per phase, the median over the eight
  starts of the BFS time and of the PFS3 time, the median of the per-start
  ratio, and the time per operation. A phase whose median ratio differs from
  the v0.3.0 report by more than 15 % is named. The PFS3 times of the probe
  parts serve as a plausibility check.
- **Too much:** for each target phase the report states the minimum that the
  semantics of the operation require, derived from the code and from the
  design documents, and sets the measured count against it. It names the
  three largest levers per phase with their counts as evidence. It does not
  design them.
- **Rejected approaches:** every lever is checked against the reports and
  plans of 28 September to 12 October (floor-resident, append split,
  single-extent, metadata-withdrawal batches, mixed reserve and the others in
  `docs/qualification` and `docs/plans`); a lever that repeats a rejected one
  is marked with the report that rejected it.

No production code, test, CI, merge, installation or issue change is part of
this step. The report is `docs/qualification/bfs-attribution-2026-12-04.md`.
