/* SPDX-License-Identifier: MPL-2.0 */
/* Test-only committed-image producer for the independent format oracle. */

#include "bfs_alloc.h"
#include "bfs_file.h"
#include "bfs_fs.h"
#include "bfs_posix_bio.h"
#include "bfs_snapshot.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DEFAULT_BLOCK_SIZE 4096u
#define DEFAULT_BLOCK_COUNT 512u

static bool parse_u32(const char *text, uint32_t *value)
{
    char *end = NULL;
    errno = 0;
    unsigned long parsed = strtoul(text, &end, 10);
    if (errno != 0 || !text[0] || !end || *end != '\0' || parsed > UINT32_MAX)
        return false;
    *value = (uint32_t)parsed;
    return true;
}

typedef struct {
    const char *image_path;
    bool directory_scale;
    bool long_names;
    bool binary_name;
    bool hard_link;
    bool leaked_allocation;
    uint32_t block_size;
    uint32_t block_count;
    uint32_t format_options;
} fixture_options_t;

static bool parse_arguments(int argc, char **argv, fixture_options_t *options)
{
    if (argc < 2) return false;
    *options = (fixture_options_t){
        .image_path = argv[1],
        .block_size = DEFAULT_BLOCK_SIZE,
        .block_count = DEFAULT_BLOCK_COUNT,
    };
    for (int index = 2; index < argc; index++) {
        if (strcmp(argv[index], "--directory-scale") == 0) options->directory_scale = true;
        else if (strcmp(argv[index], "--long-names") == 0) options->long_names = true;
        else if (strcmp(argv[index], "--binary-name") == 0) options->binary_name = true;
        else if (strcmp(argv[index], "--hard-link") == 0) options->hard_link = true;
        else if (strcmp(argv[index], "--leak") == 0) options->leaked_allocation = true;
        else if (strcmp(argv[index], "--block-size") == 0 && index + 1 < argc &&
                 parse_u32(argv[++index], &options->block_size)) continue;
        else if (strcmp(argv[index], "--block-count") == 0 && index + 1 < argc &&
                 parse_u32(argv[++index], &options->block_count)) continue;
        else if (strcmp(argv[index], "--format-options") == 0 && index + 1 < argc &&
                 parse_u32(argv[++index], &options->format_options)) continue;
        else return false;
    }
    return true;
}

static bool fixture_options_valid(const fixture_options_t *options)
{
    if (!bfs_block_size_valid(options->block_size) ||
        options->block_count < BFS_MIN_VOLUME_BLOCKS)
        return false;
    if (options->format_options & ~(BFS_OPT_DATA_CHECKSUMS | BFS_OPT_SNAPSHOTS |
                                    BFS_OPT_DATA_ORDERED))
        return false;
    return (uint64_t)options->block_size * options->block_count <= INT64_MAX;
}

static bool create_image_file(const fixture_options_t *options)
{
    uint64_t image_size = (uint64_t)options->block_size * options->block_count;
    int fd = open(options->image_path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    bool resized = ftruncate(fd, (off_t)image_size) == 0;
    return close(fd) == 0 && resized;
}

static bfs_err_t write_base_fixture(bfs_fs_t *fs, bool hard_link,
                                    uint32_t *inode, uint32_t *oracle_inode)
{
    const char contents[] = "oracle contents";
    bfs_file_t file;
    bfs_err_t error = bfs_fs_create_file(fs, BFS_ROOT_INO, "oracle.txt", 10, inode);
    if (error == BFS_OK) *oracle_inode = *inode;
    if (error == BFS_OK) error = bfs_file_open(&file, fs, *inode);
    if (error == BFS_OK && bfs_file_write(&file, contents, sizeof(contents) - 1) !=
        (int32_t)(sizeof(contents) - 1))
        error = BFS_ERR_IO;
    if (error == BFS_OK) error = bfs_fs_set_comment(fs, *inode, "fixture", 7);
    if (error == BFS_OK) error = bfs_fs_mkdir(fs, BFS_ROOT_INO, "folder", 6, inode);
    if (error == BFS_OK)
        error = bfs_fs_create_file(fs, *inode, "nested.txt", 10, inode);
    if (error == BFS_OK)
        error = bfs_fs_make_softlink(fs, BFS_ROOT_INO, "oracle-link", 11,
                                     "oracle.txt", 10);
    if (error == BFS_OK && hard_link)
        error = bfs_fs_make_hardlink(fs, BFS_ROOT_INO, "oracle-hardlink", 15, *oracle_inode);
    if (error == BFS_OK)
        error = bfs_fs_create_file(fs, BFS_ROOT_INO, "@bfs-hex-literal", 16, inode);
    return error;
}

static bfs_err_t write_binary_name_fixture(bfs_fs_t *fs, uint32_t oracle_inode)
{
    char name[BFS_NAME_MAX];
    /* A length-delimited component that cannot cross the FUSE ABI
     * verbatim and exceeds NAME_MAX when hex-escaped. */
    memset(name, 'x', sizeof(name));
    name[120] = 0;
    return bfs_fs_make_hardlink(fs, BFS_ROOT_INO, name, sizeof(name), oracle_inode);
}

static bfs_err_t write_directory_scale_fixture(bfs_fs_t *fs, uint32_t *inode)
{
    bfs_err_t error = BFS_OK;
    for (unsigned index = 0; index < 16 && error == BFS_OK; index++) {
        char name[16];
        int length = snprintf(name, sizeof(name), "entry-%02u", index);
        if (length < 0)
            error = BFS_ERR_IO;
        else
            error = bfs_fs_create_file(fs, BFS_ROOT_INO, name, (uint8_t)length, inode);
    }
    return error;
}

static bfs_err_t write_long_names_fixture(bfs_fs_t *fs, uint32_t *inode)
{
    /* Names at the bounds of the inline bytes and of continuation parts,
     * and comments that fill one and both comment records. */
    static const uint8_t lengths[] = { 33, 34, 73, 74, BFS_NAME_MAX };
    char name[BFS_NAME_MAX];
    char comment[79];
    uint32_t directory = 0;
    bfs_err_t error = BFS_OK;
    memset(comment, 'c', sizeof(comment));
    for (unsigned index = 0; index < sizeof(lengths) && error == BFS_OK; index++) {
        memset(name, 'a' + (int)index, lengths[index]);
        error = bfs_fs_create_file(fs, BFS_ROOT_INO, name, lengths[index], inode);
        if (error == BFS_OK && lengths[index] == 74)
            error = bfs_fs_set_comment(fs, *inode, comment, 79);
    }
    memset(name, 'D', 100);
    if (error == BFS_OK) error = bfs_fs_mkdir(fs, BFS_ROOT_INO, name, 100, &directory);
    if (error == BFS_OK) error = bfs_fs_set_comment(fs, directory, comment, 40);
    memset(name, 'f', 40);
    if (error == BFS_OK) error = bfs_fs_create_file(fs, directory, name, 40, inode);
    if (error == BFS_OK) error = bfs_fs_set_comment(fs, BFS_ROOT_INO, "volume note", 11);
    return error;
}

static bfs_err_t write_final_fixture(bfs_fs_t *fs, uint32_t oracle_inode,
                                     bool leaked_allocation)
{
    bfs_file_t file;
    bfs_err_t error = bfs_snapshot_create(fs, "oracle-snapshot");
    if (error == BFS_OK) error = bfs_file_open(&file, fs, oracle_inode);
    if (error == BFS_OK) error = bfs_file_truncate(&file, 0);
    if (error == BFS_OK && bfs_file_write(&file, "live contents", 13) != 13)
        error = BFS_ERR_IO;
    if (error == BFS_OK && leaked_allocation &&
        bfs_freespace_alloc(&fs->freespace, 1) == BFS_BLK_NULL)
        error = BFS_ERR_NOSPC;
    return error;
}

int main(int argc, char **argv)
{
    fixture_options_t options;
    if (!parse_arguments(argc, argv, &options) || !fixture_options_valid(&options)) return 2;
    if (!create_image_file(&options)) return 1;
    bfs_posix_bio_options_t bio_options = {
        .block_size = options.block_size,
        .writable = true,
        .lock = true,
    };
    bfs_bio_t *bio = bfs_posix_bio_open(options.image_path, &bio_options);
    if (!bio) return 1;
    bfs_fs_t fs = {0};
    uint32_t inode = 0;
    uint32_t oracle_inode = 0;
    bfs_err_t error = bfs_fs_format(bio, "Oracle", options.format_options);
    if (error == BFS_OK) error = bfs_fs_mount(&fs, bio);
    if (error == BFS_OK) error = write_base_fixture(&fs, options.hard_link, &inode, &oracle_inode);
    if (error == BFS_OK && options.binary_name)
        error = write_binary_name_fixture(&fs, oracle_inode);
    if (error == BFS_OK && options.directory_scale)
        error = write_directory_scale_fixture(&fs, &inode);
    if (error == BFS_OK && options.long_names)
        error = write_long_names_fixture(&fs, &inode);
    if (error == BFS_OK)
        error = write_final_fixture(&fs, oracle_inode, options.leaked_allocation);
    if (fs.mounted && bfs_fs_unmount(&fs) != BFS_OK && error == BFS_OK) error = BFS_ERR_IO;
    bfs_bio_close(bio);
    return error == BFS_OK ? 0 : 1;
}
