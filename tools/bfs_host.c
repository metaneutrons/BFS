/* SPDX-License-Identifier: MPL-2.0 */
/* Canonical POSIX administration command for BFS images. */

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bfs_fs.h"
#include "bfs_host_common.h"
#include "bfs_snapshot.h"

#ifdef BFS_FUSE_ENABLED
int bfs_fuse_mount_main(int argc, char **argv);
#endif

static void usage(void)
{
    fprintf(stderr,
            "Usage:\n"
            "  bfs format IMAGE --label LABEL [--block-size BYTES] [--force]\n"
            "  bfs check IMAGE [--repair]\n"
            "  bfs snapshot create IMAGE NAME\n"
            "  bfs snapshot delete IMAGE NAME\n"
            "  bfs snapshot list IMAGE\n"
            "  bfs info IMAGE\n"
            "  bfs mount IMAGE MOUNTPOINT [--read-write] [--offset BYTES] "
            "[--length BYTES] [--snapshot NAME | --snapshot-id ID]\n");
}

static void report_open_error(const char *image, bfs_err_t error, const char *diagnostic)
{
    if (diagnostic && diagnostic[0])
        fprintf(stderr, "%s\n", diagnostic);
    else
        bfs_host_report("Cannot open", image, error);
}

static int format_command(int argc, char **argv)
{
    const char *image;
    const char *label = NULL;
    const char *block_size = NULL;
    bool force = false;

    if (argc < 5) {
        usage();
        return 2;
    }
    image = argv[2];
    for (int index = 3; index < argc; index++) {
        const char **value = NULL;
        if (strcmp(argv[index], "--force") == 0 && !force) {
            force = true;
            continue;
        }
        if (strcmp(argv[index], "--label") == 0) value = &label;
        else if (strcmp(argv[index], "--block-size") == 0) value = &block_size;
        if (!value || *value || index + 1 >= argc) {
            usage();
            return 2;
        }
        *value = argv[++index];
    }
    if (!label || !*label) {
        usage();
        return 2;
    }
    char *end = NULL;
    errno = 0;
    unsigned long parsed = strtoul(block_size ? block_size : "4096", &end, 10);
    if (errno != 0 || !end || *end != '\0' || parsed > UINT32_MAX ||
        !bfs_block_size_valid((uint32_t)parsed)) {
        fprintf(stderr, "Invalid block size: %s (use a power of two from %u to %u)\n",
                block_size ? block_size : "4096", BFS_MIN_BLOCK_SIZE, BFS_MAX_BLOCK_SIZE);
        return 2;
    }
    return bfs_host_format_image(image, (uint32_t)parsed, label, force);
}

static int check_command(int argc, char **argv)
{
    if (argc == 3) {
        return bfs_host_check_image(argv[2], false);
    }
    if (argc == 4 && strcmp(argv[3], "--repair") == 0) {
        return bfs_host_check_image(argv[2], true);
    }
    usage();
    return 2;
}

typedef struct {
    uint32_t count;
} snapshot_list_t;

static bool print_snapshot(uint32_t id, const bfs_snapshot_record_t *record, void *opaque)
{
    snapshot_list_t *list = (snapshot_list_t *)opaque;
    printf("%u %.*s\n", id, BFS_SNAPSHOT_NAME_MAX, (const char *)record->name);
    list->count++;
    return true;
}

/* Runs one parsed snapshot operation on a mounted filesystem. */
static bfs_err_t run_snapshot_operation(bfs_fs_t *fs, const char *operation, const char *name)
{
    bfs_err_t error;

    if (strcmp(operation, "create") == 0) {
        error = bfs_snapshot_create(fs, name);
    } else if (strcmp(operation, "delete") == 0) {
        uint32_t id;
        error = bfs_snapshot_find_by_name(fs, name, &id, NULL);
        if (error == BFS_OK) error = bfs_snapshot_delete(fs, id);
    } else {
        snapshot_list_t list = {0};
        error = bfs_snapshot_list(fs, print_snapshot, &list);
        if (error == BFS_OK && list.count == 0) printf("No snapshots.\n");
    }
    if (error == BFS_ERR_INVAL && name)
        fputs("Snapshot names must have 1 to 31 bytes, contain neither '/' nor ':', and not start with '.deleting_'\n", stderr);
    else if (error != BFS_OK)
        bfs_host_report("Cannot run snapshot", operation, error);
    return error;
}

/* Accepts "list IMAGE", "create IMAGE NAME" and "delete IMAGE NAME". */
static bool parse_snapshot_arguments(int argc, char **argv, const char **name,
                                     bool *writable)
{
    if (argc == 4 && strcmp(argv[2], "list") == 0) {
        *writable = false;
        return true;
    }
    if (argc == 5 && argv[4][0] &&
        (strcmp(argv[2], "create") == 0 || strcmp(argv[2], "delete") == 0)) {
        *name = argv[4];
        *writable = true;
        return true;
    }
    return false;
}

static int snapshot_command(int argc, char **argv)
{
    const char *operation;
    const char *image;
    const char *name = NULL;
    bool writable = false;
    bfs_err_t open_error, error;
    char diagnostic[BFS_FORMAT_ERROR_MAX] = {0};
    bfs_bio_t *bio;
    bfs_fs_t fs;

    if (!parse_snapshot_arguments(argc, argv, &name, &writable)) {
        usage();
        return 2;
    }
    operation = argv[2];
    image = argv[3];

    bio = bfs_host_open_bfs_image(image, writable, &open_error, diagnostic);
    if (!bio) {
        report_open_error(image, open_error, diagnostic);
        return 1;
    }
    error = writable ? bfs_fs_mount(&fs, bio) : bfs_fs_mount_readonly(&fs, bio);
    if (error != BFS_OK) {
        bfs_host_report("Cannot mount", image, error);
        bfs_bio_close(bio);
        return 1;
    }

    error = run_snapshot_operation(&fs, operation, name);
    if (error == BFS_OK && writable)
        bfs_host_note_mutation_completed();
    if (error != BFS_OK) {
        bfs_fs_abandon(&fs);
        bfs_bio_close(bio);
        return 1;
    }
    error = bfs_fs_unmount(&fs);
    bfs_bio_close(bio);
    if (error != BFS_OK) {
        bfs_host_report("Cannot cleanly close", image, error);
        return 1;
    }
    return 0;
}

static int info_command(int argc, char **argv)
{
    bfs_err_t open_error, error;
    char diagnostic[BFS_FORMAT_ERROR_MAX] = {0};
    bfs_bio_t *bio;
    bfs_fs_t fs;

    if (argc != 3) {
        usage();
        return 2;
    }
    bio = bfs_host_open_bfs_image(argv[2], false, &open_error, diagnostic);
    if (!bio) {
        report_open_error(argv[2], open_error, diagnostic);
        return 1;
    }
    error = bfs_fs_mount_readonly(&fs, bio);
    if (error == BFS_OK) {
        printf("Volume: %s\nBlocks: %u\nBlock size: %u\nFree blocks: %u\n",
               fs.txn.sb.volname, bio->block_count, bio->block_size, fs.freespace.total_free);
        error = bfs_fs_unmount(&fs);
    }
    bfs_bio_close(bio);
    if (error != BFS_OK) {
        bfs_host_report("Cannot inspect", argv[2], error);
        return 1;
    }
    return 0;
}

static int mount_command(int argc, char **argv)
{
#ifdef BFS_FUSE_ENABLED
    return bfs_fuse_mount_main(argc, argv);
#else
    (void)argv;
    if (argc < 4) {
        usage();
        return 2;
    }
    fputs("bfs mount requires a Linux build with libfuse3 development files\n", stderr);
    return 1;
#endif
}

int main(int argc, char **argv)
{
    int result;
    /* A closed pipe must reach the same flush/status path as a full disk.
     * libfuse owns its own signal handling for the mount command. */
    if (argc >= 2 && strcmp(argv[1], "mount") != 0)
        signal(SIGPIPE, SIG_IGN);
    if (argc < 2) {
        usage();
        result = 2;
    } else if (strcmp(argv[1], "format") == 0) {
        result = format_command(argc, argv);
    } else if (strcmp(argv[1], "check") == 0) {
        result = check_command(argc, argv);
    } else if (strcmp(argv[1], "snapshot") == 0) {
        result = snapshot_command(argc, argv);
    } else if (strcmp(argv[1], "info") == 0) {
        result = info_command(argc, argv);
    } else if (strcmp(argv[1], "mount") == 0) {
        result = mount_command(argc, argv);
    } else {
        usage();
        result = 2;
    }
    return bfs_host_finish_command(result);
}
