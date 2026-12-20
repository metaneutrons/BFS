/* SPDX-License-Identifier: MPL-2.0 */
/* Portable structural checker for a mounted BFS filesystem. */

#ifndef BFS_FSCK_H
#define BFS_FSCK_H

#include "bfs_fs.h"

typedef enum {
    BFS_CHECK_SETUP, BFS_CHECK_FREE, BFS_CHECK_DIRECTORY, BFS_CHECK_INODE,
    BFS_CHECK_SNAPSHOTS, BFS_CHECK_REFS, BFS_CHECK_EXTENTS, BFS_CHECK_DATA,
    BFS_CHECK_REPAIR, BFS_CHECK_COMMIT
} bfs_check_phase_t;

typedef struct {
    uint32_t errors;
    uint32_t warnings;
    uint32_t leaked_blocks;
    uint32_t repaired_blocks;
    /* Context on operational failure only. A tree walk identifies its root,
     * a direct payload read identifies the data block. Zero means unknown. */
    // cppcheck-suppress unusedStructMember
    bfs_check_phase_t phase;
    /* checking() records the tree root or block for report_check_incomplete(). */
    // cppcheck-suppress unusedStructMember
    bfs_blk_t block;
    // cppcheck-suppress unusedStructMember
    uint32_t inode;
} bfs_fsck_report_t;

/*
 * The caller must exclude concurrent mutation throughout the scan.
 * Scan every metadata tree, file extent and snapshot root reachable from fs.
 * The default mode is strictly read-only. With repair=true, the function only
 * rebuilds free-space ownership for otherwise structurally clean leaked
 * blocks; callers must provide a writable, exclusively-owned mount.
 *
 * Returns BFS_ERR_CORRUPT when the scan found structural errors. Warnings are
 * reported in report and do not change the return value in read-only mode.
 */
bfs_err_t bfs_fs_check(bfs_fs_t *fs, bool repair, bfs_fsck_report_t *report);

/* Read-only check with a limit on the combined block maps. Zero allows
 * full maps. Namespace storage is separate. The volume must remain stable. */
bfs_err_t bfs_fs_check_windowed(bfs_fs_t *fs, uint32_t map_bytes, bfs_fsck_report_t *report);

/* Additional heap for the committed mount, block maps and optional CRC
 * buffer. Excludes variable namespace and tree scratch allocations.
 * Returns zero for an invalid mount or an unusable or unbounded budget. */
uint32_t bfs_check_minimum_bytes(const bfs_fs_t *fs, uint32_t map_bytes);

/* Inspect a separate committed view. A completed scan (even with structural
 * findings) returns BFS_OK with its counters. A mount or transport failure
 * returns an error and does not produce a usable report. */
bfs_err_t bfs_check_committed(bfs_bio_t *bio, uint32_t map_bytes, bfs_fsck_report_t *report);

#endif /* BFS_FSCK_H */
