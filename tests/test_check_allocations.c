/* SPDX-License-Identifier: MPL-2.0 */
/* Fail each allocation in a successful snapshot or checker trace once. */
#include "test_harness.h"
#include "bfs_file.h"
#include "bfs_fsck.h"
#include "bfs_snapshot.h"
#include "block_device_emu.h"
#include <unistd.h>

#undef malloc
#undef calloc

static unsigned attempts, fail_at;
static bool injected;

static bool should_fail(void)
{
    if (++attempts != fail_at) return false;
    injected = true;
    return true;
}

void *test_checked_malloc(size_t size)
{
    return should_fail() ? NULL : malloc(size);
}

void *test_checked_calloc(size_t count, size_t size)
{
    return should_fail() ? NULL : calloc(count, size);
}

static bool prepare_allocation_case(const char *path, bfs_bio_t **bio_out,
                                    bfs_fs_t *fs, bfs_file_t *file,
                                    uint32_t *ino)
{
    unlink(path);
    *bio_out = bio_emu_create(path, 1024, 512);
    if (!*bio_out || bfs_fs_format(*bio_out, "Fault", BFS_OPT_DATA_CHECKSUMS) != BFS_OK ||
        bfs_fs_mount(fs, *bio_out) != BFS_OK ||
        bfs_fs_create_file(fs, BFS_ROOT_INO, "keep", 4, ino) != BFS_OK ||
        bfs_file_open(file, fs, *ino) != BFS_OK ||
        bfs_file_write(file, "old", 3) != 3 ||
        bfs_snapshot_create(fs, "first") != BFS_OK ||
        bfs_fs_make_hardlink(fs, BFS_ROOT_INO, "link", 4, *ino) != BFS_OK ||
        bfs_fs_sync(fs) != BFS_OK)
        return false;
    return true;
}

static bool second_snapshot_state_valid(bfs_fs_t *fs, bool create,
                                        bfs_err_t operation_result)
{
    bfs_err_t second = bfs_snapshot_find_by_name(fs, "second", NULL, NULL);
    if (!create) return second == BFS_ERR_NOTFOUND;
    if (operation_result == BFS_OK) return second == BFS_OK;
    return second == BFS_OK || second == BFS_ERR_NOTFOUND;
}

static void exercise_allocations(bool create)
{
    const char *path = "allocations.img";
    unsigned last = 0;
    for (unsigned cut = 0; cut <= last; ++cut) {
        bfs_bio_t *bio;
        bfs_fs_t fs;
        uint32_t ino;
        bfs_file_t file;
        TEST_ASSERT(prepare_allocation_case(path, &bio, &fs, &file, &ino));
        bfs_fsck_report_t report;
        attempts = 0;
        fail_at = cut;
        injected = false;
        bfs_err_t err = create ? bfs_snapshot_create(&fs, "second") :
                                 bfs_fs_check_windowed(&fs, 512, &report);
        fail_at = 0;
        if (!cut) {
            TEST_ASSERT_EQ(err, BFS_OK);
            last = attempts;
            TEST_ASSERT(last > 0);
        } else {
            TEST_ASSERT(injected);
            /* Optional fast paths may complete after a failed allocation. */
            TEST_ASSERT(err == BFS_OK || err == BFS_ERR_NOMEM);
        }
        if (!create) {
            TEST_ASSERT_EQ(report.errors + report.leaked_blocks + report.repaired_blocks, 0);
        }
        bfs_fs_abandon(&fs);
        TEST_ASSERT_EQ(bfs_fs_mount_readonly(&fs, bio), BFS_OK);
        TEST_ASSERT_EQ(bfs_fs_check(&fs, false, &report), BFS_OK);
        TEST_ASSERT_EQ(report.errors, 0);
        TEST_ASSERT_EQ(bfs_snapshot_find_by_name(&fs, "first", NULL, NULL), BFS_OK);
        TEST_ASSERT_EQ(bfs_file_open(&file, &fs, ino), BFS_OK);
        char contents[3];
        TEST_ASSERT_EQ(bfs_file_read(&file, contents, 3), 3);
        TEST_ASSERT_EQ(memcmp(contents, "old", 3), 0);
        uint32_t found;
        TEST_ASSERT_EQ(bfs_dir_lookup(&fs.dir_tree, BFS_ROOT_INO, "link", 4, &found, NULL), BFS_OK);
        TEST_ASSERT_EQ(found, ino);
        TEST_ASSERT(second_snapshot_state_valid(&fs, create, err));
        TEST_ASSERT_EQ(bfs_fs_unmount(&fs), BFS_OK);
        bfs_bio_close(bio);
        unlink(path);
    }
    printf("(%u cuts) ", last); /* Flawfinder: ignore */
}

static void test_snapshot_allocation_failures(void) { exercise_allocations(true); }
static void test_checker_allocation_failures(void) { exercise_allocations(false); }

TEST_SUITE_BEGIN("Checker and snapshot memory pressure")
    TEST_RUN(test_snapshot_allocation_failures);
    TEST_RUN(test_checker_allocation_failures);
TEST_SUITE_END()
