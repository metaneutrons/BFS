/* SPDX-License-Identifier: MPL-2.0 */
/* An insert right after a lookup that found no entry with the name's hash
 * skips its own search only while the tree is unchanged. */

#include "test_harness.h"
#include "bfs_alloc.h"
#include "bfs_btree_internal.h"
#include "bfs_cache.h"
#include "bfs_dir.h"
#include "block_device_emu.h"

#include <string.h>
#include <unistd.h>

#define EMPTY_IMAGE "test_dir_empty_hash.img"
#define EMPTY_BLOCK_SIZE 4096u
#define EMPTY_BLOCK_COUNT 4096u
#define EMPTY_CACHE_SLOTS 64u
#define EMPTY_PARENT 10u
#define EMPTY_OTHER_PARENT 11u

typedef struct {
    bfs_bio_t *device;
    bfs_cache_t cache;
    bfs_freespace_t space;
    bfs_dir_tree_t dirs;
} empty_fixture_t;

static uint32_t compare_calls;
static const bfs_btree_ops_t *compare_base_ops;

static int counted_compare(const void *left, const void *right)
{
    compare_calls++;
    return compare_base_ops->key_compare(left, right);
}

static void fixture_open(empty_fixture_t *f)
{
    memset(f, 0, sizeof(*f));
    (void)unlink(EMPTY_IMAGE);
    f->device = bio_emu_create(EMPTY_IMAGE, EMPTY_BLOCK_SIZE, EMPTY_BLOCK_COUNT);
    TEST_ASSERT(f->device != NULL);
    TEST_ASSERT_EQ(bfs_cache_init(&f->cache, f->device, EMPTY_CACHE_SLOTS), BFS_OK);
    TEST_ASSERT_EQ(bfs_freespace_init(&f->space, &f->cache.bio, BFS_BLK_NULL, 1), BFS_OK);
    TEST_ASSERT_EQ(bfs_freespace_add(&f->space, 2, EMPTY_BLOCK_COUNT - 2), BFS_OK);
    TEST_ASSERT_EQ(bfs_freespace_refill_reserve(&f->space), BFS_OK);
    TEST_ASSERT_EQ(bfs_dir_init(&f->dirs, &f->cache.bio,
                                bfs_freespace_allocator(&f->space),
                                BFS_BLK_NULL, 1), BFS_OK);
}

static void fixture_close(empty_fixture_t *f)
{
    bfs_cache_destroy(&f->cache);
    bfs_bio_close(f->device);
    (void)unlink(EMPTY_IMAGE);
}

static void insert_some(empty_fixture_t *f, uint32_t parent, uint32_t count)
{
    char name[16];
    for (uint32_t i = 0; i < count; i++) {
        /* Constant format; "entry" plus four digits fits the buffer. */
        int len = snprintf(name, sizeof(name), "entry%04u", (unsigned)i); /* Flawfinder: ignore */
        TEST_ASSERT_EQ(bfs_dir_insert(&f->dirs, parent, name, (uint8_t)len,
                                      100 + i, BFS_INODE_FILE), BFS_OK);
    }
}

static void counted_insert(empty_fixture_t *f, const char *name, uint32_t ino,
                           uint32_t *calls_out)
{
    compare_base_ops = f->dirs.tree.ops;
    bfs_btree_ops_t counted = *compare_base_ops;
    counted.key_compare = counted_compare;
    f->dirs.tree.ops = &counted;
    compare_calls = 0;
    TEST_ASSERT_EQ(bfs_dir_insert(&f->dirs, EMPTY_PARENT, name,
                                  (uint8_t)strnlen(name, UINT8_MAX), ino,
                                  BFS_INODE_FILE), BFS_OK);
    f->dirs.tree.ops = compare_base_ops;
    *calls_out = compare_calls;
}

/* A lookup miss is remembered, and the insert after it finds the entry. */
static void test_miss_then_insert(void)
{
    empty_fixture_t f;
    fixture_open(&f);
    insert_some(&f, EMPTY_PARENT, 200);
    TEST_ASSERT_EQ(bfs_dir_lookup(&f.dirs, EMPTY_PARENT, "fresh", 5, NULL, NULL),
                   BFS_ERR_NOTFOUND);
    TEST_ASSERT(f.dirs.empty_valid);
    TEST_ASSERT_EQ(f.dirs.empty_hash, bfs_dir_name_hash("fresh", 5));
    TEST_ASSERT_EQ(bfs_dir_insert(&f.dirs, EMPTY_PARENT, "fresh", 5, 999,
                                  BFS_INODE_FILE), BFS_OK);
    uint32_t ino = 0;
    TEST_ASSERT_EQ(bfs_dir_lookup(&f.dirs, EMPTY_PARENT, "FRESH", 5, &ino, NULL), BFS_OK);
    TEST_ASSERT_EQ(ino, 999);
    TEST_ASSERT_EQ(bfs_dir_insert(&f.dirs, EMPTY_PARENT, "Fresh", 5, 1000,
                                  BFS_INODE_FILE), BFS_ERR_EXISTS);
    fixture_close(&f);
}

/* An insert between the miss and the second insert changes the generation,
 * so a case variant of the name is still caught as a duplicate. */
static void test_change_between_miss_and_insert(void)
{
    empty_fixture_t f;
    fixture_open(&f);
    insert_some(&f, EMPTY_PARENT, 50);
    TEST_ASSERT_EQ(bfs_dir_lookup(&f.dirs, EMPTY_PARENT, "twin", 4, NULL, NULL),
                   BFS_ERR_NOTFOUND);
    TEST_ASSERT_EQ(bfs_dir_insert(&f.dirs, EMPTY_PARENT, "TWIN", 4, 500,
                                  BFS_INODE_FILE), BFS_OK);
    TEST_ASSERT_EQ(bfs_dir_insert(&f.dirs, EMPTY_PARENT, "twin", 4, 501,
                                  BFS_INODE_FILE), BFS_ERR_EXISTS);
    fixture_close(&f);
}

/* The memo is bound to its owner: the same name in another directory, and a
 * remove and re-insert in between, both still search. */
static void test_other_owner_and_remove(void)
{
    empty_fixture_t f;
    fixture_open(&f);
    TEST_ASSERT_EQ(bfs_dir_insert(&f.dirs, EMPTY_OTHER_PARENT, "same", 4, 70,
                                  BFS_INODE_FILE), BFS_OK);
    TEST_ASSERT_EQ(bfs_dir_lookup(&f.dirs, EMPTY_PARENT, "same", 4, NULL, NULL),
                   BFS_ERR_NOTFOUND);
    TEST_ASSERT_EQ(bfs_dir_insert(&f.dirs, EMPTY_OTHER_PARENT, "SAME", 4, 71,
                                  BFS_INODE_FILE), BFS_ERR_EXISTS);
    TEST_ASSERT_EQ(bfs_dir_insert(&f.dirs, EMPTY_PARENT, "same", 4, 72,
                                  BFS_INODE_FILE), BFS_OK);
    TEST_ASSERT_EQ(bfs_dir_remove(&f.dirs, EMPTY_PARENT, "same", 4), BFS_OK);
    TEST_ASSERT_EQ(bfs_dir_lookup(&f.dirs, EMPTY_PARENT, "same", 4, NULL, NULL),
                   BFS_ERR_NOTFOUND);
    TEST_ASSERT_EQ(bfs_dir_insert(&f.dirs, EMPTY_PARENT, "same", 4, 73,
                                  BFS_INODE_FILE), BFS_OK);
    fixture_close(&f);
}

/* The insert after a miss does less key comparing than one whose memo a
 * change to the tree in between has voided. Cache traffic that leaves the
 * tree alone, as the inode publish of a create does, keeps the memo. */
static void test_memo_skips_search(void)
{
    empty_fixture_t f;
    fixture_open(&f);
    insert_some(&f, EMPTY_PARENT, 300);
    TEST_ASSERT_EQ(bfs_dir_lookup(&f.dirs, EMPTY_PARENT, "alpha", 5, NULL, NULL),
                   BFS_ERR_NOTFOUND);
    bfs_cache_invalidate(&f.cache);
    TEST_ASSERT(f.dirs.empty_valid);
    uint32_t fast = 0;
    counted_insert(&f, "alpha", 800, &fast);

    TEST_ASSERT_EQ(bfs_dir_lookup(&f.dirs, EMPTY_PARENT, "omega", 5, NULL, NULL),
                   BFS_ERR_NOTFOUND);
    TEST_ASSERT_EQ(bfs_dir_insert(&f.dirs, EMPTY_OTHER_PARENT, "x", 1, 802,
                                  BFS_INODE_FILE), BFS_OK);
    uint32_t slow = 0;
    counted_insert(&f, "omega", 801, &slow);
    TEST_ASSERT(slow > fast);
    fixture_close(&f);
}

/* Reinitializing the tree drops the memo. */
static void test_init_drops_memo(void)
{
    empty_fixture_t f;
    fixture_open(&f);
    insert_some(&f, EMPTY_PARENT, 10);
    TEST_ASSERT_EQ(bfs_dir_lookup(&f.dirs, EMPTY_PARENT, "beta", 4, NULL, NULL),
                   BFS_ERR_NOTFOUND);
    TEST_ASSERT(f.dirs.empty_valid);
    bfs_blk_t root = f.dirs.tree.root;
    TEST_ASSERT_EQ(bfs_dir_init(&f.dirs, &f.cache.bio,
                                bfs_freespace_allocator(&f.space), root, 1), BFS_OK);
    TEST_ASSERT(!f.dirs.empty_valid);
    fixture_close(&f);
}

TEST_SUITE_BEGIN("Directory empty-hash memo")
    TEST_RUN(test_miss_then_insert);
    TEST_RUN(test_change_between_miss_and_insert);
    TEST_RUN(test_other_owner_and_remove);
    TEST_RUN(test_memo_skips_search);
    TEST_RUN(test_init_drops_memo);
TEST_SUITE_END()
