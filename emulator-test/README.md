# BFS Emulator Integration Test

Tests the BFS handler inside an AmigaOS-compatible environment using FS-UAE and a minimal AROS
m68k runtime.

## Prerequisites

- `fs-uae` (macOS: `brew install fs-uae`)
- `m68k-amigaos-gcc` (macOS: `brew install metaneutrons/tap/amiga-gcc`)
- Internet access for the first checksum-verified AROS ROM download

## Usage

```bash
# Build and run the full integration suite
make emulator-test

# Download and verify the AROS ROMs without running tests
make emulator-setup
```

`make emulator-test-ci` is an alias for the same headless, self-verifying test path used in CI.
Generated ROMs, disk images, configuration, and the minimal system directory live under `build/`
and are ignored by Git.

## What It Tests

The on-Amiga `bfs-test` binary exercises file and directory operations, metadata, hard and soft
links, remount durability, large and sparse files, disk-full behavior, snapshots, fragmentation,
rename and delete edge cases, and repeated rewrite patterns. The host runner accepts the run only
when the structured summary is complete, at least one test ran, every test passed, and zero tests
failed.

## CI Assets

The integration job downloads two freely redistributable AROS ROM images from an immutable
upstream commit and verifies pinned SHA-256 digests. It creates a minimal system drive from the
freshly built BFS handler and test binary. No Kickstart, Workbench, downloaded tool, ROM, or disk
image is stored in this repository.

The flow is:

1. Download and verify the AROS ROM and extended ROM.
2. Create and format a blank 32MB BFS HDF image.
3. Create a minimal system drive containing `bfshandler` and `bfs-test`.
4. Boot AROS and mount the HDF through the freshly built handler.
5. Run the complete on-Amiga integrity suite.
6. Require a valid structured summary with zero failures.

## Linux-written images

`emulator-test/linux-exchange.sh NORMAL INTERRUPTED` takes the two images that the Linux FUSE
qualification writes (`tests/fuse/test_fuse_mount.py --writable-image-output ...
--interrupted-image-output ...`) and boots each one with the freshly built handler:

- `linuxread_56` checks on the normal image what Linux left there (listings, contents, a hard
  link, a soft link, comments, interleaved append records, a 107-byte name), then writes,
  extends, renames and deletes files, sets a comment, creates a directory and flushes.
- `linuxreap_57` mounts the interrupted image, which holds a file Linux unlinked while it was
  open; the writable mount reclaims it, and the test flushes.

After each boot, `emulator-test/linux-exchange.py` compares the oracle's view of the changed
image with the image as Linux left it: every expected change and nothing else, comments,
snapshots, no unreachable inode left, and a clean `bfs check`. These two tests are
`BFS_IMAGE_TEST` entries in `tools/bfs-test-cases.def`; they run only when a filter names them
exactly, never in the full suite on a fresh image. CI runs the script after the FUSE step that
writes the images; locally it needs those images from a Linux host with FUSE.

## Images exchanged with AROS

`make aros-exchange AROS_ISO=... LINUX_NORMAL=... LINUX_INTERRUPTED=...` runs
`aros-exchange.sh` on the same two images with the native AROS x86_64 handler:

- AROS reads and changes the normal image and recovers the interrupted one, with the same
  tests and host checks as above.
- The m68k handler reads the image that AROS changed (`exchanged_58`), and AROS reads one
  that the m68k handler changed. The reader must leave namespace, comments and snapshots
  as they were. `BFS_READER_HANDLER` selects the m68k reader, for example the handler of
  v0.2.0, the first release of format v3.
- `build/aros-exchange/aros-changed.bfs` goes back to Linux with
  `tests/fuse/test_fuse_mount.py --amiga-image`.

## Device faults and power cuts on AROS

`make aros-fault-test AROS_ISO=...` runs `aros-faults.py`. QEMU injects the faults, a guest test
states what a program must see, and the host checks the disk afterwards.

| Case | Expected result |
| --- | --- |
| `read_error` | `Read` reports the unreadable block; other files and new changes are unaffected |
| `write_error` | Every flush fails; the disk is byte-identical and mounts again |
| `flush_error` | Every flush fails once the disk refuses one; the next mount finds a valid state |
| `mount_flush_error` | The volume is not accessible; the disk is byte-identical |
| `first_superblock`, `second_superblock` | The volume mounts from the other superblock |
| `both_superblocks` | The volume is not accessible; the disk is byte-identical |
| `power_cut` | Every disk that a power loss may leave holds a valid committed state |

For `power_cut`, QEMU records each write and cache flush of a workload mounted with
`COMMIT=SYNC`. Writes between two flushes may reach the disk in any order or not at all, so the
host builds three disks per interval (some first writes, only the last one, a random choice). The
oracle and `bfs check` examine each disk; one disk of each outcome is booted.

The disk is on the IDE controller (`ata.device`). After a failed request `ahci.device` also fails
some requests for intact sectors, which a program that reads the device without BFS shows as
well. `--controller ahci` selects it; the superblock and power-cut cases inject no error and pass
on both. The host's page cache takes the place of the disk's cache: this qualifies the order of
writes and flushes that BFS and the driver issue, not a physical disk.

## The FS-UAE configuration

`fsuae-config.sh` is the one place that defines the emulated machine: an A1200 with a 68040 and
8 MiB of fast memory, full-speed floppies, no audio, a boot folder `System`, and the BFS volume as
an image with the handler under test loaded from a file. `ci-test.sh` (CI and local), the trace
scenarios and the real-use capture all source it and set only what differs: the ROM, the images,
the window. The AROS configuration that `ci-test.sh` generates is byte-identical to the one it
generated before the generator moved. The benchmark scripts (`bench-config.sh`, `run-bench.sh`)
still write their own configurations for the PFS3 comparison, which this does not cover.

For a release smoke test, set `BFS_GUEST_CLI` to the unpacked Amiga `bfs`
alongside `BFS_HANDLER` and `BFS_TEST_BINARY`. Use a fresh volume named
`BFSTest`. Before the test suite starts, the guest runs `bfs info DH1:` and
`bfs check DH1:`. The runner checks the volume label and the `CLEAN` result.
The run directory records SHA-256 digests of the guest binaries and ROM in
`executed.sha256`. The release workflow also records the scope of each
binary's test in `qualification.tsv`.

## Trace scenarios

`make trace-scenarios` runs eight scripted listings in FS-UAE against the handler built with
`BFS_TRACE` and checks what the handler traced against hand-derived expectations
(`trace-expectations.json`). It is a step of the CI job `integration-test`, on the AROS ROM and
twice from scratch, so the gate also checks that the image and every trace come out the same.
`docs/exall-trace.md` describes the trace, the classes and the scenarios.

```bash
make trace-scenarios                                        # AROS, one run
make trace-scenarios TRACE_SCENARIO_ARGS="--repeat 2"       # twice, compare the hashes
BFS_KICKSTART_ROM=/path/to/A1200.47.102.rom \
  make trace-scenarios TRACE_SCENARIO_ARGS="--lane kickstart"
python3 tools/exall_trace.py compare \
  build/trace-scenarios/aros/results/run1 build/trace-scenarios/kickstart/results/run1 \
  --labels aros kickstart                                   # classes must agree, packets may not
```

The image comes from `tools/bfs-trace-image.c`, which fills a new image through the core API with no
clock and a fixed order; two builds give the same SHA-256. The scenarios are `BFS_TRACE_TEST` entries
of `tools/bfs-test-cases.def`: they exist only in the guest built with `BFS_TRACE_SCENARIOS`, run only
when a filter names them (or says `traces`) and need the trace handler, so the full suite never runs
them. Results are in `build/trace-scenarios/<lane>/results/runN/`.

## Licensed files

No ROM, Workbench file or disk image is in this repository, and none is in a CI secret (a secret
may hold 48 KB, a Kickstart is 512 KiB). Licensed binaries the tests may use live in a **private
bucket** (S3-compatible, Cloudflare R2). The repository holds only a **hash** of each
file, in `tools/amiga-assets.pins`; `tools/fetch-amiga-assets.sh` downloads a file and deletes it
unless its SHA-256 is the pinned one.

The access data comes from the environment and is never printed:

| Variable | Meaning |
| --- | --- |
| `BFS_ASSETS_S3_ENDPOINT` | https URL of the endpoint, for R2 `https://<account id>.r2.cloudflarestorage.com` |
| `BFS_ASSETS_S3_BUCKET` | the bucket name |
| `BFS_ASSETS_S3_ACCESS_KEY_ID` | a key that may only read this bucket |
| `BFS_ASSETS_S3_SECRET_ACCESS_KEY` | its secret |
| `BFS_ASSETS_S3_REGION` | optional; the first label of the endpoint host by default. R2 signs with the region `auto`, so set it there: the first label of an R2 endpoint is the account id |

The same variables serve a local run: with them set, `tools/fetch-amiga-assets.sh
build/amiga-assets` fetches what is pinned and a clean checkout can run the Kickstart lane.
`BFS_AMIGA_ASSETS_DIR` (default `emulator-test/.assets`) stays the fallback for local copies.

**Object keys.** The key carries the SHA-256, so a key names exactly one file:

| File | Object key |
| --- | --- |
| `emulator-test/.assets/A1200.47.102.rom` | `kickstart/a1200-47.102-68f9d3a36c2866d054f41c29b600618642a4807dfb6bca7354d4879a36c9aa7c.rom` |
| `Workbench3.2.adf` (`ADF/` of the AmigaOS 3.2 CD) | `workbench/Workbench3.2-e44651f4805bc6e6f227048ba8cc55f152d96895316477f892a3603764d6e3e5.adf` |
| `Install3.2.adf` (`ADF/` of the same CD) | `workbench/Install3.2-db9ee2f510fcd6108e41c976117f7538a7900ebdee535e4dfc4cb05e5413f40e.adf` |

Another disk goes to `workbench/NAME-<sha256 of the file>.adf`, with its line added to `tools/amiga-assets.pins`.

**CI.** The job `kickstart-lane` (optional) runs the trace scenarios twice on the Kickstart and
compares the classes and the packets with the AROS run. It runs on pushes to `main` and by hand, in the
GitHub environment `amiga-assets`:

1. Settings, Environments: create `amiga-assets`; limit *Deployment branches and tags* to `main`.
2. Environment secrets: `BFS_ASSETS_S3_ACCESS_KEY_ID`, `BFS_ASSETS_S3_SECRET_ACCESS_KEY`.
3. Environment variables: `BFS_ASSETS_S3_ENDPOINT`, `BFS_ASSETS_S3_BUCKET`, optionally
   `BFS_ASSETS_S3_REGION` (each may be a secret instead).

The ROM is downloaded to `$RUNNER_TEMP`, outside every path a step uploads, and deleted at the end of
the job. `tools/check-no-licensed-files.sh` runs on every uploaded path and fails on a file with a
pinned hash, a Kickstart image header or the size of a floppy image. Pull requests skip the
job (the environment would refuse them), and the aggregate gate (`tools/check-ci-results.sh`) accepts that;
a failed or cancelled lane still fails the gate.

**Without the variables on `main`** the job says so (a notice and a line in its summary) and
succeeds, because a missing bucket must not break a build that the AROS lane has already qualified.
That would let the lane decay unnoticed, so once it has run green once, set the repository variable
`BFS_ASSETS_REQUIRED` to `true`: from then on a missing configuration on `main` fails the job.

The real-use capture of the plan's hit-rate measurement (`make exall-capture`) is local only and needs
the Workbench disks and `xdftool`; see `docs/exall-trace.md`. The two disks come from
`BFS_WORKBENCH_ISO` or `BFS_WORKBENCH_ADF_DIR` if one is set, else from the bucket (into
`build/capture/assets`, where the script deletes a disk that does not have its pinned hash). The CI
job never fetches them: it names the ROM only.

## Kickstart Runs

The required CI gate uses only the AROS ROM; the optional lane above runs the trace scenarios on a
Kickstart. `BFS_KICKSTART_ROM=/path/to/rom` also makes `ci-test.sh` boot that ROM with the same
generator; a boot folder with only `bfs-test` and the handler is enough on Kickstart 3.2, as the
trace scenarios show. The same suites also run locally on a lawfully obtained
Kickstart ROM with Workbench commands from the asset directory below. The
integration suite uses `ci-local.sh`; the compatibility, reset and baseline
refusal checks take `--kickstart` and `--workbench`:

```bash
xvfb-run -a ./emulator-test/ci-local.sh 1800
python3 emulator-test/compatibility-test.py \
    --kickstart emulator-test/.assets/A1200.47.102.rom --workbench emulator-test/.assets
python3 emulator-test/reset-test.py \
    --kickstart emulator-test/.assets/A1200.47.102.rom --workbench emulator-test/.assets
```

`ci-local.sh` stops the emulator once `bfs-test` publishes its completion
record next to the result log, or when the timeout expires. A run that ends
without that record reports the timeout.

Under Kickstart the reset test also requires the machine to boot again after
the reset; the AROS ROM halts at that point, also without BFS.

## Native AROS x86_64

Set [the compiler and SDK](../README.md#native-aros-x86_64) and run
`make aros-ci-test AROS_ISO=/path/to/AROS-nightly-smp.iso`. Use a matching
upstream GRUB BIOS ISO with a `pc` or `pc-smp` boot entry.

1. The host command formats a temporary 32 MiB BFS disk.
2. The runner adds `L:bfshandler`, `DEVS:DOSDrivers/BFS0`, `C:bfs-test`
   and a startup script to a temporary CD. It enables serial debugging
   and rebuilds the BIOS El Torito entry with xorriso.
3. QEMU boots a q35 machine with the BFS disk on the first AHCI port.
4. The runner checks the guest log, test inventory and completion marker.
   It accepts both plain serial records and SMP debug prefixes.

The tests use `dos64.library` for operations beyond 4 GiB, including
pointer-based seek and resize calls and the 64-bit fields of the standard
`FileInfoBlock`. The runner prints the evidence directory at startup.

## External Benchmark Assets

The optional BFS/PFS3 comparison uses third-party or licensed Amiga files that must not be
committed. By default, local copies are read from:

```text
emulator-test/.assets/A1200.47.102.rom
emulator-test/.assets/C/
emulator-test/.assets/L/
emulator-test/.assets/Libs/
emulator-test/.cache/pfs3aio
```

The locations can be overridden with `BFS_AMIGA_ASSETS_DIR`, `BFS_ROM_FILE`, and
`BFS_PFS3_HANDLER`.

```bash
make amiga tools amiga-fs-compare-bench
export BFS_BENCH_RUN_DIR="$(pwd)/build/benchmark/run-1"
export BFS_BENCH_ORDER=bfs-first
./emulator-test/build-bench-image.sh
./emulator-test/run-bench.sh 600
```

PFS3, AmigaOS ROMs, and Workbench files must come from lawfully obtained local copies. Any
redistributable dependency added to CI must be downloaded by immutable identity and verified
before execution.

Use `pfs3-first` for `BFS_BENCH_ORDER` in a second, fresh run directory to expose order effects.
Each run keeps its HDFs, FS-UAE configuration, format output, machine information, checked
workload outputs, and completion marker below `BFS_BENCH_RUN_DIR`; the scripts refuse to overwrite an
existing result. Both HDFs have equal 255.5 MiB partitions on the same virtual device type.
The workload measures 40 × 1 KiB file creation, 400 locks, 40 checked small reads,
ten ExNext and ten ExAll listings of the 40 files (each must return every file once),
8 MiB sequential write/read with byte verification, and 40 deletes. It times each phase
using `timer.device`; write phases include `Flush` and `Close`. The run is valid only when
both volumes were mounted, both complete TSVs passed verification, and the guest wrote its
completion marker. Run `emulator-test/verify-bench-results.sh "$BFS_BENCH_RUN_DIR"` to
recheck retained outputs. The result is an emulated AmigaOS comparison, not a
native-hardware throughput claim.

Schema 2 of `FS_COMPARE_BENCH` and `FS_DURABLE_COMPARE` added the two listing
phases. Schema 3 adds, after the deletes, a file grown to 1 MiB in 4 KiB
writes, one grown to 256 KiB in 1 KiB writes, and a checked read of both in
64 KiB reads, as copy tools with small buffers and log writers produce them.
These phases come last, so the earlier ones run on the same volume state as
before. Schema 4 then times listings at three directory sizes: 40, 400 and
1000 files, each listed with ExNext and with ExAll, once as a first pass
(`..._FIRST_PASS`) and ten times in a row (`..._REPEAT10_TOTAL`). The fixture
directories are created and flushed outside every timer, before the first
listing. The verifier still accepts schema 1, 2 and 3 outputs. The deep profile
keeps its phases and neither lists nor appends.

The read phases (`SMALL_READ_40`, `SEQ_READ_8M`, `APPEND_READ_1280K`) compare
every byte read inside the timed region. That check costs the same CPU time
on both filesystems, so it pulls the BFS/PFS3 ratio of a read phase towards 1
and shows a handler change there as a smaller percentage than it is. The
second filesystem of a run starts right after the first without a settle
step, so deferred work of the first one can still run while the second one is
timed; the alternating order of `bench-series.sh` balances that only when both
orders have the same number of valid runs.

To compare several handlers, `emulator-test/bench-series.sh LABEL COUNT MODE
NAME=HANDLER...` runs COUNT fresh runs of each handler in turn, starting with
BFS in odd runs and with PFS3 in even runs, and keeps each run below
`build/benchmark/LABEL-NAME-I-ORDER`. `tools/bench-summary.py LABEL-NAME...`
counts only runs of exactly that name that `verify-bench-results.sh` accepts,
lists the rejected ones, and gives the valid runs per order. It then prints per
phase the means, their variation, the ratio of means, the per-run ratio range
and median, and how many runs exceed five times PFS3. The series reads the
handler, guest and formatter at every start; do not rebuild them while it
runs.

### Relative comparison of five filesystems

`emulator-test/fs-matrix.sh LABEL COUNT` runs the same checked compare workload
on BFS, PFS3, SFS, FFS and FAT in one FS-UAE system (A1200, 68040), one RDB HDF
with an equal 255.5 MiB partition per filesystem. Run i starts with filesystem
(i − 1) mod 5 and continues in list order, so with a COUNT that is a multiple of
five every filesystem takes every position equally often. Each filesystem keeps
its own format defaults: BFS is formatted on the host with 4 KiB blocks, PFS3,
FFS (DOS\3 from the Kickstart ROM) and FAT (fat95) with `C:Format`, SFS with
`tools/sfs-quick-format.c`, because SmartFilesystem does not answer the
`ACTION_FORMAT` that `C:Format` sends and its own `SFSformat` waits for RETURN on
an interactive console. SFS keeps its default Recycled directory unless
`BFS_SFS_NORECYCLED=1`; `BFS_MATRIX_FILESYSTEMS` selects a subset.
`tools/fetch-bench-filesystems.sh` fetches SmartFilesystem 1.279 and fat95 3.18
from Aminet, checks the archives against pinned SHA-256 digests and places the
handlers in `emulator-test/.cache`; build the guest tools with
`make amiga-fs-compare-bench amiga-sfs-quick-format`.

`tools/fs-matrix-summary.py LABEL [--ref pfs3]` prints per phase the median over
runs of each filesystem's time divided by the reference's time in the same run,
and the geometric mean of these ratios over all phases and over the phases
without ExAll. Only runs in which every filesystem passed count.

`emulator-test/aros-fs-matrix.py` does the same on native AROS x86_64 in QEMU
(KVM by default): it extends an AROS boot ISO by the BFS handler, the AROS
build of the benchmark (`make aros-fs-compare-bench`), one Mountlist per
filesystem and an S:User-Startup, gives each filesystem an empty 256 MiB raw
disk on the q35 AHCI ports and uses the ISO's own pfs3, sfs, afs (FFS) and fat
handlers with `SYS:System/Format`. The guest copies its outputs to
`BFS0:fsm-results` and powers off; the runner reads them through `bfs mount`
(FUSE) into the same layout, so the same summary applies. On a GPT hybrid ISO,
as the vanilla nightlies are, the runner rebuilds only the BIOS El Torito boot
image.

Both runners measure without a commit by default, so a filesystem that defers
its writes past `Close` looks faster than one that writes at once.
`BFS_MATRIX_MODE=durable` (FS-UAE) and `--mode durable` (AROS) run the
workload's durable mode instead, in which every timed write phase ends with an
`ACTION_FLUSH` to its volume. On AROS, `--test BFS-TEST` also runs the given
AROS build of `bfs-test` on `BFS0:` before the benchmarks and fails the run
unless its log summary shows every test passed, and `--serial` boots with
`debug=serial` and writes COM1 to `LABEL-I/serial.log`. `--no-kvm` runs QEMU
without KVM (TCG), which shows how much of a KVM result comes from the host.

Set `BFS_BENCH_MODE=durable-compare` to run the same workload with an
`ACTION_FLUSH` to the volume at the end of the create, write and delete phases,
inside the timed region. Each filesystem then pays for its own commit within
the phase that caused it; PFS3, which commits from a timer, otherwise defers
that work past the measurement or into a later phase. The outputs are
`bfs.durable.tsv` and `pfs3.durable.tsv` with the schema header
`FS_DURABLE_COMPARE 4`; validate them with
`emulator-test/verify-bench-results.sh "$BFS_BENCH_RUN_DIR" durable-compare`.

For a deterministic, emulator-free view of where the core spends its work, run
`make core-workload-profile` (requires `valgrind`). It replays the compare
phases through the core API with the handler's calls and cache settings and
prints the instruction count of each phase, once with a commit after every
close and delete (`sync`) and once with one commit per mutating phase
(`group`). `tools/core-workload-profile.sh MODE N` also lists the N most
expensive functions of each phase. The counts are x86 host instructions; they
show relative cost and regressions, not 68k cycles, because CRC and memory
copies use assembler routines on the Amiga.

To see where the handler itself spends 68k time, use the PC profiler. Build
the handler object by object with `emulator-test/pc-profile-build.sh OUT_DIR`
(it checks that the code equals `make amiga`; extra arguments such as
`-fno-inline-small-functions` give a diagnostic variant whose profile splits
inlined callers), build `make amiga-pc-profile`, then run
`BFS_PC_SYMBOLS=OUT_DIR/bfshandler.map emulator-test/pc-profile.sh RUN_DIR
OUT_DIR/bfshandler build/amiga/fs-pc-profile exnext create delete read append4k
append1k`. A CIA-B timer samples the program counter of the handler task at
up to about 10 kHz while each workload runs on BFS and PFS3; `tools/pc-profile-report.py`
prints a flat profile per function, static functions included. Treat it as a
way to find candidates, not as a gain estimate: FS-UAE delivers the interrupts
at uneven points, so single instructions and small functions are unreliable,
and a candidate needs an interleaved `bench-series.sh` comparison. The timer
is one-shot and re-armed after each interrupt, so a briefly slow emulated CPU
stretches the interval instead of queueing interrupts. Some boots with the
timer still stop responding (none without it), more often when the host is
busy; the cause is not known. The runner then ends at `BFS_PC_TIMEOUT`
(default 1800 s) and the completed workloads keep their samples.

For diagnostic phase profiling, build `make amiga-fs-profile-bench`, set
`BFS_BENCH_MODE=profile`, and use a new `BFS_BENCH_RUN_DIR` with the same builder and
runner. This measures fresh-file and same-file overwrite calls separately from
`Flush` and `Close`, then verifies an 8 MiB read. The output is
`bfs.profile.tsv` and `pfs3.profile.tsv`; validate it with
`emulator-test/verify-bench-results.sh "$BFS_BENCH_RUN_DIR" profile`. These numbers
separate AmigaDOS API phases, not internal block-I/O or crash durability.

For BFS-only internal call counts, build `make amiga-perf-probe-handler
amiga-fs-profile-bench`, set `BFS_BENCH_MODE=internal` and
`BFS_BENCH_HANDLER_FILE="$(pwd)/build/amiga/bfshandler-probe"`, and choose another
fresh run directory. The debug handler exposes private reset/read packets and counts
underlying device reads, writes, updates, free-space allocations and extent maps.
The normal `make amiga` handler is unaffected; never ship the debug handler as a
release artifact. Validate retained output with
`emulator-test/verify-bench-results.sh "$BFS_BENCH_RUN_DIR" internal`.

For paired API timings plus BFS-only I/O and timer counters, build
`make amiga-perf-probe-handler amiga-fs-profile-bench`, set
`BFS_BENCH_MODE=deep`, and use another fresh run directory. The builder selects
`build/amiga/bfshandler-probe` for BFS by default; set `BFS_BENCH_HANDLER_FILE` to
override it. Deep mode measures fresh write, same-file overwrite, and checked read on
both BFS and PFS3. It reports device and data I/O counts, metadata and transaction
counts, free-space and extent-map counts, elapsed timer ticks, and clock frequency for
BFS only. Validate retained output with
`emulator-test/verify-bench-results.sh "$BFS_BENCH_RUN_DIR" deep`.

For the six-phase BFS/PFS3 comparison with per-phase BFS probe counters, build
`make amiga-perf-probe-handler amiga-fs-compare-bench`, set
`BFS_BENCH_MODE=deep-compare`, and use another fresh run directory. The builder selects
`build/amiga/bfshandler-probe` for BFS by default; set `BFS_BENCH_HANDLER_FILE` to
override it. Both filesystems run the existing checked compare workload; BFS also
reports I/O counts and ticks after each phase. Validate retained output with
`emulator-test/verify-bench-results.sh "$BFS_BENCH_RUN_DIR" deep-compare`.
The v4 schema also attributes B-tree writes to the live free-space, directory,
inode and refcount trees (remaining writes are reported as other), counts all
B-tree CRC calls, and times every 64th CRC call. `CLOCK_PAIR_TICKS` is the
integer mean of 256 empty timer pairs calibrated at each phase reset. Sampled
CRC ticks are not a full CPU profile: extrapolate the mean sample duration to
all calls, and treat the result as an estimate. Only the disposable probe
handler contains these counters.

## Troubleshooting

- **AROS ROM missing:** run `make emulator-setup` and retry.
- **No structured result:** inspect `fs-uae.log` in the run's printed evidence directory
  under `build/emulator/run.*` for a boot or handler failure.
- **Handler not mounted:** inspect `build/emulator/ci-test.fs-uae` and its
  `hard_drive_1_file_system` value.
