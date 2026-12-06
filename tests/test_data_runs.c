/* SPDX-License-Identifier: MPL-2.0 */
/*
 * BFS — Data runs: a file growing block by block takes its next blocks from
 * the free tree in one step. The held blocks never reach a committed state,
 * a fuller volume gets them back, and the file stays contiguous.
 */

#include "test_harness.h"
#include "bfs_file.h"
#include "bfs_fs.h"
#include "bfs_fsck.h"
#include "bfs_internal.h"
#include "block_device_emu.h"
#include <string.h>
#include <unistd.h>

#define DR_IMAGE "test_data_runs.img"
#define DR_BLOCK_SIZE 4096u
#define DR_FILES 6u

typedef struct {
    bfs_fs_t fs;
    bfs_bio_t *bio;
} dr_fixture_t;

static uint8_t block[DR_BLOCK_SIZE];
static uint8_t readback[DR_BLOCK_SIZE];

static bool fixture_open(dr_fixture_t *f, uint32_t block_count)
{
    memset(f, 0, sizeof(*f));
    (void)unlink(DR_IMAGE);
    f->bio = bio_emu_create(DR_IMAGE, DR_BLOCK_SIZE, block_count);
    if (!f->bio) return false;
    if (bfs_fs_format(f->bio, "DataRuns", 0) != BFS_OK) return false;
    return bfs_fs_mount(&f->fs, f->bio) == BFS_OK;
}

static void fixture_remount(dr_fixture_t *f)
{
    TEST_ASSERT_EQ(bfs_fs_unmount(&f->fs), BFS_OK);
    TEST_ASSERT_EQ(bfs_fs_mount(&f->fs, f->bio), BFS_OK);
}

static void fixture_close(dr_fixture_t *f)
{
    if (f->fs.mounted) (void)bfs_fs_unmount(&f->fs);
    if (f->bio) bfs_bio_close(f->bio);
    f->bio = NULL;
    (void)unlink(DR_IMAGE);
}

static void fill_block(uint32_t file, uint32_t index)
{
    for (uint32_t i = 0; i < DR_BLOCK_SIZE; i++)
        block[i] = (uint8_t)(file * 53u + index * 31u + i);
}

/* The new file's inode number, 0 on failure. */
static uint32_t create_file(dr_fixture_t *f, const char *name)
{
    uint32_t ino = 0;
    if (bfs_fs_create_file(&f->fs, BFS_ROOT_INO, name, (uint8_t)strlen(name), /* Flawfinder: ignore */
                           &ino) != BFS_OK)
        return 0;
    return ino;
}

static void append_blocks(bfs_file_t *file, uint32_t id, uint32_t first,
                          uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        fill_block(id, first + i);
        TEST_ASSERT_EQ(bfs_file_write(file, block, DR_BLOCK_SIZE),
                       (int32_t)DR_BLOCK_SIZE);
    }
}

static void check_blocks(bfs_fs_t *fs, uint32_t ino, uint32_t id,
                         uint32_t count)
{
    bfs_file_t reader;
    TEST_ASSERT_EQ(bfs_file_open(&reader, fs, ino), BFS_OK);
    TEST_ASSERT_EQ(reader.size, (uint64_t)count * DR_BLOCK_SIZE);
    for (uint32_t i = 0; i < count; i++) {
        fill_block(id, i);
        TEST_ASSERT_EQ(bfs_file_read(&reader, readback, DR_BLOCK_SIZE),
                       (int32_t)DR_BLOCK_SIZE);
        TEST_ASSERT_MEM_EQ(readback, block, DR_BLOCK_SIZE);
    }
}

static void check_clean(bfs_fs_t *fs)
{
    bfs_fsck_report_t report;
    TEST_ASSERT_EQ(bfs_fs_check(fs, false, &report), BFS_OK);
    TEST_ASSERT_EQ(report.errors, 0);
    TEST_ASSERT_EQ(report.warnings, 0);
    TEST_ASSERT_EQ(report.leaked_blocks, 0);
}

/* Before a commit the blocks it will free are unreferenced; data runs must
 * not add to them. */
static void check_live(bfs_fs_t *fs)
{
    bfs_fsck_report_t report;
    TEST_ASSERT_EQ(bfs_fs_check(fs, false, &report), BFS_OK);
    TEST_ASSERT_EQ(report.errors, 0);
    TEST_ASSERT(report.leaked_blocks <= fs->pending_count);
}

static uint32_t held_in_runs(const bfs_freespace_t *space)
{
    uint32_t held = 0;
    for (uint32_t i = 0; i < BFS_DATA_RUN_SLOTS; i++)
        held += space->data_runs[i].count;
    return held;
}

/* Appends take runs, the file stays one extent, an online check accounts for
 * the held blocks, and the commit returns them before it publishes. */
static void test_appends_take_runs_and_commit_returns_them(void)
{
    dr_fixture_t f;
    TEST_ASSERT(fixture_open(&f, 4096));
    uint32_t ino = create_file(&f, "grow");
    bfs_file_t file;
    TEST_ASSERT_EQ(bfs_file_open(&file, &f.fs, ino), BFS_OK);
    append_blocks(&file, 0, 0, 20);

    TEST_ASSERT(f.fs.freespace.data_run_blocks > 0);
    TEST_ASSERT_EQ(f.fs.freespace.data_run_blocks, held_in_runs(&f.fs.freespace));
    TEST_ASSERT_EQ(file.extents.inline_length, 20);
    check_live(&f.fs);

    TEST_ASSERT_EQ(bfs_fs_sync(&f.fs), BFS_OK);
    TEST_ASSERT_EQ(f.fs.freespace.data_run_blocks, 0);
    TEST_ASSERT_EQ(held_in_runs(&f.fs.freespace), 0);
    TEST_ASSERT_EQ(bfs_be32(f.fs.txn.sb.free_blocks), f.fs.freespace.total_free);
    check_clean(&f.fs);

    fixture_remount(&f);
    check_blocks(&f.fs, ino, 0, 20);
    check_clean(&f.fs);
    fixture_close(&f);
}

/* More files than slots grow in turn: every file keeps its data and the
 * replaced runs go back to the tree. */
static void test_more_appenders_than_slots(void)
{
    dr_fixture_t f;
    TEST_ASSERT(fixture_open(&f, 4096));
    uint32_t ino[DR_FILES];
    bfs_file_t file[DR_FILES];
    char name[] = "f0";
    for (uint32_t i = 0; i < DR_FILES; i++) {
        name[1] = (char)('0' + i);
        ino[i] = create_file(&f, name);
        TEST_ASSERT_EQ(bfs_file_open(&file[i], &f.fs, ino[i]), BFS_OK);
    }
    for (uint32_t round = 0; round < 40; round++)
        for (uint32_t i = 0; i < DR_FILES; i++)
            append_blocks(&file[i], i, round, 1);

    TEST_ASSERT(f.fs.freespace.data_run_blocks <=
                BFS_DATA_RUN_SLOTS * (BFS_DATA_RUN_BLOCKS - 1));
    TEST_ASSERT_EQ(f.fs.freespace.data_run_blocks, held_in_runs(&f.fs.freespace));
    check_live(&f.fs);
    TEST_ASSERT_EQ(bfs_fs_sync(&f.fs), BFS_OK);
    check_clean(&f.fs);

    fixture_remount(&f);
    for (uint32_t i = 0; i < DR_FILES; i++) check_blocks(&f.fs, ino[i], i, 40);
    check_clean(&f.fs);
    fixture_close(&f);
}

/* A multi-block write behind a run continues the file contiguously: from the
 * run when it fits, otherwise after giving the run back to the tree. */
static void test_multi_block_write_continues_a_run(void)
{
    static uint8_t big[16 * DR_BLOCK_SIZE];
    dr_fixture_t f;
    TEST_ASSERT(fixture_open(&f, 4096));
    uint32_t ino = create_file(&f, "mixed");
    bfs_file_t file;
    TEST_ASSERT_EQ(bfs_file_open(&file, &f.fs, ino), BFS_OK);
    append_blocks(&file, 0, 0, 2);
    uint32_t held = f.fs.freespace.data_run_blocks;
    TEST_ASSERT_EQ(held, BFS_DATA_RUN_BLOCKS - 1);

    /* Two blocks fit in the run. */
    memset(big, 0x5A, 2 * DR_BLOCK_SIZE);
    TEST_ASSERT_EQ(bfs_file_write(&file, big, 2 * DR_BLOCK_SIZE),
                   (int32_t)(2 * DR_BLOCK_SIZE));
    TEST_ASSERT_EQ(f.fs.freespace.data_run_blocks, held - 2);
    TEST_ASSERT_EQ(file.extents.inline_length, 4);

    /* Sixteen do not: the run goes back and the goal search continues. */
    memset(big, 0xC3, sizeof(big));
    TEST_ASSERT_EQ(bfs_file_write(&file, big, sizeof(big)), (int32_t)sizeof(big));
    TEST_ASSERT_EQ(f.fs.freespace.data_run_blocks, 0);
    TEST_ASSERT_EQ(file.extents.inline_length, 20);
    check_live(&f.fs);
    TEST_ASSERT_EQ(bfs_fs_sync(&f.fs), BFS_OK);
    check_clean(&f.fs);
    fixture_close(&f);
}

/* Freeing a block a run holds is a double free. */
static void test_free_inside_a_run_is_rejected(void)
{
    dr_fixture_t f;
    TEST_ASSERT(fixture_open(&f, 4096));
    uint32_t ino = create_file(&f, "held");
    bfs_file_t file;
    TEST_ASSERT_EQ(bfs_file_open(&file, &f.fs, ino), BFS_OK);
    append_blocks(&file, 0, 0, 2);
    const bfs_data_run_t *run = NULL;
    for (uint32_t i = 0; i < BFS_DATA_RUN_SLOTS; i++)
        if (f.fs.freespace.data_runs[i].count != 0) run = &f.fs.freespace.data_runs[i];
    TEST_ASSERT(run != NULL);
    uint32_t free_before = f.fs.freespace.total_free;
    TEST_ASSERT_EQ(bfs_freespace_free(&f.fs.freespace, run->next + 1, 1),
                   BFS_ERR_EXISTS);
    TEST_ASSERT_EQ(bfs_freespace_free(&f.fs.freespace, run->next - 1, 2),
                   BFS_ERR_EXISTS);
    TEST_ASSERT_EQ(f.fs.freespace.total_free, free_before);
    fixture_close(&f);
}

/* Discarding the transaction discards the runs with it. */
static void test_reload_drops_runs(void)
{
    dr_fixture_t f;
    TEST_ASSERT(fixture_open(&f, 4096));
    uint32_t ino = create_file(&f, "drop");
    TEST_ASSERT_EQ(bfs_fs_sync(&f.fs), BFS_OK);
    uint32_t committed_free = bfs_be32(f.fs.txn.sb.free_blocks);
    bfs_file_t file;
    TEST_ASSERT_EQ(bfs_file_open(&file, &f.fs, ino), BFS_OK);
    append_blocks(&file, 0, 0, 3);
    TEST_ASSERT(f.fs.freespace.data_run_blocks > 0);

    TEST_ASSERT_EQ(bfs_fs_reload_committed_unlocked(&f.fs), BFS_OK);
    TEST_ASSERT_EQ(f.fs.freespace.data_run_blocks, 0);
    TEST_ASSERT_EQ(held_in_runs(&f.fs.freespace), 0);
    TEST_ASSERT_EQ(f.fs.freespace.total_free, committed_free);
    check_clean(&f.fs);
    fixture_close(&f);
}

/* Filling a small volume block by block: near the global reserve the tree
 * gets every run back, so the volume fills as far as without runs and a
 * clean commit follows. */
static void test_full_volume_gets_runs_back(void)
{
    dr_fixture_t f;
    TEST_ASSERT(fixture_open(&f, 768));
    uint32_t ino = create_file(&f, "fill");
    bfs_file_t file;
    TEST_ASSERT_EQ(bfs_file_open(&file, &f.fs, ino), BFS_OK);
    uint32_t written = 0;
    for (;;) {
        fill_block(0, written);
        int32_t result = bfs_file_write(&file, block, DR_BLOCK_SIZE);
        if (result != (int32_t)DR_BLOCK_SIZE) {
            TEST_ASSERT_EQ(result, BFS_ERR_NOSPC);
            break;
        }
        written++;
        TEST_ASSERT(written < 768);
    }
    TEST_ASSERT(written > 0);
    TEST_ASSERT_EQ(f.fs.freespace.data_run_blocks, 0);
    TEST_ASSERT((uint64_t)f.fs.freespace.total_free + f.fs.freespace.reserve_count <=
                f.fs.freespace.global_reserve);
    TEST_ASSERT_EQ(bfs_fs_sync(&f.fs), BFS_OK);
    check_clean(&f.fs);
    fixture_remount(&f);
    check_blocks(&f.fs, ino, 0, written);
    check_clean(&f.fs);
    fixture_close(&f);
}

TEST_SUITE_BEGIN("Data runs")
    TEST_RUN(test_appends_take_runs_and_commit_returns_them);
    TEST_RUN(test_more_appenders_than_slots);
    TEST_RUN(test_multi_block_write_continues_a_run);
    TEST_RUN(test_free_inside_a_run_is_rejected);
    TEST_RUN(test_reload_drops_runs);
    TEST_RUN(test_full_volume_gets_runs_back);
TEST_SUITE_END()
