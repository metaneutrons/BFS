# BFS - B+tree File System for AmigaOS / AROS

![CI](https://github.com/metaneutrons/bfs/actions/workflows/ci.yml/badge.svg)
[![License: MPL-2.0](https://img.shields.io/badge/License-MPL_2.0-brightgreen.svg)](LICENSE)

> **⚠️ WARNING: Experimental software.** BFS has not yet been battle-tested.
> Always keep backups of your data and use at your own risk.

> **Release qualification** · The [source version](version.txt) uses on-disk
> format v3, unreadable by v0.1 drivers. The release gate boots the packaged
> 68020 handler, CLI and integration tests on an emulated 68040 with AROS ROMs
> and an HDF. The 68030, 68040, 68060 and 68080 variants get build and archive
> checks only. Native AROS x86_64 is outside this gate: it is tested in QEMU
> before a release, by hand, and has no release binaries yet. Physical hardware
> and AMMX are not qualified. See the [published releases](https://github.com/metaneutrons/BFS/releases).

## Motivation

[PFS3](https://github.com/tonioni/pfs3aio) is the gold standard Amiga filesystem — fast, reliable, and battle-tested for over 30 years. But its 1990s architecture has hard limits:

- **O(n) directory scans** — linear search through linked blocks
- **Anode chains** — file extent lookup is O(n) in fragment count
- **No checksums** — silent corruption goes undetected
- **~1.78 TB limit** — PFS3 refuses to format larger partitions (with 512-byte sectors)

BFS is a **clean-break successor** with a modern on-disk format. It is NOT a
fork of PFS3 — it is a complete fresh implementation from scratch with zero shared
code.

## What BFS does better

| Feature | PFS3 | BFS |
|---------|------|------|
| Directory lookup | O(n) linear scan | O(log n) B+tree |
| File extent lookup | O(n) anode chain | O(log n) B+tree |
| Metadata checksums | None | CRC32 on every block |
| Crash safety | Atomic update (new block locations) | COW + dual superblocks |
| Data consistency | None | Optional `data=ordered` core API mode |
| Snapshots | — | B+tree based (Read-only) |
| Metadata compaction | — | **Online B+tree compaction** |
| Max filename | 107 chars | 255 bytes (107 by default) |
| Address-space ceiling | ~1.78 TB (~1.62 TiB) with 512-byte sectors | <4 TiB at 1 KiB blocks; <16 TiB at 4 KiB blocks (format address limit) |
| Hard links | Yes | Yes |
| Soft links | Yes | Yes |
| File comments | Yes | Yes |
| Free space tracking | Bitmap | Self-hosting B+tree |
| Automated tests | — | Core, fault-injection, Linux FUSE and emulator suites |

The PFS3 figure is its format limit of 3,469,243,648 sectors (`MAXDISKSIZE` in
pfs3aio's `blocks.h`). The BFS figures are binary TiB limits imposed by the
on-disk block address space; 16 TiB is approximately 17.59 TB.

## Performance (preliminary)

> **Synthetic benchmark, relative figures only.** The numbers below come from a
> benchmark that runs as part of the development cycle in FS-UAE, which
> emulates an A1200 with a 68040 at maximum emulation speed (Kickstart 3.2,
> 2 MiB chip and 8 MiB fast memory); BFS and PFS3 each run on their own
> 255.5 MiB partition in the same emulator start. The figures are not absolute
> speeds and do not predict results on real hardware, other CPUs or real disks
> and controllers.

Each value is the time BFS needs for a workload divided by the time PFS3
(pfs3aio) needs for it in the same run. Below 1.00 BFS is faster, above 1.00
it is slower.

| Workload | BFS time / PFS3 time |
| --- | ---: |
| Lock 40 files, 10 passes | 0.86 |
| Sequential write, 8 MiB | 0.71 |
| Sequential read, 8 MiB | 1.01 |
| Read the appended files, 1,280 KiB | 1.09 |
| Read 40 small files | 0.96 |
| Create 40 small files | 1.34 |
| Delete 40 small files | 1.22 |
| Append 4 KiB × 256 | 1.10 |
| Append 1 KiB × 256 | 1.10 |
| ExNext, 400 entries, 10 passes | 1.54 |
| ExNext, 1,000 entries, first pass | 2.29 |
| ExNext, 1,000 entries, 10 passes | 1.55 |
| ExAll, 400 entries, 10 passes | 3.53 |
| ExAll, 1,000 entries, first pass | 6.04 |
| ExAll, 1,000 entries, 10 passes | 3.63 |

BFS is faster than PFS3 for lookups, sequential writes and small reads and
close to it for large reads and appends. Small-file creation and deletion and
above all directory listings take longer; ExAll is the largest gap.

The figures are medians of 16 emulator starts with alternating order
(BFS first, then PFS3 first), measured on 8 December 2026 on a physical
Mac mini with the 68040 release build (`-O2 -m68040`) of v0.4.0 and
Buffers = 30 for BFS. Compared with v0.3.0 in the same series, v0.4.0 needs
26–43 % less time for appends and small-file creation and deletion, 21 % less
for reading small files and 6 % less for repeated ExNext listings; lookups,
large transfers and ExAll are unchanged. Method, identities and all phases
are in the
[measurement report](docs/qualification/bfs-v0.4.0-performance-2026-12-08.md).

## Architecture

<p align="center">
  <img src="docs/images/architecture.svg" width="800"
       alt="BFS architecture: an AmigaOS/AROS handler and a Linux FUSE adapter on a portable core of four layers, from top to bottom operations, metadata trees, the B+tree engine, and storage and transactions">
</p>

The B+tree engine is shared across all metadata types, utilizing a **dynamic transaction tracking** architecture that ensures session-wide consistency and safe COW reclamation. It supports **online compaction** for metadata trees to maintain performance without downtime.

`data=ordered` and metadata compaction are core API capabilities. The current
Amiga `bfs format` does not expose arbitrary format-option flags.

The normative v3 byte layout is documented in [the on-disk format specification](docs/on-disk-format.md).
Format v3 replaced v2 and cannot read v2 volumes: copy their data with a v0.1
driver, then format the volume with `bfs format DRIVE: NAME FORCE`, which
replaces an older BFS format only with `FORCE` (see [format compatibility](docs/format-compatibility.md#replacing-an-older-format)).
v3 has been frozen since v0.2.0; a later on-disk change raises the format
version (see [format versions and releases](docs/format-compatibility.md#format-versions-and-releases)).

- **Directory tree** — (owner, kind, name hash, ordinal, part) → a name entry
  (inode, type, name), a directory's parent link or an inode's comment; long
  names and comments continue in further parts
- **Extent tree** — file_block → (disk_block, length, data CRC32); a file whose
  content is one contiguous run keeps it in its inode instead
- **Inode tree** — inode_id → metadata, flags and the optional inline extent
- **Free space tree** — block_nr → length (self-hosting)
- **Refcount tree** — block_nr → refcount (snapshot block sharing)
- **Snapshot tree** — snapshot_id → record (tree roots + cursor + name)

## Limitations

- **Data update atomicity** — snapshot-shared data uses COW; unshared live data can be overwritten in place. Ordered writes do not make those in-place updates atomic.
- **Reclamation and memory** — an interrupted snapshot deletion resumes at the next mount, after the last inode whose blocks were released in a commit. Large reclaim units reserve memory before mutation and can exceed the inline deferred-free queue, but memory exhaustion still prevents completion. Deferred frees are not a persistent journal; interrupted operations can leak space. See [failure semantics](docs/failure-semantics.md).
- **Native AROS x86_64** — tested in QEMU only. Ctrl-Alt-Del and `C:Reboot` reset a PC without warning the handler, so a change from the last second can be lost; the volume stays consistent. See the [port audit](docs/platform-contract/aros-x86_64-audit.md#limits).
- **Physical hardware qualification** — no production use on actual Amiga hardware has been established. In particular, the 68080 build has not yet been qualified on Apollo hardware and AMMX is not used.

## Building

Which compiler flags a build must set and which are policy is described in
[compiler flags](docs/compiler-flags.md).

### Host tests (macOS / Linux)

```bash
make host-test
```

The default compiler is the platform `cc`. Run the same suite with GCC by
setting `HOST_CC=gcc` where GCC is installed.

### Amiga handler (cross-compile)

Requires the [AmigaPorts m68k-amigaos-gcc toolchain](https://github.com/AmigaPorts/m68k-amigaos-gcc):

```bash
brew install metaneutrons/tap/amiga-gcc   # macOS
make amiga
```

Output: `build/amiga/bfshandler`

### Native AROS x86_64

Use an AROS x86_64 cross compiler and a matching upstream AROS SDK with
`dos64.library` and the standard `FileInfoBlock` extensions. The compiler
driver handles startup files, libraries and linking. No AROS source checkout
or package manager is required.

```sh
export AROS_CC=/path/to/aros-toolchain/bin/clang
export AROS_SDK=/path/to/AROS/Developer
make aros
make aros-check
make aros-ci-test AROS_ISO=/path/to/AROS-nightly-smp.iso
```

`AROS_CC` defaults to `x86_64-aros-gcc`. Omit `AROS_SDK` if the compiler
already uses the matching SDK. The example uses Clang configured for AROS.
The handler, `bfs` and `bfs-test` are written to `build/aros/pc-x86_64`.
`make aros-fs-compare-bench` builds the optional benchmark.

The [QEMU test](emulator-test/README.md#native-aros-x86_64) requires
`qemu-system-x86_64`, `xorriso` and a matching x86_64 AROS boot ISO with
GRUB BIOS support. It uses a temporary copy of the CD and fresh BFS disks.
These tests run locally, not in CI:

| Target | What it tests |
| --- | --- |
| `make aros-ci-test` | the `bfs-test` suite on a fresh volume |
| `make aros-platform-test` | reset, disk change, memory above 4 GiB and a partition beyond 4 GiB |
| `make aros-fault-test` | read, write and flush errors, damaged superblocks and power cuts |
| `make aros-exchange` | images exchanged with Linux and the 68k handler |

All of them need `AROS_ISO`; `aros-exchange` also needs the
[images from Linux](emulator-test/README.md#images-exchanged-with-aros) and the
68k cross compiler. The [port audit](docs/platform-contract/aros-x86_64-audit.md)
records the results and the limits of the port.

To use the handler, copy `bfshandler` to `L:` and `bfs` to `C:` and write a
Mountlist entry as [on the Amiga](#installation-on-amiga), with the AROS device
of the disk, for example `ahci.device` or `ata.device`.

### Native MorphOS PowerPC (build only)

`make morphos` cross-compiles the handler, `bfs` and the test program for
native MorphOS with `ppc-morphos-gcc` from
[morphos-cross](https://github.com/metaneutrons/morphos-cross), installed with
the MorphOS SDK:

```sh
export PATH="$HOME/.morphos-cross/current/bin:$PATH"
make morphos
```

The outputs are in `build/morphos`. They compile and link without warnings,
and nothing has run: no MorphOS runtime or hardware is available yet, so the
port is not qualified. [`docs/morphos-build.md`](docs/morphos-build.md) lists
what the build shows and what still needs a MorphOS system.

### AmigaOS administration

Release archives publish one administration binary, `bfs`:

```text
bfs format BFS: Work
bfs snapshot create Work: before-upgrade
bfs snapshot list Work:
bfs snapshot dir Work: before-upgrade
bfs snapshot inspect Work: before-upgrade FILES
bfs snapshot mount Work: before-upgrade SNAP:
bfs snapshot unmount SNAP:
bfs snapshot delete Work: before-upgrade
bfs check Work:
bfs info Work:
```

`format` replaces a mounted BFS volume, or a volume of an older BFS format,
only when `FORCE` follows the name (`bfs format Work: Work FORCE`). `info`
shows volume name, state, block size, used and free blocks and the commit
policy, and fails on a drive that holds no mounted BFS volume.

`dir` and `inspect` show the snapshot root. `mount` exposes that same immutable
root as a separate read-only DOS volume; it never follows later live-root
updates. Mounted snapshots cannot be mutated or deleted until `unmount` has
released their handler pin. See [the AmigaOS snapshot-volume contract](docs/amiga-snapshot-volumes.md).

`make release` builds separate handlers for 68020, 68030, 68040, 68060 and Apollo
68080. The unsuffixed `bfshandler` is the 68020 build; `bfshandler.080` targets
Apollo without AMMX. The command-line utilities use the same explicit libnix
runtime as the handler. A successful build is not physical hardware qualification.

Release acceptance follows the [release-readiness plan](docs/plans/release-readiness.md).

### Release assets

| Asset | Content |
| --- | --- |
| `bfs-vX.Y.Z-amiga.tar.gz`, `bfs-vX.Y.Z-amiga.lha` | AmigaOS handlers, `bfs` and `bfs-test`, with licenses and build metadata |
| `bfs-vX.Y.Z-source.tar.gz` | source of the release commit, unpacks to `bfs-vX.Y.Z-source/` |
| `*.spdx.json` | SPDX SBOMs of the two Amiga archives |
| `*.sigstore.json` | Cosign signatures of the three archives |
| `SHA256SUMS` | SHA-256 of every other asset |

The source archive is `git archive` of the release commit without
`docs/qualification/evidence`, which stays in the repository. Fixed file modes,
owners and timestamps make it reproducible: the release workflow builds it
twice, requires identical bytes and compares every file with the commit tree. Package
builds should fetch this archive and pin its SHA-256 from `SHA256SUMS`, not the
source downloads GitHub generates on request. Releases up to v0.2.1 have no
source archive. Native AROS and MorphOS binaries are not part of a release;
build them from source.

### Linux / POSIX administration

`make tools` builds the canonical host command, `build/host/bfs`. Its filesystem
operations use the same core API as the Amiga handler; only path opening and
FUSE protocol handling are platform-specific.

```bash
truncate -s 2G work.bfs
build/host/bfs format work.bfs --label Work --block-size 4096
build/host/bfs check work.bfs
build/host/bfs check work.bfs --repair
build/host/bfs snapshot create work.bfs before-upgrade
build/host/bfs snapshot list work.bfs
build/host/bfs snapshot delete work.bfs before-upgrade
build/host/bfs info work.bfs
```

`format` and every write-capable administration operation accept only regular
image files. `format` refuses an image that already holds a BFS volume unless
`--force` is given, and never replaces a volume of a newer BFS format. `check` opens the image read-only; `--repair` can reclaim only
unreachable blocks after a structurally clean scan. It does not attempt a
general corruption repair.

For a Linux mount, build the FUSE adapter as well:

```bash
make fuse
build/host/bfs mount work.bfs /mnt/bfs
build/host/bfs mount work.bfs /mnt/bfs-rw --read-write
```

The default mount is read-only. The `bfs` binary contains the FUSE adapter on
Linux builds, so mount lifecycle, image range (`--offset`, `--length`) and
snapshot selection (`--snapshot` or `--snapshot-id`) have one canonical entry
point. A writable mount is explicit and is refused for snapshots. New names longer than
107 bytes are refused unless `--long-names` is given (see "File names").

Names are case-insensitive under Linux as on the Amiga, so Linux treats a rename
that only changes case (`mv name NAME`) as a rename onto the same file and does
not pass it on; the stored spelling stays. Rename through an intermediate name
instead (`mv name tmp && mv tmp NAME`); see the
[filesystem semantics](docs/platform-contract/filesystem-semantics.md).

### Stress test binary

```bash
make amiga-stresstest
```

### Host tools

```bash
make tools
```

### Benchmark

```bash
make bench
```

## Testing

The host suites cover:

- **B+tree** — insert, split, delete, merge, scan, COW isolation, **compaction**
- **Free space** — alloc, free, coalesce, self-hosting, disk-full
- **Directory** — lookup, case-insensitive, international chars, scan
- **Extents** — single, fragmented, truncate, large files
- **File I/O** — read, write, seek, cross-block, truncate
- **Dir operations** — mkdir, rmdir, create, delete, rename
- **Filesystem** — format, mount, crash recovery, sync cycles, **ordered data**
- **Durability** — stale handles, backup SB protection, batch reclamation
- **Integration** — full workflows, persistence, multiple block sizes
- **Stress** — 2K files, disk-full recovery, random ops, deep dirs
- **Edge cases** — boundary conditions, overflow, corruption handling
- **Robustness** — concurrent-style ops, resource exhaustion
- **Hardware failure** — simulated I/O errors, partial writes
- **Crash injection** — bounded power-loss simulation across create, delete, write and sync cut points
- **Model checking** — six fixed PRNG seeds, 3,000 random operations and invariant checks after every operation
- **Real-world** — large directory workloads, fragmentation patterns
- **Hunt** — targeted regression tests
- **Snapshots** — create, delete, list, and inspect read-only snapshot metadata
- **Deferred-free queue** — headroom reserve, non-silent overflow latch, compaction mass-free, no-leak under delete-storm churn

### Emulator integration test

Full end-to-end test using FS-UAE with AROS:

```bash
make emulator-test
```

CI also boots images that the Linux FUSE qualification wrote and has the Amiga
handler read and change them; see
[Linux-written images](emulator-test/README.md#linux-written-images).

## Installation on Amiga

1. Copy `bfshandler` to `L:`:

   ```bash
   Copy bfshandler L:bfshandler
   ```

2. Add a Mountlist entry (e.g., `DEVS:DOSDrivers/BFS`) with the device and
   the partition's geometry. BFS is a file system, so the entry uses
   `FileSystem`; `Mount` passes a `Handler` no device or geometry.

   ```bash
   BFS:
       FileSystem     = L:bfshandler
       Device         = scsi.device
       Unit           = 0
       Surfaces       = 16
       BlocksPerTrack = 63
       LowCyl         = 2
       HighCyl        = 1023
       DosType        = 0x42465300
       Stacksize      = 32768
       Priority       = 5
       GlobVec        = -1
       Mount          = 1
   ```

3. Format the partition:

   ```bash
   bfs format BFS: Work
   ```

### Commit policy

The handler commits changes in the background, like PFS3: 200 ms after the
last packet, and at the latest one second after the first uncommitted change.
It also commits before replying to `ACTION_FLUSH`, before an inhibit, write
protection, `bfs check`, snapshot operations, a format or `ACTION_DIE`, and
from a keyboard reset handler before a warm reboot (after that warning, every
change is committed before its reply). A successful `Close` is
therefore durable within about one second, or immediately after a flush. A
crash or power loss in that window loses the changes since the last commit but
never leaves an inconsistent volume, because copy-on-write and the dual
superblocks remain the only publication mechanism.

`Control = "COMMIT=SYNC"` in the Mountlist entry restores a commit at every
close and every standalone metadata operation. `bfs commit DRIVE: SYNC` or
`DELAYED` switches a mounted volume until the next mount; `bfs commit DRIVE:`
shows the active mode.

### File names

BFS stores names of up to 255 bytes. An AmigaDOS `FileInfoBlock` holds only
107 of them, so Examine and ExNext would list a longer name cut short, under
which a program cannot open it. The handler therefore refuses a new name
longer than 107 bytes with `ERROR_INVALID_COMPONENT_NAME`, for files,
directories, links and rename targets. `Control = "LONGNAMES"` in the
Mountlist entry allows up to 255 bytes; ExAll reports such names in full.
Control words are separated by blanks or commas, as in
`Control = "COMMIT=SYNC LONGNAMES"`. Names that
already exist stay readable, and can be deleted or renamed to a shorter name.
The Linux mount applies the same limit (`ENAMETOOLONG`); `bfs mount
--long-names` allows 255 bytes.

### Buffers

The handler caches whole filesystem blocks. `Buffers` in the Mountlist sets
their number, but the handler keeps at least 64 of them, and for blocks
larger than 4 KiB as many as fit in 256 KiB; a larger `Buffers` value applies
as given. With 4 KiB blocks that is 256 KiB, enough for a directory of about
1,000 entries and their inodes to stay in memory. If that memory is not
available, the handler uses `Buffers` as given.

### DMA settings

File data moves between the device and the caller's buffer in transfers of
up to `MaxTransfer` bytes. BFS uses the caller's memory directly only if it
lies within the partition's `Mask`; otherwise, or if the Mountlist gives no
`Mask`, it copies through a one-block buffer of `BufMemType`. BFS checks the replacement
buffer as well. A transfer may be split into native-sector requests even
within a single filesystem block. See [DMA limits](docs/amiga-dma.md)
for mask requirements and the minimum transfer size.

## License

[Mozilla Public License 2.0](LICENSE)
