/*
 * BFS — Crash injection tests
 *
 * Simulates power loss at every possible write point during an operation,
 * then verifies the filesystem is still mountable and consistent.
 */

#include "test_harness.h"
#include "bfs_fs.h"
#include "bfs_file.h"
#include "bfs_fsck.h"
#include "block_device_emu.h"
#include <stdio.h>
#include <unistd.h>

#define TEST_IMG   "test_crash_inject.img"
#define BLK_SIZE   4096
#define BLK_COUNT  256

/* ── Crashable block device ────────────────────────────────── */

typedef struct {
    bfs_bio_t base;
    bfs_bio_t *inner;
    uint32_t writes_before_crash;
    uint32_t write_count;
    bool crashed;
} crashable_bio_t;

/* Freeze the durable prefix at the cut. The rest of the operation runs
 * against volatile blocks, so a successful write is still readable until
 * we abandon the instance. Each test uses one device at a time. */
static uint8_t volatile_blocks[BLK_COUNT][BLK_SIZE];
static bool volatile_valid[BLK_COUNT];

static bfs_err_t crash_read(bfs_bio_t *bio, bfs_blk_t blk, void *buf)
{
    crashable_bio_t *cb = (crashable_bio_t *)bio;
    if (blk >= BLK_COUNT) return BFS_ERR_INVAL;
    if (!volatile_valid[blk]) return bfs_bio_read(cb->inner, blk, buf);
    /* BIO callbacks read and write exactly one fixed-size block. */
    memcpy(buf, volatile_blocks[blk], BLK_SIZE); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
    return BFS_OK;
}

static bfs_err_t crash_write(bfs_bio_t *bio, bfs_blk_t blk, const void *buf)
{
    crashable_bio_t *cb = (crashable_bio_t *)bio;
    if (blk >= BLK_COUNT) return BFS_ERR_INVAL;
    if (++cb->write_count <= cb->writes_before_crash)
        return bfs_bio_write(cb->inner, blk, buf);
    cb->crashed = true;
    /* BIO callbacks read and write exactly one fixed-size block. */
    memcpy(volatile_blocks[blk], buf, BLK_SIZE); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
    volatile_valid[blk] = true;
    return BFS_OK;
}

static bfs_err_t crash_sync(bfs_bio_t *bio) {
    crashable_bio_t *cb = (crashable_bio_t *)bio;
    if (cb->crashed) return BFS_OK;
    return bfs_bio_sync(cb->inner);
}
static void crash_close(bfs_bio_t *bio) { (void)bio; }

static const bfs_bio_ops_t crash_ops = {
    .read_block = crash_read, .write_block = crash_write,
    .sync = crash_sync, .close = crash_close,
};

static void crashable_init(crashable_bio_t *cb, bfs_bio_t *inner, uint32_t writes) {
    cb->base.ops = &crash_ops;
    cb->base.block_size = inner->block_size;
    cb->base.block_count = inner->block_count;
    cb->inner = inner;
    cb->writes_before_crash = writes;
    cb->write_count = 0;
    memset(volatile_valid, 0, sizeof(volatile_valid));
    cb->crashed = false;
}

/* ── Helpers ───────────────────────────────────────────────── */

/* Create a formatted+synced baseline image */
static void make_baseline(void) {
    unlink(TEST_IMG);
    bfs_bio_t *bio = bio_emu_create(TEST_IMG, BLK_SIZE, BLK_COUNT);
    TEST_ASSERT(bio != NULL);
    TEST_ASSERT_EQ(bfs_fs_format(bio, "Crash", 0), BFS_OK);
    bfs_fs_t fs;
    TEST_ASSERT_EQ(bfs_fs_mount(&fs, bio), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_sync(&fs), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_unmount(&fs), BFS_OK);
    bfs_bio_close(bio);
}

/* Create baseline with a file already committed */
static void make_baseline_with_file(void) {
    unlink(TEST_IMG);
    bfs_bio_t *bio = bio_emu_create(TEST_IMG, BLK_SIZE, BLK_COUNT);
    TEST_ASSERT(bio != NULL);
    TEST_ASSERT_EQ(bfs_fs_format(bio, "Crash", 0), BFS_OK);
    bfs_fs_t fs;
    TEST_ASSERT_EQ(bfs_fs_mount(&fs, bio), BFS_OK);
    uint32_t ino;
    TEST_ASSERT_EQ(bfs_fs_create_file(&fs, BFS_ROOT_INO, "existing", 8, &ino), BFS_OK);
    bfs_file_t f;
    TEST_ASSERT_EQ(bfs_file_open(&f, &fs, ino), BFS_OK);
    uint8_t data[BLK_SIZE];
    memset(data, 0xAA, BLK_SIZE);
    TEST_ASSERT_EQ(bfs_file_write(&f, data, BLK_SIZE), sizeof(data));
    TEST_ASSERT_EQ(bfs_fs_sync(&fs), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_unmount(&fs), BFS_OK);
    bfs_bio_close(bio);
}

/* Count writes an operation takes (run with no crash limit) */
static uint32_t count_op_writes(void (*op)(bfs_fs_t *fs)) {
    bfs_bio_t *bio = bio_emu_open(TEST_IMG, BLK_SIZE);
    if (!bio) return 0;
    crashable_bio_t cb;
    crashable_init(&cb, bio, UINT32_MAX);
    bfs_fs_t fs;
    if (bfs_fs_mount(&fs, &cb.base) != BFS_OK) {
        bfs_bio_close(bio);
        return 0;
    }
    /* Reset counter AFTER mount (mount does its own writes) */
    cb.write_count = 0;
    op(&fs);
    uint32_t writes = cb.write_count;
    if (bfs_fs_unmount(&fs) != BFS_OK) writes = 0;
    bfs_bio_close(bio);
    return writes;
}

/* Verify filesystem is consistent after crash */
static bool verify_after_crash(void) {
    bfs_bio_t *bio = bio_emu_open(TEST_IMG, BLK_SIZE);
    if (!bio) return false;
    bfs_fs_t fs;
    bool valid = bfs_fs_mount_readonly(&fs, bio) == BFS_OK;
    if (valid) {
        bfs_fsck_report_t report;
        valid = bfs_fs_check(&fs, false, &report) == BFS_OK && !report.errors;
        if (bfs_fs_unmount(&fs) != BFS_OK) valid = false;
    }
    bfs_bio_close(bio);
    return valid;
}

/* ── Tests ─────────────────────────────────────────────────── */

static void op_create_file(bfs_fs_t *fs) {
    uint32_t ino;
    TEST_ASSERT_EQ(bfs_fs_create_file(fs, BFS_ROOT_INO, "newfile", 7, &ino), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);
}

static void test_crash_during_create(void)
{
    make_baseline();
    uint32_t n = count_op_writes(op_create_file);
    TEST_ASSERT(n > 0);

    for (uint32_t cp = 0; cp <= n; cp++) {
        make_baseline(); /* fresh start each time */
        bfs_bio_t *bio = bio_emu_open(TEST_IMG, BLK_SIZE);
        TEST_ASSERT(bio != NULL);
        crashable_bio_t cb;
        crashable_init(&cb, bio, UINT32_MAX);
        bfs_fs_t fs;
        TEST_ASSERT_EQ(bfs_fs_mount(&fs, &cb.base), BFS_OK);
        cb.write_count = 0;
        cb.writes_before_crash = cp;
        uint32_t ino;
        TEST_ASSERT_EQ(bfs_fs_create_file(&fs, BFS_ROOT_INO, "newfile", 7, &ino), BFS_OK);
        TEST_ASSERT_EQ(bfs_fs_sync(&fs), BFS_OK);
        TEST_ASSERT_EQ(cb.crashed, cp < n);
        bfs_fs_abandon(&fs);
        bfs_bio_close(bio);
        TEST_ASSERT(verify_after_crash());
    }
    unlink(TEST_IMG);
}

static void op_delete_file(bfs_fs_t *fs) {
    TEST_ASSERT_EQ(bfs_fs_delete_file(fs, BFS_ROOT_INO, "existing", 8), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);
}

static void test_crash_during_delete(void)
{
    make_baseline_with_file();
    uint32_t n = count_op_writes(op_delete_file);
    TEST_ASSERT(n > 0);

    for (uint32_t cp = 0; cp <= n; cp++) {
        make_baseline_with_file();
        bfs_bio_t *bio = bio_emu_open(TEST_IMG, BLK_SIZE);
        TEST_ASSERT(bio != NULL);
        crashable_bio_t cb;
        crashable_init(&cb, bio, UINT32_MAX);
        bfs_fs_t fs;
        TEST_ASSERT_EQ(bfs_fs_mount(&fs, &cb.base), BFS_OK);
        cb.write_count = 0;
        cb.writes_before_crash = cp;
        TEST_ASSERT_EQ(bfs_fs_delete_file(&fs, BFS_ROOT_INO, "existing", 8), BFS_OK);
        TEST_ASSERT_EQ(bfs_fs_sync(&fs), BFS_OK);
        TEST_ASSERT_EQ(cb.crashed, cp < n);
        bfs_fs_abandon(&fs);
        bfs_bio_close(bio);
        TEST_ASSERT(verify_after_crash());
    }
    unlink(TEST_IMG);
}

static void op_write_file(bfs_fs_t *fs) {
    bfs_file_t f;
    TEST_ASSERT_EQ(bfs_file_open(&f, fs, 2), BFS_OK); /* inode 2 = first created file */
    uint8_t data[BLK_SIZE];
    memset(data, 0xBB, BLK_SIZE);
    TEST_ASSERT_EQ(bfs_file_write(&f, data, BLK_SIZE), sizeof(data));
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);
}

static void test_crash_during_write(void)
{
    make_baseline_with_file();
    uint32_t n = count_op_writes(op_write_file);
    TEST_ASSERT(n > 0);

    for (uint32_t cp = 0; cp <= n; cp++) {
        make_baseline_with_file();
        bfs_bio_t *bio = bio_emu_open(TEST_IMG, BLK_SIZE);
        TEST_ASSERT(bio != NULL);
        crashable_bio_t cb;
        crashable_init(&cb, bio, UINT32_MAX);
        bfs_fs_t fs;
        TEST_ASSERT_EQ(bfs_fs_mount(&fs, &cb.base), BFS_OK);
        cb.write_count = 0;
        cb.writes_before_crash = cp;
        bfs_file_t f;
        TEST_ASSERT_EQ(bfs_file_open(&f, &fs, 2), BFS_OK);
        uint8_t data[BLK_SIZE];
        memset(data, 0xBB, BLK_SIZE);
        TEST_ASSERT_EQ(bfs_file_write(&f, data, BLK_SIZE), sizeof(data));
        TEST_ASSERT_EQ(bfs_fs_sync(&fs), BFS_OK);
        TEST_ASSERT_EQ(cb.crashed, cp < n);
        bfs_fs_abandon(&fs);
        bfs_bio_close(bio);
        TEST_ASSERT(verify_after_crash());
    }
    unlink(TEST_IMG);
}

static void op_append_multiple(bfs_fs_t *fs)
{
    bfs_file_t file;
    TEST_ASSERT_EQ(bfs_file_open(&file, fs, 2), BFS_OK);
    uint8_t data[4u * BLK_SIZE];
    for (uint32_t block = 0; block < 4; block++)
        memset(data + (size_t)block * BLK_SIZE, (int)(0xB0u + block), BLK_SIZE);
    TEST_ASSERT_EQ(bfs_file_append(&file, data, sizeof(data)), sizeof(data));
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);
}

static bool batch_append_contents_valid(bfs_fs_t *fs)
{
    bfs_file_t file;
    if (bfs_file_open(&file, fs, 2) != BFS_OK ||
        (file.size != BLK_SIZE && file.size != 5u * BLK_SIZE))
        return false;
    uint64_t size = file.size;
    uint8_t actual[BLK_SIZE], expected[BLK_SIZE];
    memset(expected, 0xAA, BLK_SIZE);
    if (bfs_file_read(&file, actual, BLK_SIZE) != BLK_SIZE ||
        memcmp(actual, expected, BLK_SIZE) != 0)
        return false;
    if (size == BLK_SIZE) return true;
    for (uint32_t block = 0; block < 4; block++) {
        memset(expected, (int)(0xB0u + block), BLK_SIZE);
        if (bfs_file_read(&file, actual, BLK_SIZE) != BLK_SIZE ||
            memcmp(actual, expected, BLK_SIZE) != 0)
            return false;
    }
    return true;
}

static bool batch_append_fsck_repairable(bfs_fs_t *fs)
{
    bfs_fsck_report_t report;
    if (bfs_fs_check(fs, false, &report) != BFS_OK || report.errors != 0)
        return false;
    if (report.leaked_blocks == 0) return true;

    /* The legacy one-block writer also leaves three repairable metadata blocks
     * at a crash cut inside this transaction commit. Require repairability,
     * within that pre-existing bound, not zero immediately after a crash. */
    if (report.leaked_blocks > 3) return false;
    bfs_fsck_report_t repaired;
    if (bfs_fs_check(fs, true, &repaired) != BFS_OK ||
        repaired.repaired_blocks != report.leaked_blocks)
        return false;
    return bfs_fs_check(fs, false, &report) == BFS_OK &&
           report.errors == 0 && report.leaked_blocks == 0;
}

static bool verify_batch_append_after_crash(void)
{
    bfs_bio_t *bio = bio_emu_open(TEST_IMG, BLK_SIZE);
    if (!bio) return false;
    bfs_fs_t fs;
    bool valid = bfs_fs_mount(&fs, bio) == BFS_OK;
    if (valid) {
        valid = batch_append_contents_valid(&fs) &&
                batch_append_fsck_repairable(&fs);
        if (bfs_fs_unmount(&fs) != BFS_OK) valid = false;
    }
    bfs_bio_close(bio);
    return valid;
}

static void test_crash_during_batch_append(void)
{
    make_baseline_with_file();
    uint32_t count = count_op_writes(op_append_multiple);
    TEST_ASSERT(count > 4);
    for (uint32_t cut = 0; cut <= count; cut++) {
        make_baseline_with_file();
        bfs_bio_t *bio = bio_emu_open(TEST_IMG, BLK_SIZE);
        TEST_ASSERT(bio != NULL);
        crashable_bio_t cb;
        crashable_init(&cb, bio, UINT32_MAX);
        bfs_fs_t fs;
        TEST_ASSERT_EQ(bfs_fs_mount(&fs, &cb.base), BFS_OK);
        cb.write_count = 0;
        cb.writes_before_crash = cut;
        op_append_multiple(&fs);
        TEST_ASSERT_EQ(cb.crashed, cut < count);
        bfs_fs_abandon(&fs);
        bfs_bio_close(bio);
        TEST_ASSERT(verify_after_crash());
        bool valid = verify_batch_append_after_crash();
        if (!valid) fprintf(stderr, "batch append crash cut: %u/%u\n", cut, count);
        TEST_ASSERT(valid);
    }
    unlink(TEST_IMG);
}

static const char delete_batch_names[6][7] = {
    "batch0", "batch1", "batch2", "batch3", "batch4", "batch5"
};

static void make_baseline_with_delete_batch(void)
{
    make_baseline();
    bfs_bio_t *bio = bio_emu_open(TEST_IMG, BLK_SIZE);
    TEST_ASSERT(bio != NULL);
    bfs_fs_t fs;
    TEST_ASSERT_EQ(bfs_fs_mount(&fs, bio), BFS_OK);
    for (uint32_t i = 0; i < 6; i++) {
        TEST_ASSERT_EQ(bfs_fs_create_file(&fs, BFS_ROOT_INO,
                                           delete_batch_names[i], 6, NULL), BFS_OK);
    }
    TEST_ASSERT_EQ(bfs_fs_sync(&fs), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_unmount(&fs), BFS_OK);
    bfs_bio_close(bio);
}

static void op_delete_batch(bfs_fs_t *fs)
{
    for (uint32_t i = 0; i < 6; i++) {
        TEST_ASSERT_EQ(bfs_fs_delete_file(fs, BFS_ROOT_INO, delete_batch_names[i], 6), BFS_OK);
    }
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);
}

static bool verify_delete_batch_after_crash(void)
{
    bfs_bio_t *bio = bio_emu_open(TEST_IMG, BLK_SIZE);
    if (!bio) return false;
    bfs_fs_t fs;
    bool valid = bfs_fs_mount(&fs, bio) == BFS_OK;
    if (valid) {
        bfs_err_t first = BFS_OK;
        for (uint32_t i = 0; i < 6; i++) {
            uint32_t ino, type;
            bfs_err_t err = bfs_dir_lookup(&fs.dir_tree, BFS_ROOT_INO,
                                            delete_batch_names[i], 6, &ino, &type);
            if (i == 0) first = err;
            if (err != first || (err != BFS_OK && err != BFS_ERR_NOTFOUND))
                valid = false;
        }
        bfs_fsck_report_t report, repaired;
        if (valid && (bfs_fs_check(&fs, false, &report) != BFS_OK ||
                      report.errors != 0))
            valid = false;
        if (valid && report.leaked_blocks > 0) {
            if (bfs_fs_check(&fs, true, &repaired) != BFS_OK ||
                repaired.repaired_blocks != report.leaked_blocks ||
                bfs_fs_check(&fs, false, &report) != BFS_OK ||
                report.errors != 0 || report.leaked_blocks != 0)
                valid = false;
        }
        if (bfs_fs_unmount(&fs) != BFS_OK) valid = false;
    }
    bfs_bio_close(bio);
    return valid;
}

static void test_crash_during_batch_reclaim(void)
{
    make_baseline_with_delete_batch();
    uint32_t count = count_op_writes(op_delete_batch);
    TEST_ASSERT(count > 4);
    for (uint32_t cut = 0; cut <= count; cut++) {
        make_baseline_with_delete_batch();
        bfs_bio_t *bio = bio_emu_open(TEST_IMG, BLK_SIZE);
        TEST_ASSERT(bio != NULL);
        crashable_bio_t cb;
        crashable_init(&cb, bio, UINT32_MAX);
        bfs_fs_t fs;
        TEST_ASSERT_EQ(bfs_fs_mount(&fs, &cb.base), BFS_OK);
        cb.write_count = 0;
        cb.writes_before_crash = cut;
        op_delete_batch(&fs);
        TEST_ASSERT_EQ(cb.crashed, cut < count);
        bfs_fs_abandon(&fs);
        bfs_bio_close(bio);
        TEST_ASSERT(verify_after_crash());
        bool valid = verify_delete_batch_after_crash();
        if (!valid) fprintf(stderr, "batch reclaim crash cut: %u/%u\n", cut, count);
        TEST_ASSERT(valid);
    }
    unlink(TEST_IMG);
}

static void test_crash_during_sync(void)
{
    make_baseline();
    /* Create file without syncing, then sync with crash */
    bfs_bio_t *bio = bio_emu_open(TEST_IMG, BLK_SIZE);
    TEST_ASSERT(bio != NULL);
    crashable_bio_t cb;
    crashable_init(&cb, bio, UINT32_MAX);
    bfs_fs_t fs;
    TEST_ASSERT_EQ(bfs_fs_mount(&fs, &cb.base), BFS_OK);
    uint32_t ino;
    TEST_ASSERT_EQ(bfs_fs_create_file(&fs, BFS_ROOT_INO, "unsaved", 7, &ino), BFS_OK);
    cb.write_count = 0;
    uint32_t n = 0;
    /* Count sync writes */
    TEST_ASSERT_EQ(bfs_fs_sync(&fs), BFS_OK);
    n = cb.write_count;
    TEST_ASSERT_EQ(bfs_fs_unmount(&fs), BFS_OK);
    bfs_bio_close(bio);
    TEST_ASSERT(n > 0);

    for (uint32_t cp = 0; cp <= n; cp++) {
        make_baseline();
        bio = bio_emu_open(TEST_IMG, BLK_SIZE);
        TEST_ASSERT(bio != NULL);
        crashable_init(&cb, bio, UINT32_MAX);
        TEST_ASSERT_EQ(bfs_fs_mount(&fs, &cb.base), BFS_OK);
        TEST_ASSERT_EQ(bfs_fs_create_file(&fs, BFS_ROOT_INO, "unsaved", 7, &ino), BFS_OK);
        cb.write_count = 0;
        cb.writes_before_crash = cp;
        TEST_ASSERT_EQ(bfs_fs_sync(&fs), BFS_OK);
        TEST_ASSERT_EQ(cb.crashed, cp < n);
        bfs_fs_abandon(&fs);
        bfs_bio_close(bio);
        TEST_ASSERT(verify_after_crash());
    }
    unlink(TEST_IMG);
}

TEST_SUITE_BEGIN("Crash Injection")
    TEST_RUN(test_crash_during_create);
    TEST_RUN(test_crash_during_delete);
    TEST_RUN(test_crash_during_write);
    TEST_RUN(test_crash_during_batch_append);
    TEST_RUN(test_crash_during_batch_reclaim);
    TEST_RUN(test_crash_during_sync);
TEST_SUITE_END()
