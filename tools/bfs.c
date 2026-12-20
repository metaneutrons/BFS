/* SPDX-License-Identifier: MPL-2.0 */
/* Canonical AmigaOS administration command for BFS. */

#include <exec/types.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/rdargs.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "bfs_command.h"
#include "commit_protocol.h"
#include "../include/bfs_diagnostics.h"

#ifndef BFS_VERSION
#define BFS_VERSION "development"
#endif

#define VSTRING "bfs " BFS_VERSION
#define VERSTAG "\0$VER: " VSTRING

static const char version[] = VERSTAG;

static void usage(void)
{
    bfs_put(VSTRING "\n\n");
    bfs_put("Usage:\n");
    bfs_put("  bfs format DRIVE: NAME [FORCE]\n");
    bfs_put("  bfs snapshot create DRIVE: NAME\n");
    bfs_put("  bfs snapshot delete DRIVE: NAME\n");
    bfs_put("  bfs snapshot list DRIVE:\n");
    bfs_put("  bfs snapshot dir DRIVE: NAME [DIRS|FILES]\n");
    bfs_put("  bfs snapshot inspect DRIVE: NAME [DIRS|FILES]\n");
    bfs_put("  bfs snapshot mount DRIVE: NAME TARGET:\n");
    bfs_put("  bfs snapshot unmount TARGET:\n");
    bfs_put("  bfs check DRIVE:\n");
    bfs_put("  bfs info DRIVE:\n");
    bfs_put("  bfs commit DRIVE: [SYNC|DELAYED]\n");
}

static int finish_command(int result)
{
    if (bfs_output_failed()) {
        /* DOS return codes keep an output failure distinct from command errors.
         * The second status tells scripts that the operation already completed. */
        return bfs_mutation_completed() ? BFS_CLI_MUTATION_OUTPUT_FAILURE
                                        : BFS_CLI_OUTPUT_FAILURE;
    }
    return result;
}

/* Show or change when the handler commits: DELAYED (default) commits within
 * about a second, SYNC at every close and metadata change. */
int bfs_commit_command(const char *drive, const char *mode)
{
    struct MsgPort *port = DeviceProc(DOS_CSTR(drive));
    LONG requested = BFS_COMMIT_MODE_QUERY;
    LONG result;

    if (mode) {
        if (bfs_equal_nocase(mode, "sync")) {
            requested = BFS_COMMIT_MODE_SYNC;
        } else if (bfs_equal_nocase(mode, "delayed")) {
            requested = BFS_COMMIT_MODE_DELAYED;
        } else {
            usage();
            return 10;
        }
    }
    if (!port) {
        bfs_put("Cannot find handler for ");
        bfs_put(drive);
        bfs_put("\n");
        return 20;
    }
    result = DoPkt(port, BFS_ACTION_COMMIT_MODE, requested, 0, 0, 0, 0);
    if (result != BFS_COMMIT_MODE_SYNC && result != BFS_COMMIT_MODE_DELAYED) {
        PrintFault(IoErr(), DOS_CSTR("bfs commit"));
        return 20;
    }
    if (mode) bfs_note_mutation_completed();
    bfs_put(drive);
    bfs_put(result == BFS_COMMIT_MODE_SYNC ? " commits SYNC\n" : " commits DELAYED\n");
    return 0;
}

static void put_state(LONG state)
{
    if (state == ID_WRITE_PROTECTED) bfs_put("read-only\n");
    else if (state == ID_VALIDATED) bfs_put("read/write\n");
    else bfs_put("not mounted\n");
}

/* Explains why a drive holds no mounted BFS volume. */
static int info_refusal(struct MsgPort *port, const char *drive, int packet_ok)
{
    char message[BFS_FORMAT_ERROR_MAX] = {0};

    if (!packet_ok) {
        PrintFault(IoErr(), DOS_CSTR("bfs info"));
        return 20;
    }
    bfs_put(drive);
    bfs_put(" holds no mounted BFS volume.\n");
    if (DoPkt(port, BFS_ACTION_FORMAT_ERROR, BFS_CLI_PTR(message), sizeof(message),
              0, 0, 0)) {
        message[sizeof(message) - 1] = 0;
        bfs_put(message);
        bfs_put("\n");
    }
    return 20;
}

int bfs_info_command(const char *drive)
{
    struct MsgPort *port = DeviceProc(DOS_CSTR(drive));
    struct InfoData *info;
    char name[32];
    int packet_ok;
    LONG commit;

    if (!port) {
        bfs_put("Cannot find handler for ");
        bfs_put(drive);
        bfs_put("\n");
        return 20;
    }
    info = (struct InfoData *)AllocVec(sizeof(*info), MEMF_PUBLIC | MEMF_CLEAR);
    if (!info) {
        PrintFault(ERROR_NO_FREE_STORE, DOS_CSTR("bfs info"));
        return 20;
    }
    if (!bfs_mounted_bfs(port, info, &packet_ok)) {
        FreeVec(info);
        return info_refusal(port, drive, packet_ok);
    }
    bfs_volume_name(info, name, (int)sizeof(name));
    bfs_put(VSTRING "\nDrive:      ");
    bfs_put(drive);
    bfs_put("\nVolume:     ");
    bfs_put(name);
    bfs_put("\nState:      ");
    put_state(info->id_DiskState);
    bfs_put("Block size: ");
    bfs_putnum(info->id_BytesPerBlock);
    bfs_put("\nBlocks:     ");
    bfs_putnum(info->id_NumBlocks);
    bfs_put(" total, ");
    bfs_putnum(info->id_NumBlocksUsed);
    bfs_put(" used, ");
    bfs_putnum(info->id_NumBlocks - info->id_NumBlocksUsed);
    bfs_put(" free\n");
    FreeVec(info);
    commit = DoPkt(port, BFS_ACTION_COMMIT_MODE, BFS_COMMIT_MODE_QUERY, 0, 0, 0, 0);
    if (commit == BFS_COMMIT_MODE_SYNC || commit == BFS_COMMIT_MODE_DELAYED) {
        bfs_put("Commit:     ");
        bfs_put(commit == BFS_COMMIT_MODE_SYNC ? "SYNC\n" : "DELAYED\n");
    }
    return 0;
}

static int dispatch_command(const char *command, const char *first,
                            const char *second, const char *third,
                            const char *fourth)
{
    if (bfs_equal_nocase(command, "format")) {
        if (!first || !second || fourth || (third && !bfs_equal_nocase(third, "force"))) {
            usage();
            return 10;
        }
        return bfs_format_command(first, second, third != NULL);
    }
    if (bfs_equal_nocase(command, "snapshot")) {
        if (!first || !second) {
            usage();
            return 10;
        }
        return bfs_snapshot_command(first, second, third, fourth);
    }
    if (bfs_equal_nocase(command, "info")) {
        if (!first || second || third || fourth) {
            usage();
            return 10;
        }
        return bfs_info_command(first);
    }
    if (bfs_equal_nocase(command, "commit")) {
        if (!first || third || fourth) {
            usage();
            return 10;
        }
        return bfs_commit_command(first, second);
    }
    if (bfs_equal_nocase(command, "check")) {
        if (!first || second || third || fourth) {
            usage();
            return 10;
        }
        return bfs_check_command(first);
    }
    usage();
    return 10;
}

int main(void)
{
    struct Process *process = (struct Process *)FindTask(NULL);
    APTR old_window = process->pr_WindowPtr;
    struct RDArgs *rdargs;
    bfs_cli_word_t arguments[5] = {0, 0, 0, 0, 0};
    const char *command;
    const char *first;
    const char *second;
    const char *third;
    const char *fourth;
    int result;

    (void)version;
    bfs_output_reset();
    process->pr_WindowPtr = (APTR)-1;
    rdargs = ReadArgs(DOS_CSTR("COMMAND/A,ARG1,ARG2,ARG3,ARG4"), arguments, NULL);
    if (!rdargs) {
        usage();
        process->pr_WindowPtr = old_window;
        return finish_command(10);
    }

    command = (const char *)arguments[0];
    first = (const char *)arguments[1];
    second = (const char *)arguments[2];
    third = (const char *)arguments[3];
    fourth = (const char *)arguments[4];
    result = dispatch_command(command, first, second, third, fourth);

    FreeArgs(rdargs);
    process->pr_WindowPtr = old_window;
    return finish_command(result);
}
