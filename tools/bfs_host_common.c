/* SPDX-License-Identifier: MPL-2.0 */

#include "bfs_host_common.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "bfs_fs.h"
#include "bfs_fsck.h"
#include "bfs_posix_bio.h"
#include "bfs_superblock.h"

static bool mutation_completed;

static const char *system_open_error_text(int error)
{
    switch (error) {
    case ENOENT: return "the image does not exist";
    case EACCES: return "access was denied";
    case EPERM: return "access was denied";
    case EAGAIN:
    case EBUSY: return "the image is locked by another process";
    case ENOMEM: return "not enough memory is available";
    case ENOTSUP: return "the path is not a supported regular image or block device";
    default: return strerror(error);
    }
}

void bfs_host_report_open_failure(const char *path, bool writable, int system_error)
{
    fprintf(stderr, "Cannot open %s %s: %s (%s)\n", path,
            writable ? "for writing" : "for reading",
            system_open_error_text(system_error), strerror(system_error));
}

static void describe_open_failure(char diagnostic[BFS_FORMAT_ERROR_MAX],
                                  const char *path, bool writable, int system_error)
{
    (void)snprintf(diagnostic, BFS_FORMAT_ERROR_MAX, /* Flawfinder: ignore */
                   "Cannot open %s %s: %s (%s)", path,
                   writable ? "for writing" : "for reading",
                   system_open_error_text(system_error), strerror(system_error));
}

bfs_bio_t *bfs_host_open_bfs_image(const char *path, bool writable,
                                    bfs_err_t *error,
                                    char diagnostic[BFS_FORMAT_ERROR_MAX])
{
    bfs_posix_bio_options_t options = {
        .block_size = BFS_MIN_BLOCK_SIZE,
        .writable = writable,
        .lock = true,
    };
    bfs_superblock_t superblock = {0};
    uint64_t byte_offset, byte_length;
    bfs_bio_t *bio;

    if (!path || !error || !diagnostic) return NULL;
    *error = BFS_ERR_IO;
    diagnostic[0] = 0;
    bio = bfs_posix_bio_open(path, &options);
    if (!bio) {
        int system_error = errno;
        *error = system_error == ENOMEM ? BFS_ERR_NOMEM : BFS_ERR_IO;
        describe_open_failure(diagnostic, path, writable, system_error);
        return NULL;
    }
    bfs_err_t result = bfs_posix_bio_get_range(bio, &byte_offset, &byte_length);
    if (result == BFS_OK && byte_offset == 0)
        result = bfs_sb_probe(bio, byte_length, &superblock);
    if (result != BFS_OK) {
        if (result == BFS_ERR_UNSUPPORTED)
            bfs_sb_describe_unsupported(&superblock, diagnostic);
        bfs_bio_close(bio);
        *error = result;
        return NULL;
    }
    *error = BFS_OK;
    return bio;
}

const char *bfs_host_error_text(bfs_err_t error)
{
    switch (error) {
    case BFS_OK: return "success";
    case BFS_ERR_IO: return "input/output error";
    case BFS_ERR_NOMEM: return "out of memory";
    case BFS_ERR_CORRUPT: return "filesystem structure is damaged";
    case BFS_ERR_NOSPC: return "no space left on the volume";
    case BFS_ERR_NOTFOUND: return "not found";
    case BFS_ERR_EXISTS: return "already exists";
    case BFS_ERR_NOTEMPTY: return "not empty";
    case BFS_ERR_INVAL: return "invalid argument";
    case BFS_ERR_AGAIN: return "operation incomplete";
    case BFS_ERR_UNSUPPORTED: return "unsupported on-disk format";
    case BFS_ERR_OVERFLOW: return "geometry exceeds the block address range";
    case BFS_ERR_PROTECTED: return "protected";
    case BFS_ERR_NAME_TOO_LONG: return "name too long";
    default: return "unknown error";
    }
}

void bfs_host_report(const char *prefix, const char *subject, bfs_err_t error)
{
    fputs(prefix, stderr);
    fputs(" ", stderr);
    fputs(subject, stderr);
    fputs(": ", stderr);
    fputs(bfs_host_error_text(error), stderr);
    fputs("\n", stderr);
}

void bfs_host_note_mutation_completed(void)
{
    mutation_completed = true;
}

int bfs_host_finish_command(int command_status)
{
    bool output_failed = ferror(stdout) != 0;
    if (fflush(stdout) != 0 || ferror(stdout)) output_failed = true;
    if (!output_failed) return command_status;

    if (mutation_completed) {
        fputs("Output failed after a filesystem change completed. Inspect the image before retrying.\n",
              stderr);
        return BFS_HOST_EXIT_MUTATION_OUTPUT_FAILURE;
    } else {
        fputs("Failed to write the command output to stdout.\n", stderr);
        return BFS_HOST_EXIT_OUTPUT_FAILURE;
    }
}

/* Returns 0 when formatting may proceed, otherwise the command's exit code. */
static int format_preflight(bfs_bio_t *bio, const char *path, bool force)
{
    bfs_superblock_t superblock = {0};
    uint64_t byte_offset, byte_length;
    uint32_t block_size = bio->block_size;
    bfs_blk_t block_count = bio->block_count;
    bfs_err_t result = bfs_posix_bio_get_range(bio, &byte_offset, &byte_length);
    bool replaceable;

    if (result != BFS_OK) {
        bfs_host_report("Cannot inspect", path, result);
        return 1;
    }
    result = bfs_sb_probe(bio, byte_length, &superblock);
    replaceable = result == BFS_ERR_UNSUPPORTED && bfs_sb_replaceable(bio, byte_length);
    /* A successful probe leaves the detected geometry behind. */
    bio->block_size = block_size;
    bio->block_count = block_count;
    if (result == BFS_OK) {
        if (force) return 0;
        fprintf(stderr, "%s already holds the BFS volume \"%s\"; "
                "use --force to replace it\n", path, (const char *)superblock.volname);
        return 1;
    }
    if (result == BFS_ERR_UNSUPPORTED) {
        char diagnostic[BFS_FORMAT_ERROR_MAX] = {0};
        bfs_sb_describe_unsupported(&superblock, diagnostic);
        if (replaceable && force) return 0;
        fputs(diagnostic, stderr);
        fputs("\n", stderr);
        if (replaceable)
            fprintf(stderr, "Use --force to replace the older BFS volume on %s\n", path);
        return 1;
    }
    return 0;
}

int bfs_host_format_image(const char *path, uint32_t block_size, const char *label,
                          bool force)
{
    bfs_posix_bio_options_t options = {
        .block_size = block_size,
        .writable = true,
        .lock = true,
    };
    bfs_bio_t *bio = bfs_posix_bio_open(path, &options);
    if (!bio) {
        bfs_host_report_open_failure(path, true, errno);
        return 1;
    }
    int refused = format_preflight(bio, path, force);
    if (refused) {
        bfs_bio_close(bio);
        return refused;
    }
    bfs_err_t error = bfs_fs_format(bio, label, 0);
    if (error != BFS_OK) {
        bfs_host_report("Cannot format", path, error);
        bfs_bio_close(bio);
        return 1;
    }
    bfs_host_note_mutation_completed();
    printf("Formatted %s: %u blocks of %u bytes\n", path, bio->block_count, block_size);
    bfs_bio_close(bio);
    return 0;
}

/* Keep all variable labels separate from the fixed numeric format. */
static void check_count(FILE *stream, const char *label, uint32_t count)
{
    fputs(label, stream);
    fprintf(stream, "%u", count); /* Flawfinder: ignore */
}

static void report_check_incomplete(const char *path, bfs_err_t result,
                                    const bfs_fsck_report_t *report)
{
    static const char *const phases[] = {
        "setup", "free tree", "directory tree", "inode tree", "snapshot tree",
        "refcount tree", "extent tree", "data", "repair", "repair commit"
    };
    bfs_host_report("Check incomplete for", path, result);
    fputs("  Phase: ", stderr);
    fputs(phases[report->phase], stderr);
    if (report->block) {
        bool direct = report->phase == BFS_CHECK_DATA || report->phase == BFS_CHECK_REPAIR;
        check_count(stderr, direct ? "  block: " : "  tree root: ", report->block);
    }
    if (report->inode) check_count(stderr, "  inode: ", report->inode);
    if (report->leaked_blocks) {
        check_count(stderr, "  Repair proposed: ", report->leaked_blocks);
        fputs(" blocks, unconfirmed", stderr);
    }
    fputc('\n', stderr);
}

static bfs_err_t close_checked_image(bfs_bio_t *bio, bfs_fs_t *fs, bool repair)
{
    bfs_err_t result = BFS_OK;
    if (!repair) {
        result = bfs_fs_unmount(fs);
    } else {
        /* bfs_fs_check() commits exactly once only when it repaired leaked
         * blocks. A normal writable unmount would publish an otherwise empty
         * transaction after a clean repair check. */
        bfs_fs_abandon(fs);
    }
    bfs_bio_close(bio);
    return result;
}

static int report_check_result(const bfs_fsck_report_t *report, bool repair)
{
    if (report->leaked_blocks) {
        check_count(stdout, "  Leaked blocks: ", report->leaked_blocks);
        if (repair) {
            check_count(stdout, "\n  Repair proposed: ", report->leaked_blocks);
            puts(" blocks");
            if (report->repaired_blocks) {
                check_count(stdout, "  Repair confirmed: ", report->repaired_blocks);
                puts(" blocks");
                bfs_host_note_mutation_completed();
            }
        } else {
            check_count(stdout, "\n  Repair available: ", report->leaked_blocks);
            puts(" blocks (run --repair)");
        }
    }
    check_count(stdout, "\n  Errors: ", report->errors);
    check_count(stdout, "  Warnings: ", report->warnings);
    puts(report->errors ? "\n  ERRORS FOUND" :
         (report->warnings ? "\n  Minor issues" : "\n  CLEAN"));
    return report->errors ? 2 : (report->warnings ? 1 : 0);
}

int bfs_host_check_image(const char *path, bool repair)
{
    bfs_err_t open_error;
    char diagnostic[BFS_FORMAT_ERROR_MAX] = {0};
    bfs_bio_t *bio = bfs_host_open_bfs_image(path, repair, &open_error, diagnostic);
    if (!bio) {
        if (diagnostic[0]) {
            fputs(diagnostic, stderr);
            fputs("\n", stderr);
        } else {
            bfs_host_report("Cannot open", path, open_error);
        }
        return 1;
    }

    bfs_fs_t fs;
    bfs_err_t result = repair ? bfs_fs_mount(&fs, bio) : bfs_fs_mount_readonly(&fs, bio);
    if (result != BFS_OK) {
        bfs_host_report("Cannot mount", path, result);
        bfs_bio_close(bio);
        return 1;
    }

    printf("=== BFS Filesystem Check ===\n");
    printf("  Volume: %s  Blocks: %u  Free: %u\n", fs.txn.sb.volname,
           bio->block_count, fs.freespace.total_free);
    bfs_fsck_report_t report = {0};
    result = bfs_fs_check(&fs, repair, &report);
    bool check_incomplete = result != BFS_OK &&
                            !(result == BFS_ERR_CORRUPT && report.errors);
    if (check_incomplete) report_check_incomplete(path, result, &report);

    bfs_err_t close_result = close_checked_image(bio, &fs, repair);
    if (close_result != BFS_OK)
        bfs_host_report("Cannot close after check", path, close_result);
    if (check_incomplete || close_result != BFS_OK)
        return BFS_HOST_EXIT_CHECK_INCOMPLETE;

    return report_check_result(&report, repair);
}
