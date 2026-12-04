# Attribution scope

Fixed before execution, 4 December 2026. Retargeted the same evening from
Cachy to a Lima VM on the Mac (see Host); the first version is commit
`1c305770`. Nothing had been measured when the target changed.

The main session wants to close as much of the gap to PFS3 as possible without
a format change and without ExAll. The gaps are those of the
[v0.3.0 report](../../bfs-v0.3.0-performance-2026-10-12.md): appends 1.6–1.8,
small-file creation and deletion 1.7–1.8, small reads 1.26 and ExNext
1.5–2.1 times the PFS3 time, measured on Cachy. Lookups and large transfers
are at or below 1.05 and must not get worse. This step is the diagnosis: it
measures what the handler does per operation on today's `main` and changes no
production code. Counts that date from before #83, #87 and #88 are not
reused.

## Host

Cachy was unreachable from the Mac on 4 December (SSH timeout, no route). The
series runs in a new Lima VM `bfs-bench` on the same Mac instead:

- Mac: Apple M5 Max, macOS 27.2.1 (26B131), Lima 2.3.0.
- VM: Ubuntu 24.04 arm64 (kernel 6.8.0-147), `vz`, 8 CPUs, 16 GiB, 40 GiB
  disk, no host mounts; files go in as tar archives. The existing VM
  `ami-rust-local-arm64` is not touched. The Mac is kept awake with
  `caffeinate` during the series. The VM is stopped afterwards, not deleted.
- Emulator: FS-UAE 3.1.66 from the Ubuntu package, with the configuration of
  `emulator-test/run-bench.sh` (A1200, 68040, `uae_cpu_speed = max`, 2 MiB
  chip, 8 MiB fast). The emulator log shows `JIT=0`: the benchmark
  configuration does not enable the JIT, and whether the arm64 build has a
  usable one was not tested. Cachy and the Mac use FS-UAE 3.2.35.
- Tools: amitools 0.10.1 (`rdbtool`), GCC and make of the distribution; the
  formatter `build/host/bfs` is built inside the VM from the archived source,
  so it is an arm64 Linux binary whose hash is recorded, not fixed here.
- A smoke start (`deep-compare`, probe handler, bfs-first) checked the VM
  before this scope was retargeted. It took 29 s and passed the verifier. It
  is not one of the 20 starts and its values are not used.

With `uae_cpu_speed = max` the emulated 68040 runs as fast as the host allows,
so the emulated times depend on the host. The Mac VM is several times faster
than Cachy (the smoke start measured 17.9 ms for 40 small creates; the
October series on Cachy took hundreds of milliseconds), and the balance
between CPU work and emulated device time differs. Counts are exact and do not
depend on the host. Times are used only as the BFS / PFS3 ratio inside one
start and are not comparable with Cachy or with the October series.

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
no source line. The break is an open point of the report; its fix belongs in
a separate change. The probe handlers serve counts. Their times are not used.

`fs-compare-bench` is not the pinned guest `eb641e32…` of the October series.
#87 added the split modes to the same source file; the phases of `compare` and
`deep-compare` run the same code as before. The release part therefore uses
today's guest, and nothing is pooled with the October series.

PFS3 (`bc72fac…`) and the ROM (`68f9d3a3…`) are the local copies in
`emulator-test/.assets` and `.cache` of the checkout; they go into the VM only
and not into the repository or the evidence. RDB Buffers = 30 as before. The
emulator scripts, `tools/verify-split-bench.py` and the headers they read are
those of `aabb2212`.

## Emulator run

Exactly 20 fresh starts in the VM, in this order, each part with alternating
order (rounds 1 and 3 BFS first, rounds 2 and 4 PFS3 first; for part `rel`
rounds 1, 3, 5, 7 BFS first):

| Part | Mode | Handler | Guest | Starts |
| --- | --- | --- | --- | ---: |
| `rel` | `compare` | `release040` | `fs-compare-bench` | 8 |
| `deep` | `deep-compare` | `probe` | `fs-compare-bench` | 4 |
| `split` | `split-write-compare` | `write-probe` | `fs-compare-write-bench` | 4 |
| `splitd` | `split-write-durable-compare` | `write-probe` | `fs-compare-write-bench` | 4 |

`launch-lima.sh` stages the workspace and starts `run-profile.sh` detached in
the VM; the run script refuses to start an emulator while another one runs
and records the host identity and the load before every start. No retries,
exclusions or extensions; no pooling with earlier runs. If a start fails, the
series stops there and everything is reported as failed, with the raw record
kept.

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
- **Times** come from part `rel` only, and only as ratios: per phase, the
  median over the eight starts of the per-start BFS / PFS3 ratio, with its
  range and the medians of both orders. The BFS and PFS3 times of this host
  are shown as a pair, also per operation (phase time divided by the
  operations of the guest), and never compared across hosts. The report puts the ratios beside
  those of the v0.3.0 report and says where they differ; a difference is
  reported and not corrected. The PFS3 times of the probe parts serve as a
  plausibility check.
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
