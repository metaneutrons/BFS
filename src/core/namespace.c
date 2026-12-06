/* SPDX-License-Identifier: MPL-2.0 */
/*
 * BFS — Namespace operations (directory / inode CRUD)
 *
 * create / mkdir / delete / rmdir / rename / hard+soft links / comments, plus
 * their fs-lock wrappers. Split out of fs.c, which keeps format, mount, the
 * sync/reclaim engine and space reservation. These ops sit on top of the dir,
 * inode and extent trees and call fs.c's exported helpers (bfs_fs_alloc_ino,
 * bfs_fs_queue_pending_free) and the transaction boundary bfs_txn_commit().
 */
#include "bfs_fs.h"
#include "bfs_file.h"
#include "bfs_internal.h"
#include "bfs_inode.h"
#include "bfs_extent.h"
#include "bfs_snapshot.h"
#include <string.h>
#include <stdlib.h>
#ifdef BFS_PERF_PROBE
#include "perf_probe.h"
#endif

typedef struct {
    char name[80];
    uint8_t len;
    bool found;
} comment_key_ctx_t;

static bfs_err_t fs_find_comment_unlocked(bfs_fs_t *fs, const bfs_inode_t *inode,
                                          uint32_t ino, comment_key_ctx_t *key);

static bfs_err_t fs_restore_comment(bfs_fs_t *fs, uint32_t ino,
                                     const comment_key_ctx_t *comment)
{
    if (!comment->found) return BFS_OK;
    return bfs_dir_comment_insert(&fs->dir_tree, ino, comment->name, comment->len);
}

static bfs_err_t fs_cleanup_result(bfs_fs_t *fs, bfs_err_t primary, bfs_err_t cleanup)
{
    if (cleanup != BFS_OK) fs->recovery_error = cleanup;
    return cleanup == BFS_OK ? primary : cleanup;
}

/* Compensating directory mutations clear the tree's transient free-sink error.
 * Preserve an uncertain COW retirement before any such compensation begins. */
static void fs_latch_dir_retirement_error(bfs_fs_t *fs)
{
    if (fs->dir_tree.tree.free_sink_err != BFS_OK &&
        fs->recovery_error == BFS_OK)
        fs->recovery_error = fs->dir_tree.tree.free_sink_err;
}

static bfs_err_t fs_namespace_result(bfs_fs_t *fs, bfs_err_t result)
{
    bfs_err_t error = fs->recovery_error;
    if (error == BFS_OK) error = fs->dir_tree.sticky_err;
    if (error == BFS_OK) error = fs->dir_tree.tree.free_sink_err;
    if (error == BFS_OK) error = fs->inode_tree.free_sink_err;
    if (error == BFS_OK) error = fs->freespace.tree.free_sink_err;
    if (error == BFS_OK) error = fs->refcount.tree.free_sink_err;
    if (error == BFS_OK) return result;
    /* An incomplete rollback must never become the next committed namespace. */
    fs->recovery_error = error;
    return error;
}

static bool fs_name_valid(const char *name, uint8_t len)
{
    if (!name || len == 0) return false;
    if ((len == 1 && name[0] == '.') ||
        (len == 2 && name[0] == '.' && name[1] == '.'))
        return false;
    for (uint8_t i = 0; i < len; i++) {
        if (name[i] == '/' || name[i] == ':') return false;
    }
    return true;
}

/* The mount's name limit applies to names a call creates, not to existing
 * names it looks up or removes. */
static bfs_err_t fs_new_name_check(const bfs_fs_t *fs, uint8_t len)
{
    return len > fs->name_max ? BFS_ERR_NAME_TOO_LONG : BFS_OK;
}

static bool fs_handle_valid(const bfs_fs_t *fs)
{
    return fs && fs->mounted;
}

static bfs_err_t fs_read_inode_type(bfs_fs_t *fs, uint32_t ino,
                                    bfs_inode_t *inode_out, uint32_t *type_out)
{
    bfs_inode_t inode;
    bfs_err_t err = bfs_inode_read(&fs->inode_tree, ino, &inode);
    if (err != BFS_OK) return err;
    if (ino >= 0x80000000u) return BFS_ERR_CORRUPT;
    uint32_t type = bfs_be32(inode.type);
    if (inode_out) *inode_out = inode;
    if (type_out) *type_out = type;
    return BFS_OK;
}

static bfs_err_t fs_require_dir(bfs_fs_t *fs, uint32_t ino)
{
    uint32_t type;
    bfs_err_t err = fs_read_inode_type(fs, ino, NULL, &type);
    if (err != BFS_OK) return err;
    return type == BFS_INODE_DIR ? BFS_OK : BFS_ERR_INVAL;
}

static void fs_release_ino_if_last(bfs_fs_t *fs, uint32_t ino)
{
    if (fs->next_ino == ino + 1)
        fs->next_ino = ino;
}

typedef struct {
    bfs_blk_t *items;
    size_t count;
    size_t capacity;
    size_t limit;
    bfs_err_t err;
} fs_delete_blocks_t;

static void fs_delete_blocks_destroy(fs_delete_blocks_t *blocks)
{
    free(blocks->items);
    blocks->items = NULL;
    blocks->count = blocks->capacity = 0;
}

static void fs_collect_delete_block(bfs_blk_t blk, void *ctx)
{
    fs_delete_blocks_t *blocks = (fs_delete_blocks_t *)ctx;
    if (blocks->err != BFS_OK) return;
    if (blk == BFS_BLK_NULL) {
        blocks->err = BFS_ERR_CORRUPT;
        return;
    }
    if (blocks->count >= blocks->limit) {
        blocks->err = BFS_ERR_NOSPC;
        return;
    }
    if (blocks->count == blocks->capacity) {
        size_t capacity = blocks->capacity ? blocks->capacity * 2u : 256u;
        if (capacity < blocks->capacity ||
            capacity > SIZE_MAX / sizeof(*blocks->items)) {
            blocks->err = BFS_ERR_NOMEM;
            return;
        }
        bfs_blk_t *items = malloc(capacity * sizeof(*items));
        if (!items) {
            blocks->err = BFS_ERR_NOMEM;
            return;
        }
        if (blocks->items) {
            /* count equals the old capacity; the checked new allocation doubles it. */
            memcpy(items, blocks->items, blocks->count * sizeof(*items)); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
        }
        free(blocks->items);
        blocks->items = items;
        blocks->capacity = capacity;
    }
    blocks->items[blocks->count++] = blk;
}

static void fs_sort_blocks(bfs_blk_t *items, size_t count)
{
    for (size_t gap = count / 2u; gap > 0; gap /= 2u) {
        for (size_t i = gap; i < count; i++) {
            bfs_blk_t value = items[i];
            size_t j = i;
            while (j >= gap && items[j - gap] > value) {
                items[j] = items[j - gap];
                j -= gap;
            }
            items[j] = value;
        }
    }
}

static bfs_err_t fs_collect_extent_tree_for_delete(bfs_fs_t *fs,
                                                   const bfs_inode_t *inode,
                                                   fs_delete_blocks_t *blocks)
{
    uint32_t cap = bfs_fs_pending_cap(fs);
    blocks->limit = cap >= BFS_PENDING_FREES_MAX ? fs->bio->block_count :
                    cap > BFS_FS_OP_FREE_RESERVE
                        ? cap - BFS_FS_OP_FREE_RESERVE : 0;
    bfs_err_t err = bfs_extent_walk(fs->bio, &fs->freespace, fs->live_txn_id,
                                    inode, fs_collect_delete_block,
                                    fs_collect_delete_block, blocks);
    if (err != BFS_OK) return err;
    if (blocks->err != BFS_OK) return blocks->err;

    if (blocks->count > 1)
        fs_sort_blocks(blocks->items, blocks->count);
    for (size_t i = 1; i < blocks->count; i++) {
        if (blocks->items[i] == blocks->items[i - 1])
            return BFS_ERR_CORRUPT;
    }
    if (blocks->count > UINT32_MAX - BFS_FS_OP_FREE_RESERVE)
        return BFS_ERR_NOSPC;
    return bfs_fs_ensure_free_headroom(
        fs, (uint32_t)blocks->count + BFS_FS_OP_FREE_RESERVE);
}

static bfs_err_t fs_queue_extent_tree_for_delete(bfs_fs_t *fs,
                                                 const fs_delete_blocks_t *blocks)
{
    for (size_t i = 0; i < blocks->count; i++) {
        bfs_err_t err = bfs_fs_queue_pending_free(fs, blocks->items[i]);
        if (err != BFS_OK) return err;
    }
    return BFS_OK;
}

static bfs_err_t fs_create_file_unlocked(bfs_fs_t *fs, uint32_t parent_ino,
                                         const char *name, uint8_t name_len,
                                         bfs_inode_stamp_fn stamp_fn,
                                         void *stamp_context, uint32_t *ino_out)
{
    bfs_err_t err = fs_require_dir(fs, parent_ino);
    if (err != BFS_OK) return err;

    uint32_t ino = bfs_fs_alloc_ino(fs);
    if (ino == 0) return BFS_ERR_NOSPC;
    bfs_inode_t inode;
    memset(&inode, 0, sizeof(inode));
    inode.inode_nr = bfs_be32(ino);
    inode.type = bfs_be32(BFS_INODE_FILE);
    inode.link_count = bfs_be32(1);
    if (stamp_fn) {
        bfs_inode_stamp_t stamp = {0};
        stamp_fn(stamp_context, &stamp);
        bfs_inode_apply_stamp(&inode, &stamp, true);
    }
    /* The new inode starts in the pending table, so the first write to the
     * file in this transaction updates the copy, not the tree. */
    err = bfs_inode_publish(&fs->inode_tree, ino, &inode);
    if (err != BFS_OK) {
        fs_release_ino_if_last(fs, ino);
        return err;
    }
    err = bfs_dir_insert(&fs->dir_tree, parent_ino, name, name_len, ino, BFS_INODE_FILE);
    if (err != BFS_OK) {
        bfs_err_t cleanup_err = bfs_inode_delete(&fs->inode_tree, ino);
        if (cleanup_err == BFS_OK) fs_release_ino_if_last(fs, ino);
        return fs_cleanup_result(fs, err, cleanup_err);
    }
    if (ino_out) *ino_out = ino;
    return BFS_OK;
}

static bfs_err_t fs_mkdir_unlocked(bfs_fs_t *fs, uint32_t parent_ino, const char *name, uint8_t name_len, uint32_t *ino_out)
{
    bfs_err_t err = fs_require_dir(fs, parent_ino);
    if (err != BFS_OK) return err;

    uint32_t ino = bfs_fs_alloc_ino(fs);
    if (ino == 0) return BFS_ERR_NOSPC;
    bfs_inode_t inode;
    memset(&inode, 0, sizeof(inode));
    inode.inode_nr = bfs_be32(ino);
    inode.type = bfs_be32(BFS_INODE_DIR);
    inode.link_count = bfs_be32(1);
    err = bfs_inode_write(&fs->inode_tree, ino, &inode);
    if (err != BFS_OK) {
        fs_release_ino_if_last(fs, ino);
        return err;
    }
    err = bfs_dir_parent_insert(&fs->dir_tree, ino, parent_ino);
    if (err != BFS_OK) {
        bfs_err_t cleanup_err = bfs_inode_delete(&fs->inode_tree, ino);
        if (cleanup_err == BFS_OK) fs_release_ino_if_last(fs, ino);
        return fs_cleanup_result(fs, err, cleanup_err);
    }
    err = bfs_dir_insert(&fs->dir_tree, parent_ino, name, name_len, ino, BFS_INODE_DIR);
    if (err != BFS_OK) {
        fs_latch_dir_retirement_error(fs);
        bfs_err_t cleanup_err = bfs_dir_parent_remove(&fs->dir_tree, ino);
        if (cleanup_err == BFS_OK)
            cleanup_err = bfs_inode_delete(&fs->inode_tree, ino);
        if (cleanup_err == BFS_OK) fs_release_ino_if_last(fs, ino);
        return fs_cleanup_result(fs, err, cleanup_err);
    }
    if (ino_out) *ino_out = ino;
    return BFS_OK;
}

/* A protection word with any bit of deny set refuses the removal before
 * anything changes; 0 checks nothing. */
static bfs_err_t fs_check_protection(const bfs_inode_t *inode, uint32_t deny)
{
    return (bfs_be32(inode->protection) & deny) != 0 ? BFS_ERR_PROTECTED : BFS_OK;
}

/* Read the inode a directory entry names, for its removal. */
static bfs_err_t fs_read_for_removal(bfs_fs_t *fs, uint32_t ino, uint32_t deny,
                                     bfs_inode_t *inode)
{
    bfs_err_t err = bfs_inode_read(&fs->inode_tree, ino, inode);
    if (err != BFS_OK) return err == BFS_ERR_NOTFOUND ? BFS_ERR_CORRUPT : err;
    return fs_check_protection(inode, deny);
}

/* Remove one name of an inode that outlives it: a further hard link keeps
 * it with one link less, the final link of an open file keeps it as an
 * orphan with link count 0. The inode write is undone if the removal fails. */
static bfs_err_t fs_remove_name_keep_inode(bfs_fs_t *fs, uint32_t parent_ino,
                                           const char *name, uint8_t name_len,
                                           const bfs_dir_pos_t *pos, uint32_t ino,
                                           bfs_inode_t *inode)
{
    uint32_t lc = bfs_be32(inode->link_count);
    inode->link_count = bfs_be32(lc - 1);
    bfs_err_t err = lc > 1 ? bfs_inode_write(&fs->inode_tree, ino, inode)
                           : bfs_inode_write_unlinked(&fs->inode_tree, ino, inode);
    if (err != BFS_OK) return err;
    err = bfs_dir_remove_at(&fs->dir_tree, parent_ino, name, name_len, pos);
    if (err != BFS_OK) {
        inode->link_count = bfs_be32(lc);
        bfs_err_t rollback_err = bfs_inode_write(&fs->inode_tree, ino, inode);
        return fs_cleanup_result(fs, err, rollback_err);
    }
    return BFS_OK;
}

/* Remove the last name of a file together with its inode, comment and data
 * blocks; a failure after the name is gone puts the name back. */
static bfs_err_t fs_delete_final_link(bfs_fs_t *fs, uint32_t parent_ino,
                                      const char *name, uint8_t name_len,
                                      uint32_t ino, uint32_t type,
                                      const bfs_dir_pos_t *pos,
                                      const bfs_inode_t *inode)
{
    bfs_err_t err;
    fs_delete_blocks_t blocks = {0};
    err = fs_collect_extent_tree_for_delete(fs, inode, &blocks);
    if (err != BFS_OK) {
        fs_delete_blocks_destroy(&blocks);
        return err;
    }

    comment_key_ctx_t comment;
    err = fs_find_comment_unlocked(fs, inode, ino, &comment);
    if (err != BFS_OK) goto delete_out;
    if (comment.found) {
        err = bfs_dir_comment_remove(&fs->dir_tree, ino);
        if (err != BFS_OK) goto delete_out;
    }
    err = bfs_dir_remove_at(&fs->dir_tree, parent_ino, name, name_len, pos);
    if (err != BFS_OK) {
        fs_latch_dir_retirement_error(fs);
        err = fs_cleanup_result(fs, err, fs_restore_comment(fs, ino, &comment));
        goto delete_out;
    }
    err = bfs_inode_delete(&fs->inode_tree, ino);
    if (err != BFS_OK) {
        bfs_err_t rollback_err = bfs_dir_insert_at(&fs->dir_tree, parent_ino, name,
                                                   name_len, ino, type, pos);
        bfs_err_t comment_err = fs_restore_comment(fs, ino, &comment);
        if (rollback_err == BFS_OK) rollback_err = comment_err;
        err = fs_cleanup_result(fs, err, rollback_err);
        goto delete_out;
    }
    err = fs_queue_extent_tree_for_delete(fs, &blocks);

delete_out:
    fs_delete_blocks_destroy(&blocks);
    return err;
}

/* The entry the caller looked up, at pos. */
typedef struct {
    uint32_t parent_ino;
    const char *name;
    uint8_t name_len;
    uint32_t ino;
    uint32_t type;
    bfs_dir_pos_t pos;
} fs_found_entry_t;

static bfs_err_t fs_lookup_entry(bfs_fs_t *fs, uint32_t parent_ino, const char *name,
                                 uint8_t name_len, fs_found_entry_t *entry)
{
    entry->parent_ino = parent_ino;
    entry->name = name;
    entry->name_len = name_len;
    return bfs_dir_lookup_pos(&fs->dir_tree, parent_ino, name, name_len,
                              &entry->ino, &entry->type, &entry->pos);
}

static bfs_err_t fs_delete_found_file(bfs_fs_t *fs, const fs_found_entry_t *entry,
                                      bool preserve_final_link,
                                      uint32_t protection_deny,
                                      uint32_t *orphan_ino_out)
{
    uint32_t parent_ino = entry->parent_ino;
    const char *name = entry->name;
    uint8_t name_len = entry->name_len;
    uint32_t ino = entry->ino, type = entry->type;
    bfs_dir_pos_t pos = entry->pos;
    if (type == BFS_INODE_DIR) return BFS_ERR_INVAL;
    bfs_inode_t inode;
    bfs_err_t err = fs_read_for_removal(fs, ino, protection_deny, &inode);
    if (err != BFS_OK) return err;

    uint32_t lc = bfs_be32(inode.link_count);
    if (lc == 0) return BFS_ERR_CORRUPT;
    if (orphan_ino_out) *orphan_ino_out = 0;
    if (lc > 1 || preserve_final_link) {
        err = fs_remove_name_keep_inode(fs, parent_ino, name, name_len, &pos, ino,
                                        &inode);
        if (err == BFS_OK && lc == 1 && orphan_ino_out) *orphan_ino_out = ino;
        return err;
    }

    return fs_delete_final_link(fs, parent_ino, name, name_len, ino, type, &pos, &inode);
}

static bfs_err_t fs_delete_file_unlocked(bfs_fs_t *fs, uint32_t parent_ino,
                                         const char *name, uint8_t name_len,
                                         bool preserve_final_link,
                                         uint32_t protection_deny,
                                         uint32_t *orphan_ino_out)
{
    fs_found_entry_t entry;
    bfs_err_t err = fs_lookup_entry(fs, parent_ino, name, name_len, &entry);
    if (err != BFS_OK) return err;
    return fs_delete_found_file(fs, &entry, preserve_final_link, protection_deny,
                                orphan_ino_out);
}

static bfs_err_t fs_reap_unlinked_file_unlocked(bfs_fs_t *fs, uint32_t ino)
{
    bfs_inode_t inode;
    bfs_err_t err = bfs_inode_read_unlinked(&fs->inode_tree, ino, &inode);
    if (err != BFS_OK) return err;
    if (bfs_be32(inode.type) == BFS_INODE_DIR) return BFS_ERR_INVAL;

    fs_delete_blocks_t blocks = {0};
    err = fs_collect_extent_tree_for_delete(fs, &inode, &blocks);
    if (err != BFS_OK) {
        fs_delete_blocks_destroy(&blocks);
        return err;
    }

    comment_key_ctx_t comment;
    err = fs_find_comment_unlocked(fs, &inode, ino, &comment);
    if (err == BFS_OK && comment.found)
        err = bfs_dir_comment_remove(&fs->dir_tree, ino);
    if (err == BFS_OK)
        err = bfs_inode_delete(&fs->inode_tree, ino);
    if (err == BFS_OK)
        err = fs_queue_extent_tree_for_delete(fs, &blocks);
    if (err != BFS_OK) fs->recovery_error = err;
    fs_delete_blocks_destroy(&blocks);
    return err;
}

typedef struct {
    const bfs_fs_t *fs;
    uint32_t *items;
    size_t count;
    size_t capacity;
    bfs_err_t error;
} fs_unlinked_scan_t;

static bool fs_collect_unlinked_inode(const void *key, const void *value, void *opaque)
{
    fs_unlinked_scan_t *scan = opaque;
    uint32_t ino = bfs_load_be32(key);
    const bfs_inode_t *inode = value;
    uint32_t type = bfs_be32(inode->type);
    uint32_t links = bfs_be32(inode->link_count);
    if (!bfs_inode_valid(&scan->fs->inode_tree, ino, inode)) {
        scan->error = BFS_ERR_CORRUPT;
        return false;
    }
    if (links != 0) return true;
    if (type == BFS_INODE_DIR) {
        scan->error = BFS_ERR_CORRUPT;
        return false;
    }
    if (scan->count == scan->capacity) {
        size_t capacity = scan->capacity ? scan->capacity * 2u : 16u;
        if (capacity < scan->capacity || capacity > SIZE_MAX / sizeof(*scan->items) ||
            scan->count > capacity) {
            scan->error = BFS_ERR_NOMEM;
            return false;
        }
        uint32_t *items = malloc(capacity * sizeof(*items));
        if (!items) {
            scan->error = BFS_ERR_NOMEM;
            return false;
        }
        if (scan->items) {
            for (size_t index = 0; index < scan->count; index++)
                items[index] = scan->items[index];
            free(scan->items);
        }
        scan->items = items;
        scan->capacity = capacity;
    }
    scan->items[scan->count++] = ino;
    return true;
}

bfs_err_t bfs_fs_reap_unlinked_on_mount_unlocked(bfs_fs_t *fs)
{
    if (!fs || !fs->mounted || fs->read_only) return BFS_ERR_INVAL;
    fs_unlinked_scan_t scan = { .fs = fs };
    /* The scan reads the inode tree directly; during mount no inode is pending. */
    bfs_err_t err = bfs_btree_scan(&fs->inode_tree, NULL, fs_collect_unlinked_inode, &scan);
    if (err == BFS_OK) err = scan.error;
    for (size_t index = 0; err == BFS_OK && index < scan.count; index++)
        err = fs_reap_unlinked_file_unlocked(fs, scan.items[index]);
    free(scan.items);
    return err;
}

typedef struct { uint32_t count; } empty_check_t;
static bool empty_check_cb(const char *n, uint8_t nl, uint32_t ino, uint32_t t, void *ctx)
{
    (void)n; (void)nl; (void)ino; (void)t;
    ((empty_check_t *)ctx)->count++;
    return false;
}

static bfs_err_t fs_require_empty_dir(bfs_fs_t *fs, uint32_t dir_ino)
{
    empty_check_t ec = {0};
    bfs_err_t err = bfs_dir_scan(&fs->dir_tree, dir_ino, empty_check_cb, &ec);
    if (err != BFS_OK) return err;
    return ec.count > 0 ? BFS_ERR_NOTEMPTY : BFS_OK;
}

/* Put back the ".." record and the comment of a directory whose removal
 * failed; returns the first rollback error. */
static bfs_err_t fs_restore_dir_links(bfs_fs_t *fs, uint32_t dir_ino, uint32_t parent_ino,
                                      bool removed_dotdot,
                                      const comment_key_ctx_t *comment)
{
    bfs_err_t err = removed_dotdot
                        ? bfs_dir_parent_insert(&fs->dir_tree, dir_ino, parent_ino)
                        : BFS_OK;
    bfs_err_t comment_err = fs_restore_comment(fs, dir_ino, comment);
    return err != BFS_OK ? err : comment_err;
}

static bfs_err_t fs_rmdir_found(bfs_fs_t *fs, const fs_found_entry_t *entry,
                                uint32_t protection_deny)
{
    uint32_t parent_ino = entry->parent_ino;
    const char *name = entry->name;
    uint8_t name_len = entry->name_len;
    uint32_t dir_ino = entry->ino;
    bfs_dir_pos_t pos = entry->pos;
    if (entry->type != BFS_INODE_DIR) return BFS_ERR_INVAL;
    /* Protection is checked before emptiness, as the handler did. */
    bfs_inode_t dir_inode;
    bfs_err_t err = fs_read_for_removal(fs, dir_ino, protection_deny, &dir_inode);
    if (err != BFS_OK) return err;
    err = fs_require_empty_dir(fs, dir_ino);
    if (err != BFS_OK) return err;
    comment_key_ctx_t comment;
    err = fs_find_comment_unlocked(fs, &dir_inode, dir_ino, &comment);
    if (err != BFS_OK) return err;
    if (comment.found) {
        err = bfs_dir_comment_remove(&fs->dir_tree, dir_ino);
        if (err != BFS_OK) return err;
    }
    err = bfs_dir_parent_remove(&fs->dir_tree, dir_ino);
    if (err != BFS_OK && err != BFS_ERR_NOTFOUND) {
        fs_latch_dir_retirement_error(fs);
        return fs_cleanup_result(fs, err, fs_restore_comment(fs, dir_ino, &comment));
    }
    bool removed_dotdot = err == BFS_OK;

    err = bfs_dir_remove_at(&fs->dir_tree, parent_ino, name, name_len, &pos);
    if (err != BFS_OK) {
        fs_latch_dir_retirement_error(fs);
        return fs_cleanup_result(fs, err,
                                 fs_restore_dir_links(fs, dir_ino, parent_ino,
                                                      removed_dotdot, &comment));
    }

    err = bfs_inode_delete(&fs->inode_tree, dir_ino);
    if (err != BFS_OK) {
        bfs_err_t rollback_err = bfs_dir_insert_at(&fs->dir_tree, parent_ino, name,
                                                   name_len, dir_ino, BFS_INODE_DIR,
                                                   &pos);
        bfs_err_t restore_err = fs_restore_dir_links(fs, dir_ino, parent_ino,
                                                     removed_dotdot, &comment);
        if (rollback_err == BFS_OK) rollback_err = restore_err;
        return fs_cleanup_result(fs, err, rollback_err);
    }
    return BFS_OK;
}

static bfs_err_t fs_rmdir_unlocked(bfs_fs_t *fs, uint32_t parent_ino, const char *name,
                                   uint8_t name_len, uint32_t protection_deny)
{
    bfs_err_t err = fs_require_dir(fs, parent_ino);
    if (err != BFS_OK) return err;
    fs_found_entry_t entry;
    err = fs_lookup_entry(fs, parent_ino, name, name_len, &entry);
    if (err != BFS_OK) return err;
    return fs_rmdir_found(fs, &entry, protection_deny);
}

/* One lookup for the guard and the removal: a directory goes the rmdir way,
 * anything else the file way, both at the position found. */
static bfs_err_t fs_delete_object_unlocked(bfs_fs_t *fs, uint32_t parent_ino,
                                           const char *name, uint8_t name_len,
                                           uint32_t protection_deny,
                                           bfs_fs_delete_guard_fn guard, void *ctx)
{
    fs_found_entry_t entry;
    bfs_err_t err = fs_lookup_entry(fs, parent_ino, name, name_len, &entry);
    if (err != BFS_OK) return err;
    if (guard) {
        err = guard(ctx, entry.ino, entry.type);
        if (err != BFS_OK) return err;
    }
    if (entry.type != BFS_INODE_DIR)
        return fs_delete_found_file(fs, &entry, false, protection_deny, NULL);
    err = fs_require_dir(fs, parent_ino);
    if (err != BFS_OK) return err;
    return fs_rmdir_found(fs, &entry, protection_deny);
}

static bfs_err_t fs_dir_is_descendant(bfs_fs_t *fs, uint32_t dir_ino, uint32_t ancestor_ino,
                                      bool *is_descendant)
{
    *is_descendant = false;
    uint32_t cur = dir_ino;
    uint32_t fast = dir_ino;
    while (cur != BFS_ROOT_INO) {
        if (cur == ancestor_ino) {
            *is_descendant = true;
            return BFS_OK;
        }
        uint32_t parent = 0;
        bfs_err_t err = bfs_dir_parent_get(&fs->dir_tree, cur, &parent);
        if (err == BFS_ERR_NOTFOUND) return BFS_ERR_CORRUPT;
        if (err != BFS_OK) return err;
        if (parent == cur) return BFS_ERR_CORRUPT;
        cur = parent;

        for (unsigned int step = 0; step < 2 && fast != BFS_ROOT_INO; step++) {
            uint32_t fast_parent = 0;
            err = bfs_dir_parent_get(&fs->dir_tree, fast, &fast_parent);
            if (err == BFS_ERR_NOTFOUND) return BFS_ERR_CORRUPT;
            if (err != BFS_OK) return err;
            if (fast_parent == fast) return BFS_ERR_CORRUPT;
            fast = fast_parent;
        }
        if (cur != BFS_ROOT_INO && cur == fast) return BFS_ERR_CORRUPT;
    }
    *is_descendant = (ancestor_ino == BFS_ROOT_INO);
    return BFS_OK;
}

static bool same_name_folded(const char *a, uint8_t alen, const char *b, uint8_t blen)
{
    if (alen != blen) return false;
    for (uint8_t i = 0; i < alen; i++) {
        if (bfs_intl_toupper((uint8_t)a[i]) != bfs_intl_toupper((uint8_t)b[i]))
            return false;
    }
    return true;
}

static bool same_name_bytes(const char *a, uint8_t alen, const char *b, uint8_t blen)
{
    return alen == blen && memcmp(a, b, alen) == 0;
}

static bfs_err_t fs_dispose_replaced_file_unlocked(bfs_fs_t *fs, uint32_t ino,
                                                    bool preserve_final_link,
                                                    uint32_t *orphan_ino_out)
{
    bfs_inode_t inode;
    bfs_err_t err = bfs_inode_read(&fs->inode_tree, ino, &inode);
    if (err != BFS_OK) return err;
    if (bfs_be32(inode.type) == BFS_INODE_DIR) return BFS_ERR_INVAL;
    uint32_t links = bfs_be32(inode.link_count);
    if (links == 0) return BFS_ERR_CORRUPT;
    if (orphan_ino_out) *orphan_ino_out = 0;
    if (links > 1) {
        inode.link_count = bfs_be32(links - 1);
        return bfs_inode_write(&fs->inode_tree, ino, &inode);
    }
    inode.link_count = bfs_be32(0);
    err = bfs_inode_write_unlinked(&fs->inode_tree, ino, &inode);
    if (err != BFS_OK) return err;
    if (preserve_final_link) {
        if (orphan_ino_out) *orphan_ino_out = ino;
        return BFS_OK;
    }
    return fs_reap_unlinked_file_unlocked(fs, ino);
}

static bfs_err_t fs_dispose_replaced_dir_unlocked(bfs_fs_t *fs, uint32_t ino)
{
    empty_check_t empty = {0};
    bfs_err_t err = bfs_dir_scan(&fs->dir_tree, ino, empty_check_cb, &empty);
    if (err != BFS_OK) return err;
    if (empty.count != 0) return BFS_ERR_NOTEMPTY;
    bfs_inode_t inode;
    err = bfs_inode_read(&fs->inode_tree, ino, &inode);
    if (err == BFS_ERR_NOTFOUND) err = BFS_ERR_CORRUPT;
    comment_key_ctx_t comment;
    if (err == BFS_OK) err = fs_find_comment_unlocked(fs, &inode, ino, &comment);
    if (err == BFS_OK && comment.found)
        err = bfs_dir_comment_remove(&fs->dir_tree, ino);
    if (err == BFS_OK) err = bfs_dir_parent_remove(&fs->dir_tree, ino);
    if (err == BFS_OK) err = bfs_inode_delete(&fs->inode_tree, ino);
    if (err != BFS_OK) fs->recovery_error = err;
    return err;
}

typedef struct {
    uint32_t old_parent;
    const char *old_name;
    uint8_t old_len;
    uint32_t new_parent;
    const char *new_name;
    uint8_t new_len;
    bool preserve_replaced;
    uint32_t *orphan_ino_out;
} fs_rename_request_t;

typedef struct {
    uint32_t ino;
    uint32_t type;
    uint32_t old_dotdot;
    uint32_t replaced_ino;
    uint32_t replaced_type;
    bool replacing;
} fs_rename_state_t;

static bfs_err_t fs_rename_lookup_source(bfs_fs_t *fs,
                                         const fs_rename_request_t *request,
                                         fs_rename_state_t *state)
{
    bfs_err_t err = fs_require_dir(fs, request->old_parent);
    if (err != BFS_OK) return err;
    err = fs_require_dir(fs, request->new_parent);
    if (err != BFS_OK) return err;
    return bfs_dir_lookup(&fs->dir_tree, request->old_parent, request->old_name,
                          request->old_len, &state->ino, &state->type);
}

static bfs_err_t fs_rename_check_directory_move(bfs_fs_t *fs,
                                                const fs_rename_request_t *request,
                                                fs_rename_state_t *state)
{
    if (state->type != BFS_INODE_DIR) return BFS_OK;
    bool descendant = false;
    bfs_err_t err = fs_dir_is_descendant(fs, request->new_parent, state->ino, &descendant);
    if (err != BFS_OK) return err;
    if (descendant) return BFS_ERR_INVAL;
    err = bfs_dir_parent_get(&fs->dir_tree, state->ino, &state->old_dotdot);
    if (err == BFS_ERR_NOTFOUND) return BFS_ERR_CORRUPT;
    if (err != BFS_OK) return err;
    return state->old_dotdot == request->old_parent ? BFS_OK : BFS_ERR_CORRUPT;
}

static bfs_err_t fs_rename_install_destination(bfs_fs_t *fs,
                                               const fs_rename_request_t *request,
                                               fs_rename_state_t *state)
{
    bfs_err_t err = bfs_dir_lookup(&fs->dir_tree, request->new_parent,
                                   request->new_name, request->new_len,
                                   &state->replaced_ino, &state->replaced_type);
    if (err == BFS_ERR_NOTFOUND)
        return bfs_dir_insert(&fs->dir_tree, request->new_parent, request->new_name,
                              request->new_len, state->ino, state->type);
    if (err != BFS_OK) return err;
    state->replacing = true;
    if ((state->type == BFS_INODE_DIR) != (state->replaced_type == BFS_INODE_DIR))
        return BFS_ERR_INVAL;
    if (state->replaced_type == BFS_INODE_DIR) {
        empty_check_t empty = {0};
        err = bfs_dir_scan(&fs->dir_tree, state->replaced_ino, empty_check_cb, &empty);
        if (err != BFS_OK) return err;
        if (empty.count != 0) return BFS_ERR_NOTEMPTY;
    }
    return bfs_dir_replace(&fs->dir_tree, request->new_parent, request->new_name,
                           request->new_len, state->ino, state->type, NULL, NULL);
}

static bfs_err_t fs_rename_restore_destination(bfs_fs_t *fs,
                                               const fs_rename_request_t *request,
                                               const fs_rename_state_t *state)
{
    if (state->replacing)
        return bfs_dir_replace(&fs->dir_tree, request->new_parent, request->new_name,
                               request->new_len, state->replaced_ino,
                               state->replaced_type, NULL, NULL);
    return bfs_dir_remove(&fs->dir_tree, request->new_parent, request->new_name,
                          request->new_len);
}

static bfs_err_t fs_rename_update_dotdot(bfs_fs_t *fs,
                                         const fs_rename_request_t *request,
                                         const fs_rename_state_t *state,
                                         uint32_t parent)
{
    if (state->type != BFS_INODE_DIR || request->old_parent == request->new_parent)
        return BFS_OK;
    return bfs_dir_parent_replace(&fs->dir_tree, state->ino, parent, NULL);
}

static bfs_err_t fs_rename_unlocked(bfs_fs_t *fs, const fs_rename_request_t *request)
{
    fs_rename_state_t state = {0};
    if (request->orphan_ino_out) *request->orphan_ino_out = 0;
    bfs_err_t err = fs_rename_lookup_source(fs, request, &state);
    if (err != BFS_OK) return err;
    if (request->old_parent == request->new_parent && same_name_folded(
            request->old_name, request->old_len, request->new_name, request->new_len)) {
        if (same_name_bytes(request->old_name, request->old_len,
                            request->new_name, request->new_len)) return BFS_OK;
        return bfs_dir_rekey_case(&fs->dir_tree, request->old_parent, request->old_name,
                                  request->old_len, request->new_name, request->new_len);
    }
    err = fs_rename_check_directory_move(fs, request, &state);
    if (err != BFS_OK) return err;
    err = fs_rename_install_destination(fs, request, &state);
    if (err != BFS_OK) return err;
    err = fs_rename_update_dotdot(fs, request, &state, request->new_parent);
    if (err != BFS_OK) {
        fs_latch_dir_retirement_error(fs);
        return fs_cleanup_result(fs, err,
                                 fs_rename_restore_destination(fs, request, &state));
    }

    err = bfs_dir_remove(&fs->dir_tree, request->old_parent, request->old_name,
                         request->old_len);
    if (err != BFS_OK) {
        fs_latch_dir_retirement_error(fs);
        bfs_err_t rollback_err = fs_rename_update_dotdot(fs, request, &state, state.old_dotdot);
        bfs_err_t destination_err = fs_rename_restore_destination(fs, request, &state);
        if (rollback_err == BFS_OK) rollback_err = destination_err;
        return fs_cleanup_result(fs, err, rollback_err);
    }

    if (!state.replacing) return BFS_OK;
    if (state.replaced_type == BFS_INODE_DIR)
        err = fs_dispose_replaced_dir_unlocked(fs, state.replaced_ino);
    else
        err = fs_dispose_replaced_file_unlocked(fs, state.replaced_ino,
                                                request->preserve_replaced,
                                                request->orphan_ino_out);
    if (err != BFS_OK) fs->recovery_error = err;
    return err;
}

static bfs_err_t fs_make_hardlink_unlocked(bfs_fs_t *fs, uint32_t parent_ino, const char *name, uint8_t name_len, uint32_t target_ino)
{
    bfs_err_t err = fs_require_dir(fs, parent_ino);
    if (err != BFS_OK) return err;

    bfs_inode_t inode;
    err = bfs_inode_read(&fs->inode_tree, target_ino, &inode);
    if (err != BFS_OK) return err;
    if (bfs_be32(inode.type) != BFS_INODE_FILE) return BFS_ERR_INVAL;

    uint32_t old_lc = bfs_be32(inode.link_count);
    if (old_lc == 0) return BFS_ERR_CORRUPT;
    if (old_lc == UINT32_MAX) return BFS_ERR_NOSPC;

    err = bfs_dir_insert(&fs->dir_tree, parent_ino, name, name_len, target_ino, BFS_INODE_FILE);
    if (err != BFS_OK) return err;

    inode.link_count = bfs_be32(old_lc + 1);
    err = bfs_inode_write(&fs->inode_tree, target_ino, &inode);
    if (err != BFS_OK) {
        bfs_err_t rollback_err = bfs_dir_remove(&fs->dir_tree, parent_ino, name,
                                                name_len);
        return fs_cleanup_result(fs, err, rollback_err);
    }
    return err;
}

static bfs_err_t fs_make_softlink_unlocked(bfs_fs_t *fs, uint32_t parent_ino, const char *name, uint8_t name_len, const char *target_path, uint16_t path_len)
{
    bfs_err_t err = fs_require_dir(fs, parent_ino);
    if (err != BFS_OK) return err;

    uint32_t ino = bfs_fs_alloc_ino(fs);
    if (ino == 0) return BFS_ERR_NOSPC;
    bfs_inode_t inode;
    memset(&inode, 0, sizeof(inode));
    inode.inode_nr = bfs_be32(ino);
    inode.type = bfs_be32(BFS_INODE_SOFTLINK);
    inode.size_lo = bfs_be32(path_len);
    inode.link_count = bfs_be32(1);
    err = bfs_inode_write(&fs->inode_tree, ino, &inode);
    if (err != BFS_OK) {
        fs_release_ino_if_last(fs, ino);
        return err;
    }

    bfs_file_t f;
    err = bfs_file_open_unlocked(&f, fs, ino);
    if (err == BFS_OK) {
        int32_t written = bfs_file_write_unlocked(&f, target_path, path_len);
        err = (written == path_len) ? BFS_OK : (written < 0 ? (bfs_err_t)written : BFS_ERR_IO);
    }
    if (err == BFS_OK)
        err = bfs_dir_insert(&fs->dir_tree, parent_ino, name, name_len, ino, BFS_INODE_SOFTLINK);
    if (err != BFS_OK) {
        bfs_file_t cleanup;
        bfs_err_t cleanup_err = bfs_file_open_unlocked(&cleanup, fs, ino);
        if (cleanup_err == BFS_OK)
            cleanup_err = bfs_file_truncate_unlocked(&cleanup, 0);
        if (cleanup_err == BFS_OK)
            cleanup_err = bfs_inode_delete(&fs->inode_tree, ino);
        if (cleanup_err == BFS_OK) fs_release_ino_if_last(fs, ino);
        err = fs_cleanup_result(fs, err, cleanup_err);
    }
    return err;
}

/* Read the comment record of ino into key, whether or not the flag says so. */
static bfs_err_t fs_read_comment_record(bfs_fs_t *fs, uint32_t ino,
                                        comment_key_ctx_t *key)
{
    memset(key, 0, sizeof(*key));
    bfs_err_t err = bfs_dir_comment_get(&fs->dir_tree, ino, key->name, &key->len);
    if (err == BFS_ERR_NOTFOUND) return BFS_OK;
    if (err != BFS_OK) return err;
    key->found = true;
    return BFS_OK;
}

/* HAS_COMMENT is authoritative: without it there is no record to look for,
 * with it exactly one record must exist. */
static bfs_err_t fs_find_comment_unlocked(bfs_fs_t *fs, const bfs_inode_t *inode,
                                          uint32_t ino, comment_key_ctx_t *key)
{
    memset(key, 0, sizeof(*key));
    if (!(bfs_be32(inode->flags) & BFS_INODE_FLAG_HAS_COMMENT)) return BFS_OK;
    bfs_err_t err = fs_read_comment_record(fs, ino, key);
    if (err != BFS_OK) return err;
    return key->found ? BFS_OK : BFS_ERR_CORRUPT;
}

static bfs_err_t fs_set_comment_unlocked(bfs_fs_t *fs, uint32_t ino,
                                         const char *comment, uint8_t len)
{
    if (len > 79 || (len != 0 && !comment)) return BFS_ERR_INVAL;

    bfs_inode_t inode;
    bfs_err_t err = bfs_inode_read(&fs->inode_tree, ino, &inode);
    if (err != BFS_OK) return err;
    if (ino >= 0x80000000u) return BFS_ERR_CORRUPT;

    /* Setting a comment is rare, so look at the directory tree itself rather
     * than trusting the flag: a stray record or a stray flag left by damaged
     * metadata is replaced instead of blocking the update. */
    comment_key_ctx_t old_comment;
    err = fs_read_comment_record(fs, ino, &old_comment);
    if (err != BFS_OK) return err;

    if (old_comment.found) {
        err = bfs_dir_comment_remove(&fs->dir_tree, ino);
        if (err != BFS_OK) return err;
    }
    if (len != 0) {
        err = bfs_dir_comment_insert(&fs->dir_tree, ino, comment, len);
        if (err != BFS_OK) {
            if (!old_comment.found) return err;
            fs_latch_dir_retirement_error(fs);
            return fs_cleanup_result(fs, err, fs_restore_comment(fs, ino, &old_comment));
        }
    }

    /* The flag follows the entry in the same transaction. */
    uint32_t flags = bfs_be32(inode.flags);
    bool flagged = (flags & BFS_INODE_FLAG_HAS_COMMENT) != 0;
    if ((len != 0) == flagged) return BFS_OK;
    inode.flags = bfs_be32(flags ^ BFS_INODE_FLAG_HAS_COMMENT);
    err = bfs_inode_write(&fs->inode_tree, ino, &inode);
    if (err == BFS_OK) return BFS_OK;
    fs_latch_dir_retirement_error(fs);
    bfs_err_t rollback_err = BFS_OK;
    if (len != 0)
        rollback_err = bfs_dir_comment_remove(&fs->dir_tree, ino);
    bfs_err_t restore_err = fs_restore_comment(fs, ino, &old_comment);
    if (rollback_err == BFS_OK) rollback_err = restore_err;
    return fs_cleanup_result(fs, err, rollback_err);
}

static bfs_err_t fs_get_comment_unlocked(bfs_fs_t *fs, uint32_t ino, char *buf, uint8_t max_len)
{
    if (!buf || max_len == 0) return BFS_ERR_INVAL;
    buf[0] = 0;
    bfs_inode_t inode;
    bfs_err_t err = bfs_inode_read(&fs->inode_tree, ino, &inode);
    if (err != BFS_OK) return err;
    if (ino >= 0x80000000u) return BFS_ERR_CORRUPT;
    if (!(bfs_be32(inode.flags) & BFS_INODE_FLAG_HAS_COMMENT)) return BFS_ERR_NOTFOUND;
    char text[BFS_DIR_COMMENT_MAX];
    uint8_t len;
    err = bfs_dir_comment_get(&fs->dir_tree, ino, text, &len);
    if (err == BFS_ERR_NOTFOUND) return BFS_ERR_CORRUPT;
    if (err != BFS_OK) return err;
    uint8_t copy_len = len < max_len ? len : (uint8_t)(max_len - 1);
    memcpy(buf, text, copy_len); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
    buf[copy_len] = 0;
    return BFS_OK;
}
bfs_err_t bfs_fs_create_file(bfs_fs_t *fs, uint32_t parent_ino, const char *name, uint8_t name_len, uint32_t *ino_out)
{
    return bfs_fs_create_file_with_stamp(fs, parent_ino, name, name_len,
                                         NULL, NULL, ino_out);
}

#ifdef BFS_PERF_PROBE
static bfs_err_t fs_create_file_with_stamp_work(bfs_fs_t *fs, uint32_t parent_ino,
#else
bfs_err_t bfs_fs_create_file_with_stamp(bfs_fs_t *fs, uint32_t parent_ino,
#endif
                                       const char *name, uint8_t name_len,
                                       bfs_inode_stamp_fn stamp_fn,
                                       void *stamp_context, uint32_t *ino_out)
{
    if (!fs_handle_valid(fs)) return BFS_ERR_INVAL;
    if (fs->read_only) return BFS_ERR_UNSUPPORTED;
    if (parent_ino == 0 || !fs_name_valid(name, name_len))
        return BFS_ERR_INVAL;
    bfs_err_t limit_err = fs_new_name_check(fs, name_len);
    if (limit_err != BFS_OK) return limit_err;
    bfs_lock_write(&fs->lock);
    bfs_err_t err = bfs_fs_ensure_free_headroom(fs, BFS_FS_OP_FREE_RESERVE);
    if (err == BFS_OK)
        err = fs_create_file_unlocked(fs, parent_ino, name, name_len,
                                      stamp_fn, stamp_context, ino_out);
    err = fs_namespace_result(fs, err);
    bfs_lock_unlock(&fs->lock);
    return err;
}

#ifdef BFS_PERF_PROBE
bfs_err_t bfs_fs_create_file_with_stamp(bfs_fs_t *fs, uint32_t parent_ino,
                                       const char *name, uint8_t name_len,
                                       bfs_inode_stamp_fn stamp_fn,
                                       void *stamp_context, uint32_t *ino_out)
{
    struct EClockVal started = {0};
    bfs_perf_probe_begin(&started);
    bfs_err_t result = fs_create_file_with_stamp_work(fs, parent_ino, name,
                         name_len, stamp_fn, stamp_context, ino_out);
    bfs_perf_probe_cpu_scope_record(BFS_PERF_CPU_SCOPE_CORE_CREATE,
                                    bfs_perf_probe_elapsed(&started));
    return result;
}
#endif

bfs_err_t bfs_fs_mkdir(bfs_fs_t *fs, uint32_t parent_ino, const char *name, uint8_t name_len, uint32_t *ino_out)
{
    if (!fs_handle_valid(fs)) return BFS_ERR_INVAL;
    if (fs->read_only) return BFS_ERR_UNSUPPORTED;
    if (parent_ino == 0 || !fs_name_valid(name, name_len))
        return BFS_ERR_INVAL;
    bfs_err_t limit_err = fs_new_name_check(fs, name_len);
    if (limit_err != BFS_OK) return limit_err;
    bfs_lock_write(&fs->lock);
    bfs_err_t err = bfs_fs_ensure_free_headroom(fs, BFS_FS_OP_FREE_RESERVE);
    if (err == BFS_OK)
        err = fs_mkdir_unlocked(fs, parent_ino, name, name_len, ino_out);
    err = fs_namespace_result(fs, err);
    bfs_lock_unlock(&fs->lock);
    return err;
}

#ifdef BFS_PERF_PROBE
static bfs_err_t fs_delete_file_work(bfs_fs_t *fs, uint32_t parent_ino, const char *name,
                                     uint8_t name_len, uint32_t protection_deny)
#else
bfs_err_t bfs_fs_delete_file_checked(bfs_fs_t *fs, uint32_t parent_ino, const char *name,
                                     uint8_t name_len, uint32_t protection_deny)
#endif
{
    if (!fs_handle_valid(fs)) return BFS_ERR_INVAL;
    if (fs->read_only) return BFS_ERR_UNSUPPORTED;
    if (parent_ino == 0 || !fs_name_valid(name, name_len))
        return BFS_ERR_INVAL;
    bfs_lock_write(&fs->lock);
    bfs_err_t err = bfs_fs_ensure_free_headroom(fs, BFS_FS_OP_FREE_RESERVE);
    if (err == BFS_OK)
        err = fs_delete_file_unlocked(fs, parent_ino, name, name_len, false,
                                      protection_deny, NULL);
    err = fs_namespace_result(fs, err);
    bfs_lock_unlock(&fs->lock);
    return err;
}

#ifdef BFS_PERF_PROBE
bfs_err_t bfs_fs_delete_file_checked(bfs_fs_t *fs, uint32_t parent_ino, const char *name,
                                     uint8_t name_len, uint32_t protection_deny)
{
    struct EClockVal started = {0};
    bfs_perf_probe_begin(&started);
    bfs_err_t result = fs_delete_file_work(fs, parent_ino, name, name_len,
                                           protection_deny);
    bfs_perf_probe_cpu_scope_record(BFS_PERF_CPU_SCOPE_CORE_DELETE,
                                    bfs_perf_probe_elapsed(&started));
    return result;
}
#endif

bfs_err_t bfs_fs_delete_file(bfs_fs_t *fs, uint32_t parent_ino, const char *name,
                             uint8_t name_len)
{
    return bfs_fs_delete_file_checked(fs, parent_ino, name, name_len, 0);
}

bfs_err_t bfs_fs_unlink_open_file(bfs_fs_t *fs, uint32_t parent_ino,
                                  const char *name, uint8_t name_len,
                                  uint32_t *orphan_ino_out)
{
    if (orphan_ino_out) *orphan_ino_out = 0;
    if (!fs_handle_valid(fs)) return BFS_ERR_INVAL;
    if (fs->read_only) return BFS_ERR_UNSUPPORTED;
    if (parent_ino == 0 || !fs_name_valid(name, name_len)) return BFS_ERR_INVAL;
    bfs_lock_write(&fs->lock);
    uint32_t orphan = 0;
    bfs_err_t err = bfs_fs_ensure_free_headroom(fs, BFS_FS_OP_FREE_RESERVE);
    if (err == BFS_OK)
        err = fs_delete_file_unlocked(fs, parent_ino, name, name_len, true, 0, &orphan);
    err = fs_namespace_result(fs, err);
    bfs_lock_unlock(&fs->lock);
    if (err == BFS_OK && orphan_ino_out) *orphan_ino_out = orphan;
    return err;
}

bfs_err_t bfs_fs_reap_unlinked_file(bfs_fs_t *fs, uint32_t ino)
{
    if (!fs_handle_valid(fs) || ino == 0 || ino >= 0x80000000u) return BFS_ERR_INVAL;
    if (fs->read_only) return BFS_ERR_UNSUPPORTED;
    bfs_lock_write(&fs->lock);
    bfs_err_t err = bfs_fs_ensure_free_headroom(fs, BFS_FS_OP_FREE_RESERVE);
    if (err == BFS_OK) err = fs_reap_unlinked_file_unlocked(fs, ino);
    err = fs_namespace_result(fs, err);
    bfs_lock_unlock(&fs->lock);
    return err;
}

bfs_err_t bfs_fs_rmdir_checked(bfs_fs_t *fs, uint32_t parent_ino, const char *name,
                               uint8_t name_len, uint32_t protection_deny)
{
    if (!fs_handle_valid(fs)) return BFS_ERR_INVAL;
    if (fs->read_only) return BFS_ERR_UNSUPPORTED;
    if (parent_ino == 0 || !fs_name_valid(name, name_len))
        return BFS_ERR_INVAL;
    bfs_lock_write(&fs->lock);
    bfs_err_t err = bfs_fs_ensure_free_headroom(fs, BFS_FS_OP_FREE_RESERVE);
    if (err == BFS_OK)
        err = fs_rmdir_unlocked(fs, parent_ino, name, name_len, protection_deny);
    err = fs_namespace_result(fs, err);
    bfs_lock_unlock(&fs->lock);
    return err;
}

bfs_err_t bfs_fs_rmdir(bfs_fs_t *fs, uint32_t parent_ino, const char *name, uint8_t name_len)
{
    return bfs_fs_rmdir_checked(fs, parent_ino, name, name_len, 0);
}

#ifdef BFS_PERF_PROBE
static bfs_err_t fs_delete_object_work(bfs_fs_t *fs, uint32_t parent_ino, const char *name,
                                       uint8_t name_len, uint32_t protection_deny,
                                       bfs_fs_delete_guard_fn guard, void *ctx)
#else
bfs_err_t bfs_fs_delete_object_checked(bfs_fs_t *fs, uint32_t parent_ino, const char *name,
                                       uint8_t name_len, uint32_t protection_deny,
                                       bfs_fs_delete_guard_fn guard, void *ctx)
#endif
{
    if (!fs_handle_valid(fs)) return BFS_ERR_INVAL;
    if (fs->read_only) return BFS_ERR_UNSUPPORTED;
    if (parent_ino == 0 || !fs_name_valid(name, name_len))
        return BFS_ERR_INVAL;
    bfs_lock_write(&fs->lock);
    bfs_err_t err = bfs_fs_ensure_free_headroom(fs, BFS_FS_OP_FREE_RESERVE);
    if (err == BFS_OK)
        err = fs_delete_object_unlocked(fs, parent_ino, name, name_len, protection_deny,
                                        guard, ctx);
    err = fs_namespace_result(fs, err);
    bfs_lock_unlock(&fs->lock);
    return err;
}

#ifdef BFS_PERF_PROBE
bfs_err_t bfs_fs_delete_object_checked(bfs_fs_t *fs, uint32_t parent_ino, const char *name,
                                       uint8_t name_len, uint32_t protection_deny,
                                       bfs_fs_delete_guard_fn guard, void *ctx)
{
    struct EClockVal started = {0};
    bfs_perf_probe_begin(&started);
    bfs_err_t result = fs_delete_object_work(fs, parent_ino, name, name_len,
                                             protection_deny, guard, ctx);
    bfs_perf_probe_cpu_scope_record(BFS_PERF_CPU_SCOPE_CORE_DELETE,
                                    bfs_perf_probe_elapsed(&started));
    return result;
}
#endif

bfs_err_t bfs_fs_rename(bfs_fs_t *fs, uint32_t old_parent, const char *old_name, uint8_t old_len, uint32_t new_parent, const char *new_name, uint8_t new_len)
{
    return bfs_fs_rename_replace(fs, old_parent, old_name, old_len,
                                 new_parent, new_name, new_len, NULL);
}

bfs_err_t bfs_fs_rename_replace(bfs_fs_t *fs,
                                uint32_t old_parent, const char *old_name, uint8_t old_len,
                                uint32_t new_parent, const char *new_name, uint8_t new_len,
                                const bfs_rename_options_t *options)
{
    uint32_t *orphan_ino_out = options ? options->orphan_ino_out : NULL;
    if (orphan_ino_out) *orphan_ino_out = 0;
    if (!fs_handle_valid(fs)) return BFS_ERR_INVAL;
    if (fs->read_only) return BFS_ERR_UNSUPPORTED;
    if (old_parent == 0 || new_parent == 0 ||
        !fs_name_valid(old_name, old_len) || !fs_name_valid(new_name, new_len))
        return BFS_ERR_INVAL;
    bfs_err_t limit_err = fs_new_name_check(fs, new_len);
    if (limit_err != BFS_OK) return limit_err;
    bfs_lock_write(&fs->lock);
    uint32_t orphan = 0;
    fs_rename_request_t request = {
        .old_parent = old_parent, .old_name = old_name, .old_len = old_len,
        .new_parent = new_parent, .new_name = new_name, .new_len = new_len,
        .preserve_replaced = options && options->preserve_replaced,
        .orphan_ino_out = &orphan,
    };
    bfs_err_t err = bfs_fs_ensure_free_headroom(fs, BFS_FS_OP_FREE_RESERVE);
    if (err == BFS_OK)
        err = fs_rename_unlocked(fs, &request);
    err = fs_namespace_result(fs, err);
    bfs_lock_unlock(&fs->lock);
    if (err == BFS_OK && orphan_ino_out) *orphan_ino_out = orphan;
    return err;
}

bfs_err_t bfs_fs_make_hardlink(bfs_fs_t *fs, uint32_t parent_ino, const char *name, uint8_t name_len, uint32_t target_ino)
{
    if (!fs_handle_valid(fs)) return BFS_ERR_INVAL;
    if (fs->read_only) return BFS_ERR_UNSUPPORTED;
    if (parent_ino == 0 || target_ino == 0 ||
        !fs_name_valid(name, name_len))
        return BFS_ERR_INVAL;
    bfs_err_t limit_err = fs_new_name_check(fs, name_len);
    if (limit_err != BFS_OK) return limit_err;
    bfs_lock_write(&fs->lock);
    bfs_err_t err = bfs_fs_ensure_free_headroom(fs, BFS_FS_OP_FREE_RESERVE);
    if (err == BFS_OK)
        err = fs_make_hardlink_unlocked(fs, parent_ino, name, name_len, target_ino);
    err = fs_namespace_result(fs, err);
    bfs_lock_unlock(&fs->lock);
    return err;
}

bfs_err_t bfs_fs_make_softlink(bfs_fs_t *fs, uint32_t parent_ino, const char *name, uint8_t name_len, const char *target_path, uint16_t path_len)
{
    if (!fs_handle_valid(fs)) return BFS_ERR_INVAL;
    if (fs->read_only) return BFS_ERR_UNSUPPORTED;
    if (parent_ino == 0 ||
        !fs_name_valid(name, name_len) || !target_path || path_len == 0)
        return BFS_ERR_INVAL;
    bfs_err_t limit_err = fs_new_name_check(fs, name_len);
    if (limit_err != BFS_OK) return limit_err;
    bfs_lock_write(&fs->lock);
    bfs_err_t err = bfs_fs_ensure_free_headroom(fs, BFS_FS_OP_FREE_RESERVE);
    if (err == BFS_OK)
        err = fs_make_softlink_unlocked(fs, parent_ino, name, name_len, target_path, path_len);
    err = fs_namespace_result(fs, err);
    bfs_lock_unlock(&fs->lock);
    return err;
}

bfs_err_t bfs_fs_set_comment(bfs_fs_t *fs, uint32_t ino, const char *comment, uint8_t len)
{
    if (!fs_handle_valid(fs)) return BFS_ERR_INVAL;
    if (fs->read_only) return BFS_ERR_UNSUPPORTED;
    if (ino == 0 ||
        (len != 0 && !comment) || len > 79)
        return BFS_ERR_INVAL;
    bfs_lock_write(&fs->lock);
    bfs_err_t err = bfs_fs_ensure_free_headroom(fs, BFS_FS_OP_FREE_RESERVE);
    if (err == BFS_OK)
        err = fs_set_comment_unlocked(fs, ino, comment, len);
    err = fs_namespace_result(fs, err);
    bfs_lock_unlock(&fs->lock);
    return err;
}

bfs_err_t bfs_fs_get_comment(bfs_fs_t *fs, uint32_t ino, char *buf, uint8_t max_len)
{
    if (!fs_handle_valid(fs) || ino == 0 ||
        !buf || max_len == 0)
        return BFS_ERR_INVAL;
    bfs_lock_read(&fs->lock);
    bfs_err_t err = fs->recovery_error != BFS_OK ? fs->recovery_error :
                       fs_get_comment_unlocked(fs, ino, buf, max_len);
    bfs_lock_unlock(&fs->lock);
    return err;
}
