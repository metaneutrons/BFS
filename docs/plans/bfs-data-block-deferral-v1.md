# BFS deferred partial data blocks, v1

Decision state: proposed on 6 December 2026 as P5 of the campaign without a
format change. Fabian accepted the wider error reach described under
*Strongest objection* on the same day, on the condition of a significant
gain; the measurement below meets it (`APPEND_1K_256K` 25 % faster). No
on-disk change. This is the separate design that
`docs/plans/bfs-metadata-listing-performance-v1.md` (partial-block
investigation, M4-A2) asks for before any dirty data block is held.

## Problem

The attribution of 4 December 2026
(`docs/qualification/bfs-attribution-2026-12-04.md`, PR #119) counts for
`APPEND_1K_256K`, 256 Write packets of 1 KiB on 4 KiB blocks: 256 device
writes and 64 device reads where 64 writes and no read are needed. Per block,
the first write zero-fills and writes the block, the second reads it back
(the cache miss that admits it), and the third and fourth hit the cache. Every
write rewrites the whole block. The phase runs at 1.85 times PFS3.

## Rule

A data block that the current handle allocated in the live transaction is
referenced by no committed superblock and no snapshot. Until the next commit
its content cannot be seen after a crash, and the transaction already decides
whether the write survives. Such a block may therefore stay in the cache as
a dirty image, as transaction-owned B-tree nodes already do
(`bfs_cache_set_deferred_node_limit`), without changing what a crash or a
failed commit can leave behind.

The handle records the block it allocated last together with the transaction
id (`bfs_file_t.deferred_blk`, `deferred_txn`). A partial write defers its
block when all of these hold:

- the backend can defer data blocks (the cache with a deferred-node limit;
  the Amiga handler enables it, FUSE and plain host BIOs do not),
- the file has no data checksums,
- the block was newly mapped by this write, or the extent lookup returns the
  recorded block and the live transaction id equals the recorded one,
- the write ends inside the block.

The write copies its bytes straight into the held image; a new block starts
as a zeroed image in the cache. Neither costs a read or a whole-block copy.
A write that completes a held block writes the image back at once. A
sequential append therefore writes each block once, at its last write.
Overwrites of committed blocks, copy-on-write blocks, files with data
checksums and full-block writes do not change.

The record checks itself: if the lookup returns the recorded block in the
recorded transaction, the block is mapped in the live state and was free in
the committed state, so the rule holds even after another handle truncated
and re-extended the file. A reload of the committed state invalidates the
handle (`recovery_generation`) and discards all dirty images.

## Lifetime of a dirty data image

- Reads by any handle see the image: single-block reads hit the slot, and a
  multi-block read that overlaps a resident slot is read slot by slot
  (`cache_read_blocks`). The next partial write's read-modify-write also hits
  it, which removes the 64 device reads.
- A write of the block through the cache, single or multi-block, supersedes
  the image (existing write-through behaviour).
- When the handle defers a different block, it first writes back the one it
  recorded, so a handle holds at most one dirty data block.
- `bfs_file_release_deferred`, called by the handler at `ACTION_END`, writes
  back the handle's block. A file written with one small packet therefore
  still costs one device write, now at the close.
- The commit writes every dirty image before the superblock
  (`bfs_bio_flush_deferred`), so data always reaches the disk before an
  extent that points to it is published.
- When dirty images reach the limit, the oldest is written early. Data and
  node images share the limit (half of the slots).
- Freeing data blocks discards their images, so a freed block is never
  written with old bytes. The three ways a block leaves the live state all
  do it: `bfs_freespace_free`, `bfs_fs_queue_pending_free` (deletion) and the
  B-tree free sink that truncation uses (`fs_defer_free`).
- Abandon, unmount after a recovery error and the reload of the committed
  state discard the images like deferred nodes.
- A data image is never marked as a node with a valid CRC, so a corrupt
  pointer to it is still caught by the node CRC check.

## Error timing

Today a device error on such a block fails the Write packet, and the block is
freed again without a mapping. With the rule, a write-back at a block end, at
a block change or at `ACTION_END` fails that packet, which is the same timing
up to one packet. The image stays dirty in every case: dropping it would let
the commit publish an extent to a block whose content never reached the
disk, which may still hold bytes of a deleted file. The next commit
therefore writes the block again. If the device still fails, the commit
fails, `recovery_error` is latched and the transaction is recovered to the
last committed state, as after a failed deferred node; the handler reports
the error on `ACTION_FLUSH` and later packets. The same happens when a commit
starts while a handle is in the middle of a block and the write fails there.

## Strongest objection

A deferred write failure is reported later than the write that caused it,
and if the device keeps failing, the commit discards the whole open
transaction instead of failing one Write packet. The October plan forbids
silently deferring a write failure.

The failure is not silent: the packet that writes the block back reports it,
and the commit reports it like a failed deferred node, which the handler
already accepts for every metadata change. The durability promise of a
successful Write does not change, because the block belongs to the open
transaction and the Write survives only if that commit succeeds. What does
change is the reach of a persistent write error on one data block: today
that Write fails and the transaction continues, with P5 the transaction
since the last commit is lost (at most about one second of changes under
the delayed commit policy, and only for a device that fails a write and
keeps failing it). Releasing the block without the bytes would keep the
transaction but could expose stale data, so this design accepts the larger
reach. If that is not acceptable, the alternative is to write back each
handle's block at the end of every packet, which keeps the read saving (the
block stays cached) but not the write saving.

## Tests

- Cache: a data image is dirty until flushed, is never marked as a valid
  node, is written back alone on request, is discarded for a freed range, and
  a failed write-back keeps it dirty.
- File: 1 KiB appends write each block once; another handle and multi-block
  reads see deferred bytes; release writes the block; a commit in the middle
  of a block writes it before the superblock; truncation and deletion discard
  it; files with checksums and overwrites of committed blocks write through.
- Faults: a failed write-back at release fails that packet and keeps the
  block held; the commit then fails and a remount shows the previous
  committed state with a clean check. The crash and write-failure sweeps of
  `tests/test_deferred_nodes.c` cover data deferral as well, because their
  workload ends files in a partial block.

## Measurement

arch-build, 16 interleaved compare runs against main. Pre-registered:
`APPEND_1K_256K` improves; no phase is more than 10 % worse; lookup and the
large transfers are not worse.

Result of series `p5b` (6 December 2026, b9479d82 against main), BFS mean:
`APPEND_1K_256K` 47.8 ms to 35.9 ms (−24.9 %, median ratio to PFS3 1.83 to
1.37), `SMALL_READ_40` −14.6 %, `SMALL_CREATE_40` +4.7 % and
`SMALL_DELETE_40` +6.4 % (both inside their run-to-run spread),
`APPEND_4K_1M` +8.6 % with PFS3 +7 % in the same runs, lookup and the large
transfers within ±2.5 %, listings within ±5 %. The rule is met.
