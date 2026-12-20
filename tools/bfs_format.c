/* SPDX-License-Identifier: MPL-2.0 */
/* Formatting subcommand for the AmigaOS BFS administration command. */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/filehandler.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include "../include/bfs_diagnostics.h"
#include "bfs_command.h"

#define ACTION_FORMAT 1020

/* Refuses to replace a mounted BFS volume without FORCE. Returns 0 to go on. */
static int refuse_mounted_volume(struct MsgPort *port, const char *drive, int force)
{
    struct InfoData *info = (struct InfoData *)AllocVec(sizeof(*info),
                                                        MEMF_PUBLIC | MEMF_CLEAR);
    char name[32];
    int packet_ok;
    int mounted;

    if (!info) {
        PrintFault(ERROR_NO_FREE_STORE, DOS_CSTR("bfs format"));
        return 20;
    }
    mounted = bfs_mounted_bfs(port, info, &packet_ok);
    if (mounted) bfs_volume_name(info, name, (int)sizeof(name));
    FreeVec(info);
    if (!mounted || force) return 0;
    bfs_put(drive);
    bfs_put(" holds the BFS volume \"");
    bfs_put(name);
    bfs_put("\". Add FORCE to replace it.\n");
    return 20;
}

/* Reports an incompatible medium. Returns 0 when formatting may go on. */
static int refuse_incompatible_medium(struct MsgPort *port, int force)
{
    char message[BFS_FORMAT_ERROR_MAX] = {0};
    BOOL replaceable;

    if (!DoPkt(port, BFS_ACTION_FORMAT_ERROR, BFS_CLI_PTR(message), sizeof(message),
               0, 0, 0))
        return 0;
    replaceable = IoErr() == BFS_FORMAT_REPLACEABLE;
    message[sizeof(message) - 1] = 0;
    bfs_put(message);
    bfs_put("\n");
    /* Only an older BFS format may be replaced, and only on request. */
    if (!replaceable) return 20;
    if (force) return 0;
    bfs_put("Add FORCE to replace the older BFS volume.\n");
    return 20;
}

/* Sends ACTION_FORMAT while the drive is inhibited and reports the result. */
static int format_inhibited(struct MsgPort *port, const char *drive, bfs_bstr_t *bstr)
{
    char format_message[BFS_FORMAT_ERROR_MAX] = {0};
    LONG result, format_error, uninhibited, uninhibit_error;

    if (!Inhibit(DOS_CSTR(drive), DOSTRUE)) {
        PrintFault(IoErr(), DOS_CSTR("bfs"));
        return 20;
    }
    result = DoPkt(port, ACTION_FORMAT, BFS_CLI_PTR(MKBADDR(bfs_bstr_bytes(bstr))), 0, 0, 0, 0);
    format_error = IoErr();
    uninhibited = Inhibit(DOS_CSTR(drive), DOSFALSE);
    uninhibit_error = IoErr();
    if (!result && format_error == ERROR_NOT_IMPLEMENTED) {
        DoPkt(port, BFS_ACTION_FORMAT_ERROR, BFS_CLI_PTR(format_message),
              sizeof(format_message), 0, 0, 0);
        format_message[sizeof(format_message) - 1] = 0;
    }
    if (!uninhibited) {
        PrintFault(uninhibit_error, DOS_CSTR("bfs"));
        return 20;
    }
    if (result) {
        bfs_note_mutation_completed();
        bfs_put("Format complete.\n");
        return 0;
    }
    if (format_message[0]) {
        bfs_put(format_message);
        bfs_put("\n");
    } else {
        PrintFault(format_error, DOS_CSTR("bfs"));
    }
    return 20;
}

int bfs_format_command(const char *drive, const char *name, int force)
{
    struct MsgPort *port = NULL;
    struct DevProc *device;
    bfs_bstr_t bstr;
    int result;

    if (!bfs_build_name_bstr(bfs_bstr_bytes(&bstr), name)) {
        bfs_put("Volume names must contain 1 to 31 characters.\n");
        return 10;
    }
    device = GetDeviceProc(DOS_CSTR(drive), NULL);
    if (device) port = device->dvp_Port;
    if (!port) {
        bfs_put("Cannot find handler for ");
        bfs_put(drive);
        bfs_put("\n");
        if (device) FreeDeviceProc(device);
        return 20;
    }

    result = refuse_mounted_volume(port, drive, force);
    if (!result) result = refuse_incompatible_medium(port, force);
    if (!result) {
        bfs_put("Formatting ");
        bfs_put(drive);
        bfs_put(" as \"");
        bfs_put(name);
        bfs_put("\"...\n");
        if (bfs_output_failed()) result = 20;
        else result = format_inhibited(port, drive, &bstr);
    }
    FreeDeviceProc(device);
    return result;
}
