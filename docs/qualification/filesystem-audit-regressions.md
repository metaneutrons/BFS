# Filesystem audit regression record · 2026-12-20

Baseline `dea9dc1e` (0.4.1). Local binary candidate `12026897f471`.
Later commits add regression tests, local CLI build dependencies and this
record. The rebuilt guest CLI matched the binary in the archive byte for byte. The disk format remains v3.

## Changes and regression coverage

| Finding | Implemented contract | Main regression coverage |
| --- | --- | --- |
| A01 · publication order | Flush deferred blocks and wait for durable metadata before each superblock write. Wait again before recycling old blocks. Apply the same rule to every reclaim round. | `test_txn_sealed_persistence.c` exercises both superblock slots, bootstrap, fragmentation, snapshots, ordered writes, checksums, cache and four persistence outcomes. |
| A02 · accounting | Reconcile file name counts separately per namespace. Accept retained unnamed inodes. Reject overlapping free ranges and compare their 64-bit total with the published count. | `test_fsck.c` covers high and low link counts, unequal snapshot and live counts, retained files and contradictory free totals. |
| A03 · incomplete checks | Preserve operational failures and the first diagnostic context. Suppress leak estimates from incomplete traversals. Credit repairs only after commit. | `test_fsck.c`, `test_check_allocations.c`, host CLI diagnostics. |
| A04 · Amiga CHECK | Return counters only when a separate committed mount produced a result. Preserve the caller's buffer on failure. | Mount, I/O, clean and structural outcomes in `test_fsck.c`. Guest packet size and CLI checks in the compatibility suite. |
| A05 · device I/O | Validate the address range and transfer length for each request. Reuse a checked bounce buffer and split transfers at native-sector boundaries. | `test_amiga_dma.c` and `test_amiga_bio.c` with the production backend and simulated Exec requests. See [DMA](../amiga-dma.md). |
| A06 · FUSE names | Preserve the short escape. Use a compact spelling for long reserved prefixes and directory-local aliases for other oversized escaped names. Aliases expire on directory mutation and are local to the mount. | Linux FUSE mounts, small buffers, rename, remount, legacy binary names. See [name mapping](../platform-contract/filesystem-semantics.md). |
| A07 · CRC zero | Treat a stored zero as unchecked in v3. Warn during a check with data checksums enabled. The reader and independent oracle skip verification of that value. | `test_fsck.c` and `tests/conformance/test_conformance.py`. |
| A08 · memory | Limit the Amiga block maps and report the minimum additional heap before CHECK. Recover failed snapshot creation by reloading the committed checkpoint. | `test_fsck.c`, `test_check_allocations.c` and interrupted creation tests. Injected one failure at each of 78 allocation positions during creation and 75 during checking. |
| A09 · enumeration | Resume LIST from the next snapshot ID. Resume SHOW and FUSE at a directory key. Invalidate stale positions after mutation. | `test_snapshot.c`, `test_committed_snapshot_page_cost` and Linux mount tests. |
| A10 · scaling | Collect 32 orphan IDs per batch and restart by key. Stop a wrapped allocation scan at its original start. Compress validated directory paths in checker scratch memory. | `test_reap_multiple_batches`, allocator and reachability tests. See operation counts below. |
| A11 · CLI | Report failed output, distinguish completed mutations and identify incomplete scans. Distinguish opening and locking failures. | Host closed pipes and read-only output, including successful mutations. Amiga short-write handling. See [exit codes](../failure-semantics.md). |
| A12 · responsibilities | Separate handler startup, dispatch, packet operations, completion and shutdown. Split core writes, free-range merging and FUSE setup. Preserve the special 64-bit reply and deferred snapshot shutdown paths. | Guest file/seek, snapshot and compatibility cases, probe and trace builds, host allocation and write tests. |
| A13 · test validity | Check setup and fault delivery, inspect the durable image read-only before recovery and check the post-repair state after remount. Assert exact allocation progress and exhaustion. | `test_crash_inject.c`, `test_txn_sealed_persistence.c`, `test_alloc.c`. |
| A14 · release evidence | Run the unpacked CLI, handler and guest tests together. Record runtime input hashes and a per-binary qualification table separately from hardware status. | Local repeat packaging, archive integrity and tamper rejection, guest `info` and `check`, eight rows in `qualification.tsv`. |

## Durability results and cost

The three original audit probes replayed **44 injected sync failures**.
All images mounted read-only and passed the structural checks. With 0.4.1
the probes reached 34 failures, including seven failed mounts and two
structurally inconsistent images. The change in sample size follows from
the new barrier count.

In 24 of the 44 interrupted commits the selected generation still owned
one to six unreachable blocks. This is the documented space cost of losing
a subsequent reclaim round. The permanent matrix observes the unmodified
image first. When it sees a leak, it repairs the disposable copy, checks the
repaired count, simulates a restart and verifies the data and allocation map.

The sealed single-publication path now needs two synchronizations instead
of three. Three ordinary publications require six instead of four.
Ordered mode adds its earlier flush. Storage must honor barriers.
[Recovery semantics](../on-disk-format/commit-recovery.md) still allow
partial overwrites of unshared data written in place.

## 68k resource measurements

* With `-m68020 -O2 -fstack-usage`, the main dispatcher frame fell from
  984 to 264 bytes. The largest observed individual frame remained 5,740 bytes
  in `bfs_btree_insert`. These are per-function figures. Callee frames,
  interrupts and recursion contribute to the stack high-water mark.
* `sizeof(bfs_fs_t)` remained 74,366 bytes. On a fresh 32 MiB volume with
  4 KiB blocks the guest reported at least 82,558 additional bytes for CHECK.
  The default 256 KiB budget applies to block maps only. With 8 GiB and
  4 KiB blocks this gives eight windows without snapshots or sixteen with
  snapshots. Each window repeats metadata walks. Namespace arrays, comments,
  tree buffers and work for deleting a large snapshot file remain variable.
  The serial handler is busy during the check. See [packet contract](../amiga-packets.md).
* The 68020 handler grew from 181,068 to 182,844 bytes (+0.98%).
  This is the file size. It does not measure resident memory.

### Operation counts

For each root listing the host probe reopened a captured snapshot record,
read one directory entry per request and made a final end-of-directory
request. The counts exclude separate inode fetches. The host used a 4 KiB
memory-backed block device with no cache.

| Entries | Callbacks | Block reads |
| ---: | ---: | ---: |
| 100 | 100 | 407 |
| 1,000 | 1,000 | 4,043 |
| 10,000 | 10,000 | 40,379 |

The permanent 1,000-entry test checks strict key order, one callback per
entry and fewer than ten reads per entry after remount.

A separate instrumented host run measured 16 and 70 raw reads for writable
mounts with 100 and 1,000 directories. Both flat and deep fixtures gave
the same counts. Writable mount still scans all inodes. For chains of
those lengths, reachability verification performed 198 and 1,998 additional
parent lookups, including path compression. Flat trees needed none.
A failed contiguous request for 3,000 of 3,354 free blocks on the fragmented
fixture, after reserve refill with the search pointer at block 1,024,
visited 643 keys in seven reads. Disabling the wrap stop visited 788 keys
in eight reads. These counts describe the fixtures and do not predict
controller latency.

### Maintainability

Lizard 1.17.31, non-comment lines / cyclomatic complexity. The dispatcher
still contains the top-level packet switch. The measurements describe
individual functions and exclude the extracted helpers.

| Function | 0.4.1 | Candidate |
| --- | ---: | ---: |
| `HandlePacket` (main branch) | 1,427 / 474 | 410 / 146 |
| `EntryPoint` | 256 / 71 | 112 / 28 |
| `file_write_with_metadata_unlocked` | 163 / 60 | 45 / 18 |
| `bfs_freespace_free` | 110 / 46 | 36 / 19 |
| `bfs_fuse_mount_main` | 150 / 60 | 13 / 4 |

## Qualification

* 703 tests across 77 host executables, also run with AddressSanitizer
  and UndefinedBehaviorSanitizer. Portable core coverage was 92.4% of
  lines, 97.3% of functions and 72.7% of branches.
* 39 conformance tests, 30 qualification tests and nine fault-campaign
  cases. Linux FUSE tests used actual mounts. Additional plain and
  reserved-prefix names of 123, 124 and 255 bytes survived remount.
* AROS x86-64 and MorphOS PowerPC cross-builds passed. Neither target
  received a native runtime test.
* ShellCheck, actionlint, repository audit and 292 quality-gate tests
  passed. The local packaging run rebuilt identical tar.gz, LHA and
  source archives and rejected tampered gzip payloads.
* Ten guest compatibility scenarios passed. A private reply port and
  a following synchronous query checked for duplicate replies or late
  result writes after an undersized CHECK packet. The Linux FS-UAE
  keyboard-reset test recovered all 17,035 acknowledged records.

### Local emulator runs

FS-UAE used an A1200 profile with 2 MiB chip and 8 MiB fast memory, AROS
ROMs and a 32 MiB HDF. The default release smoke ran the unpacked .020
handler on an emulated 68040 and passed 55/55. Additional local runs set
the CPU in a disposable copy of the generated configuration. Each run
also checked the unpacked CLI's volume label and clean scan.

| Handler | Configured CPU | Result |
| --- | --- | --- |
| .020 | 68020 | 55/55 on rerun with 320 s timeout. The first 100 s limit expired during the last case. |
| .030 | 68030 | 5/5 selected tests |
| .040 | 68040 | 55/55 |
| .060 | 68060 | 5/5 selected tests |
| .080 | 68080 | Build and archive checks only |

The five selected tests were `basic_01`, `seek_10`, `snap_34`,
`snapcow_35` and `commit_47`. These additional local runs are separate
from the release workflow's default scope. No physical DMA controller,
power interruption, hardware latency or stack high-water measurements
were available. Emulator results do not qualify physical hardware.

### Reproduction

Use GNU Make and the toolchains described in the project README.
Choose an unused output path for the fault campaign. Run guest tests
serially. Linux FUSE requires a usable `/dev/fuse`.

```sh
make host-test
make conformance-test
make fault-qualification OUTPUT=build/audit-fault-run
make sanitize
make coverage
make quality-gates
make fuse-test
make compatibility-test
make reset-test  # Linux with Xvfb and xdotool
make release
BFS_HANDLER="$PWD/build/release/bfshandler.020" \
BFS_GUEST_CLI="$PWD/build/release/bfs" \
BFS_TEST_BINARY="$PWD/build/release/bfs-test" emulator-test/ci-test.sh
```

The commands exercise the committed regressions. The original audit
programs and the one-off instrumented operation counts are separate local
measurements. The release workflow tests the copy extracted from the archive.
