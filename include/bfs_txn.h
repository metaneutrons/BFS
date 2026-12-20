/* SPDX-License-Identifier: MPL-2.0 */
/*
 * BFS — Transaction manager
 *
 * COW transaction model:
 *   txn_begin  → snapshot superblock, start tracking changes
 *   (mutations → all COW'd, tree roots updated in working copy)
 *   txn_commit → write new superblock (atomic commit point)
 *   txn_abort  → discard working copy, revert to snapshot
 *
 * Crash recovery:
 *   On mount, read both superblocks, pick highest valid txn_id.
 *   No log replay needed — the COW model ensures the committed
 *   state is always consistent.
 */

#ifndef BFS_TXN_H
#define BFS_TXN_H

#include "bfs_superblock.h"
#include "bfs_btree.h"

struct bfs_fs;  /* full filesystem handle, defined in bfs_fs.h */

typedef struct {
    bfs_bio_t *bio;
    bfs_superblock_t sb;       /* snapshot at txn_begin */
    bfs_superblock_t sb_new;   /* working copy, updated during txn */
    bool active;
} bfs_txn_t;

/* Begin a transaction: snapshot current superblock state */
bfs_err_t bfs_txn_begin(bfs_txn_t *txn, bfs_bio_t *bio);

/* Open the currently committed transaction state for inspection only. This
 * path requires no write or sync callback and never prepares a new commit. */
bfs_err_t bfs_txn_begin_readonly(bfs_txn_t *txn, bfs_bio_t *bio);

/* Update tree roots in the working superblock copy */
void bfs_txn_set_dir_root(bfs_txn_t *txn, bfs_blk_t root);
void bfs_txn_set_free_root(bfs_txn_t *txn, bfs_blk_t root);
void bfs_txn_set_free_blocks(bfs_txn_t *txn, uint32_t count);
void bfs_txn_set_inode_root(bfs_txn_t *txn, bfs_blk_t root);

/* Drain deferred images and fence the graph, then write and sync the working SB. */
bfs_err_t bfs_txn_write_sb(bfs_txn_t *txn);

/* The single full-filesystem commit boundary (defined in txn.c): seal eligible
 * settlement and publish, otherwise use the established pending-reclaim loop.
 * Internal callers require the write lock or exclusive lifecycle/serialized
 * handler ownership. Public bfs_fs_sync takes the filesystem write lock. */
bfs_err_t bfs_txn_commit(struct bfs_fs *fs);

/* Abort: discard changes */
void bfs_txn_abort(bfs_txn_t *txn);

/* Get current txn_id */
uint64_t bfs_txn_id(const bfs_txn_t *txn);

#endif /* BFS_TXN_H */
