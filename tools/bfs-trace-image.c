/* SPDX-License-Identifier: MPL-2.0 */
/* Fill a new BFS image with the directory tree that the trace scenarios of
 * tools/bfs-test-cases.def list (emulator-test/trace-scenarios.sh). The tree is
 * made through the core API with no clock and no randomness, in a fixed order, so
 * the same source and the same flags give the same image, bit for bit.
 *
 *   bfs-trace-image OUTPUT [BLOCKS]       OUTPUT must not exist; default 8192 blocks
 *                                         of 4096 bytes, the size ci-test.sh uses
 *
 * The tree (names and counts are what trace-expectations.json relies on):
 *   hrt/    f01 .. f12, hrt2/ f01 .. f05      the thirteen passes
 *   deep/   l01/ .. l14/, a and b in each     fourteen levels
 *   flat/   e000 .. e599                      one folder of 600 entries
 *   work/   w01 .. w08 and sub/ s1 .. s3      copy, rename and delete
 *   mixed/  a1..a4.txt b1..b3.iff c1..c3      the pattern pass
 *   aside/  (empty)                           changes the volume without touching a
 *                                             directory that a scenario lists
 */
#include "bfs_file.h"
#include "bfs_fs.h"
#include "bfs_posix_bio.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BLOCK_SIZE 4096u
#define DEFAULT_BLOCKS 8192u

typedef struct {
    bfs_fs_t fs;
    bfs_err_t error;
} builder_t;

/* The names and contents of this tool are string literals and snprintf results, all of them
 * terminated and far below BFS_NAME_MAX. The scan is bounded all the same: a text that is not
 * terminated within the limit stops the build instead of being read past its end. */
static size_t text_length(builder_t *b, const char *text)
{
    size_t length = strnlen(text, BFS_NAME_MAX + 1u);
    if (length > BFS_NAME_MAX) {
        b->error = BFS_ERR_NAME_TOO_LONG;
        return 0;
    }
    return length;
}

static void make_directory(builder_t *b, uint32_t parent, const char *name, uint32_t *ino)
{
    uint32_t scratch;
    size_t length = text_length(b, name);
    if (b->error != BFS_OK) return;
    b->error = bfs_fs_mkdir(&b->fs, parent, name, (uint8_t)length, ino ? ino : &scratch);
}

/* A file with the given contents, or an empty one. */
static void make_file(builder_t *b, uint32_t parent, const char *name, const char *contents)
{
    uint32_t ino;
    bfs_file_t file;
    size_t name_length = text_length(b, name);
    if (b->error != BFS_OK) return;
    b->error = bfs_fs_create_file(&b->fs, parent, name, (uint8_t)name_length, &ino);
    if (b->error != BFS_OK || !contents) return;
    b->error = bfs_file_open(&file, &b->fs, ino);
    if (b->error != BFS_OK) return;
    size_t length = text_length(b, contents);
    if (b->error != BFS_OK) return;
    if (bfs_file_write(&file, contents, (uint32_t)length) != (int32_t)length) b->error = BFS_ERR_IO;
}

static void numbered_files(builder_t *b, uint32_t parent, const char *dir, unsigned count)
{
    char name[16], contents[32];
    for (unsigned i = 1; i <= count && b->error == BFS_OK; i++) {
        snprintf(name, sizeof(name), "f%02u", i % 100u);
        snprintf(contents, sizeof(contents), "%.8s/%s\n", dir, name);
        make_file(b, parent, name, contents);
    }
}

static void build_tree(builder_t *b)
{
    uint32_t hrt, hrt2, deep, flat, work, sub, mixed, aside, level;
    char name[16];

    make_directory(b, BFS_ROOT_INO, "hrt", &hrt);
    numbered_files(b, hrt, "hrt", 12);
    make_directory(b, BFS_ROOT_INO, "hrt2", &hrt2);
    numbered_files(b, hrt2, "hrt2", 5);

    make_directory(b, BFS_ROOT_INO, "deep", &deep);
    level = deep;
    for (unsigned i = 1; i <= 14 && b->error == BFS_OK; i++) {
        snprintf(name, sizeof(name), "l%02u", i);
        make_directory(b, level, name, &level);
        make_file(b, level, "a", "a\n");
        make_file(b, level, "b", "b\n");
    }

    make_directory(b, BFS_ROOT_INO, "flat", &flat);
    for (unsigned i = 0; i < 600 && b->error == BFS_OK; i++) {
        snprintf(name, sizeof(name), "e%03u", i % 1000u);
        make_file(b, flat, name, NULL);
    }

    make_directory(b, BFS_ROOT_INO, "work", &work);
    for (unsigned i = 1; i <= 8 && b->error == BFS_OK; i++) {
        snprintf(name, sizeof(name), "w%02u", i % 100u);
        make_file(b, work, name, "work file\n");
    }
    make_directory(b, work, "sub", &sub);
    for (unsigned i = 1; i <= 3 && b->error == BFS_OK; i++) {
        snprintf(name, sizeof(name), "s%u", i % 10u);
        make_file(b, sub, name, "sub file\n");
    }

    make_directory(b, BFS_ROOT_INO, "mixed", &mixed);
    for (unsigned i = 1; i <= 4 && b->error == BFS_OK; i++) {
        snprintf(name, sizeof(name), "a%u.txt", i % 10u);
        make_file(b, mixed, name, "text\n");
    }
    for (unsigned i = 1; i <= 3 && b->error == BFS_OK; i++) {
        snprintf(name, sizeof(name), "b%u.iff", i % 10u);
        make_file(b, mixed, name, "picture\n");
    }
    for (unsigned i = 1; i <= 3 && b->error == BFS_OK; i++) {
        snprintf(name, sizeof(name), "c%u", i % 10u);
        make_file(b, mixed, name, "other\n");
    }

    make_directory(b, BFS_ROOT_INO, "aside", &aside);
}

int main(int argc, char **argv)
{
    uint32_t blocks = DEFAULT_BLOCKS;
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "Usage: %s OUTPUT [BLOCKS]\n", argv[0]);
        return 2;
    }
    if (argc == 3) {
        char *end = NULL;
        errno = 0;
        unsigned long parsed = strtoul(argv[2], &end, 10);
        if (errno != 0 || !argv[2][0] || *end != '\0' || parsed < BFS_MIN_VOLUME_BLOCKS ||
            parsed > 1u << 20) {
            fprintf(stderr, "Invalid block count: %s\n", argv[2]);
            return 2;
        }
        blocks = (uint32_t)parsed;
    }
    int fd = open(argv[1], O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0 || ftruncate(fd, (off_t)BLOCK_SIZE * blocks) != 0 || close(fd) != 0) {
        fprintf(stderr, "Cannot create %s: %s\n", argv[1], strerror(errno));
        return 1;
    }
    bfs_posix_bio_options_t options = {.block_size = BLOCK_SIZE, .writable = true, .lock = true};
    bfs_bio_t *bio = bfs_posix_bio_open(argv[1], &options);
    if (!bio) return 1;
    builder_t b = {.error = BFS_OK};
    b.error = bfs_fs_format(bio, "TraceTest", 0);
    if (b.error == BFS_OK) b.error = bfs_fs_mount(&b.fs, bio);
    if (b.error == BFS_OK) build_tree(&b);
    if (b.fs.mounted) {
        bfs_err_t unmounted = bfs_fs_unmount(&b.fs);
        if (b.error == BFS_OK) b.error = unmounted;
    }
    bfs_bio_close(bio);
    if (b.error != BFS_OK) {
        fprintf(stderr, "Building the image failed (BFS error %d)\n", b.error);
        return 1;
    }
    return 0;
}
