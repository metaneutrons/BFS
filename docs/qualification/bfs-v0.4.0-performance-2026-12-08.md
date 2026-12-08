# BFS v0.4.0 performance against PFS3

The 68040 release handler of v0.4.0 takes 0.897 of the time of the v0.3.0
handler in the geometric mean over all 23 workload phases, measured in one
paired series. Appends take 0.57–0.68 of their former time, small-file
creation, deletion and reading 0.68–0.79 and repeated ExNext listings 0.94;
lookups, large transfers and ExAll are unchanged within the run-to-run spread.
Against PFS3, v0.4.0 needs 0.71–1.10 times the time for lookups, large
transfers, appends and small reads, 1.2–1.3 times for small-file creation and
deletion, 1.5–2.3 times for ExNext and 2.9–6.0 times for ExAll.

## Handlers

Uninstrumented release handlers, built on the Mac with m68k-amigaos-gcc
6.5.0b and the release flags for the 68040 (`-O2 -m68040`, `make release`,
`build/release/bfshandler.040`):

- `v030`: tag `v0.3.0`, `e2e274bb…`, the handler of the
  [v0.3.0 report](bfs-v0.3.0-performance-2026-10-12.md), rebuilt to the same
  bytes.
- `v031`: `main` at `f1476fd3`, `3304ac9c…`. The pull requests that follow
  until the v0.4.0 release change only host tools, guest tools and
  documentation, so v0.4.0 ships this handler.

Between them lie the performance changes without a format change: #120,
#122–#129, #134, #138 and #140. The on-disk format is the same. The full
hashes, including the guest benchmark `fs-compare-bench` (`87acabf9…`), are
in [`source-identities.sha256`](evidence/bfs-v0.4.0-performance-2026-12-08/source-identities.sha256).

## Run

`emulator-test/bench-series.sh rel 16 compare v030=… v031=…` on macmini-m6, a
physical Mac mini that runs FS-UAE with an A1200, a 68040, Kickstart 47.102,
2 MiB chip and 8 MiB fast memory. Sixteen rounds of both handlers, BFS first
in odd rounds and PFS3 first in even rounds; BFS and PFS3 each on their own
255.5 MiB partition, Buffers = 30 for BFS. The CI runners on the host were
paused for the series and restored afterwards. All 32 starts pass
`emulator-test/verify-bench-results.sh`, none reports a FAIL line. The series
ran 22:16–22:31 CET on 8 December 2026.

This host replaces the virtual Cachy host of the v0.3.0 report. Its starts
spread far less, so the BFS / PFS3 medians of `v030` here differ from the
v0.3.0 report by up to 0.33 (ExNext 1,000, first pass: 2.40 against 2.07). Only
figures of the same series are compared below.

## Results

BFS / PFS3, median of 16 starts, and the median paired ratio `v031` / `v030`
with its range over the 16 rounds:

| Phase | v030 | v031 | v031 / v030 | range |
| --- | ---: | ---: | ---: | ---: |
| Lookup 400 | 0.86 | 0.86 | 0.998 | 0.97–1.05 |
| Sequential write 8 MiB | 0.76 | 0.71 | 0.944 | 0.91–1.02 |
| Sequential read 8 MiB | 1.01 | 1.01 | 0.999 | 0.96–1.03 |
| Append read 1,280 KiB | 1.09 | 1.09 | 1.000 | 0.96–1.05 |
| Small read 40 | 1.21 | 0.96 | 0.790 | 0.77–0.82 |
| Small create 40 | 1.81 | 1.34 | 0.742 | 0.71–0.78 |
| Small delete 40 | 1.78 | 1.22 | 0.683 | 0.62–0.73 |
| Append 4 KiB × 256 | 1.64 | 1.10 | 0.678 | 0.65–0.69 |
| Append 1 KiB × 256 | 1.92 | 1.10 | 0.566 | 0.55–0.58 |
| ExNext 400 × 10 | 1.64 | 1.54 | 0.939 | 0.91–0.97 |
| ExNext 1,000, first pass | 2.40 | 2.29 | 0.957 | 0.92–0.99 |
| ExNext 1,000 × 10 | 1.65 | 1.55 | 0.939 | 0.91–0.96 |
| ExAll 400 × 10 | 3.56 | 3.53 | 0.989 | 0.95–1.01 |
| ExAll 1,000, first pass | 6.12 | 6.04 | 0.978 | 0.95–1.02 |
| ExAll 1,000 × 10 | 3.67 | 3.63 | 0.989 | 0.96–1.01 |

Geometric mean of the paired medians over all 23 phases: 0.897. Geometric
mean of the BFS / PFS3 medians: 2.051 for `v030`, 1.843 for `v031`. The
full table, including the 40-entry listings, is in
[`summary.md`](evidence/bfs-v0.4.0-performance-2026-12-08/summary.md), which
[`summarize.py`](evidence/bfs-v0.4.0-performance-2026-12-08/summarize.py)
computes from the result files of all starts.

## Consequence

v0.4.0 needs a quarter to two fifths less time than v0.3.0 for appends and
small-file creation and deletion, a fifth less for reading small files and
about 6 % less for ExNext listings. The README's preliminary figures now show
the `v031` medians of this series. ExAll remains the largest gap to PFS3,
followed by the first ExNext pass and small-file creation and deletion.
