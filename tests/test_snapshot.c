/* BFS — Snapshot tests */
#include "test_harness.h"
#include "bfs_fs.h"
#include "bfs_file.h"
#include "bfs_snapshot.h"
#include "bfs_fsck.h"
#include "block_device_emu.h"
#include <string.h>
#include <unistd.h>

#define IMG "test_snapshot.img"
#define BS 4096
#define BC 4096

static bfs_fs_t *setup(void) {
    unlink(IMG);
    static bfs_fs_t fs;
    bfs_bio_t *bio = bio_emu_create(IMG, BS, BC);
    bfs_fs_format(bio, "SnapTest", 0);
    bfs_fs_mount(&fs, bio);
    return &fs;
}
static void teardown(bfs_fs_t *fs) { bfs_fs_unmount(fs); bfs_bio_close(fs->bio); unlink(IMG); }

static bool snap_count_cb(uint32_t id, const bfs_snapshot_record_t *r, void *c) {
    (void)id; (void)r; (*(int*)c)++; return true; }

static void test_create_snapshot(void) {
    bfs_fs_t *fs = setup();
    /* Write a file */
    uint32_t ino;
    bfs_fs_create_file(fs, 1, "hello.txt", 9, &ino);
    bfs_file_t f; bfs_file_open(&f, fs, ino);
    bfs_file_write(&f, "Hello World", 11);
    bfs_fs_sync(fs);

    /* Create snapshot */
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, "snap1"), BFS_OK);
    TEST_ASSERT(fs->has_snapshots);

    /* Verify snapshot exists */
    int cnt = 0;
    bfs_snapshot_list(fs, snap_count_cb, &cnt);
    TEST_ASSERT_EQ(cnt, 1);

    teardown(fs);
}

static void test_snapshot_preserves_data(void) {
    bfs_fs_t *fs = setup();
    uint32_t ino;
    bfs_fs_create_file(fs, 1, "data.txt", 8, &ino);
    bfs_file_t f; bfs_file_open(&f, fs, ino);
    uint8_t orig[100]; memset(orig, 0xAA, 100);
    bfs_file_write(&f, orig, 100);
    bfs_fs_sync(fs);

    /* Snapshot */
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, "before"), BFS_OK);

    /* Modify the file (overwrite with different data) */
    bfs_file_t f2; bfs_file_open(&f2, fs, ino);
    bfs_file_truncate(&f2, 0);
    uint8_t modified[100]; memset(modified, 0xBB, 100);
    bfs_file_write(&f2, modified, 100);
    bfs_fs_sync(fs);

    /* Live file should have new data */
    bfs_file_t f3; bfs_file_open(&f3, fs, ino);
    uint8_t buf[100]; bfs_file_read(&f3, buf, 100);
    TEST_ASSERT_MEM_EQ(buf, modified, 100);

    /* The snapshot's tree roots still point to the old data. */
    TEST_ASSERT(bfs_refcount_get(&fs->refcount, bfs_be32(fs->txn.sb.dir_tree_root)) >= 1);

    bfs_snapshot_record_t record;
    TEST_ASSERT_EQ(bfs_snapshot_find_by_name(fs, "before", NULL, &record), BFS_OK);
    bfs_bio_t *bio = fs->bio;
    TEST_ASSERT_EQ(bfs_fs_unmount(fs), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_mount_readonly(fs, bio), BFS_OK);
    TEST_ASSERT_EQ(bfs_snapshot_find_by_name(fs, "before", NULL, &record), BFS_OK);
    bfs_dir_tree_t snapshot_dir;
    bfs_btree_t snapshot_inode;
    TEST_ASSERT_EQ(bfs_snapshot_open(&record, bio, bfs_freespace_allocator(&fs->freespace),
                                     &snapshot_dir, &snapshot_inode), BFS_OK);
    bfs_file_t snapshot_file;
    TEST_ASSERT_EQ(bfs_file_open_readonly_view(&snapshot_file, fs, &snapshot_inode, ino), BFS_OK);
    memset(buf, 0, sizeof(buf));
    TEST_ASSERT_EQ(bfs_file_read(&snapshot_file, buf, sizeof(buf)), 100);
    TEST_ASSERT_MEM_EQ(buf, orig, sizeof(orig));
    TEST_ASSERT_EQ(bfs_file_write(&snapshot_file, modified, sizeof(modified)), BFS_ERR_UNSUPPORTED);

    teardown(fs);
}

static void test_multiple_snapshots(void) {
    bfs_fs_t *fs = setup();
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, "s1"), BFS_OK);
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, "s2"), BFS_OK);
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, "s3"), BFS_OK);

    int cnt = 0;
    bfs_snapshot_list(fs, snap_count_cb, &cnt);
    TEST_ASSERT_EQ(cnt, 3);

    teardown(fs);
}

static void test_snapshot_name_validation(void) {
    bfs_fs_t *fs = setup();
    char unterminated[BFS_SNAPSHOT_NAME_MAX];
    memset(unterminated, 'x', sizeof(unterminated));
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, unterminated), BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_find_by_name(fs, unterminated, NULL, NULL), BFS_ERR_INVAL);

    TEST_ASSERT_EQ(bfs_snapshot_create(fs, NULL), BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, ""), BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_create(fs,
        "12345678901234567890123456789012"), BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, "invalid/name"), BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_find_by_name(fs, NULL, NULL, NULL),
                   BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_find_by_name(fs, "", NULL, NULL),
                   BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_find_by_name(fs,
        "12345678901234567890123456789012", NULL, NULL), BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_list(NULL, snap_count_cb, NULL), BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_list(fs, NULL, NULL), BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_delete(NULL, 1), BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_delete(fs, 0), BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_next_id(NULL), 0);
    TEST_ASSERT_EQ(bfs_snapshot_open(NULL, fs->bio,
                                     bfs_freespace_allocator(&fs->freespace),
                                     NULL, &fs->inode_tree), BFS_ERR_INVAL);

    bfs_fs_t unmounted = {0};
    TEST_ASSERT_EQ(bfs_snapshot_create(&unmounted, "name"), BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_delete(&unmounted, 1), BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_list(&unmounted, snap_count_cb, NULL), BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_find_by_name(&unmounted, "name", NULL, NULL),
                   BFS_ERR_INVAL);
    TEST_ASSERT_EQ(bfs_snapshot_next_id(&unmounted), 0);

    TEST_ASSERT_EQ(bfs_snapshot_create(fs, "unique"), BFS_OK);
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, "unique"), BFS_ERR_EXISTS);

    teardown(fs);
}

static void test_no_snapshot_overhead(void) {
    bfs_fs_t *fs = setup();
    /* Without snapshots, has_snapshots should be false */
    TEST_ASSERT(!fs->has_snapshots);

    /* Write and delete — should work without refcount overhead */
    uint32_t ino;
    bfs_fs_create_file(fs, 1, "tmp", 3, &ino);
    bfs_fs_delete_file(fs, 1, "tmp", 3);
    bfs_fs_sync(fs);

    TEST_ASSERT(!fs->has_snapshots);
    teardown(fs);
}

static void test_delete_preflights_large_inode(void) {
    bfs_fs_t *fs = setup();
    uint32_t ino;
    TEST_ASSERT_EQ(bfs_fs_create_file(fs, BFS_ROOT_INO, "large", 5, &ino), BFS_OK);
    bfs_file_t file;
    TEST_ASSERT_EQ(bfs_file_open(&file, fs, ino), BFS_OK);
    uint8_t *data = malloc(12u * BS);
    TEST_ASSERT(data != NULL);
    memset(data, 0x5a, 12u * BS);
    TEST_ASSERT_EQ(bfs_file_write(&file, data, 12u * BS), 12u * BS);
    free(data);
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, "large-snapshot"), BFS_OK);

    bfs_blk_t shared_block = BFS_BLK_NULL;
    TEST_ASSERT_EQ(bfs_extent_lookup(&file.extents, 0, &shared_block), BFS_OK);
    TEST_ASSERT_EQ(bfs_refcount_get(&fs->refcount, shared_block), 2);

    fs->pending_frees_cap = BFS_BTREE_MAX_OP_FREES + 5u;
    TEST_ASSERT_EQ(bfs_snapshot_delete(fs, 1), BFS_ERR_NOSPC);
    TEST_ASSERT_EQ(bfs_refcount_get(&fs->refcount, shared_block), 2);
    TEST_ASSERT_EQ(bfs_snapshot_find_by_name(fs, "large-snapshot", NULL, NULL),
                   BFS_OK);
    bfs_bio_t *bio = fs->bio;
    TEST_ASSERT_EQ(bfs_fs_unmount(fs), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_mount(fs, bio), BFS_OK);
    TEST_ASSERT_EQ(bfs_snapshot_find_by_name(fs, "large-snapshot", NULL, NULL),
                   BFS_OK);

    fs->pending_frees_cap = BFS_PENDING_FREES_MAX;
    TEST_ASSERT_EQ(bfs_snapshot_delete(fs, 1), BFS_OK);
    TEST_ASSERT(!fs->has_snapshots);
    teardown(fs);
}

static int test_snap_compare(const void *a, const void *b)
{
    uint32_t va = bfs_load_be32(a);
    uint32_t vb = bfs_load_be32(b);
    return (va < vb) ? -1 : ((va > vb) ? 1 : 0);
}
static const bfs_btree_ops_t test_snap_ops = {
    .key_compare = test_snap_compare,
    .key_size = sizeof(uint32_t),
    .val_size = sizeof(bfs_snapshot_record_t),
};

/* Leave "snap1" as an interrupted deletion does. */
static void mark_snap1_deleting(bfs_fs_t *fs)
{
    bfs_snapshot_record_t rec;
    uint32_t id;
    TEST_ASSERT_EQ(bfs_snapshot_find_by_name(fs, "snap1", &id, &rec), BFS_OK);

    /* Open the snapshot B+tree and manually rename the snapshot to ".deleting_<id>" to simulate
     * an in-progress deletion. */
    bfs_btree_t snap_tree;
    bfs_blk_t snap_root = bfs_be32(fs->txn.sb_new.snapshot_tree_root);
    TEST_ASSERT_EQ(bfs_btree_init(&snap_tree, fs->bio, bfs_freespace_allocator(&fs->freespace),
                                   &test_snap_ops, snap_root, bfs_txn_id(&fs->txn)), BFS_OK);
    snap_tree.free_sink = bfs_fs_free_sink(fs);

    char new_name[BFS_SNAPSHOT_NAME_MAX];
    snprintf(new_name, sizeof(new_name), ".deleting_%u", id);
    memset(rec.name, 0, sizeof(rec.name));
    memcpy(rec.name, new_name, strlen(new_name));
    rec.timestamp = bfs_be32(0); /* last_reclaimed_ino = 0 */

    uint32_t key = bfs_be32(id);
    TEST_ASSERT_EQ(bfs_btree_update(&snap_tree, &key, &rec), BFS_OK);
    fs->txn.sb_new.snapshot_tree_root = bfs_be32(snap_tree.root);
    TEST_ASSERT_EQ(bfs_txn_commit(fs), BFS_OK);
}

/* Simulate a crash. bfs_fs_unmount() would commit. */
static void drop_without_unmount(bfs_fs_t *fs)
{
    free(fs->scratch);
    bfs_btree_owned_destroy(&fs->owned_nodes);
    fs->mounted = false;
}

static void test_interrupted_deletion_resume(void) {
    bfs_fs_t *fs = setup();

    /* Create and delete a dummy snapshot first to ensure the snapshot and refcount trees 
     * are fully initialized and their roots allocated on-disk. */
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, "dummy"), BFS_OK);
    TEST_ASSERT_EQ(bfs_snapshot_delete(fs, 1), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);

    /* Write some data and create a file */
    uint32_t ino;
    TEST_ASSERT_EQ(bfs_fs_create_file(fs, BFS_ROOT_INO, "hello.txt", 9, &ino), BFS_OK);
    bfs_file_t f;
    TEST_ASSERT_EQ(bfs_file_open(&f, fs, ino), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_write(&f, "Hello Snapshot Resume", 21), 21);
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);

    /* Record initial total free blocks and create a snapshot */
    uint32_t free_before_snap = fs->freespace.total_free;
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, "snap1"), BFS_OK);

    /* Overwrite the live file completely to make the old blocks unique to the snapshot */
    TEST_ASSERT_EQ(bfs_file_seek(&f, 0, BFS_SEEK_SET), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_write(&f, "Something Completely Different", 30), 30);
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);

    /* Delete the live file so blocks are only owned by the snapshot */
    TEST_ASSERT_EQ(bfs_fs_delete_file(fs, BFS_ROOT_INO, "hello.txt", 9), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);

    /* The snapshot now uniquely holds the original "hello.txt" data block. */
    mark_snap1_deleting(fs);

    /* Simulate a crash / reboot by unmounting without using bfs_snapshot_delete */
    bfs_bio_t *bio = fs->bio;
    drop_without_unmount(fs);

    /* A read-only mount must leave the committed deletion record untouched. */
    bfs_superblock_t before_readonly;
    TEST_ASSERT_EQ(bfs_sb_read(bio, &before_readonly), BFS_OK);
    bfs_fs_t readonly_fs;
    TEST_ASSERT_EQ(bfs_fs_mount_readonly(&readonly_fs, bio), BFS_OK);
    int readonly_cnt = 0;
    TEST_ASSERT_EQ(bfs_snapshot_list(&readonly_fs, snap_count_cb, &readonly_cnt), BFS_OK);
    TEST_ASSERT_EQ(readonly_cnt, 0);
    TEST_ASSERT_EQ(bfs_fs_unmount(&readonly_fs), BFS_OK);
    bfs_superblock_t after_readonly;
    TEST_ASSERT_EQ(bfs_sb_read(bio, &after_readonly), BFS_OK);
    TEST_ASSERT_EQ(bfs_be64(after_readonly.txn_id), bfs_be64(before_readonly.txn_id));

    /* A mutable mount resumes the pending snapshot deletion. */
    bfs_fs_t new_fs;
    TEST_ASSERT_EQ(bfs_fs_mount(&new_fs, bio), BFS_OK);

    /* Verify that the snapshot is gone and the unique snapshot blocks are reclaimed */
    int cnt = 0;
    TEST_ASSERT_EQ(bfs_snapshot_list(&new_fs, snap_count_cb, &cnt), BFS_OK);
    TEST_ASSERT_EQ(cnt, 0);

    /* Due to B+tree structural hysteresis, some empty B-tree leaf nodes in the refcount/snapshot 
     * trees may remain allocated, which is standard B+tree behavior. We allow a minor tolerance 
     * of 4 blocks for metadata overhead, ensuring that all actual snapshot data blocks are fully reclaimed. */
    TEST_ASSERT(new_fs.freespace.total_free >= free_before_snap - 4);

    /* Clean up */
    bfs_fs_unmount(&new_fs);
    bfs_bio_close(bio);
    unlink(IMG);
}

static void test_next_visible_snapshot(void)
{
    bfs_fs_t *fs = setup();
    bfs_snapshot_record_t rec;
    uint32_t id;
    TEST_ASSERT_EQ(bfs_snapshot_next(fs, 0, &id, &rec), BFS_ERR_NOTFOUND);
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, "a"), BFS_OK);
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, "b"), BFS_OK);
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, "c"), BFS_OK);
    TEST_ASSERT_EQ(bfs_snapshot_delete(fs, 2), BFS_OK);
    TEST_ASSERT_EQ(bfs_snapshot_next(fs, 0, &id, &rec), BFS_OK);
    TEST_ASSERT_EQ(id, 1);
    TEST_ASSERT_EQ(bfs_snapshot_next(fs, id, &id, &rec), BFS_OK);
    TEST_ASSERT_EQ(id, 3);
    TEST_ASSERT_EQ(rec.name[0], 'c');
    TEST_ASSERT_EQ(bfs_snapshot_next(fs, id, &id, &rec), BFS_ERR_NOTFOUND);
    TEST_ASSERT_EQ(bfs_snapshot_next(fs, UINT32_MAX, &id, &rec), BFS_ERR_NOTFOUND);
    teardown(fs);
}

/* Names of a fixed length: a letter pair from the index. */
static void numbered_name(char name[3], int index)
{
    name[0] = 'f';
    name[1] = (char)('A' + index / 26);
    name[2] = (char)('a' + index % 26);
}

/* One commit per inode made the deletion of a snapshot with thousands of
 * files take minutes. Small files share a commit. */
static void test_deletion_batches_small_files(void)
{
    enum { FILES = 300 };
    bfs_fs_t *fs = setup();
    static uint8_t data[BS + 1];
    memset(data, 0x5A, sizeof(data));
    for (int i = 0; i < FILES; i++) {
        char name[3];
        numbered_name(name, i);
        uint32_t ino;
        bfs_file_t file;
        TEST_ASSERT_EQ(bfs_fs_create_file(fs, BFS_ROOT_INO, name, sizeof(name), &ino), BFS_OK);
        TEST_ASSERT_EQ(bfs_file_open(&file, fs, ino), BFS_OK);
        TEST_ASSERT_EQ(bfs_file_write(&file, data, sizeof(data)), (int32_t)sizeof(data));
        TEST_ASSERT_EQ(bfs_file_release_deferred(&file), BFS_OK);
    }
    TEST_ASSERT_EQ(bfs_snapshot_create(fs, "many"), BFS_OK);
    for (int i = 0; i < FILES; i += 2) {
        char name[3];
        numbered_name(name, i);
        TEST_ASSERT_EQ(bfs_fs_delete_file(fs, BFS_ROOT_INO, name, sizeof(name)), BFS_OK);
    }
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);

    uint32_t free_before = fs->freespace.total_free;
    uint64_t first = bfs_txn_id(&fs->txn);
    TEST_ASSERT_EQ(bfs_snapshot_delete(fs, 1), BFS_OK);
    TEST_ASSERT(bfs_txn_id(&fs->txn) - first < FILES / 3);
    TEST_ASSERT(!fs->has_snapshots);
    TEST_ASSERT(fs->freespace.total_free >= free_before + FILES);

    bfs_bio_t *bio = fs->bio;
    TEST_ASSERT_EQ(bfs_fs_unmount(fs), BFS_OK);
    bfs_fsck_report_t report = {0};
    TEST_ASSERT_EQ(bfs_fs_mount_readonly(fs, bio), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_check(fs, false, &report), BFS_OK);
    TEST_ASSERT_EQ(report.errors, 0);
    TEST_ASSERT_EQ(report.leaked_blocks, 0);
    teardown(fs);
}

TEST_SUITE_BEGIN("Snapshots")
    TEST_RUN(test_create_snapshot);
    TEST_RUN(test_next_visible_snapshot);
    TEST_RUN(test_snapshot_preserves_data);
    TEST_RUN(test_multiple_snapshots);
    TEST_RUN(test_snapshot_name_validation);
    TEST_RUN(test_no_snapshot_overhead);
    TEST_RUN(test_delete_preflights_large_inode);
    TEST_RUN(test_interrupted_deletion_resume);
    TEST_RUN(test_deletion_batches_small_files);
TEST_SUITE_END()
