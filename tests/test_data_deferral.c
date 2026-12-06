/* SPDX-License-Identifier: MPL-2.0 */
/*
 * BFS — deferred partial data blocks
 *
 * A partial write to a block that the handle allocated in the live
 * transaction may stay in the cache until the block is complete, the handle
 * is released or the transaction commits
 * (docs/plans/bfs-data-block-deferral-v1.md). These tests check the cache
 * contract for data images and the file behaviour on top of it. The crash and
 * write-failure sweeps of tests/test_deferred_nodes.c cover the commit
 * ordering with deferred data as well: their workload ends files in a
 * partial block.
 */

#include "test_harness.h"
#include "bfs_cache.h"
#include "bfs_dir.h"
#include "bfs_file.h"
#include "bfs_fs.h"
#include "bfs_fsck.h"
#include "block_device_emu.h"
#include <stdio.h>
#include <unistd.h>

#define TEST_IMG    "test_data_deferral.img"
#define BLK_SIZE    4096
#define BLK_COUNT   512
#define CACHE_SLOTS 30

/* ── Cache contract ────────────────────────────────────────── */

#define MEM_BLOCKS 16

typedef struct {
    bfs_bio_t bio;
    uint8_t blocks[MEM_BLOCKS][BLK_SIZE];
    uint32_t writes[MEM_BLOCKS];
    uint32_t total_writes;
    bool fail_writes;
} memory_bio_t;

static bfs_err_t memory_read(bfs_bio_t *bio, bfs_blk_t blk, void *buf)
{
    memory_bio_t *m = (memory_bio_t *)bio;
    if (blk >= MEM_BLOCKS) return BFS_ERR_INVAL;
    memcpy(buf, m->blocks[blk], BLK_SIZE); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
    return BFS_OK;
}

static bfs_err_t memory_write(bfs_bio_t *bio, bfs_blk_t blk, const void *buf)
{
    memory_bio_t *m = (memory_bio_t *)bio;
    if (blk >= MEM_BLOCKS) return BFS_ERR_INVAL;
    if (m->fail_writes) return BFS_ERR_IO;
    memcpy(m->blocks[blk], buf, BLK_SIZE); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
    m->writes[blk]++;
    m->total_writes++;
    return BFS_OK;
}

static bfs_err_t memory_sync(bfs_bio_t *bio) { (void)bio; return BFS_OK; }
static void memory_close(bfs_bio_t *bio) { (void)bio; }

static const bfs_bio_ops_t memory_ops = {
    .read_block = memory_read, .write_block = memory_write,
    .sync = memory_sync, .close = memory_close,
};

static memory_bio_t memory;
static uint32_t finalize_calls;

static bfs_err_t mark_final(const void *layout, uint32_t block_size, uint8_t *buf)
{
    (void)layout;
    finalize_calls++;
    buf[block_size - 1] = 0xF1;
    return BFS_OK;
}

static bool memory_cache(bfs_cache_t *cache, uint32_t limit)
{
    memset(&memory, 0, sizeof(memory));
    memory.bio.ops = &memory_ops;
    memory.bio.block_size = BLK_SIZE;
    memory.bio.block_count = MEM_BLOCKS;
    finalize_calls = 0;
    if (bfs_cache_init(cache, &memory.bio, 8) != BFS_OK) return false;
    bfs_cache_set_deferred_node_limit(cache, limit);
    return true;
}

static void test_cache_data_image_is_never_a_node(void)
{
    bfs_cache_t cache;
    TEST_ASSERT(memory_cache(&cache, 4));
    uint8_t buf[BLK_SIZE], out[BLK_SIZE];
    memset(buf, 0x51, sizeof(buf));
    TEST_ASSERT(bfs_bio_can_defer_data(&cache.bio));
    TEST_ASSERT_EQ(bfs_bio_defer_data(&cache.bio, 5, buf), BFS_OK);
    TEST_ASSERT_EQ(memory.total_writes, 0);
    TEST_ASSERT_EQ(cache.dirty_count, 1);
    TEST_ASSERT_EQ(bfs_bio_read(&cache.bio, 5, out), BFS_OK);
    TEST_ASSERT_EQ(out[0], 0x51);
    TEST_ASSERT(!bfs_bio_node_crc_valid(&cache.bio, 5));
    TEST_ASSERT_EQ(bfs_bio_write_back_block(&cache.bio, 5), BFS_OK);
    TEST_ASSERT_EQ(memory.writes[5], 1);
    TEST_ASSERT_EQ(memory.blocks[5][BLK_SIZE - 1], 0x51);
    TEST_ASSERT_EQ(finalize_calls, 0);
    TEST_ASSERT(!bfs_bio_node_crc_valid(&cache.bio, 5));
    TEST_ASSERT_EQ(cache.dirty_count, 0);
    /* A clean or absent block needs no write. */
    TEST_ASSERT_EQ(bfs_bio_write_back_block(&cache.bio, 5), BFS_OK);
    TEST_ASSERT_EQ(bfs_bio_write_back_block(&cache.bio, 6), BFS_OK);
    TEST_ASSERT_EQ(memory.total_writes, 1);
    bfs_cache_destroy(&cache);
}

static void test_cache_discards_a_freed_range(void)
{
    bfs_cache_t cache;
    TEST_ASSERT(memory_cache(&cache, 4));
    uint8_t buf[BLK_SIZE];
    memset(buf, 0x61, sizeof(buf));
    TEST_ASSERT_EQ(bfs_bio_defer_data(&cache.bio, 4, buf), BFS_OK);
    TEST_ASSERT_EQ(bfs_bio_defer_data(&cache.bio, 5, buf), BFS_OK);
    TEST_ASSERT_EQ(bfs_bio_defer_data(&cache.bio, 6, buf), BFS_OK);
    TEST_ASSERT_EQ(bfs_bio_defer_node(&cache.bio, 7, buf, mark_final, NULL), BFS_OK);
    bfs_bio_discard_deferred_range(&cache.bio, 5, 3);
    TEST_ASSERT_EQ(cache.dirty_count, 1);
    TEST_ASSERT_EQ(bfs_bio_flush_deferred(&cache.bio), BFS_OK);
    TEST_ASSERT_EQ(memory.writes[4], 1);
    TEST_ASSERT_EQ(memory.writes[5], 0);
    TEST_ASSERT_EQ(memory.writes[6], 0);
    TEST_ASSERT_EQ(memory.writes[7], 0);
    TEST_ASSERT_EQ(finalize_calls, 0);
    bfs_cache_destroy(&cache);
}

static void test_cache_failed_data_write_back_keeps_image(void)
{
    bfs_cache_t cache;
    TEST_ASSERT(memory_cache(&cache, 4));
    uint8_t buf[BLK_SIZE];
    memset(buf, 0x71, sizeof(buf));
    TEST_ASSERT_EQ(bfs_bio_defer_data(&cache.bio, 3, buf), BFS_OK);
    memory.fail_writes = true;
    TEST_ASSERT_EQ(bfs_bio_write_back_block(&cache.bio, 3), BFS_ERR_IO);
    TEST_ASSERT_EQ(cache.dirty_count, 1);
    memset(buf, 0, sizeof(buf));
    TEST_ASSERT_EQ(bfs_bio_read(&cache.bio, 3, buf), BFS_OK);
    TEST_ASSERT_EQ(buf[0], 0x71);
    memory.fail_writes = false;
    TEST_ASSERT_EQ(bfs_bio_flush_deferred(&cache.bio), BFS_OK);
    TEST_ASSERT_EQ(memory.blocks[3][0], 0x71);
    bfs_cache_destroy(&cache);
}

/* ── Files ─────────────────────────────────────────────────── */

typedef struct {
    bfs_bio_t base;
    bfs_bio_t *inner;
    uint32_t writes[BLK_COUNT];
    uint32_t reads[BLK_COUNT];
    bool fail_writes;
} counting_bio_t;

static bfs_err_t counting_read(bfs_bio_t *bio, bfs_blk_t blk, void *buf)
{
    counting_bio_t *c = (counting_bio_t *)bio;
    if (blk < BLK_COUNT) c->reads[blk]++;
    return bfs_bio_read(c->inner, blk, buf);
}

static bfs_err_t counting_write(bfs_bio_t *bio, bfs_blk_t blk, const void *buf)
{
    counting_bio_t *c = (counting_bio_t *)bio;
    if (c->fail_writes) return BFS_ERR_IO;
    if (blk < BLK_COUNT) c->writes[blk]++;
    return bfs_bio_write(c->inner, blk, buf);
}

static bfs_err_t counting_sync(bfs_bio_t *bio)
{
    return bfs_bio_sync(((counting_bio_t *)bio)->inner);
}

static void counting_close(bfs_bio_t *bio) { (void)bio; }

static const bfs_bio_ops_t counting_ops = {
    .read_block = counting_read, .write_block = counting_write,
    .sync = counting_sync, .close = counting_close,
};

typedef struct {
    bfs_bio_t *emu;
    counting_bio_t dev;
    bfs_cache_t cache;
    bfs_fs_t fs;
} fixture_t;

static fixture_t fx;
static uint8_t data[8 * BLK_SIZE];

static bool fixture_mount(uint32_t options)
{
    unlink(TEST_IMG);
    fx.emu = bio_emu_create(TEST_IMG, BLK_SIZE, BLK_COUNT);
    if (!fx.emu || bfs_fs_format(fx.emu, "Deferred", options) != BFS_OK) return false;
    memset(&fx.dev, 0, sizeof(fx.dev));
    fx.dev.base.ops = &counting_ops;
    fx.dev.base.block_size = BLK_SIZE;
    fx.dev.base.block_count = fx.emu->block_count;
    fx.dev.inner = fx.emu;
    for (uint32_t i = 0; i < sizeof(data); i++) data[i] = (uint8_t)(i * 31u + 7u);
    if (bfs_cache_init(&fx.cache, &fx.dev.base, CACHE_SLOTS) != BFS_OK) return false;
    bfs_cache_set_node_write_retention(&fx.cache, true);
    bfs_cache_set_deferred_node_limit(&fx.cache, CACHE_SLOTS / 2);
    return bfs_fs_mount(&fx.fs, &fx.cache.bio) == BFS_OK;
}

/* Unmount, then mount the image without a cache and check it. */
static bool fixture_unmount_clean(void)
{
    bool ok = bfs_fs_unmount(&fx.fs) == BFS_OK;
    bfs_cache_destroy(&fx.cache);
    bfs_fs_t check;
    bfs_fsck_report_t report = {0};
    ok = ok && bfs_fs_mount_readonly(&check, fx.emu) == BFS_OK;
    if (ok) {
        ok = bfs_fs_check(&check, false, &report) == BFS_OK && !report.errors &&
             !report.warnings;
        bfs_fs_unmount(&check);
    }
    return ok;
}

static void fixture_close(void)
{
    bfs_bio_close(fx.emu);
    unlink(TEST_IMG);
}

static bool create_open(const char *name, bfs_file_t *file)
{
    uint32_t ino;
    /* Test names are short string literals. */
    return bfs_fs_create_file(&fx.fs, BFS_ROOT_INO, name, (uint8_t)strlen(name), &ino) == BFS_OK && /* Flawfinder: ignore */
           bfs_file_open(file, &fx.fs, ino) == BFS_OK;
}

static bfs_blk_t block_of(bfs_file_t *file, uint32_t file_block)
{
    bfs_blk_t blk = BFS_BLK_NULL;
    return bfs_extent_lookup(&file->extents, file_block, &blk) == BFS_OK ? blk
                                                                         : BFS_BLK_NULL;
}

/* Read the whole file back without the cache, from the device image. */
static bool image_holds(const char *name, const uint8_t *expected, uint32_t size)
{
    bfs_fs_t fs;
    if (bfs_fs_mount_readonly(&fs, fx.emu) != BFS_OK) return false;
    uint32_t ino, type;
    bfs_file_t file;
    static uint8_t back[sizeof(data) + 1];
    bool ok = bfs_dir_lookup(&fs.dir_tree, BFS_ROOT_INO, name, (uint8_t)strlen(name), /* Flawfinder: ignore */
                             &ino, &type) == BFS_OK &&
              bfs_file_open(&file, &fs, ino) == BFS_OK &&
              bfs_file_read(&file, back, sizeof(back)) == (int32_t)size &&
              memcmp(back, expected, size) == 0;
    bfs_fs_unmount(&fs);
    return ok;
}

static void test_one_kib_appends_write_each_block_once(void)
{
    TEST_ASSERT(fixture_mount(0));
    bfs_file_t file;
    TEST_ASSERT(create_open("append", &file));
    for (uint32_t i = 0; i < 16; i++)
        TEST_ASSERT_EQ(bfs_file_write(&file, data + i * 1024u, 1024), 1024);
    TEST_ASSERT_EQ(bfs_file_release_deferred(&file), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_sync(&fx.fs), BFS_OK);
    for (uint32_t b = 0; b < 4; b++) {
        bfs_blk_t blk = block_of(&file, b);
        TEST_ASSERT(blk != BFS_BLK_NULL);
        TEST_ASSERT_EQ(fx.dev.writes[blk], 1);
        TEST_ASSERT_EQ(fx.dev.reads[blk], 0);
    }
    TEST_ASSERT(fixture_unmount_clean());
    TEST_ASSERT(image_holds("append", data, 16u * 1024u));
    fixture_close();
}

static void test_other_handles_and_bulk_reads_see_held_bytes(void)
{
    TEST_ASSERT(fixture_mount(0));
    bfs_file_t writer, reader;
    TEST_ASSERT(create_open("shared", &writer));
    /* Two full blocks, then a partial third one that stays held. */
    const uint32_t size = 2u * BLK_SIZE + 700u;
    TEST_ASSERT_EQ(bfs_file_write(&writer, data, size), (int32_t)size);
    bfs_blk_t tail = block_of(&writer, 2);
    TEST_ASSERT(tail != BFS_BLK_NULL);
    TEST_ASSERT_EQ(fx.dev.writes[tail], 0);
    TEST_ASSERT_EQ(bfs_file_open(&reader, &fx.fs, writer.inode_nr), BFS_OK);
    static uint8_t back[sizeof(data)];
    TEST_ASSERT_EQ(bfs_file_read(&reader, back, sizeof(back)), (int32_t)size);
    TEST_ASSERT(memcmp(back, data, size) == 0);
    /* The reader writes into the held block: its write goes through and
     * keeps the writer's bytes. */
    TEST_ASSERT_EQ(bfs_file_seek(&reader, (int64_t)size, BFS_SEEK_SET), (int64_t)size);
    TEST_ASSERT_EQ(bfs_file_write(&reader, data + size, 100), 100);
    TEST_ASSERT_EQ(fx.dev.writes[tail], 1);
    TEST_ASSERT_EQ(bfs_file_write(&writer, data + size, 100), 100);
    TEST_ASSERT_EQ(bfs_file_release_deferred(&writer), BFS_OK);
    TEST_ASSERT_EQ(fx.dev.writes[tail], 2);
    TEST_ASSERT(fixture_unmount_clean());
    TEST_ASSERT(image_holds("shared", data, size + 100u));
    fixture_close();
}

static void test_release_and_commit_write_the_held_block(void)
{
    TEST_ASSERT(fixture_mount(0));
    bfs_file_t first, second;
    TEST_ASSERT(create_open("first", &first));
    TEST_ASSERT(create_open("second", &second));
    TEST_ASSERT_EQ(bfs_file_write(&first, data, 500), 500);
    TEST_ASSERT_EQ(bfs_file_write(&second, data, 600), 600);
    bfs_blk_t a = block_of(&first, 0), b = block_of(&second, 0);
    TEST_ASSERT_EQ(fx.dev.writes[a] + fx.dev.writes[b], 0);
    TEST_ASSERT_EQ(bfs_file_release_deferred(&first), BFS_OK);
    TEST_ASSERT_EQ(fx.dev.writes[a], 1);
    TEST_ASSERT_EQ(bfs_file_release_deferred(&first), BFS_OK);
    TEST_ASSERT_EQ(fx.dev.writes[a], 1);
    /* The commit writes the other handle's block before the superblock. */
    TEST_ASSERT_EQ(bfs_fs_sync(&fx.fs), BFS_OK);
    TEST_ASSERT_EQ(fx.dev.writes[b], 1);
    TEST_ASSERT(image_holds("second", data, 600));
    /* The block is committed now: the next partial write goes through. */
    TEST_ASSERT_EQ(bfs_file_write(&second, data + 600, 100), 100);
    TEST_ASSERT_EQ(fx.dev.writes[b], 2);
    TEST_ASSERT_EQ(bfs_file_release_deferred(&second), BFS_OK);
    TEST_ASSERT_EQ(fx.dev.writes[b], 2);
    TEST_ASSERT(fixture_unmount_clean());
    TEST_ASSERT(image_holds("first", data, 500));
    TEST_ASSERT(image_holds("second", data, 700));
    fixture_close();
}

static void test_a_handle_holds_one_block(void)
{
    TEST_ASSERT(fixture_mount(0));
    bfs_file_t file;
    TEST_ASSERT(create_open("sparse", &file));
    TEST_ASSERT_EQ(bfs_file_write(&file, data, 300), 300);
    bfs_blk_t first = block_of(&file, 0);
    TEST_ASSERT_EQ(fx.dev.writes[first], 0);
    /* A partial write to another new block writes the held one first. */
    TEST_ASSERT_EQ(bfs_file_seek(&file, 2 * BLK_SIZE, BFS_SEEK_SET), 2 * BLK_SIZE);
    TEST_ASSERT_EQ(bfs_file_write(&file, data, 300), 300);
    TEST_ASSERT_EQ(fx.dev.writes[first], 1);
    bfs_blk_t third = block_of(&file, 2);
    TEST_ASSERT_EQ(fx.dev.writes[third], 0);
    TEST_ASSERT_EQ(bfs_file_release_deferred(&file), BFS_OK);
    TEST_ASSERT_EQ(fx.dev.writes[third], 1);
    TEST_ASSERT(fixture_unmount_clean());
    fixture_close();
}

static void test_freed_blocks_are_never_written(void)
{
    TEST_ASSERT(fixture_mount(0));
    bfs_file_t cut, gone;
    TEST_ASSERT(create_open("cut", &cut));
    TEST_ASSERT(create_open("gone", &gone));
    TEST_ASSERT_EQ(bfs_file_write(&cut, data, BLK_SIZE + 200), BLK_SIZE + 200);
    TEST_ASSERT_EQ(bfs_file_write(&gone, data, 800), 800);
    bfs_blk_t cut_tail = block_of(&cut, 1), gone_blk = block_of(&gone, 0);
    TEST_ASSERT(cut_tail != BFS_BLK_NULL && gone_blk != BFS_BLK_NULL);
    TEST_ASSERT_EQ(bfs_file_truncate(&cut, BLK_SIZE), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_delete_file(&fx.fs, BFS_ROOT_INO, "gone", 4), BFS_OK);
    TEST_ASSERT_EQ(bfs_file_release_deferred(&cut), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_sync(&fx.fs), BFS_OK);
    TEST_ASSERT_EQ(fx.dev.writes[cut_tail], 0);
    TEST_ASSERT_EQ(fx.dev.writes[gone_blk], 0);
    TEST_ASSERT(fixture_unmount_clean());
    TEST_ASSERT(image_holds("cut", data, BLK_SIZE));
    fixture_close();
}

static void test_checksummed_files_write_through(void)
{
    TEST_ASSERT(fixture_mount(BFS_OPT_DATA_CHECKSUMS));
    TEST_ASSERT(fx.fs.data_checksums);
    bfs_file_t file;
    TEST_ASSERT(create_open("crc", &file));
    TEST_ASSERT_EQ(bfs_file_write(&file, data, 900), 900);
    TEST_ASSERT_EQ(fx.dev.writes[block_of(&file, 0)], 1);
    TEST_ASSERT(fixture_unmount_clean());
    TEST_ASSERT(image_holds("crc", data, 900));
    fixture_close();
}

/* A failed write-back is reported by the release. The block stays held, so
 * the commit cannot publish an extent to bytes that never reached the disk;
 * it fails and the transaction is recovered, as for a deferred node. */
static void test_failed_release_reports_and_keeps_the_block(void)
{
    TEST_ASSERT(fixture_mount(0));
    bfs_file_t keep, file;
    TEST_ASSERT(create_open("keep", &keep));
    TEST_ASSERT_EQ(bfs_file_write(&keep, data, 400), 400);
    TEST_ASSERT_EQ(bfs_fs_sync(&fx.fs), BFS_OK);
    TEST_ASSERT(create_open("fail", &file));
    TEST_ASSERT_EQ(bfs_file_write(&file, data, 1500), 1500);
    bfs_blk_t blk = block_of(&file, 0);
    fx.dev.fail_writes = true;
    TEST_ASSERT_EQ(bfs_file_release_deferred(&file), BFS_ERR_IO);
    TEST_ASSERT_EQ(file.deferred_blk, BFS_BLK_NULL);
    TEST_ASSERT(fx.cache.dirty_count > 0);
    TEST_ASSERT(bfs_fs_sync(&fx.fs) != BFS_OK);
    TEST_ASSERT(fx.fs.recovery_error != BFS_OK);
    fx.dev.fail_writes = false;
    TEST_ASSERT_EQ(fx.dev.writes[blk], 0);
    bfs_fs_abandon(&fx.fs);
    bfs_cache_destroy(&fx.cache);
    TEST_ASSERT(image_holds("keep", data, 400));
    TEST_ASSERT(!image_holds("fail", data, 1500));
    bfs_fs_t check;
    bfs_fsck_report_t report = {0};
    TEST_ASSERT_EQ(bfs_fs_mount_readonly(&check, fx.emu), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_check(&check, false, &report), BFS_OK);
    TEST_ASSERT_EQ(report.errors, 0);
    bfs_fs_unmount(&check);
    fixture_close();
}

TEST_SUITE_BEGIN("Deferred partial data blocks")
    TEST_RUN(test_cache_data_image_is_never_a_node);
    TEST_RUN(test_cache_discards_a_freed_range);
    TEST_RUN(test_cache_failed_data_write_back_keeps_image);
    TEST_RUN(test_one_kib_appends_write_each_block_once);
    TEST_RUN(test_other_handles_and_bulk_reads_see_held_bytes);
    TEST_RUN(test_release_and_commit_write_the_held_block);
    TEST_RUN(test_a_handle_holds_one_block);
    TEST_RUN(test_freed_blocks_are_never_written);
    TEST_RUN(test_checksummed_files_write_through);
    TEST_RUN(test_failed_release_reports_and_keeps_the_block);
TEST_SUITE_END()
