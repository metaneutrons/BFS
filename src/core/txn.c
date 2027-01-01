/* SPDX-License-Identifier: MPL-2.0 */
/*
 * BFS — Transaction manager
 *
 * COW transaction model:
 *   txn_begin   → snapshot superblock, start tracking changes
 *   (mutations  → all COW'd, tree roots updated in the working copy)
 *   txn_commit  → seal eligible free-leaf settlement, gather matching roots,
 *                 publish+sync; otherwise use the established reclaim loop
 *   txn_abort   → discard working copy, revert to snapshot
 *
 * bfs_txn_write_sb is the low-level "make the working superblock durable"
 * primitive; bfs_txn_commit(fs) orchestrates the full filesystem commit on top
 * of it. The transaction manager is fs-aware on purpose — a BFS transaction IS
 * the filesystem's atomic state transition.
 *
 * Crash recovery: on mount, read both superblocks, pick highest valid txn_id.
 * No log replay needed — the COW model keeps the committed state consistent.
 */

#include "bfs_txn.h"
#include "bfs_fs.h"
#include "bfs_internal.h"
#include <string.h>
#include <stdlib.h>
#ifdef BFS_PERF_PROBE
#include "perf_probe.h"
#endif

bfs_err_t bfs_txn_begin(bfs_txn_t *txn, bfs_bio_t *bio)
{
    if (!txn || !bio || !bio->ops || !bio->ops->read_block ||
        !bio->ops->write_block || !bio->ops->sync)
        return BFS_ERR_INVAL;
    memset(txn, 0, sizeof(*txn));
    txn->bio = bio;
    bfs_err_t err = bfs_sb_read(bio, &txn->sb);
    if (err != BFS_OK) return err;
    uint64_t committed_id = bfs_be64(txn->sb.txn_id);
    if (committed_id >= UINT64_MAX - 1) return BFS_ERR_NOSPC;
    txn->sb_new = txn->sb;
    txn->sb_new.txn_id = bfs_be64(committed_id + 1);
    txn->active = true;
    return BFS_OK;
}

bfs_err_t bfs_txn_begin_readonly(bfs_txn_t *txn, bfs_bio_t *bio)
{
    if (!txn || !bio || !bio->ops || !bio->ops->read_block)
        return BFS_ERR_INVAL;
    memset(txn, 0, sizeof(*txn));
    txn->bio = bio;
    bfs_err_t err = bfs_sb_read(bio, &txn->sb);
    if (err != BFS_OK) return err;
    txn->sb_new = txn->sb;
    txn->active = true;
    return BFS_OK;
}

void bfs_txn_set_dir_root(bfs_txn_t *txn, bfs_blk_t root)
{
    if (!txn) return;
    txn->sb_new.dir_tree_root = bfs_be32(root);
}

void bfs_txn_set_free_root(bfs_txn_t *txn, bfs_blk_t root)
{
    if (!txn) return;
    txn->sb_new.free_tree_root = bfs_be32(root);
}

void bfs_txn_set_free_blocks(bfs_txn_t *txn, uint32_t count)
{
    if (!txn) return;
    txn->sb_new.free_blocks = bfs_be32(count);
}

void bfs_txn_set_inode_root(bfs_txn_t *txn, bfs_blk_t root)
{
    if (!txn) return;
    txn->sb_new.inode_tree_root = bfs_be32(root);
}

/* Low-level commit primitive: write the working superblock and roll to the next
 * txn_id. The full filesystem commit boundary is bfs_txn_commit(fs), below. */
bfs_err_t bfs_txn_write_sb(bfs_txn_t *txn)
{
    if (!txn || !txn->active || !txn->bio) return BFS_ERR_INVAL;
    uint64_t next_id = bfs_be64(txn->sb_new.txn_id);
    if (next_id == UINT64_MAX) return BFS_ERR_NOSPC;
    /* Every publication (including each reclaim pass) is a two-barrier
     * protocol. A failed second sync may persist only the new superblock.
     * Drain private cache images before the first device barrier. */
    bfs_err_t err = bfs_bio_flush_deferred(txn->bio);
    if (err != BFS_OK) return err;
    err = bfs_bio_sync(txn->bio);
    if (err != BFS_OK) return err;
    err = bfs_sb_write(txn->bio, &txn->sb_new);
    if (err != BFS_OK) return err;
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_counters.superblock_publications++;
#endif
    txn->sb = txn->sb_new;
    txn->sb_new.txn_id = bfs_be64(next_id + 1);
    /* active remains true: the transaction stays open for the next commit cycle.
     * Call txn_abort() to explicitly end the transaction without committing. */
    return BFS_OK;
}

void bfs_txn_abort(bfs_txn_t *txn)
{
    if (!txn || !txn->active) return;
    txn->sb_new = txn->sb;
    txn->sb_new.txn_id = bfs_be64(bfs_be64(txn->sb.txn_id) + 1);
    txn->active = false;
}

uint64_t bfs_txn_id(const bfs_txn_t *txn)
{
    if (!txn) return 0;
    return bfs_be64(txn->sb_new.txn_id);
}

/* ── Full filesystem commit boundary ───────────────────────── */

static void update_tree_txns(bfs_fs_t *fs)
{
    fs->live_txn_id = bfs_txn_id(&fs->txn);
}

static void shellsort_blocks(bfs_blk_t *arr, uint32_t count)
{
    static const uint32_t gaps[] = {1750, 701, 301, 132, 57, 23, 10, 4, 1, 0};
    for (const uint32_t *g = gaps; *g; g++) {
        uint32_t gap = *g;
        for (uint32_t i = gap; i < count; i++) {
            bfs_blk_t tmp = arr[i];
            uint32_t j = i;
            while (j >= gap && arr[j - gap] > tmp) {
                arr[j] = arr[j - gap];
                j -= gap;
            }
            arr[j] = tmp;
        }
    }
}

static bool preserve_pending_tail(bfs_fs_t *fs, const bfs_blk_t *items,
                                  uint32_t first, uint32_t count)
{
    uint32_t cap = bfs_fs_pending_cap(fs);
    while (first < count && fs->pending_count < cap)
        bfs_fs_pending_items(fs)[fs->pending_count++] = items[first++];
    return first == count;
}

static bfs_err_t reclaim_range(bfs_fs_t *fs, bfs_blk_t start, uint32_t count,
                               bool settling)
{
    return settling ? bfs_freespace_free_settling(&fs->freespace, start, count)
                    : bfs_freespace_free(&fs->freespace, start, count);
}

/* The single transaction-commit boundary for a mounted filesystem: flush data
 * (data=ordered), seal eligible settlement without reuse until publication,
 * or return reserve and publish before refcount-aware pending reclamation.
 * Every caller that needs to make
 * filesystem state durable — file/snapshot/namespace mid-op, sync, unmount —
 * goes through here. */
static bfs_err_t reclaim_shared_blocks(bfs_fs_t *fs, const bfs_blk_t *blocks,
                                       uint32_t count, bool settling)
{
    for (uint32_t i = 0; i < count; i++) {
        bool freed = false;
        bfs_err_t err = bfs_refcount_dec(&fs->refcount, blocks[i], &freed);
        if (err == BFS_OK && freed)
            err = reclaim_range(fs, blocks[i], 1, settling);
        if (err != BFS_OK)
            return preserve_pending_tail(fs, blocks, i + 1, count)
                       ? err : BFS_ERR_NOSPC;
    }
    return BFS_OK;
}

static bfs_err_t reclaim_block_ranges(bfs_fs_t *fs, const bfs_blk_t *blocks,
                                      uint32_t count, bool settling)
{
    uint32_t i = 0;
    while (i < count) {
        bfs_blk_t start = blocks[i];
        uint32_t len = 1;
        while (len < count - i && blocks[i + len] == start + len) len++;
        bfs_err_t err = reclaim_range(fs, start, len, settling);
        if (err != BFS_OK)
            return preserve_pending_tail(fs, blocks, i + len, count)
                       ? err : BFS_ERR_NOSPC;
        i += len;
    }
    return BFS_OK;
}

/* Move emergency pool blocks to the front, keeping both parts sorted, and
 * return their number. */
static uint32_t pool_blocks_first(const bfs_fs_t *fs, bfs_blk_t *blocks,
                                  uint32_t count)
{
    uint32_t pool = 0;
    for (uint32_t i = 0; i < count; i++) {
        bfs_blk_t blk = blocks[i];
        if (!bfs_freespace_pool_block(&fs->freespace, blk)) continue;
        for (uint32_t j = i; j > pool; j--) blocks[j] = blocks[j - 1];
        blocks[pool++] = blk;
    }
    return pool;
}

static bfs_err_t reclaim_pending_batch(bfs_fs_t *fs, bool first_pass)
{
    uint32_t count = fs->pending_count;
    if (count > bfs_fs_pending_cap(fs) ||
        (uint64_t)count * sizeof(bfs_blk_t) > SIZE_MAX)
        return BFS_ERR_CORRUPT;
    bfs_blk_t *blocks = malloc(count * sizeof(*blocks));
    if (!blocks) return BFS_ERR_NOMEM;
    /* The source capacity and exactly matching allocation size were checked above. */
    memcpy(blocks, bfs_fs_pending_items(fs), count * sizeof(*blocks)); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
    shellsort_blocks(blocks, count);
    for (uint32_t i = 1; i < count; i++) {
        if (blocks[i] == blocks[i - 1]) {
            free(blocks);
            return BFS_ERR_CORRUPT;
        }
    }
    fs->pending_count = 0;
    bfs_err_t err;
    if (fs->has_snapshots && fs->refcount.tree.root != BFS_BLK_NULL) {
        err = reclaim_shared_blocks(fs, blocks, count, !first_pass);
    } else {
        /* Emergency pool blocks return to the pool one by one. In a range or
         * a leaf batch they would enter the free tree instead, and a depleted
         * pool can keep this reclaim from ever settling: every pass then
         * retires the free tree root it has just rewritten. */
        uint32_t pool = pool_blocks_first(fs, blocks, count);
        err = BFS_OK;
        for (uint32_t i = 0; i < pool && err == BFS_OK; i++) {
            err = bfs_freespace_free(&fs->freespace, blocks[i], 1);
            if (err != BFS_OK && !preserve_pending_tail(fs, blocks, i + 1, count))
                err = BFS_ERR_NOSPC;
        }
        uint32_t rest = count - pool;
        if (err == BFS_OK && rest > 0) {
            err = first_pass && rest > 1
                ? bfs_freespace_free_sorted_blocks(&fs->freespace, blocks + pool, rest)
                : BFS_ERR_UNSUPPORTED;
            if (err == BFS_ERR_UNSUPPORTED)
                err = reclaim_block_ranges(fs, blocks + pool, rest, !first_pass);
        }
    }
    free(blocks);
    return err;
}

/* With snapshots, a retired block that a snapshot still shares only loses the
 * live reference: its count drops and it stays allocated. Doing this before
 * publication keeps the published refcounts exact, so a crash before the
 * post-publication reclaim can only leak unshared blocks. Blocks that become
 * free still wait for publication. If the queue cannot hold the refcount
 * tree's own retirements, the rest keep the post-publication path. */
static bfs_err_t settle_shared_retirements(bfs_fs_t *fs)
{
    uint32_t count = fs->pending_count;
    if (count == 0) return BFS_OK;
    if (count > bfs_fs_pending_cap(fs) ||
        (uint64_t)count * sizeof(bfs_blk_t) > SIZE_MAX)
        return BFS_ERR_CORRUPT;
    bfs_blk_t *blocks = malloc(count * sizeof(*blocks));
    if (!blocks) return BFS_ERR_NOMEM;
    /* The source capacity and exactly matching allocation size were checked above. */
    memcpy(blocks, bfs_fs_pending_items(fs), count * sizeof(*blocks)); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
    fs->pending_count = 0;
    bfs_err_t err = BFS_OK;
    uint32_t i = 0;
    for (; i < count; i++) {
        uint32_t refs;
        err = bfs_refcount_get_checked(&fs->refcount, blocks[i], &refs);
        if (err != BFS_OK) break;
        if (refs > 1) {
            /* Room for every block not yet decided plus this mutation's
             * own retirements. */
            uint64_t need = (uint64_t)fs->pending_count + (count - i) +
                            BFS_BTREE_MAX_OP_FREES;
            if (need > UINT32_MAX ||
                bfs_fs_reserve_pending(fs, (uint32_t)need) != BFS_OK)
                break;
            bool freed = false;
            err = bfs_refcount_dec(&fs->refcount, blocks[i], &freed);
            if (err == BFS_OK && freed) err = BFS_ERR_CORRUPT;
            if (err != BFS_OK) break;
        } else {
            bfs_fs_pending_items(fs)[fs->pending_count++] = blocks[i];
        }
    }
    /* Undecided blocks keep the post-publication path. */
    if (err == BFS_OK && !preserve_pending_tail(fs, blocks, i, count))
        err = BFS_ERR_NOSPC;
    free(blocks);
    return err;
}

/* Hand the data runs to the reserve, settle shared retirements and try the
 * sealed commit. Blocks held for appends are free on disk: the reserve returns
 * them. A failure here leaves the allocator as it was. */
static bfs_err_t txn_seal_pools(bfs_fs_t *fs, bfs_data_run_undo_t *runs_undo,
                                bool *sealed)
{
    bfs_err_t err = bfs_freespace_retire_data_runs(&fs->freespace, runs_undo);
    if (err != BFS_OK) return err;
    if (fs->has_snapshots && fs->refcount.tree.root != BFS_BLK_NULL)
        err = settle_shared_retirements(fs);
    if (err == BFS_OK) err = bfs_freespace_seal_commit(fs, sealed);
    if (err != BFS_OK) bfs_freespace_restore_data_runs(&fs->freespace, runs_undo);
    return err;
}

static bfs_err_t txn_reclaim_after_publication(bfs_fs_t *fs)
{
    bfs_err_t err;
    /* Process pending frees: Use a local buffer to avoid overwriting while processing */
    int sync_iterations = 0;
#ifdef BFS_PERF_PROBE
    ULONG post_publish_reclaim_passes = 0;
#endif
    while (fs->pending_count > 0 && sync_iterations < 256) {
        sync_iterations++;
        /* A bulk root swap itself retires the preceding root. Limit batching
         * to the initial reclaim pass; the ordinary path settles the resulting
         * small tail without repeatedly swapping one root for another. */
#ifdef BFS_PERF_PROBE
        ULONG previous_phase = bfs_perf_probe_free_tree_phase_enter(
            BFS_PERF_FREE_TREE_PHASE_POST_PUBLISH_PENDING_RECLAIM);
#endif
        err = reclaim_pending_batch(fs, sync_iterations == 1);
#ifdef BFS_PERF_PROBE
        bfs_perf_probe_free_tree_phase_leave(previous_phase);
#endif
        if (err != BFS_OK) return err;
#ifdef BFS_PERF_PROBE
        post_publish_reclaim_passes++;
        bfs_perf_probe_counters.post_publish_reclaim_passes++;
        if (post_publish_reclaim_passes >
            bfs_perf_probe_counters.max_post_publish_reclaim_passes_per_commit)
            bfs_perf_probe_counters.max_post_publish_reclaim_passes_per_commit =
                post_publish_reclaim_passes;
#endif

        /* Mixed ordinary/emergency batches are useful before publication,
         * but can perpetually create another retired ordinary root here.
         * Keep the established settlement path for this fixed-point tail. */
        err = bfs_freespace_settle_reserve(&fs->freespace);
        if (err != BFS_OK) return err;

        /* Final commit of free tree changes */
        bfs_txn_set_free_root(&fs->txn, fs->freespace.tree.root);
        bfs_txn_set_free_blocks(&fs->txn, fs->freespace.total_free);
        if (fs->has_snapshots)
            fs->txn.sb_new.refcount_tree_root = bfs_be32(fs->refcount.tree.root);
        err = bfs_txn_write_sb(&fs->txn);
        if (err != BFS_OK) return err;
        update_tree_txns(fs);
    }

    if (fs->pending_count > 0) return BFS_ERR_AGAIN;

    /* The final superblock write already completed its device sync. */
    return BFS_OK;
}

static bfs_err_t txn_commit_working(bfs_fs_t *fs)
{
    bool sealed = false;
    bfs_data_run_undo_t runs_undo;
    bfs_err_t err = txn_seal_pools(fs, &runs_undo, &sealed);
    if (err != BFS_OK) return err;
    if (!sealed) {
        bfs_freespace_replenish_pool(&fs->freespace);
        err = bfs_freespace_return_reserve(&fs->freespace);
        if (err != BFS_OK) {
            bfs_freespace_restore_data_runs(&fs->freespace, &runs_undo);
            return err;
        }
    }

    /* Update superblock with current tree roots */
    bfs_txn_set_dir_root(&fs->txn, fs->dir_tree.tree.root);
    bfs_txn_set_free_root(&fs->txn, fs->freespace.tree.root);
    bfs_txn_set_free_blocks(&fs->txn, fs->freespace.total_free);
    bfs_txn_set_inode_root(&fs->txn, fs->inode_tree.root);
    if (fs->has_snapshots)
        fs->txn.sb_new.refcount_tree_root = bfs_be32(fs->refcount.tree.root);
    fs->txn.sb_new.next_ino = bfs_be32(fs->next_ino);

    err = bfs_txn_write_sb(&fs->txn);
    if (err != BFS_OK) return err;
    update_tree_txns(fs);

    if (sealed) {
        /* The replacement cannot be consumed before write_sb's successful
         * sync. Only now are included retirements durably free. No callbacks
         * or filesystem allocation occurred in the sealed interval. */
        fs->pending_count = 0;
        fs->freespace.allocation_frozen = false;
#ifdef BFS_PERF_PROBE
        bfs_perf_probe_counters.sealed_metadata_fences++;
        bfs_perf_probe_counters.sealed_commits++;
#endif
        return BFS_OK;
    }

    return txn_reclaim_after_publication(fs);
}

bfs_err_t bfs_txn_commit(bfs_fs_t *fs)
{
    if (!fs || !fs->mounted || !fs->bio || !fs->txn.active)
        return BFS_ERR_INVAL;
    if (fs->recovery_error != BFS_OK) return fs->recovery_error;
    if (fs->read_only) return BFS_ERR_UNSUPPORTED;
    if (fs->freespace.allocation_frozen) return BFS_ERR_AGAIN;
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_counters.txn_commit_calls++;
#endif
    /* Inodes published in this transaction belong to it. A failed write leaves
     * the inode tree uncertain, so the transaction is never committed. */
    bfs_err_t pending_err = bfs_inode_flush_pending(&fs->inode_tree);
    if (pending_err != BFS_OK) {
        fs->recovery_error = pending_err;
        return pending_err;
    }
    /* An ordered-data flush has not modified commit state, so it can be retried. */
    if (fs->options & BFS_OPT_DATA_ORDERED) {
        bfs_err_t err = bfs_bio_sync(fs->bio);
        if (err != BFS_OK) return err;
    }
    bfs_err_t err = txn_commit_working(fs);
    /* Later failures can follow a partial superblock write or reclamation.
     * Require recovery instead of letting the next operation commit that state. */
    if (err != BFS_OK) fs->recovery_error = err;
    return err;
}
