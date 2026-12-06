# BFS inode write-back within a transaction, v1

Decision state: approved by Fabian on 10 October 2026, including the
exception to the rule against holding inodes between packets. Implemented on
`feat/compact-directory-records` (uncommitted); the bound and the pilot are in
`docs/qualification/bfs-inode-write-back-bound-2026-10-10.md` and
`docs/qualification/bfs-inode-write-back-pilot-2026-10-10.md`. No on-disk
change.

## Problem

Every Write packet reads the file's inode to refresh the handle and writes it
back with the new size, extent root and date: one search and one
copy-on-write update of the inode tree per packet. The production run of
10 October (`docs/qualification/bfs-production-codegen-pilot-2026-10-10.md`)
puts appends at 2.2–2.5 times PFS3: about 280 µs per 4 KiB Write packet
against 127 µs. The write-path diagnostic of 9 October attributed roughly
40 µs per packet to the inode write and, before the write guard, twice that
to inode reads; these are sampled, inclusive probe times and only indicate the
order of magnitude.

Listing fields in directory entries (`docs/plans/bfs-listing-metadata-v1.md`)
would add a directory record update to every inode write, so they need this
change first.

## Design

The live inode tree carries a table of pending inodes (eight in v1, 64 since
the creation change below)
(`bfs_inode_pending_t` in `include/bfs_inode.h`, attached through
`tree->inode_pending`; snapshot views have none):

- `bfs_inode_publish`, used by `src/core/file.c` when a write or truncate
  publishes size, extents and date of a linked inode, writes the tree on the
  first publication of that inode in a transaction and records a clean copy
  with the transaction id. Later publications in the same transaction replace
  only the copy. The first write leaves the leaf owned by the transaction, so
  writing the copy later is an in-place update without allocation.
- Every read (`bfs_inode_read`, `_read_unlinked`, `_read_sorted`) returns the
  copy when there is one, with the usual validation.
- Every other write or delete of the inode (`bfs_inode_write`,
  `_write_unlinked`, `_delete`) writes the tree and then drops the copy. Its
  caller read the inode through the same functions, so it writes the newest
  state. If the tree operation fails without changing the tree, the copy
  stays, because it is still the newest state.
- `bfs_txn_commit` writes all copies first; a failure there sets
  `recovery_error` and the transaction is never committed. Writing a copy
  needs no deferred-free headroom: `bfs_btree_update` counts only path nodes
  of older transactions, and the copy's path was written in this one.
  `bfs_fs_check` stays read-only and checks the pending copies in place of the
  tree values (`bfs_inode_pending_peek`). The reload of the committed state
  drops them, also when it fails early. Snapshot creation commits before its
  walk; the unlinked scan runs at mount, before any publication.
- When all slots hold newer copies, a publication of another inode writes the
  tree directly, as before. (Changed by the creation change below.)

A pending inode is not a cache of disk state. It is the current state of the
open transaction, like a dirty B+tree node in the cache, and exists only until
the next commit, which the delayed-commit timer bounds.

## Strongest objection

The handoff rules say that inodes and permissions must not be cached between
packets without safeguards, and a single path that reads or writes the inode
tree directly would see stale size and extents. A write based on such a read
could replace the newer pending state when the table is flushed.

The safeguard is structural: every access to an inode goes through
`src/core/inode.c`, which knows the table, and a quality-gate check
(`tests/quality/test_inode_tree_access.py`) fails when code outside it calls a
raw B+tree function on an inode tree beyond the three reviewed walks.
Permission checks keep reading the current inode under the operation's lock;
they now get the pending copy, which is the newest state. Sixteen tests in
`tests/test_inode_write_back.c` and `tests/test_inode_write_back_recovery.c`
cover readers, sorted reads, other writers
and their failures, reload, crash, fsck, a full table and a full free queue,
snapshots, a failed flush and unlinked handles. An independent review found
that an early drop of the copy lost it when another write failed; that and
two smaller findings are fixed, and each fix is held by a test that fails
when the fix is reverted.

## Effect

One inode search and one inode tree update fewer per Write packet after the
first in each transaction. Files written with one packet are unchanged. The
bound puts appends at 0.72–0.77 of the previous time; the allocation of each
new block, the other large part of the write path, is unchanged.

## Creation and a full table (6 December 2026)

A file created in the transaction now starts with a clean copy:
`fs_create_file_unlocked` publishes the new inode with `bfs_inode_publish`,
which inserts it into the tree as before and records the copy. The first
write to the file then replaces only the copy, so a file written with one
packet no longer writes the inode tree twice in one transaction.

This alone made one case worse. On the Amiga the delayed commit groups many
small files into one transaction, and each of them now leaves a newer copy
behind, where before it left a clean one that could be replaced. With eight
slots the table filled with newer copies, and a large file written after
them found no slot: in the emulator, its 128 Write packets wrote the inode
tree 129 times instead of twice, and the 8 MiB write took 33 % longer.
Raising the slot count only moves that limit. So `pending_take` now writes
one newer copy back, in turn, when no slot is free or clean; that write needs
no deferred-free headroom for the same reason as the flush at commit. A new
inode then costs at most what it cost before the table existed, and the table
has 64 slots (72 bytes each), so the 40 files of the compare workload fit.

`test_dirty_table_makes_room_for_a_new_file` fills the table with newer
copies and checks that a later file still stays pending; it fails without the
write-back.

Measurement on arch-build (FS-UAE, A1200/68040), 16 interleaved compare runs,
median BFS/PFS3 ratio, main aabb2212 against this change: small create 1.80 →
1.59, small read 1.29 → 1.09, small delete 1.70 → 1.58; sequential write
0.69 → 0.70, lookup 0.89 → 0.88, the other phases within ±0.03. The small
read gain comes from the same transaction: the compare workload reads the
files before the commit timer fires, so their inodes are still pending. Reads
long after creation do not change.
