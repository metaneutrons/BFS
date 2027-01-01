/* SPDX-License-Identifier: MPL-2.0 */
/*
 * BFS — Deferred-free queue (pending_frees) regression tests for finding #41.
 *
 * #41: btree_free_node() used to silently DROP an old COW'd node block when the
 * pending-free queue was full, leaking it until offline fsck. The "just free it
 * immediately" shortcut is unsafe (a block freed mid-COW could be reused before
 * commit, corrupting the last committed state), and the queue cannot be drained
 * mid-mutation. The fix:
 *   - reserves queue headroom at safe fs-entry points (bfs_fs_ensure_free_headroom)
 *     so the in-COW defer() provably never overflows for bounded ops;
 *   - latches any residual overflow and surfaces it as a loud BFS_ERR_AGAIN
 *     instead of a silent drop;
 *   - reorders compaction to swap-root -> commit -> free-old-nodes, so its
 *     unbounded whole-old-tree free happens post-commit and can drain.
 *
 * These tests lower fs->pending_frees_cap so the reserve/drain paths are
 * exercised with modest churn, and assert: (1) no overflow under churn, (2) the
 * queue actually filled and drained (commits fired — the test isn't vacuous),
 * (3) no space leak (free count round-trips), (4) compaction's mass-free loses
 * nothing with the tree left intact, (5) a genuine overflow is LOUD, not silent.
 */

#include "test_harness.h"
#include "bfs_fs.h"
#include "bfs_file.h"
#include "bfs_inode.h"
#include "bfs_snapshot.h"
#include "bfs_fsck.h"
#include "block_device_emu.h"
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_IMG  "test_pending_frees.img"
#define BLK_SIZE  4096
#define BLK_COUNT 8192     /* 32 MB */
/* Above BFS_FS_OP_FREE_RESERVE so ops can still reserve, and low enough that a
 * storm over the dense directory tree reaches the drain threshold. */
#define SMALL_CAP (BFS_FS_OP_FREE_RESERVE + 64u)

static bfs_fs_t   g_fs;
static bfs_bio_t *g_bio;

static uint64_t available_free_blocks(void)
{
    uint64_t total = (uint64_t)g_fs.freespace.total_free +
                     g_fs.freespace.reserve_count;
    if (g_fs.freespace.sb)
        total += bfs_be32(g_fs.freespace.sb->emergency_count);
    return total;
}

static void setup(void)
{
    g_bio = bio_emu_create(TEST_IMG, BLK_SIZE, BLK_COUNT);
    bfs_fs_format(g_bio, "Pending", 0);
    bfs_fs_mount(&g_fs, g_bio);
}

static void teardown(void)
{
    bfs_fs_unmount(&g_fs);
    bfs_fs_abandon(&g_fs);
    bfs_bio_close(g_bio);
    g_bio = NULL;
    unlink(TEST_IMG);
}

/* Create n files and COMMIT them, so their tree nodes belong to an OLDER
 * transaction. This matters: nodes created and freed within the same uncommitted
 * transaction are deallocated immediately and never touch the queue — only
 * old-txn nodes are deferred. So the deferred-free queue only fills when
 * *committed* data is modified, which is what the delete storm below drives. */
static void create_and_commit(int n)
{
    for (int i = 0; i < n; i++) {
        char name[24]; snprintf(name, sizeof(name), "f%05d", i);
        TEST_ASSERT_EQ(bfs_fs_create_file(&g_fs, BFS_ROOT_INO, name, (uint8_t)strlen(name), NULL), BFS_OK);
    }
    TEST_ASSERT_EQ(bfs_fs_sync(&g_fs), BFS_OK);
}

/* Delete all n committed files under a small queue cap. Each delete COWs OLD-txn
 * dir/inode nodes, so the queue fills and the entry-point reserve must
 * commit-drain mid-storm. Asserts every delete succeeds (no overflow) and that
 * the reserve actually fired many commits (proof the queue truly filled — the
 * test isn't vacuous). Restores the full cap before returning. */
static void delete_storm(int n)
{
    g_fs.pending_frees_cap = SMALL_CAP;
    uint64_t txn_before = g_fs.live_txn_id;
    for (int i = 0; i < n; i++) {
        char name[24]; snprintf(name, sizeof(name), "f%05d", i);
        TEST_ASSERT_EQ(bfs_fs_delete_file(&g_fs, BFS_ROOT_INO, name, (uint8_t)strlen(name)), BFS_OK);
    }
    /* At least one commit must have fired DURING the deletes (before the sync
     * below) — only the reserve commits there, so this proves the queue actually
     * reached the drain threshold rather than the test passing vacuously. */
    TEST_ASSERT(g_fs.live_txn_id > txn_before);
    TEST_ASSERT_EQ(bfs_fs_sync(&g_fs), BFS_OK);
    g_fs.pending_frees_cap = BFS_PENDING_FREES_MAX;
}

/* (1)+(2)+(3): a committed tree mass-deleted under a small cap fills the queue
 * and forces the reserve to drain repeatedly; no op overflows, and free space
 * round-trips across settled cycles — a dropped (#41) block on each storm would
 * make it strictly decrease cycle over cycle. */
static void test_small_cap_delete_storm_no_leak(void)
{
    setup();
    const int N = 2000;
    uint64_t prev_free = 0;
    for (int cycle = 0; cycle < 4; cycle++) {
        create_and_commit(N);
        delete_storm(N);
        uint64_t f = available_free_blocks();
        if (cycle >= 2)                           /* let the free tree settle */
            TEST_ASSERT_EQ(f, prev_free);
        prev_free = f;
    }
    teardown();
}

/* (1)+(3) with snapshots enabled: the btree defer path is NOT has_snapshots
 * gated, so the fill/fix must hold on snapshot volumes too. */
static void test_small_cap_delete_storm_snapshots(void)
{
    setup();
    TEST_ASSERT_EQ(bfs_snapshot_create(&g_fs, "snap0"), BFS_OK);
    TEST_ASSERT(g_fs.has_snapshots);
    const int N = 1500;
    uint64_t prev_free = 0;
    for (int cycle = 0; cycle < 4; cycle++) {
        create_and_commit(N);
        delete_storm(N);
        uint64_t f = available_free_blocks();
        if (cycle >= 2)
            TEST_ASSERT_EQ(f, prev_free);
        prev_free = f;
    }
    teardown();
}

/* Build a fragmented dir tree (N entries, every other deleted), compact it with
 * the given queue cap, sync, verify every survivor still resolves, and report
 * the resulting free-block count. With no leak the count is independent of the
 * cap — that is the differential oracle the test below relies on. */
static void compact_fragmented(uint32_t cap, uint32_t *free_after_out)
{
    setup();
    const int N = 800;
    for (int i = 0; i < N; i++) {
        char name[24]; snprintf(name, sizeof(name), "c%05d", i);
        TEST_ASSERT_EQ(bfs_fs_create_file(&g_fs, BFS_ROOT_INO, name, (uint8_t)strlen(name), NULL), BFS_OK);
    }
    /* Delete every other entry to drop utilisation below the 90% threshold. */
    for (int i = 0; i < N; i += 2) {
        char name[24]; snprintf(name, sizeof(name), "c%05d", i);
        TEST_ASSERT_EQ(bfs_fs_delete_file(&g_fs, BFS_ROOT_INO, name, (uint8_t)strlen(name)), BFS_OK);
    }
    TEST_ASSERT_EQ(bfs_fs_sync(&g_fs), BFS_OK);

    g_fs.pending_frees_cap = cap;
    TEST_ASSERT_EQ(bfs_fs_compact_tree(&g_fs, &g_fs.dir_tree.tree), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_sync(&g_fs), BFS_OK);

    /* Every surviving entry must still resolve through the rebuilt tree. */
    for (int i = 1; i < N; i += 2) {
        char name[24]; snprintf(name, sizeof(name), "c%05d", i);
        uint32_t ino, type;
        TEST_ASSERT_EQ(bfs_dir_lookup(&g_fs.dir_tree, BFS_ROOT_INO, name,
                                      (uint8_t)strlen(name), &ino, &type), BFS_OK);
    }
    *free_after_out = g_fs.freespace.total_free;
    teardown();
}

/* (4): compaction's post-commit old-node mass-free must reclaim EVERYTHING even
 * when the old tree has more nodes than the queue holds (forcing the mid-walk
 * drain). Differential oracle: a tiny cap must reclaim exactly as much as a full
 * cap that never drains mid-walk; a #41-style drop would leave the tiny-cap run
 * with strictly less free space. (Isolates the leak from compaction's own
 * constant COW overhead, which is identical in both runs.) */
static void test_compaction_mass_free_no_leak(void)
{
    uint32_t free_full = 0, free_small = 0;
    compact_fragmented(BFS_PENDING_FREES_MAX, &free_full);  /* never drains mid-walk */
    compact_fragmented(8, &free_small);                     /* must drain mid-walk repeatedly */
    TEST_ASSERT_EQ(free_small, free_full);
}

/* (5) negative control / oracle: with the reserve deliberately bypassed (direct
 * btree delete, not a namespace wrapper) and the queue full, a COW delete that
 * frees OLD nodes must report BFS_ERR_AGAIN via the latch — NOT return OK with a
 * silently dropped block. Proves the overflow is now loud, and that the harness
 * can actually drive the queue to full (so the other tests aren't vacuous). */
static void test_overflow_is_loud_not_silent(void)
{
    setup();

    /* Build an inode tree deep enough (>= 2 levels) that a delete COWs interior
     * nodes, then COMMIT so those nodes belong to an older transaction — only
     * old-txn nodes are deferred; current-txn nodes are freed immediately. */
    const int N = 2000;
    for (int i = 1; i <= N; i++) {
        bfs_inode_t in; memset(&in, 0, sizeof in);
        in.inode_nr   = bfs_be32((uint32_t)i);
        in.type       = bfs_be32(BFS_INODE_FILE);
        in.link_count = bfs_be32(1);
        TEST_ASSERT_EQ(bfs_inode_write(&g_fs.inode_tree, (uint32_t)i, &in), BFS_OK);
    }
    TEST_ASSERT_EQ(bfs_fs_sync(&g_fs), BFS_OK);   /* nodes are now old-txn */

    /* Simulate a full deferred-free queue (exactly the #41 condition), bypassing
     * the entry-point reserve. */
    g_fs.pending_frees_cap = 64;
    g_fs.pending_count     = 64;

    /* The delete COWs old interior nodes; every old-node defer hits the full
     * queue. The latch must surface the retryable error rather than dropping it. */
    bfs_err_t r = bfs_inode_delete(&g_fs.inode_tree, 1000);
    TEST_ASSERT_EQ(r, BFS_ERR_AGAIN);

    /* Discard the intentionally-degraded queue state before teardown's sync so
     * it does not try to drain the dummy entries. */
    g_fs.pending_count = 0;
    teardown();
}

static bool free_tree_holds(bfs_blk_t blk)
{
    uint32_t key = bfs_be32(blk), found_key, found_len;
    if (bfs_btree_search_floor(&g_fs.freespace.tree, &key, &found_key, &found_len) != BFS_OK)
        return false;
    return blk - bfs_be32(found_key) < bfs_be32(found_len);
}

/* Emergency pool blocks retired together with other blocks must return to
 * the pool. Freed as a batch or a range they would enter the free tree, and
 * with the pool short the post-publication reclaim can retire every free tree
 * root it rewrites without ever settling. */
static void test_pending_pool_blocks_return_to_pool(void)
{
    setup();
    TEST_ASSERT_EQ(bfs_fs_sync(&g_fs), BFS_OK);
    bfs_superblock_t *sb = g_fs.freespace.sb;
    uint32_t active = bfs_be32(sb->emergency_count);
    TEST_ASSERT(active >= 2);

    /* An ordinary block beside a pool block, allocated in an earlier
     * transaction: an unchanged free tree root keeps the commit below off the
     * sealed path, so the blocks are reclaimed after publication. */
    bfs_blk_t goal = bfs_be32(sb->emergency_pool[active - 1]) + 1;
    bfs_blk_t neighbour = bfs_freespace_alloc_data(&g_fs.freespace, 1, goal);
    TEST_ASSERT(neighbour != BFS_BLK_NULL);
    TEST_ASSERT(!bfs_freespace_pool_block(&g_fs.freespace, neighbour));
    TEST_ASSERT_EQ(bfs_fs_sync(&g_fs), BFS_OK);

    /* Take two pool blocks as COW paths do, then retire all three blocks in
     * one transaction. */
    active = bfs_be32(sb->emergency_count);
    TEST_ASSERT(active >= 2);
    bfs_blk_t first = bfs_be32(sb->emergency_pool[active - 1]);
    bfs_blk_t second = bfs_be32(sb->emergency_pool[active - 2]);
    sb->emergency_count = bfs_be32(active - 2);
    bfs_blk_t *pending = bfs_fs_pending_items(&g_fs);
    pending[g_fs.pending_count++] = first;
    pending[g_fs.pending_count++] = second;
    pending[g_fs.pending_count++] = neighbour;

    TEST_ASSERT_EQ(bfs_fs_sync(&g_fs), BFS_OK);
    TEST_ASSERT_EQ(g_fs.pending_count, 0);
    TEST_ASSERT_EQ(bfs_be32(sb->emergency_count), active);
    TEST_ASSERT(!free_tree_holds(first));
    TEST_ASSERT(!free_tree_holds(second));
    TEST_ASSERT(free_tree_holds(neighbour));
    TEST_ASSERT_EQ(bfs_fs_unmount(&g_fs), BFS_OK);

    bfs_fs_t check;
    bfs_fsck_report_t report = {0};
    TEST_ASSERT_EQ(bfs_fs_mount_readonly(&check, g_bio), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_check(&check, false, &report), BFS_OK);
    TEST_ASSERT_EQ(report.errors, 0);
    TEST_ASSERT_EQ(report.leaked_blocks, 0);
    bfs_fs_unmount(&check);
    bfs_bio_close(g_bio);
    g_bio = NULL;
    unlink(TEST_IMG);
}

#define STRESS_BLK_SIZE  1024
#define STRESS_BLK_COUNT 102400     /* 100 MB */

static uint32_t g_random;

static uint32_t next_random(void)
{
    g_random = g_random * 1103515245u + 12345u;
    return g_random >> 8;
}

static void stress_setup(void)
{
    g_bio = bio_emu_create(TEST_IMG, STRESS_BLK_SIZE, STRESS_BLK_COUNT);
    TEST_ASSERT(g_bio != NULL);
    TEST_ASSERT_EQ(bfs_fs_format(g_bio, "Stress", 0), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_mount(&g_fs, g_bio), BFS_OK);
    g_random = 1;
}

/* Take single blocks with gaps between them, so that each adds an extent to
 * the free tree, and commit now and then. */
static void fragment_free_space(uint8_t *used, uint32_t blocks)
{
    uint32_t held = 0;
    for (bfs_blk_t goal = 100; held < blocks; goal += 2u + next_random() % 2u) {
        bfs_blk_t blk = bfs_freespace_alloc_data(&g_fs.freespace, 1, goal);
        TEST_ASSERT(blk != BFS_BLK_NULL);
        used[blk] = 1;
        held++;
        if (held % 500 == 0) TEST_ASSERT_EQ(bfs_fs_sync(&g_fs), BFS_OK);
    }
}

/* The blocks taken belong to no file, so the check counts exactly those. */
static void stress_teardown(uint32_t held)
{
    TEST_ASSERT_EQ(bfs_fs_unmount(&g_fs), BFS_OK);
    bfs_fs_t check;
    bfs_fsck_report_t report = {0};
    TEST_ASSERT_EQ(bfs_fs_mount_readonly(&check, g_bio), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_check(&check, false, &report), BFS_OK);
    TEST_ASSERT_EQ(report.errors, 0);
    TEST_ASSERT_EQ(report.leaked_blocks, held);
    bfs_fs_unmount(&check);
    bfs_bio_close(g_bio);
    g_bio = NULL;
    unlink(TEST_IMG);
}

/* With more than one free-tree leaf, a reserve refill and the block freed
 * used to touch different leaves in each pass after the publication. One of
 * them was retired again every time, until the commit gave up. */
static void test_reclaim_settles_with_many_leaves(void)
{
    stress_setup();
    uint8_t *used = calloc(STRESS_BLK_COUNT, 1);
    TEST_ASSERT(used != NULL);
    uint32_t held = 3000;
    fragment_free_space(used, held);
    for (uint32_t commit = 0; commit < 400; commit++) {
        for (uint32_t i = 1u + next_random() % 40u; i > 0; i--) {
            bfs_blk_t blk = 100u + next_random() % (STRESS_BLK_COUNT - 200u);
            if (used[blk]) {
                TEST_ASSERT_EQ(bfs_fs_queue_pending_free(&g_fs, blk), BFS_OK);
                used[blk] = 0;
                held--;
                continue;
            }
            blk = bfs_freespace_alloc_data(&g_fs.freespace, 1, blk);
            TEST_ASSERT(blk != BFS_BLK_NULL && !used[blk]);
            used[blk] = 1;
            held++;
        }
        TEST_ASSERT_EQ(bfs_fs_sync(&g_fs), BFS_OK);
        TEST_ASSERT_EQ(g_fs.pending_count, 0);
    }
    TEST_ASSERT(g_fs.freespace.tree.height >= 2);
    free(used);
    stress_teardown(held);
}

/* A leaf that is never written again keeps its pool block. A growing free
 * tree used to take the whole pool that way, and then commits ran out of
 * space on a nearly empty volume. */
static void test_growing_free_tree_keeps_the_pool(void)
{
    stress_setup();
    uint8_t *used = calloc(STRESS_BLK_COUNT, 1);
    TEST_ASSERT(used != NULL);
    uint32_t held = 25000;
    fragment_free_space(used, held);
    TEST_ASSERT(bfs_be32(g_fs.freespace.sb->emergency_count) >=
                BFS_EMERGENCY_POOL_SIZE / 2u);
    free(used);
    stress_teardown(held);
}

TEST_SUITE_BEGIN("Pending-Free Queue (#41)")
    TEST_RUN(test_small_cap_delete_storm_no_leak);
    TEST_RUN(test_small_cap_delete_storm_snapshots);
    TEST_RUN(test_compaction_mass_free_no_leak);
    TEST_RUN(test_overflow_is_loud_not_silent);
    TEST_RUN(test_pending_pool_blocks_return_to_pool);
    TEST_RUN(test_reclaim_settles_with_many_leaves);
    TEST_RUN(test_growing_free_tree_keeps_the_pool);
TEST_SUITE_END()
