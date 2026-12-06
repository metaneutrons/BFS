/* SPDX-License-Identifier: MPL-2.0 */
/*
 * BFS — File I/O operations
 */

#include "bfs_file.h"
#include "bfs_internal.h"
#include "bfs_inode.h"
#include "bfs_crc32.h"
#include "bfs_refcount.h"
#include <string.h>
#include <stdlib.h>
#ifdef BFS_PERF_PROBE
#include "perf_probe.h"
#endif

/* Operation-local copy of a validated inode. It never outlives the locked
 * write/append call and is usable only while the selected tree is unchanged. */
typedef struct {
    bool valid;
    bfs_fs_t *fs;
    bfs_btree_t *tree;
    bfs_blk_t root;
    uint64_t generation;
    uint64_t recovery_generation;
    uint32_t inode_nr;
    bool unlinked;
    bfs_inode_t inode;
} file_inode_seed_t;

typedef struct {
    bfs_inode_stamp_fn stamp_fn;
    void *stamp_context;
    uint32_t protection_clear;
    uint32_t protection_deny;
    file_inode_seed_t *inode_seed;
} file_write_metadata_t;

/* Only the disposable profiler marks file payload I/O. The production build
 * compiles these wrappers to the ordinary BIO calls. */
static bfs_err_t file_data_bio_read(bfs_bio_t *bio, bfs_blk_t blk, void *buf)
{
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_data_depth++;
#endif
    bfs_err_t err = bfs_bio_read(bio, blk, buf);
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_data_depth--;
#endif
    return err;
}

static bfs_err_t file_data_bio_write(bfs_bio_t *bio, bfs_blk_t blk,
                                     const void *buf)
{
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_data_depth++;
#endif
    bfs_err_t err = bfs_bio_write(bio, blk, buf);
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_data_depth--;
#endif
    return err;
}

static bfs_err_t file_data_bio_read_blocks(bfs_bio_t *bio, bfs_blk_t blk,
                                           uint32_t count, void *buf)
{
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_data_depth++;
#endif
    bfs_err_t err = bfs_bio_read_blocks(bio, blk, count, buf);
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_data_depth--;
#endif
    return err;
}

static bfs_err_t file_data_bio_write_blocks(bfs_bio_t *bio, bfs_blk_t blk,
                                            uint32_t count, const void *buf,
                                            uint32_t *written)
{
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_data_depth++;
#endif
    bfs_err_t err = bfs_bio_write_blocks(bio, blk, count, buf, written);
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_data_depth--;
#endif
    return err;
}

static bfs_err_t file_data_bio_defer(bfs_bio_t *bio, bfs_blk_t blk, const void *buf)
{
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_data_depth++;
#endif
    bfs_err_t err = bfs_bio_defer_data(bio, blk, buf);
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_data_depth--;
#endif
    return err;
}

static bfs_err_t file_data_bio_write_back(bfs_bio_t *bio, bfs_blk_t blk)
{
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_data_depth++;
#endif
    bfs_err_t err = bfs_bio_write_back_block(bio, blk);
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_data_depth--;
#endif
    return err;
}

static bfs_err_t file_handle_error(const bfs_file_t *f)
{
    if (!f || !f->fs || !f->fs->mounted) return BFS_ERR_INVAL;
    if (f->fs->recovery_error != BFS_OK) return f->fs->recovery_error;
    return f->recovery_generation == f->fs->recovery_generation
               ? BFS_OK : BFS_ERR_IO;
}

static uint64_t max_file_size_for_block_size(uint32_t block_size)
{
    return ((uint64_t)UINT32_MAX + 1ULL) * (uint64_t)block_size;
}

static bfs_err_t file_block_for_offset(bfs_fs_t *fs, uint64_t offset, uint32_t *file_block)
{
    uint64_t blk = offset / fs->bio->block_size;
    if (blk > UINT32_MAX)
        return BFS_ERR_INVAL;
    *file_block = (uint32_t)blk;
    return BFS_OK;
}

/* The handle's inode view. A read of the inode tree returns the pending copy
 * if one exists, else the tree's leaf. Every change to either moves the tree's
 * root or generation (B+tree mutation) or the pending version (slot taken,
 * updated, dropped, flushed or discarded), so a view taken from a read stays
 * equal to a fresh read while all three are unchanged. Only reads store it. */
static void file_view_store(bfs_file_t *f, const bfs_inode_t *inode)
{
    if (inode != &f->view) f->view = *inode;
    f->view_root = f->inode_tree->root;
    f->view_generation = f->inode_tree->generation;
    f->view_pending_version = bfs_inode_pending_version(f->inode_tree);
    f->view_valid = true;
}

static bool file_view_current(const bfs_file_t *f)
{
    return f->view_valid && f->view_root == f->inode_tree->root &&
           f->view_generation == f->inode_tree->generation &&
           f->view_pending_version == bfs_inode_pending_version(f->inode_tree);
}

/* The current inode of the handle: the view while it is current, else a read
 * that renews the view. A failed read leaves no view. */
static bfs_err_t file_read_inode(bfs_file_t *f, bfs_inode_t *inode)
{
    if (file_view_current(f)) {
        *inode = f->view;
        return BFS_OK;
    }
    f->view_valid = false;
    bfs_err_t err = f->unlinked
                        ? bfs_inode_read_unlinked(f->inode_tree, f->inode_nr, inode)
                        : bfs_inode_read(f->inode_tree, f->inode_nr, inode);
    if (err == BFS_OK) file_view_store(f, inode);
    return err;
}

static bfs_err_t file_open_from_inode_unlocked(bfs_file_t *f, bfs_fs_t *fs,
                                               bfs_btree_t *inode_tree,
                                               uint32_t inode_nr, bool unlinked,
                                               const bfs_inode_t *inode)
{
    if (!f || !fs || !fs->mounted || !inode_tree || inode_nr == 0 || !inode)
        return BFS_ERR_INVAL;
    if (fs->recovery_error != BFS_OK) return fs->recovery_error;
    memset(f, 0, sizeof(*f));
    f->fs = fs;
    f->inode_tree = inode_tree;
    f->inode_nr = inode_nr;
    f->offset = 0;
    f->recovery_generation = fs->recovery_generation;
    f->unlinked = unlinked;

    uint32_t type = bfs_be32(inode->type);
    if (type != BFS_INODE_FILE && type != BFS_INODE_SOFTLINK && type != BFS_INODE_HARDLINK)
        return BFS_ERR_INVAL;
    f->size = ((uint64_t)bfs_be32(inode->size_hi) << 32) |
              bfs_be32(inode->size_lo);

    bfs_err_t err = bfs_extent_open(&f->extents, fs->bio, &fs->freespace, inode,
                          fs->live_txn_id);
    if (err != BFS_OK) return err;
    f->extents.tree.txn_id_ptr = &fs->live_txn_id;
    f->extents.data_checksums = fs->data_checksums;
    f->extents.tree.free_sink = bfs_fs_free_sink(fs);
    return BFS_OK;
}

static bfs_err_t file_open_from_tree_unlocked(bfs_file_t *f, bfs_fs_t *fs,
                                              bfs_btree_t *inode_tree,
                                              uint32_t inode_nr, bool unlinked)
{
    if (!f || !fs || !fs->mounted || !inode_tree || inode_nr == 0)
        return BFS_ERR_INVAL;
    if (fs->recovery_error != BFS_OK) return fs->recovery_error;
    /* Keep the prior failure state: a failed open leaves a cleared, identified
     * handle rather than preserving uninitialized or earlier caller bytes. */
    memset(f, 0, sizeof(*f));
    f->fs = fs;
    f->inode_tree = inode_tree;
    f->inode_nr = inode_nr;
    f->recovery_generation = fs->recovery_generation;
    f->unlinked = unlinked;
    bfs_inode_t inode;
    bfs_err_t err = unlinked ? bfs_inode_read_unlinked(inode_tree, inode_nr, &inode)
                             : bfs_inode_read(inode_tree, inode_nr, &inode);
    if (err != BFS_OK) return err;
    err = file_open_from_inode_unlocked(f, fs, inode_tree, inode_nr, unlinked,
                                        &inode);
    if (err == BFS_OK) file_view_store(f, &inode);
    return err;
}

bfs_err_t bfs_file_open_unlocked(bfs_file_t *f, bfs_fs_t *fs, uint32_t inode_nr)
{
    return file_open_from_tree_unlocked(f, fs, &fs->inode_tree, inode_nr, false);
}

static void file_inode_seed_store(file_inode_seed_t *seed, const bfs_file_t *f,
                                  const bfs_inode_t *inode)
{
    if (!seed) return;
    seed->valid = true;
    seed->fs = f->fs;
    seed->tree = f->inode_tree;
    seed->root = f->inode_tree->root;
    seed->generation = f->inode_tree->generation;
    seed->recovery_generation = f->fs->recovery_generation;
    seed->inode_nr = f->inode_nr;
    seed->unlinked = f->unlinked;
    if (inode != &seed->inode) seed->inode = *inode;
}

static bool file_inode_seed_matches(const file_inode_seed_t *seed,
                                    const bfs_file_t *f)
{
    return seed && seed->valid && seed->fs == f->fs &&
           seed->tree == f->inode_tree && seed->root == f->inode_tree->root &&
           seed->generation == f->inode_tree->generation &&
           seed->recovery_generation == f->fs->recovery_generation &&
           seed->inode_nr == f->inode_nr && seed->unlinked == f->unlinked;
}

static bfs_err_t file_update_inode(bfs_file_t *f,
                                    const file_write_metadata_t *metadata)
{
    file_inode_seed_t *seed = metadata ? metadata->inode_seed : NULL;
    bfs_inode_t fallback;
    bfs_inode_t *inode = &fallback;
    if (seed && file_inode_seed_matches(seed, f)) {
        inode = &seed->inode;
    } else {
        bfs_err_t read_err = f->unlinked
                                 ? bfs_inode_read_unlinked(f->inode_tree, f->inode_nr,
                                                           inode)
                                 : bfs_inode_read(f->inode_tree, f->inode_nr,
                                                  inode);
        if (read_err != BFS_OK) return read_err;
    }
    inode->inode_nr = bfs_be32(f->inode_nr);
    inode->size_hi = bfs_be32((uint32_t)(f->size >> 32));
    inode->size_lo = bfs_be32((uint32_t)(f->size & 0xFFFFFFFF));
    bfs_extent_store(&f->extents, inode);
    if (metadata) {
        if (metadata->stamp_fn) {
            bfs_inode_stamp_t stamp = {0};
            metadata->stamp_fn(metadata->stamp_context, &stamp);
            bfs_inode_apply_stamp(inode, &stamp, false);
        }
        if (metadata->protection_clear != 0)
            inode->protection = bfs_be32(bfs_be32(inode->protection) &
                                        ~metadata->protection_clear);
    }
    /* A linked inode of the live tree stays pending until the commit after
     * its first publication in the transaction (bfs_inode_publish). */
    bfs_err_t err = f->unlinked
                        ? bfs_inode_write_unlinked(f->inode_tree, f->inode_nr, inode)
                        : bfs_inode_publish(f->inode_tree, f->inode_nr, inode);
    if (err == BFS_OK)
        file_inode_seed_store(seed, f, inode);
    else if (seed)
        seed->valid = false;
    return err;
}

/* Reached a transaction commit point in the middle of a write or truncate: the
 * inode must be made current (size + extent mapping) BEFORE the commit. Otherwise a
 * crash — or any later error return — leaves the just-allocated extent/data
 * blocks unreferenced by the inode (orphaned and leaked), with the on-disk size
 * inconsistent with the extent map. Always flush the inode, then sync. */
static bfs_err_t file_flush_and_sync(bfs_file_t *f,
                                     const file_write_metadata_t *metadata)
{
    /* Intermediate commits publish size and extents without applying the
     * operation's final timestamp or protection update. */
    file_write_metadata_t sync_metadata = {
        .inode_seed = metadata ? metadata->inode_seed : NULL,
    };
    bfs_err_t err = file_update_inode(f, &sync_metadata);
    if (err != BFS_OK) return err;
    err = bfs_txn_commit(f->fs);
    if (metadata && metadata->inode_seed)
        metadata->inode_seed->valid = false;
    return err;
}

static bfs_err_t file_publish_or_recover(bfs_file_t *f, bool update_inode,
                                         const file_write_metadata_t *metadata)
{
    bfs_fs_t *fs = f->fs;
    /* A reclamation failure can follow a successful tree-root change. Do not
     * publish a partial result from a transaction whose ownership is uncertain. */
    bfs_err_t state_error = fs->recovery_error;
    if (state_error == BFS_OK) state_error = f->extents.tree.free_sink_err;
    if (state_error == BFS_OK) state_error = fs->inode_tree.free_sink_err;
    if (state_error == BFS_OK) state_error = fs->freespace.tree.free_sink_err;
    if (state_error == BFS_OK) state_error = fs->refcount.tree.free_sink_err;
    if (state_error == BFS_OK && update_inode)
        state_error = file_update_inode(f, metadata);
    if (state_error != BFS_OK) {
        if (metadata && metadata->inode_seed)
            metadata->inode_seed->valid = false;
        bfs_err_t reload_error = bfs_fs_reload_committed_unlocked(fs);
        return reload_error == BFS_OK ? state_error : reload_error;
    }
    return BFS_OK;
}

static int32_t file_finish_write(const file_write_metadata_t *metadata,
                                bfs_file_t *f, uint32_t total, bfs_err_t error)
{
    bfs_err_t state_error = file_publish_or_recover(f, total > 0, metadata);
    if (state_error != BFS_OK) return state_error;
    return total > 0 ? (int32_t)total : (int32_t)error;
}

static bfs_err_t file_read_checked_block(bfs_file_t *f, uint32_t file_block,
                                         bfs_blk_t disk_block, uint8_t *buffer)
{
    bfs_err_t err = file_data_bio_read(f->fs->bio, disk_block, buffer);
    if (err != BFS_OK || !f->extents.data_checksums) return err;
    bfs_extent_val_t value;
    err = bfs_extent_lookup_val(&f->extents, file_block, &value);
    if (err != BFS_OK) return err;
    uint32_t stored = bfs_be32(value.data_crc32);
    if (stored != 0 && stored != bfs_crc32(0, buffer, f->fs->bio->block_size))
        return BFS_ERR_CORRUPT;
    return BFS_OK;
}

int32_t bfs_file_read_unlocked(bfs_file_t *f, void *buf, uint32_t len)
{
    bfs_err_t handle_err = file_handle_error(f);
    if (handle_err != BFS_OK) return handle_err;
    if ((len != 0 && !buf) || len > INT32_MAX) return BFS_ERR_INVAL;
    uint32_t bs = f->fs->bio->block_size;
    uint8_t *out = (uint8_t *)buf;
    uint32_t total = 0;

    /* Clamp to file size */
    if (f->offset >= f->size) return 0;
    if ((uint64_t)len > f->size - f->offset) len = (uint32_t)(f->size - f->offset);

    uint8_t *blk_buf = f->fs->scratch;
    if (!blk_buf) return BFS_ERR_NOMEM;

    while (len > 0) {
        uint32_t file_blk;
        if (file_block_for_offset(f->fs, f->offset, &file_blk) != BFS_OK)
            return (total > 0) ? (int32_t)total : (int32_t)BFS_ERR_INVAL;
        uint32_t blk_off = (uint32_t)(f->offset % bs);
        uint32_t chunk = bs - blk_off;
        if (chunk > len) chunk = len;

        bfs_blk_t disk_blk;
        bfs_err_t err;
        /* Whole blocks of one extent go straight into the caller's buffer in
         * one transfer; checksummed data is verified block by block below. */
        if (blk_off == 0 && len >= bs && !f->extents.data_checksums) {
            uint32_t run;
            err = bfs_extent_lookup_run(&f->extents, file_blk, &disk_blk, &run);
            if (err == BFS_OK) {
                uint32_t blocks = len / bs;
                if (blocks > run) blocks = run;
                err = file_data_bio_read_blocks(f->fs->bio, disk_blk, blocks, out);
                if (err != BFS_OK)
                    return (total > 0) ? (int32_t)total : (int32_t)err;
                uint32_t bytes = blocks * bs;
                out += bytes;
                f->offset += bytes;
                total += bytes;
                len -= bytes;
                continue;
            }
            if (err != BFS_ERR_NOTFOUND)
                return (total > 0) ? (int32_t)total : (int32_t)err;
        }
        err = bfs_extent_lookup(&f->extents, file_blk, &disk_blk);
        if (err == BFS_ERR_NOTFOUND) {
            /* Sparse region — return zeros */
            memset(out, 0, chunk);
        } else if (err != BFS_OK) {
            return (total > 0) ? (int32_t)total : (int32_t)err;
        } else {
            err = file_read_checked_block(f, file_blk, disk_blk, blk_buf);
            if (err != BFS_OK) { return (total > 0) ? (int32_t)total : (int32_t)err; }

            memcpy(out, blk_buf + blk_off, chunk);
        }

        out += chunk;
        f->offset += chunk;
        total += chunk;
        len -= chunk;
    }

    return (int32_t)total;
}

/* Threshold to trigger transaction commit and block reclamation 
 * when near ENOSPC, balancing overhead vs. allocation success. */
#define BFS_SYNC_THRESHOLD 256

static uint64_t data_alloc_available(const bfs_fs_t *fs)
{
    return (uint64_t)bfs_freespace_free_blocks(&fs->freespace) +
           fs->freespace.reserve_count;
}

static bfs_err_t file_alloc_error(const bfs_freespace_t *fs)
{
    return fs->last_error == BFS_OK ? BFS_ERR_NOSPC : fs->last_error;
}

/* Bound a run to keep short-write recovery local to one modest allocation.
 * The AmigaOS benchmark issues 64 KiB writes (16 blocks at 4 KiB). */
#define BFS_WRITE_RUN_BLOCKS 16u

/* Allocation goal for file_block: the disk block after the one holding the
 * previous file block, so data written in small steps continues the file's
 * last extent. Only a hint: a hole or a failed lookup gives no goal, and the
 * write path reports real extent errors itself. */
static bfs_blk_t file_data_goal(bfs_file_t *f, uint32_t file_block)
{
    bfs_blk_t previous;
    if (file_block == 0 ||
        bfs_extent_lookup(&f->extents, file_block - 1, &previous) != BFS_OK)
        return BFS_BLK_NULL;
    return previous + 1;
}

static bfs_err_t file_prepare_new_run(bfs_file_t *f, uint32_t len,
                                      uint32_t file_block,
                                      const file_write_metadata_t *metadata,
                                      uint32_t *run_count)
{
    bfs_fs_t *fs = f->fs;
    const uint32_t bs = fs->bio->block_size;
    *run_count = 0;

    if (fs->scratch_capacity < bs) return BFS_ERR_CORRUPT;
    if (f->extents.data_checksums || fs->has_snapshots ||
        f->offset != f->size || f->offset % bs != 0 || len / bs < 2)
        return BFS_OK;

    uint32_t count = len / bs;
    if (count > BFS_WRITE_RUN_BLOCKS) count = BFS_WRITE_RUN_BLOCKS;
    uint64_t addressable = (max_file_size_for_block_size(bs) - f->offset) / bs;
    if (count > addressable) count = (uint32_t)addressable;
    if (count < 2 || count - 1 > UINT32_MAX - file_block)
        return BFS_OK;

    bfs_blk_t existing;
    bfs_err_t err = bfs_extent_lookup(&f->extents, file_block, &existing);
    if (err == BFS_OK) return BFS_OK;
    if (err != BFS_ERR_NOTFOUND) return err;

    uint64_t available = data_alloc_available(fs);
    if (available <= fs->freespace.global_reserve ||
        available - fs->freespace.global_reserve < count)
        return BFS_OK;

    /* Allocation, a possible suffix cleanup, and extent insertion can each
     * COW metadata. Commit earlier file progress before starting the run if
     * its worst-case deferred frees would exceed the queue. */
    const uint32_t reserve = 4u * BFS_BTREE_MAX_OP_FREES;
    if (reserve > bfs_fs_pending_cap(fs)) return BFS_OK;
    if (fs->pending_count + reserve > bfs_fs_pending_cap(fs)) {
        err = file_flush_and_sync(f, metadata);
        if (err != BFS_OK) return err;
    }

    *run_count = count;
    return BFS_OK;
}

static bfs_err_t file_release_unmapped_run(bfs_fs_t *fs, bfs_blk_t start,
                                           uint32_t count)
{
    bfs_err_t err = bfs_freespace_free(&fs->freespace, start, count);
    if (err != BFS_OK) fs->recovery_error = err;
    return err;
}

static bfs_err_t file_write_allocated_run(bfs_file_t *f, const uint8_t *input,
                                          uint32_t file_block, bfs_blk_t start,
                                          uint32_t count, uint32_t *written)
{
    bfs_fs_t *fs = f->fs;
    const uint32_t bs = fs->bio->block_size;
    if (fs->scratch_capacity < bs) {
        bfs_err_t cleanup = file_release_unmapped_run(fs, start, count);
        return cleanup != BFS_OK ? cleanup : BFS_ERR_CORRUPT;
    }
    /* One transfer from the caller's buffer; a backend with DMA limits
     * bounces it. On failure the leading blocks known written are kept. */
    uint32_t initialized = 0;
    bfs_err_t write_error = file_data_bio_write_blocks(fs->bio, start, count, input,
                                                       &initialized);
    if (initialized > count) initialized = 0;

    if (initialized < count) {
        bfs_err_t err = file_release_unmapped_run(fs, start + initialized,
                                                   count - initialized);
        if (err != BFS_OK) return err;
    }
    if (initialized == 0) return write_error;

    bfs_err_t err = bfs_extent_map_run(&f->extents, file_block, start, initialized);
    if (err != BFS_OK) {
        if (f->extents.tree.free_sink_err == BFS_OK)
            (void)file_release_unmapped_run(fs, start, initialized);
        return err;
    }

    *written = initialized * bs;
    return write_error;
}

static bfs_err_t file_write_new_run(bfs_file_t *f, const uint8_t *input,
                                    uint32_t len, uint32_t file_block,
                                    const file_write_metadata_t *metadata,
                                    uint32_t *written, bool *handled)
{
    *written = 0;
    *handled = false;
    uint32_t count;
    bfs_err_t err = file_prepare_new_run(f, len, file_block, metadata, &count);
    if (err != BFS_OK) {
        *handled = true;
        return err;
    }
    if (count == 0) return BFS_OK;

    bfs_fs_t *fs = f->fs;
    bfs_blk_t start = bfs_freespace_alloc_data(&fs->freespace, count,
                                               file_data_goal(f, file_block));
    if (start == BFS_BLK_NULL) {
        err = file_alloc_error(&fs->freespace);
        if (err == BFS_ERR_NOSPC) return BFS_OK;
        *handled = true;
        return err;
    }
    *handled = true;
    return file_write_allocated_run(f, input, file_block, start, count, written);
}

/* The bytes to write for one file block. A chunk that covers the whole block
 * is written from the caller's buffer as is. Otherwise the chunk is merged
 * into blk_buf: for a new mapping the bytes around it become zero, for an
 * existing block blk_buf already holds its verified contents. */
static const uint8_t *file_stage_block(uint8_t *blk_buf, const uint8_t *in,
                                       uint32_t bs, uint32_t blk_off,
                                       uint32_t chunk, bool new_mapping)
{
    if (blk_off == 0 && chunk == bs) return in;
    if (new_mapping) {
        memset(blk_buf, 0, blk_off);
        memset(blk_buf + blk_off + chunk, 0, bs - blk_off - chunk);
    }
    memcpy(blk_buf + blk_off, in, chunk); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
    return blk_buf;
}

/* Write one staged block. The caller's buffer goes through the multi-block
 * path, which bounces memory the device cannot reach by DMA. */
static bfs_err_t file_write_staged_block(bfs_fs_t *fs, bfs_blk_t blk,
                                         const uint8_t *data)
{
    if (data == fs->scratch) return file_data_bio_write(fs->bio, blk, data);
    uint32_t written = 0;
    bfs_err_t err = file_data_bio_write_blocks(fs->bio, blk, 1, data, &written);
    if (err == BFS_OK && written != 1) err = BFS_ERR_IO;
    return err;
}

/* Partial writes to a block this handle allocated in the live transaction
 * may stay in the cache: no committed superblock or snapshot references the
 * block, so the transaction decides whether the bytes survive either way
 * (docs/plans/bfs-data-block-deferral-v1.md). The extent lookup returned
 * blk, so a matching record is still mapped in the live state. */
static bool file_may_hold(const bfs_file_t *f, bfs_blk_t blk, bool new_mapping,
                          bool cow_block)
{
    if (cow_block || f->extents.data_checksums || !bfs_bio_can_defer_data(f->fs->bio))
        return false;
    return new_mapping ||
           (blk == f->deferred_blk && f->deferred_txn == f->fs->live_txn_id);
}

/* Write the block this handle holds, if it is still held. The record is
 * dropped either way; a failed block stays dirty for the commit to retry. */
static bfs_err_t file_release_deferred_unlocked(bfs_file_t *f)
{
    bfs_blk_t blk = f->deferred_blk;
    f->deferred_blk = BFS_BLK_NULL;
    if (blk == BFS_BLK_NULL || f->deferred_txn != f->fs->live_txn_id)
        return BFS_OK;
    return file_data_bio_write_back(f->fs->bio, blk);
}

/* Write a data block, or hold it in the cache when defer is set. fresh marks
 * a block this write allocated; it becomes the handle's record, after the
 * block held before is written, so a handle holds at most one. */
static bfs_err_t file_store_block(bfs_file_t *f, bfs_blk_t blk, const uint8_t *buf,
                                  bool defer, bool fresh)
{
    if ((defer || fresh) && f->deferred_blk != blk) {
        bfs_err_t err = file_release_deferred_unlocked(f);
        if (err != BFS_OK) return err;
    }
    if (defer) {
        bfs_err_t err = file_data_bio_defer(f->fs->bio, blk, buf);
        if (err == BFS_OK) {
            f->deferred_blk = blk;
            f->deferred_txn = f->fs->live_txn_id;
            return BFS_OK;
        }
        if (err != BFS_ERR_UNSUPPORTED) return err;
    }
    bfs_err_t err = file_write_staged_block(f->fs, blk, buf);
    if (err == BFS_OK && fresh) {
        f->deferred_blk = blk;
        f->deferred_txn = f->fs->live_txn_id;
    }
    return err;
}

/* Copy a chunk straight into the held image of blk, so a held block costs no
 * read and no whole-block copy. A new block gets a zeroed image first and
 * becomes the handle's record. *held stays false when no image can be used;
 * the caller then takes the ordinary path. */
static bfs_err_t file_write_held(bfs_file_t *f, bfs_blk_t blk, bool new_mapping,
                                 const uint8_t *in, uint32_t offset, uint32_t chunk,
                                 bool *held)
{
    *held = false;
    if (new_mapping) {
        bfs_err_t err = f->deferred_blk != blk ? file_release_deferred_unlocked(f)
                                               : BFS_OK;
        if (err == BFS_OK) err = file_data_bio_defer(f->fs->bio, blk, NULL);
        if (err == BFS_ERR_UNSUPPORTED) return BFS_OK;
        if (err != BFS_OK) return err;
        f->deferred_blk = blk;
        f->deferred_txn = f->fs->live_txn_id;
    }
    uint8_t *image = bfs_bio_modify_dirty_data(f->fs->bio, blk);
    if (!image) return new_mapping ? BFS_ERR_CORRUPT : BFS_OK;
    memcpy(image + offset, in, chunk); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
    *held = true;
    return BFS_OK;
}

/* Undo a new block whose data or mapping failed; returns err. */
static bfs_err_t file_drop_new_block(bfs_file_t *f, bfs_blk_t blk, bfs_err_t err)
{
    if (f->deferred_blk == blk) f->deferred_blk = BFS_BLK_NULL;
    if (f->extents.tree.free_sink_err != BFS_OK) return err;
    bfs_err_t cleanup_err = bfs_freespace_free(&f->fs->freespace, blk, 1);
    if (cleanup_err != BFS_OK) f->fs->recovery_error = cleanup_err;
    return err;
}

static void file_advance(bfs_file_t *f, const uint8_t **in, uint32_t *len,
                         uint32_t *total, uint32_t chunk)
{
    *in += chunk;
    f->offset += chunk;
    *total += chunk;
    *len -= chunk;
    if (f->offset > f->size) f->size = f->offset;
}

static int32_t file_write_with_metadata_unlocked(
    bfs_file_t *f, const void *buf, uint32_t len,
    const file_write_metadata_t *metadata)
{
    bfs_err_t handle_err = file_handle_error(f);
    if (handle_err != BFS_OK) return handle_err;
    if (f->fs->read_only) return BFS_ERR_UNSUPPORTED;
    if ((len != 0 && !buf) || len > INT32_MAX) return BFS_ERR_INVAL;
    const uint32_t bs = f->fs->bio->block_size;
    const uint8_t *in = (const uint8_t *)buf;
    uint32_t total = 0;
    uint8_t *blk_buf = f->fs->scratch;
    if (!blk_buf) return BFS_ERR_NOMEM;
    if (f->offset >= max_file_size_for_block_size(bs))
        return BFS_ERR_INVAL;

    while (len > 0) {
        /* Reserve deferred-free headroom for this block's worst-case COW node
         * frees (extent tree + freespace tree + refcount) before mutating. Drain
         * via the inode-flushing sync if short — a raw commit here would persist a
         * stale inode (see file_flush_and_sync / C1). */
        if (f->fs->pending_count + 3u * BFS_BTREE_MAX_OP_FREES > bfs_fs_pending_cap(f->fs)) {
            bfs_err_t ferr = file_flush_and_sync(f, metadata);
            if (ferr != BFS_OK)
                return file_finish_write(metadata, f, total, ferr);
        }
        uint32_t file_blk;
        bfs_err_t err = file_block_for_offset(f->fs, f->offset, &file_blk);
        if (err != BFS_OK) return file_finish_write(metadata, f, total, err);

        uint32_t run_written;
        bool run_handled;
        err = file_write_new_run(f, in, len, file_blk, metadata, &run_written,
                                 &run_handled);
        if (run_handled) {
            in += run_written;
            f->offset += run_written;
            total += run_written;
            len -= run_written;
            if (f->offset > f->size) f->size = f->offset;
            if (err != BFS_OK) return file_finish_write(metadata, f, total, err);
            continue;
        }

        uint32_t blk_off = (uint32_t)(f->offset % bs);
        uint32_t chunk = bs - blk_off;
        if (chunk > len) chunk = len;
        if ((uint64_t)chunk > max_file_size_for_block_size(bs) - f->offset)
            chunk = (uint32_t)(max_file_size_for_block_size(bs) - f->offset);
        if (chunk == 0)
            return file_finish_write(metadata, f, total, BFS_ERR_INVAL);

        bfs_blk_t disk_blk;
        err = bfs_extent_lookup(&f->extents, file_blk, &disk_blk);
        bool shared_block = false;
        bool new_mapping = false;
        bool cow_block = false;

        if (err == BFS_ERR_NOTFOUND) {
            /* Try to reclaim pending frees if needed and worthwhile */
            if (data_alloc_available(f->fs) <= f->fs->freespace.global_reserve) {
                if (f->fs->pending_count > BFS_SYNC_THRESHOLD) {
                    bfs_err_t serr = file_flush_and_sync(f, metadata);
                    if (serr != BFS_OK)
                        return file_finish_write(metadata, f, total, serr);
                }
            }
            /* Stop data writes when only global reserve remains */
            if (data_alloc_available(f->fs) <= f->fs->freespace.global_reserve) {
                return file_finish_write(metadata, f, total, BFS_ERR_NOSPC);
            }
            /* Allocate and initialize data before publishing its extent mapping. */
            disk_blk = bfs_freespace_alloc_data(&f->fs->freespace, 1,
                                                file_data_goal(f, file_blk));
            if (disk_blk == BFS_BLK_NULL)
                return file_finish_write(metadata, f, total,
                                         file_alloc_error(&f->fs->freespace));
            new_mapping = true;
            if (blk_off + chunk < bs && file_may_hold(f, disk_blk, true, false)) {
                bool held;
                err = file_write_held(f, disk_blk, true, in, blk_off, chunk, &held);
                if (err == BFS_OK && held)
                    err = bfs_extent_map_block(&f->extents, file_blk, disk_blk, 0);
                if (err != BFS_OK)
                    return file_finish_write(metadata, f, total,
                                             file_drop_new_block(f, disk_blk, err));
                if (held) {
                    file_advance(f, &in, &len, &total, chunk);
                    continue;
                }
            }
        } else if (err != BFS_OK) {
            return file_finish_write(metadata, f, total, err);
        } else {
            if (f->fs->has_snapshots) {
                uint32_t refcount;
                err = bfs_refcount_get_checked(&f->fs->refcount, disk_blk, &refcount);
                if (err != BFS_OK)
                    return file_finish_write(metadata, f, total, err);
                shared_block = refcount > 1;
            }
            cow_block = shared_block || f->extents.data_checksums;
            if (file_may_hold(f, disk_blk, false, cow_block)) {
                /* A write that completes the block writes it back now. */
                bool held;
                err = file_write_held(f, disk_blk, false, in, blk_off, chunk, &held);
                if (err == BFS_OK && held && blk_off + chunk == bs)
                    err = file_data_bio_write_back(f->fs->bio, disk_blk);
                if (err != BFS_OK) return file_finish_write(metadata, f, total, err);
                if (held) {
                    file_advance(f, &in, &len, &total, chunk);
                    continue;
                }
            }
            if (blk_off != 0 || chunk < bs) {
                /* Verify retained data before calculating a replacement CRC. */
                err = file_read_checked_block(f, file_blk, disk_blk, blk_buf);
                if (err != BFS_OK) return file_finish_write(metadata, f, total, err);
            }
        }

        const uint8_t *data = file_stage_block(blk_buf, in, bs, blk_off, chunk,
                                               new_mapping);
        uint32_t crc = f->extents.data_checksums ? bfs_crc32(0, data, bs) : 0;
        bool defer = blk_off + chunk < bs &&
                     file_may_hold(f, disk_blk, new_mapping, cow_block);

        if (new_mapping) {
            err = file_store_block(f, disk_blk, data, defer, true);
            if (err == BFS_OK)
                err = bfs_extent_map_block(&f->extents, file_blk, disk_blk, crc);
            if (err != BFS_OK)
                return file_finish_write(metadata, f, total,
                                         file_drop_new_block(f, disk_blk, err));
        } else if (cow_block) {
            if (data_alloc_available(f->fs) <= f->fs->freespace.global_reserve) {
                bfs_err_t serr = file_flush_and_sync(f, metadata);
                if (serr != BFS_OK)
                    return file_finish_write(metadata, f, total, serr);
            }
            if (data_alloc_available(f->fs) <= f->fs->freespace.global_reserve) {
                return file_finish_write(metadata, f, total, BFS_ERR_NOSPC);
            }

            bfs_blk_t new_blk = bfs_freespace_alloc_data(&f->fs->freespace, 1,
                                                         file_data_goal(f, file_blk));
            if (new_blk == BFS_BLK_NULL)
                return file_finish_write(metadata, f, total,
                                         file_alloc_error(&f->fs->freespace));

            err = file_write_staged_block(f->fs, new_blk, data);
            if (err != BFS_OK) {
                bfs_err_t cleanup_err = bfs_freespace_free(&f->fs->freespace, new_blk, 1);
                if (cleanup_err != BFS_OK) f->fs->recovery_error = cleanup_err;
                return file_finish_write(metadata, f, total, err);
            }

            bfs_blk_t old_blk = BFS_BLK_NULL;
            err = bfs_extent_remap_block_crc(&f->extents, file_blk, new_blk, crc,
                                             &old_blk);
            if (err != BFS_OK) {
                if (f->extents.tree.free_sink_err != BFS_OK)
                    return file_finish_write(metadata, f, total, err);
                bfs_err_t cleanup_err = bfs_freespace_free(&f->fs->freespace, new_blk, 1);
                if (cleanup_err != BFS_OK) f->fs->recovery_error = cleanup_err;
                return file_finish_write(metadata, f, total, err);
            }

            err = bfs_fs_queue_pending_free(f->fs, old_blk);
            if (err != BFS_OK) {
                f->fs->recovery_error = err;
                return file_finish_write(metadata, f, total, err);
            }
            disk_blk = new_blk;
        } else {
            err = file_store_block(f, disk_blk, data, defer, false);
            if (err != BFS_OK)
                return file_finish_write(metadata, f, total, err);
        }

        file_advance(f, &in, &len, &total, chunk);
    }

    return file_finish_write(metadata, f, total, BFS_OK);
}

int32_t bfs_file_write_unlocked(bfs_file_t *f, const void *buf, uint32_t len)
{
    return file_write_with_metadata_unlocked(f, buf, len, NULL);
}

static int64_t file_seek_unlocked(bfs_file_t *f, int64_t offset, int mode)
{
    bfs_err_t handle_err = file_handle_error(f);
    if (handle_err != BFS_OK) return handle_err;
    uint64_t base;
    switch (mode) {
        case BFS_SEEK_SET: base = 0; break;
        case BFS_SEEK_CUR: base = f->offset; break;
        case BFS_SEEK_END: base = f->size; break;
        default: return BFS_ERR_INVAL;
    }
    uint64_t new_off;
    if (offset >= 0) {
        uint64_t add = (uint64_t)offset;
        if (base > UINT64_MAX - add) return BFS_ERR_INVAL;
        new_off = base + add;
    } else {
        uint64_t subtract = (uint64_t)(-(offset + 1)) + 1;
        if (subtract > base) return BFS_ERR_INVAL;
        new_off = base - subtract;
    }
    if (new_off > max_file_size_for_block_size(f->fs->bio->block_size) ||
        new_off > INT64_MAX)
        return BFS_ERR_INVAL;
    f->offset = new_off;
    return (int64_t)f->offset;
}

static bfs_err_t file_zero_truncated_tail(bfs_file_t *f, uint64_t new_size)
{
    uint32_t bs = f->fs->bio->block_size;
    uint32_t offset = (uint32_t)(new_size % bs);
    if (offset == 0) return BFS_OK;
    bfs_blk_t disk;
    bfs_err_t err = bfs_extent_lookup(&f->extents, (uint32_t)(new_size / bs), &disk);
    if (err == BFS_ERR_NOTFOUND) return BFS_OK;
    if (err != BFS_OK) return err;

    uint32_t length = bs - offset;
    uint8_t *zeroes = malloc(length);
    if (!zeroes) return BFS_ERR_NOMEM;
    memset(zeroes, 0, length);
    uint64_t old_size = f->size, old_offset = f->offset;
    f->offset = new_size;
    /* Use the normal writer so snapshot sharing and checksums remain valid. */
    int32_t written = bfs_file_write_unlocked(f, zeroes, length);
    free(zeroes);
    err = file_handle_error(f);
    if (err != BFS_OK) return err;
    f->size = old_size;
    f->offset = old_offset;
    err = file_publish_or_recover(f, true, NULL);
    if (err != BFS_OK) return err;
    return written == (int32_t)length ? BFS_OK :
           written < 0 ? (bfs_err_t)written : BFS_ERR_IO;
}

static bfs_err_t file_finish_truncate(bfs_file_t *f, bfs_err_t error)
{
    bfs_err_t state_error = file_publish_or_recover(f, true, NULL);
    return state_error == BFS_OK ? error : state_error;
}

bfs_err_t bfs_file_truncate_unlocked(bfs_file_t *f, uint64_t new_size)
{
    bfs_err_t handle_err = file_handle_error(f);
    if (handle_err != BFS_OK) return handle_err;
    if (f->fs->read_only) return BFS_ERR_UNSUPPORTED;
    uint32_t bs = f->fs->bio->block_size;
    if (new_size > max_file_size_for_block_size(bs))
        return BFS_ERR_INVAL;

    if (new_size < f->size) {
        bfs_err_t tail_error = file_zero_truncated_tail(f, new_size);
        if (tail_error != BFS_OK) return tail_error;
        /* Free blocks beyond new_size in batches to avoid pending_frees overflow */
        uint64_t first_free = (new_size + bs - 1) / bs;
        if (first_free > UINT32_MAX)
            first_free = UINT32_MAX;
        uint32_t first_free_blk = (uint32_t)first_free;
        bfs_err_t err;
        bfs_blk_t prev_root = BFS_BLK_NULL;
        uint32_t prev_inline = 0;
        bool have_prev = false;
        while ((err = bfs_extent_truncate_batch(&f->extents, first_free_blk, 128)) == BFS_ERR_AGAIN) {
            /* AGAIN means the next extent's frees won't fit the deferred-free queue
             * right now; the flush+sync below drains it and the retry proceeds. But
             * if the batch removed NO extent since the last drain (the mapping is
             * unchanged), a single extent is larger than the whole queue and
             * draining can never make it fit — fail loudly instead of spinning. */
            if (have_prev && f->extents.tree.root == prev_root &&
                f->extents.inline_length == prev_inline)
                return file_finish_truncate(f, BFS_ERR_NOSPC);
            prev_root = f->extents.tree.root;
            prev_inline = f->extents.inline_length;
            have_prev = true;
            /* Flush the inode so it reflects the partially-truncated extent tree
             * before the commit, then sync to reclaim pending_frees — a crash
             * mid-truncate must not leave the inode pointing at freed blocks. */
            bfs_err_t sync_err = file_flush_and_sync(f, NULL);
            if (sync_err != BFS_OK) return file_finish_truncate(f, sync_err);
        }
        if (err != BFS_OK) return file_finish_truncate(f, err);
    }

    f->size = new_size;
    if (f->offset > f->size) f->offset = f->size;
    return file_finish_truncate(f, BFS_OK);
}

static bfs_err_t file_refresh_unlocked(bfs_file_t *f,
                                       file_inode_seed_t *seed)
{
    bfs_err_t err = file_handle_error(f);
    if (err != BFS_OK) return err;
    if (f->extents.tree.free_sink_err != BFS_OK) {
        f->fs->recovery_error = f->extents.tree.free_sink_err;
        return f->fs->recovery_error;
    }
    bfs_inode_t fallback;
    bfs_inode_t *inode = seed ? &seed->inode : &fallback;
    if (seed) seed->valid = false;
    err = file_read_inode(f, inode);
    if (err != BFS_OK) return err;
    uint64_t size = ((uint64_t)bfs_be32(inode->size_hi) << 32) | bfs_be32(inode->size_lo);
    /* An inline extent can grow while root and size stay the same. */
    if (bfs_extent_matches(&f->extents, inode) && size == f->size) {
        file_inode_seed_store(seed, f, inode);
        return BFS_OK;
    }
    /* Another handle published a new inode. Keep this handle's independent offset. */
    bfs_file_t current;
    uint64_t offset = f->offset;
    err = file_open_from_inode_unlocked(&current, f->fs, f->inode_tree, f->inode_nr,
                                        f->unlinked, inode);
    if (err != BFS_OK) return err;
    current.offset = offset;
    /* The record checks itself against the extent lookup, so it survives. */
    current.deferred_blk = f->deferred_blk;
    current.deferred_txn = f->deferred_txn;
    *f = current;
    file_view_store(f, inode);
    file_inode_seed_store(seed, f, inode);
    return BFS_OK;
}

bfs_err_t bfs_file_open(bfs_file_t *f, bfs_fs_t *fs, uint32_t inode_nr)
{
    if (!f || !fs || !fs->mounted || inode_nr == 0) return BFS_ERR_INVAL;
    bfs_lock_read(&fs->lock);
    bfs_err_t err = bfs_file_open_unlocked(f, fs, inode_nr);
    bfs_lock_unlock(&fs->lock);
    return err;
}

bfs_err_t bfs_file_open_readonly_view(bfs_file_t *f, bfs_fs_t *fs,
                                      bfs_btree_t *inode_tree,
                                      uint32_t inode_nr)
{
    if (!f || !fs || !fs->mounted || !inode_tree || inode_nr == 0)
        return BFS_ERR_INVAL;
    if (!fs->read_only)
        return BFS_ERR_UNSUPPORTED;
    bfs_lock_read(&fs->lock);
    bfs_err_t err = file_open_from_tree_unlocked(f, fs, inode_tree, inode_nr, false);
    bfs_lock_unlock(&fs->lock);
    return err;
}

int64_t bfs_file_seek(bfs_file_t *f, int64_t offset, int mode)
{
    if (!f || !f->fs || !f->fs->mounted) return BFS_ERR_INVAL;
    bfs_lock_write(&f->fs->lock);
    bfs_err_t err = file_refresh_unlocked(f, NULL);
    int64_t result = err == BFS_OK ? file_seek_unlocked(f, offset, mode) : err;
    bfs_lock_unlock(&f->fs->lock);
    return result;
}

int32_t bfs_file_read(bfs_file_t *f, void *buf, uint32_t len)
{
    if (!f || !f->fs || !f->fs->mounted || (len != 0 && !buf))
        return BFS_ERR_INVAL;
    /* File data I/O reads disk blocks into the filesystem-wide fs->scratch
     * buffer, which is shared by every open file handle. Two concurrent readers
     * holding a shared read lock would clobber each other's scratch and return
     * corrupted data, so file reads must be exclusive: take the WRITE lock.
     * (Metadata-only readers — bfs_file_open, dir lookup, snapshot list/find —
     * never touch fs->scratch and keep the shared read lock, so they still run
     * concurrently.) */
    bfs_lock_write(&f->fs->lock);
    int32_t err = file_refresh_unlocked(f, NULL);
    if (err == BFS_OK) err = bfs_file_read_unlocked(f, buf, len);
    bfs_lock_unlock(&f->fs->lock);
    return err;
}

int32_t bfs_file_read_checked(bfs_file_t *f, void *buf, uint32_t len,
                              uint32_t protection_deny)
{
    if (!f || !f->fs || !f->fs->mounted || (len != 0 && !buf))
        return BFS_ERR_INVAL;
    /* Exclusive for the shared scratch buffer, as bfs_file_read. */
    bfs_lock_write(&f->fs->lock);
    int32_t err = file_refresh_unlocked(f, NULL);
    /* A successful refresh leaves the view current: it is the inode the read
     * uses. Without it, deny. */
    if (err == BFS_OK && protection_deny != 0 &&
        (!f->view_valid ||
         (bfs_be32(f->view.protection) & protection_deny) != 0))
        err = BFS_ERR_PROTECTED;
    if (err == BFS_OK) err = bfs_file_read_unlocked(f, buf, len);
    bfs_lock_unlock(&f->fs->lock);
    return err;
}

uint32_t bfs_file_protection(const bfs_file_t *f)
{
    return f && f->view_valid ? bfs_be32(f->view.protection) : 0;
}

#ifdef BFS_PERF_PROBE
static int32_t file_write_operation_work(bfs_file_t *f, const void *buf, uint32_t len,
#else
static int32_t file_write_operation(bfs_file_t *f, const void *buf, uint32_t len,
#endif
                                     const file_write_metadata_t *metadata)
{
    if (!f || !f->fs || !f->fs->mounted || (len != 0 && !buf) || len > INT32_MAX)
        return BFS_ERR_INVAL;
    if (f->fs->read_only) return BFS_ERR_UNSUPPORTED;
    bfs_lock_write(&f->fs->lock);
    file_inode_seed_t seed = {0};
    file_write_metadata_t write_metadata = { .inode_seed = &seed };
    if (metadata) {
        write_metadata.stamp_fn = metadata->stamp_fn;
        write_metadata.stamp_context = metadata->stamp_context;
        write_metadata.protection_clear = metadata->protection_clear;
    }
    int32_t err = file_refresh_unlocked(f, &seed);
    /* The refreshed inode is the one this operation writes, so the check and
     * the write see the same state. Without a refreshed inode, deny. */
    if (err == BFS_OK && metadata && metadata->protection_deny != 0 &&
        (!seed.valid ||
         (bfs_be32(seed.inode.protection) & metadata->protection_deny) != 0))
        err = BFS_ERR_PROTECTED;
    if (err == BFS_OK)
        err = file_write_with_metadata_unlocked(f, buf, len, &write_metadata);
    bfs_lock_unlock(&f->fs->lock);
    return err;
}

#ifdef BFS_PERF_PROBE
static int32_t file_write_operation(bfs_file_t *f, const void *buf, uint32_t len,
                                     const file_write_metadata_t *metadata)
{
    struct EClockVal started = {0};
    bfs_perf_probe_begin(&started);
    int32_t result = file_write_operation_work(f, buf, len, metadata);
    bfs_perf_probe_cpu_scope_record(BFS_PERF_CPU_SCOPE_CORE_FILE_WRITE,
                                    bfs_perf_probe_elapsed(&started));
    return result;
}
#endif

int32_t bfs_file_write(bfs_file_t *f, const void *buf, uint32_t len)
{
    return file_write_operation(f, buf, len, NULL);
}

int32_t bfs_file_write_with_stamp(bfs_file_t *f, const void *buf, uint32_t len,
                                  bfs_inode_stamp_fn stamp_fn,
                                  void *stamp_context, uint32_t protection_clear)
{
    const file_write_metadata_t metadata = {
        .stamp_fn = stamp_fn,
        .stamp_context = stamp_context,
        .protection_clear = protection_clear,
    };
    return file_write_operation(f, buf, len, &metadata);
}

int32_t bfs_file_write_checked(bfs_file_t *f, const void *buf, uint32_t len,
                               bfs_inode_stamp_fn stamp_fn, void *stamp_context,
                               uint32_t protection_clear,
                               uint32_t protection_deny)
{
    const file_write_metadata_t metadata = {
        .stamp_fn = stamp_fn,
        .stamp_context = stamp_context,
        .protection_clear = protection_clear,
        .protection_deny = protection_deny,
    };
    return file_write_operation(f, buf, len, &metadata);
}

int32_t bfs_file_append(bfs_file_t *f, const void *buf, uint32_t len)
{
    if (!f || !f->fs || !f->fs->mounted || (len != 0 && !buf))
        return BFS_ERR_INVAL;
    if (f->fs->read_only) return BFS_ERR_UNSUPPORTED;
    bfs_lock_write(&f->fs->lock);
    file_inode_seed_t seed = {0};
    file_write_metadata_t write_metadata = { .inode_seed = &seed };
    bfs_err_t err = file_refresh_unlocked(f, &seed);
    if (err == BFS_OK) {
        int64_t offset = file_seek_unlocked(f, 0, BFS_SEEK_END);
        if (offset < 0) err = (bfs_err_t)offset;
    }
    int32_t result = err == BFS_OK
                         ? file_write_with_metadata_unlocked(f, buf, len,
                                                            &write_metadata)
                         : err;
    bfs_lock_unlock(&f->fs->lock);
    return result;
}

bfs_err_t bfs_file_release_deferred(bfs_file_t *f)
{
    if (!f || !f->fs || !f->fs->mounted) return BFS_ERR_INVAL;
    bfs_lock_write(&f->fs->lock);
    /* After a reload the held block was discarded with its transaction. */
    bfs_err_t err = file_handle_error(f) == BFS_OK
                        ? file_release_deferred_unlocked(f) : BFS_OK;
    f->deferred_blk = BFS_BLK_NULL;
    bfs_lock_unlock(&f->fs->lock);
    return err;
}

bfs_err_t bfs_file_mark_unlinked(bfs_file_t *f)
{
    if (!f || !f->fs || !f->fs->mounted) return BFS_ERR_INVAL;
    bfs_lock_write(&f->fs->lock);
    bfs_inode_t inode;
    bfs_err_t err = bfs_inode_read_unlinked(f->inode_tree, f->inode_nr, &inode);
    if (err == BFS_OK) {
        f->unlinked = true;
        file_view_store(f, &inode);
    }
    bfs_lock_unlock(&f->fs->lock);
    return err;
}

bfs_err_t bfs_file_truncate(bfs_file_t *f, uint64_t new_size)
{
    if (!f || !f->fs || !f->fs->mounted) return BFS_ERR_INVAL;
    if (f->fs->read_only) return BFS_ERR_UNSUPPORTED;
    bfs_lock_write(&f->fs->lock);
    bfs_err_t err = file_refresh_unlocked(f, NULL);
    if (err == BFS_OK) err = bfs_file_truncate_unlocked(f, new_size);
    bfs_lock_unlock(&f->fs->lock);
    return err;
}
