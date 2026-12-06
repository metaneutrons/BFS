/*
 * BFS — File I/O tests
 */

#include "test_harness.h"
#include "bfs_file.h"
#include "block_device_emu.h"
#include <unistd.h>

#define TEST_IMG "test_file.img"
#define BLK_SIZE 4096
#define BLK_COUNT 8192

static bfs_fs_t g_fs;

static bfs_fs_t *setup_with_options(uint32_t options)
{
    unlink(TEST_IMG);
    bfs_bio_t *bio = bio_emu_create(TEST_IMG, BLK_SIZE, BLK_COUNT);
    bfs_fs_format(bio, "FileTest", options);
    bfs_fs_mount(&g_fs, bio);
    return &g_fs;
}

static bfs_fs_t *setup(void)
{
    return setup_with_options(0);
}

static void teardown(bfs_fs_t *fs)
{
    bfs_bio_t *bio = fs->bio;
    bfs_fs_unmount(fs);
    bfs_bio_close(bio);
    unlink(TEST_IMG);
}

/* ── Test: write and read back ─────────────────────────────── */

static void test_write_read(void)
{
    bfs_fs_t *fs = setup();

    uint32_t ino;
    bfs_fs_create_file(fs, BFS_ROOT_INO, "test", 4, &ino);

    bfs_file_t f;
    bfs_file_open(&f, fs, ino);

    /* Write "Hello, BFS!" */
    const char *msg = "Hello, BFS!";
    TEST_ASSERT_EQ(bfs_file_write(&f, msg, 12), 12);
    TEST_ASSERT_EQ(f.size, 12);

    /* Seek back and read */
    TEST_ASSERT_EQ(bfs_file_seek(&f, 0, BFS_SEEK_SET), 0);
    char buf[32] = {0};
    TEST_ASSERT_EQ(bfs_file_read(&f, buf, 32), 12);
    TEST_ASSERT_MEM_EQ(buf, "Hello, BFS!", 12);

    teardown(fs);
}

/* ── Test: write across block boundary ─────────────────────── */

static void test_cross_block_write(void)
{
    bfs_fs_t *fs = setup();

    uint32_t ino;
    bfs_fs_create_file(fs, BFS_ROOT_INO, "test", 4, &ino);

    bfs_file_t f;
    bfs_file_open(&f, fs, ino);

    /* Write a pattern larger than one block */
    uint8_t pattern[BLK_SIZE + 100];
    for (uint32_t i = 0; i < sizeof(pattern); i++)
        pattern[i] = (uint8_t)(i & 0xFF);

    TEST_ASSERT_EQ(bfs_file_write(&f, pattern, sizeof(pattern)), (int32_t)sizeof(pattern));

    /* Read back */
    bfs_file_seek(&f, 0, BFS_SEEK_SET);
    uint8_t readback[BLK_SIZE + 100];
    TEST_ASSERT_EQ(bfs_file_read(&f, readback, sizeof(readback)), (int32_t)sizeof(readback));
    TEST_ASSERT_MEM_EQ(readback, pattern, sizeof(pattern));

    teardown(fs);
}

/* ── Test: seek modes ──────────────────────────────────────── */

static void test_seek(void)
{
    bfs_fs_t *fs = setup();

    uint32_t ino;
    bfs_fs_create_file(fs, BFS_ROOT_INO, "test", 4, &ino);

    bfs_file_t f;
    bfs_file_open(&f, fs, ino);

    uint8_t data[100];
    memset(data, 'A', 100);
    bfs_file_write(&f, data, 100);

    TEST_ASSERT_EQ(bfs_file_seek(&f, 0, BFS_SEEK_SET), 0);
    TEST_ASSERT_EQ(bfs_file_seek(&f, 50, BFS_SEEK_SET), 50);
    TEST_ASSERT_EQ(bfs_file_seek(&f, 10, BFS_SEEK_CUR), 60);
    TEST_ASSERT_EQ(bfs_file_seek(&f, -5, BFS_SEEK_END), 95);
    TEST_ASSERT_EQ(bfs_file_seek(&f, -200, BFS_SEEK_SET), BFS_ERR_INVAL);

    teardown(fs);
}

/* ── Test: truncate ────────────────────────────────────────── */

static void test_truncate(void)
{
    bfs_fs_t *fs = setup();

    uint32_t ino;
    bfs_fs_create_file(fs, BFS_ROOT_INO, "test", 4, &ino);

    bfs_file_t f;
    bfs_file_open(&f, fs, ino);

    /* Write 3 blocks worth of data */
    uint8_t data[BLK_SIZE];
    memset(data, 0xBB, BLK_SIZE);
    for (int i = 0; i < 3; i++)
        bfs_file_write(&f, data, BLK_SIZE);

    TEST_ASSERT_EQ(f.size, 3 * BLK_SIZE);

    /* Truncate to 1 block */
    TEST_ASSERT_EQ(bfs_file_truncate(&f, BLK_SIZE), BFS_OK);
    TEST_ASSERT_EQ(f.size, (uint64_t)BLK_SIZE);

    /* Read first block — should still have data */
    bfs_file_seek(&f, 0, BFS_SEEK_SET);
    uint8_t readback[BLK_SIZE];
    TEST_ASSERT_EQ(bfs_file_read(&f, readback, BLK_SIZE), BLK_SIZE);
    TEST_ASSERT_EQ(readback[0], 0xBB);

    /* Truncate to 0 */
    TEST_ASSERT_EQ(bfs_file_truncate(&f, 0), BFS_OK);
    TEST_ASSERT_EQ(f.size, 0);

    teardown(fs);
}

/* ── Test: large file (many blocks) ────────────────────────── */

static void test_large_file(void)
{
    bfs_fs_t *fs = setup();

    uint32_t ino;
    bfs_fs_create_file(fs, BFS_ROOT_INO, "test", 4, &ino);

    bfs_file_t f;
    bfs_file_open(&f, fs, ino);

    /* Write 100 blocks */
    uint8_t data[BLK_SIZE];
    for (uint32_t i = 0; i < 100; i++) {
        memset(data, (uint8_t)(i & 0xFF), BLK_SIZE);
        TEST_ASSERT_EQ(bfs_file_write(&f, data, BLK_SIZE), BLK_SIZE);
    }

    /* Spot-check reads */
    for (uint32_t i = 0; i < 100; i += 17) {
        bfs_file_seek(&f, (int64_t)i * BLK_SIZE, BFS_SEEK_SET);
        TEST_ASSERT_EQ(bfs_file_read(&f, data, BLK_SIZE), BLK_SIZE);
        TEST_ASSERT_EQ(data[0], (uint8_t)(i & 0xFF));
        TEST_ASSERT_EQ(data[BLK_SIZE - 1], (uint8_t)(i & 0xFF));
    }

    teardown(fs);
}

static void test_truncate_regrow_zeroes_tail(void)
{
    bfs_fs_t *fs = setup();
    uint32_t ino;
    TEST_ASSERT_EQ(bfs_fs_create_file(fs, BFS_ROOT_INO, "tail", 4, &ino), BFS_OK);
    bfs_file_t file;
    TEST_ASSERT_EQ(bfs_file_open(&file, fs, ino), BFS_OK);
    uint8_t data[BLK_SIZE], actual[BLK_SIZE];
    memset(data, 0x7c, sizeof(data));
    TEST_ASSERT_EQ(bfs_file_write(&file, data, sizeof(data)), sizeof(data));
    TEST_ASSERT_EQ(bfs_file_truncate(&file, 17), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_truncate(&file, BLK_SIZE), BFS_OK);
    memset(data + 17, 0, sizeof(data) - 17);
    TEST_ASSERT_EQ(bfs_file_seek(&file, 0, BFS_SEEK_SET), 0);
    TEST_ASSERT_EQ(bfs_file_read(&file, actual, sizeof(actual)), sizeof(actual));
    TEST_ASSERT_MEM_EQ(actual, data, sizeof(data));
    bfs_bio_t *bio = fs->bio;
    TEST_ASSERT_EQ(bfs_fs_unmount(fs), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_mount(fs, bio), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_open(&file, fs, ino), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_read(&file, actual, sizeof(actual)), sizeof(actual));
    TEST_ASSERT_MEM_EQ(actual, data, sizeof(data));
    teardown(fs);
}

static void test_shared_handles_refresh_inode_state(void)
{
    bfs_fs_t *fs = setup();
    uint32_t ino;
    TEST_ASSERT_EQ(bfs_fs_create_file(fs, BFS_ROOT_INO, "shared", 6, &ino), BFS_OK);
    bfs_file_t first, second;
    TEST_ASSERT_EQ(bfs_file_open(&first, fs, ino), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_open(&second, fs, ino), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_write(&first, "abcdef", 6), 6);
    char data[8] = {0};
    TEST_ASSERT_EQ(bfs_file_read(&second, data, sizeof(data)), 6);
    TEST_ASSERT_MEM_EQ(data, "abcdef", 6);
    TEST_ASSERT_EQ(bfs_file_seek(&second, 0, BFS_SEEK_END), 6);
    TEST_ASSERT_EQ(bfs_file_write(&second, "gh", 2), 2);
    TEST_ASSERT_EQ(bfs_file_seek(&first, 0, BFS_SEEK_SET), 0);
    TEST_ASSERT_EQ(bfs_file_read(&first, data, sizeof(data)), 8);
    TEST_ASSERT_MEM_EQ(data, "abcdefgh", 8);
    TEST_ASSERT_EQ(bfs_file_truncate(&second, 2), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_seek(&first, 0, BFS_SEEK_END), 2);
    TEST_ASSERT_EQ(bfs_file_write(&first, "XY", 2), 2);
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_seek(&second, 0, BFS_SEEK_SET), 0);
    TEST_ASSERT_EQ(bfs_file_read(&second, data, sizeof(data)), 4);
    TEST_ASSERT_MEM_EQ(data, "abXY", 4);
    TEST_ASSERT_EQ(bfs_fs_delete_file(fs, BFS_ROOT_INO, "shared", 6), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_seek(&first, 0, BFS_SEEK_SET), BFS_ERR_NOTFOUND);
    TEST_ASSERT_EQ(bfs_file_write(&second, "bad", 3), BFS_ERR_NOTFOUND);
    teardown(fs);
}

static void test_append_uses_current_end_of_file(void)
{
    bfs_fs_t *fs = setup();
    uint32_t ino;
    TEST_ASSERT_EQ(bfs_fs_create_file(fs, BFS_ROOT_INO, "append", 6, &ino), BFS_OK);
    bfs_file_t first, second;
    TEST_ASSERT_EQ(bfs_file_open(&first, fs, ino), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_open(&second, fs, ino), BFS_OK);

    TEST_ASSERT_EQ(bfs_file_write(&first, "base", 4), 4);
    TEST_ASSERT_EQ(bfs_file_append(&first, "-first", 6), 6);
    TEST_ASSERT_EQ(bfs_file_append(&second, "-second", 7), 7);
    TEST_ASSERT_EQ(bfs_file_seek(&first, 0, BFS_SEEK_SET), 0);
    char data[18] = {0};
    TEST_ASSERT_EQ(bfs_file_read(&first, data, sizeof(data)), 17);
    TEST_ASSERT_MEM_EQ(data, "base-first-second", 17);
    teardown(fs);
}

static void test_batch_append_single_contiguous_extent(void)
{
    enum { APPEND_BLOCKS = 4 };
    bfs_fs_t *fs = setup();
    uint32_t ino;
    TEST_ASSERT_EQ(bfs_fs_create_file(fs, BFS_ROOT_INO, "batch", 5, &ino), BFS_OK);

    uint8_t data[APPEND_BLOCKS * BLK_SIZE];
    uint8_t actual[sizeof(data)];
    for (uint32_t i = 0; i < sizeof(data); i++)
        data[i] = (uint8_t)((i / BLK_SIZE) * 37u + (i % BLK_SIZE) * 13u);

    bfs_file_t file;
    TEST_ASSERT_EQ(bfs_file_open(&file, fs, ino), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_append(&file, data, sizeof(data)), (int32_t)sizeof(data));
    TEST_ASSERT_EQ(file.size, sizeof(data));
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);

    bfs_bio_t *bio = fs->bio;
    TEST_ASSERT_EQ(bfs_fs_unmount(fs), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_mount(fs, bio), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_open(&file, fs, ino), BFS_OK);
    TEST_ASSERT_EQ(file.size, sizeof(data));
    TEST_ASSERT_EQ(bfs_file_read(&file, actual, sizeof(actual)), (int32_t)sizeof(actual));
    TEST_ASSERT_MEM_EQ(actual, data, sizeof(data));

    bfs_extent_val_t extent;
    TEST_ASSERT_EQ(bfs_extent_lookup_val(&file.extents, 0, &extent), BFS_OK);
    bfs_blk_t first_disk_block = bfs_be32(extent.disk_block);
    TEST_ASSERT_EQ(bfs_be32(extent.length), APPEND_BLOCKS);
    for (uint32_t block = 0; block < APPEND_BLOCKS; block++) {
        TEST_ASSERT_EQ(bfs_extent_lookup_val(&file.extents, block, &extent), BFS_OK);
        TEST_ASSERT_EQ(bfs_be32(extent.disk_block), first_disk_block);
        TEST_ASSERT_EQ(bfs_be32(extent.length), APPEND_BLOCKS);
        bfs_blk_t mapped_block;
        TEST_ASSERT_EQ(bfs_extent_lookup(&file.extents, block, &mapped_block), BFS_OK);
        TEST_ASSERT_EQ(mapped_block, first_disk_block + block);
    }

    teardown(fs);
}

static void test_append_unaligned_eof_multiblock(void)
{
    enum { PREFIX_SIZE = 29, APPEND_SIZE = 3 * BLK_SIZE + 71 };
    bfs_fs_t *fs = setup();
    uint32_t ino;
    TEST_ASSERT_EQ(bfs_fs_create_file(fs, BFS_ROOT_INO, "unaligned", 9, &ino), BFS_OK);

    uint8_t prefix[PREFIX_SIZE];
    uint8_t appended[APPEND_SIZE];
    uint8_t expected[PREFIX_SIZE + APPEND_SIZE];
    uint8_t actual[sizeof(expected)];
    for (uint32_t i = 0; i < sizeof(prefix); i++)
        prefix[i] = (uint8_t)(i * 7u + 0x40u);
    for (uint32_t i = 0; i < sizeof(appended); i++)
        appended[i] = (uint8_t)(i * 11u + (i / BLK_SIZE) * 29u + 3u);
    for (uint32_t i = 0; i < sizeof(expected); i++)
        expected[i] = i < sizeof(prefix) ? prefix[i] : appended[i - sizeof(prefix)];

    bfs_file_t file;
    TEST_ASSERT_EQ(bfs_file_open(&file, fs, ino), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_write(&file, prefix, sizeof(prefix)), PREFIX_SIZE);
    TEST_ASSERT_EQ(bfs_file_append(&file, appended, sizeof(appended)), APPEND_SIZE);
    TEST_ASSERT_EQ(file.size, sizeof(expected));
    TEST_ASSERT_EQ(bfs_file_seek(&file, 0, BFS_SEEK_SET), 0);
    TEST_ASSERT_EQ(bfs_file_read(&file, actual, sizeof(actual)), (int32_t)sizeof(actual));
    TEST_ASSERT_MEM_EQ(actual, expected, sizeof(expected));
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);

    bfs_bio_t *bio = fs->bio;
    TEST_ASSERT_EQ(bfs_fs_unmount(fs), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_mount(fs, bio), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_open(&file, fs, ino), BFS_OK);
    TEST_ASSERT_EQ(file.size, sizeof(expected));
    TEST_ASSERT_EQ(bfs_file_read(&file, actual, sizeof(actual)), (int32_t)sizeof(actual));
    TEST_ASSERT_MEM_EQ(actual, expected, sizeof(expected));
    teardown(fs);
}

static void test_checksum_append_uses_per_block_extents(void)
{
    enum { APPEND_BLOCKS = 3 };
    bfs_fs_t *fs = setup_with_options(BFS_OPT_DATA_CHECKSUMS);
    uint32_t ino;
    TEST_ASSERT_EQ(bfs_fs_create_file(fs, BFS_ROOT_INO, "checked", 7, &ino), BFS_OK);

    uint8_t data[APPEND_BLOCKS * BLK_SIZE];
    uint8_t actual[sizeof(data)];
    for (uint32_t i = 0; i < sizeof(data); i++)
        data[i] = (uint8_t)((i / BLK_SIZE) * 53u + (i % BLK_SIZE) * 17u);

    bfs_file_t file;
    TEST_ASSERT_EQ(bfs_file_open(&file, fs, ino), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_append(&file, data, sizeof(data)), (int32_t)sizeof(data));
    TEST_ASSERT_EQ(file.size, sizeof(data));
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);

    bfs_bio_t *bio = fs->bio;
    TEST_ASSERT_EQ(bfs_fs_unmount(fs), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_mount(fs, bio), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_open(&file, fs, ino), BFS_OK);
    TEST_ASSERT_EQ(file.size, sizeof(data));
    TEST_ASSERT_EQ(bfs_file_read(&file, actual, sizeof(actual)), (int32_t)sizeof(actual));
    TEST_ASSERT_MEM_EQ(actual, data, sizeof(data));

    for (uint32_t block = 0; block < APPEND_BLOCKS; block++) {
        bfs_extent_val_t extent;
        TEST_ASSERT_EQ(bfs_extent_lookup_val(&file.extents, block, &extent), BFS_OK);
        TEST_ASSERT_EQ(bfs_be32(extent.length), 1);
    }

    teardown(fs);
}

static void test_batch_append_checks_scratch_capacity(void)
{
    bfs_fs_t *fs = setup();
    uint32_t ino;
    TEST_ASSERT_EQ(bfs_fs_create_file(fs, BFS_ROOT_INO, "capacity", 8, &ino), BFS_OK);
    bfs_file_t file;
    TEST_ASSERT_EQ(bfs_file_open(&file, fs, ino), BFS_OK);
    uint8_t data[2u * BLK_SIZE] = {0};
    uint32_t capacity = fs->scratch_capacity;
    TEST_ASSERT_EQ(capacity, BLK_SIZE);
    fs->scratch_capacity = capacity - 1;
    TEST_ASSERT_EQ(bfs_file_append(&file, data, sizeof(data)), BFS_ERR_CORRUPT);
    TEST_ASSERT_EQ(file.size, 0);
    fs->scratch_capacity = capacity;
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);
    teardown(fs);
}

/* ── Test: full-block writes skip the scratch buffer ───────── */

#define SCRATCH_MARK 0xA5u

static bool scratch_still_marked(const bfs_fs_t *fs)
{
    for (uint32_t i = 0; i < BLK_SIZE; i++)
        if (fs->scratch[i] != SCRATCH_MARK) return false;
    return true;
}

/* Write one full block at offset and check that it came from data directly
 * (the scratch buffer keeps its mark) and reads back. */
static void write_full_block_direct(bfs_fs_t *fs, bfs_file_t *file,
                                    uint64_t offset, const uint8_t *data)
{
    uint8_t actual[BLK_SIZE];
    TEST_ASSERT_EQ(bfs_file_seek(file, (int64_t)offset, BFS_SEEK_SET), (int64_t)offset);
    memset(fs->scratch, SCRATCH_MARK, BLK_SIZE);
    TEST_ASSERT_EQ(bfs_file_write(file, data, BLK_SIZE), BLK_SIZE);
    TEST_ASSERT(scratch_still_marked(fs));
    TEST_ASSERT_EQ(bfs_file_seek(file, (int64_t)offset, BFS_SEEK_SET), (int64_t)offset);
    TEST_ASSERT_EQ(bfs_file_read(file, actual, BLK_SIZE), BLK_SIZE);
    TEST_ASSERT_MEM_EQ(actual, data, BLK_SIZE);
}

static void check_full_block_writes(uint32_t options)
{
    bfs_fs_t *fs = setup_with_options(options);
    uint32_t ino;
    TEST_ASSERT_EQ(bfs_fs_create_file(fs, BFS_ROOT_INO, "full", 4, &ino), BFS_OK);
    bfs_file_t file;
    TEST_ASSERT_EQ(bfs_file_open(&file, fs, ino), BFS_OK);

    uint8_t first[BLK_SIZE];
    uint8_t second[BLK_SIZE];
    for (uint32_t i = 0; i < BLK_SIZE; i++) {
        first[i] = (uint8_t)(i * 7u + 1u);
        second[i] = (uint8_t)(i * 13u + 5u);
    }
    write_full_block_direct(fs, &file, 0, first);           /* new mapping */
    write_full_block_direct(fs, &file, BLK_SIZE, first);    /* new, appended */
    write_full_block_direct(fs, &file, 0, second);          /* existing block */
    TEST_ASSERT_EQ(file.size, 2u * BLK_SIZE);
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);

    /* After a remount every block reads back, which also checks the CRCs
     * computed from the caller's buffer when data checksums are on. */
    bfs_bio_t *bio = fs->bio;
    uint8_t actual[2u * BLK_SIZE];
    TEST_ASSERT_EQ(bfs_fs_unmount(fs), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_mount(fs, bio), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_open(&file, fs, ino), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_read(&file, actual, sizeof(actual)), (int32_t)sizeof(actual));
    TEST_ASSERT_MEM_EQ(actual, second, BLK_SIZE);
    TEST_ASSERT_MEM_EQ(actual + BLK_SIZE, first, BLK_SIZE);
    teardown(fs);
}

static void test_full_block_write_uses_caller_buffer(void)
{
    check_full_block_writes(0);
}

static void test_full_block_write_with_data_checksums(void)
{
    check_full_block_writes(BFS_OPT_DATA_CHECKSUMS);
}

/* A partial write into a new block zeroes the bytes before and after the
 * chunk, whatever the scratch buffer held. */
static void test_partial_new_block_zeroes_around_chunk(void)
{
    bfs_fs_t *fs = setup();
    uint32_t ino;
    TEST_ASSERT_EQ(bfs_fs_create_file(fs, BFS_ROOT_INO, "part", 4, &ino), BFS_OK);
    bfs_file_t file;
    TEST_ASSERT_EQ(bfs_file_open(&file, fs, ino), BFS_OK);

    const uint8_t chunk[10] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    TEST_ASSERT_EQ(bfs_file_seek(&file, 100, BFS_SEEK_SET), 100);
    memset(fs->scratch, SCRATCH_MARK, BLK_SIZE);
    TEST_ASSERT_EQ(bfs_file_write(&file, chunk, sizeof(chunk)), (int32_t)sizeof(chunk));
    /* Extend the size past the chunk inside the same block, so the bytes
     * written after it become readable. */
    TEST_ASSERT_EQ(bfs_file_seek(&file, 200, BFS_SEEK_SET), 200);
    TEST_ASSERT_EQ(bfs_file_write(&file, chunk, 1), 1);

    uint8_t actual[201];
    uint8_t expected[201];
    memset(expected, 0, sizeof(expected));
    for (uint32_t i = 0; i < sizeof(chunk); i++) expected[100 + i] = chunk[i];
    expected[200] = chunk[0];
    TEST_ASSERT_EQ(bfs_file_seek(&file, 0, BFS_SEEK_SET), 0);
    TEST_ASSERT_EQ(bfs_file_read(&file, actual, sizeof(actual)), (int32_t)sizeof(actual));
    TEST_ASSERT_MEM_EQ(actual, expected, sizeof(expected));
    teardown(fs);
}

static void test_unlinked_open_file_lifetime_and_mount_recovery(void)
{
    bfs_fs_t *fs = setup();
    uint32_t ino, orphan;
    TEST_ASSERT_EQ(bfs_fs_create_file(fs, BFS_ROOT_INO, "unlinked", 8, &ino), BFS_OK);
    bfs_file_t first, second;
    TEST_ASSERT_EQ(bfs_file_open(&first, fs, ino), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_open(&second, fs, ino), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_write(&first, "before", 6), 6);

    TEST_ASSERT_EQ(bfs_fs_unlink_open_file(fs, BFS_ROOT_INO, "unlinked", 8, &orphan),
                   BFS_OK);
    TEST_ASSERT_EQ(orphan, ino);
    TEST_ASSERT_EQ(bfs_dir_lookup(&fs->dir_tree, BFS_ROOT_INO, "unlinked", 8,
                                  NULL, NULL), BFS_ERR_NOTFOUND);
    TEST_ASSERT_EQ(bfs_file_mark_unlinked(&first), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_mark_unlinked(&second), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_seek(&second, 0, BFS_SEEK_SET), 0);
    char data[16] = {0};
    TEST_ASSERT_EQ(bfs_file_read(&second, data, sizeof(data)), 6);
    TEST_ASSERT_MEM_EQ(data, "before", 6);
    TEST_ASSERT_EQ(bfs_file_seek(&first, 0, BFS_SEEK_END), 6);
    TEST_ASSERT_EQ(bfs_file_write(&first, "-after", 6), 6);
    TEST_ASSERT_EQ(bfs_fs_sync(fs), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_seek(&second, 0, BFS_SEEK_SET), 0);
    TEST_ASSERT_EQ(bfs_file_read(&second, data, sizeof(data)), 12);
    TEST_ASSERT_MEM_EQ(data, "before-after", 12);

    /* A process crash loses the handles, so the next writable mount reclaims
     * the committed zero-link inode rather than leaking its extents. */
    bfs_bio_t *bio = fs->bio;
    bfs_fs_abandon(fs);
    TEST_ASSERT_EQ(bfs_fs_mount(fs, bio), BFS_OK);
    bfs_inode_t inode;
    TEST_ASSERT_EQ(bfs_inode_read(&fs->inode_tree, ino, &inode), BFS_ERR_NOTFOUND);
    teardown(fs);
}

TEST_SUITE_BEGIN("File I/O")
    TEST_RUN(test_write_read);
    TEST_RUN(test_cross_block_write);
    TEST_RUN(test_seek);
    TEST_RUN(test_truncate);
    TEST_RUN(test_large_file);
    TEST_RUN(test_truncate_regrow_zeroes_tail);
    TEST_RUN(test_shared_handles_refresh_inode_state);
    TEST_RUN(test_append_uses_current_end_of_file);
    TEST_RUN(test_batch_append_single_contiguous_extent);
    TEST_RUN(test_append_unaligned_eof_multiblock);
    TEST_RUN(test_checksum_append_uses_per_block_extents);
    TEST_RUN(test_batch_append_checks_scratch_capacity);
    TEST_RUN(test_full_block_write_uses_caller_buffer);
    TEST_RUN(test_full_block_write_with_data_checksums);
    TEST_RUN(test_partial_new_block_zeroes_around_chunk);
    TEST_RUN(test_unlinked_open_file_lifetime_and_mount_recovery);
TEST_SUITE_END()
