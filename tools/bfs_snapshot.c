/* SPDX-License-Identifier: MPL-2.0 */
/* Snapshot subcommands for the AmigaOS BFS administration command. */

#include <exec/types.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/datetime.h>
#include <proto/dos.h>

#include "bfs_command.h"
#include "snapshot_protocol.h"
#include "../include/bfs_types.h"

static int name_contains(const char *name, char character)
{
    while (*name) {
        if (*name++ == character) return 1;
    }
    return 0;
}

static int reserved_snapshot_name(const char *name)
{
    static const char prefix[] = ".deleting_";
    int index;
    for (index = 0; index < 10; index++) {
        if (name[index] != prefix[index]) return 0;
    }
    return 1;
}

static void put_protection(ULONG protection)
{
    static const char letters[] = "hsparwed";
    char text[9];
    int index;

    for (index = 0; index < 8; index++) {
        ULONG bit = 1UL << (7 - index);
        int enabled = (index < 4) ? ((protection & bit) != 0)
                                  : ((protection & bit) == 0);
        text[index] = enabled ? letters[index] : '-';
    }
    text[8] = 0;
    bfs_put(text);
}

static void put_date(ULONG days)
{
    struct DateStamp stamp;
    struct DateTime date_time;
    char buffer[32];

    stamp.ds_Days = days;
    stamp.ds_Minute = 0;
    stamp.ds_Tick = 0;
    date_time.dat_Stamp = stamp;
    date_time.dat_Format = FORMAT_DEF;
    date_time.dat_Flags = 0;
    date_time.dat_StrDay = NULL;
    date_time.dat_StrDate = DOS_UBYTES(buffer);
    date_time.dat_StrTime = NULL;
    if (DateToStr(&date_time)) bfs_put(buffer);
    else bfs_putnum((LONG)days);
}

static int snapshot_create_or_delete(struct MsgPort *port, const char *operation,
                                     const char *name, const char *option)
{
    bfs_bstr_t bstr = {0};
    const char *label = bfs_equal_nocase(operation, "create") ? "CREATE" : "DELETE";
    LONG action;

    if (!name || !name[0]) {
        bfs_put(label);
        bfs_put(" requires a name.\n");
        return 10;
    }
    if (option) {
        bfs_put(label);
        bfs_put(" does not accept an option.\n");
        return 10;
    }
    if (bfs_equal_nocase(operation, "create") &&
        (bfs_contains_slash(name) || name_contains(name, ':'))) {
        bfs_put("Snapshot names cannot contain '/' or ':'.\n");
        return 10;
    }
    if (bfs_equal_nocase(operation, "create") && reserved_snapshot_name(name)) {
        bfs_put("Snapshot names cannot start with '.deleting_'.\n");
        return 10;
    }
    if (!bfs_build_name_bstr(bfs_bstr_bytes(&bstr), name)) {
        bfs_put("Snapshot names must contain 1 to 31 bytes.\n");
        return 10;
    }
    action = bfs_equal_nocase(operation, "create") ? BFS_ACTION_SNAPSHOT_CREATE
                                                    : BFS_ACTION_SNAPSHOT_DELETE;
    bfs_put(bfs_equal_nocase(operation, "create") ? "Creating snapshot \""
                                                   : "Deleting snapshot \"");
    bfs_put(name);
    bfs_put("\"...\n");
    if (bfs_output_failed()) return 20;
    if (DoPkt(port, action, BFS_CLI_PTR(MKBADDR(bfs_bstr_bytes(&bstr))), 0, 0, 0, 0)) {
        bfs_note_mutation_completed();
        bfs_put(bfs_equal_nocase(operation, "create") ? "Snapshot created.\n"
                                                       : "Snapshot deleted.\n");
        return 0;
    }
    PrintFault(IoErr(), DOS_CSTR("bfs"));
    return 20;
}

static void put_snapshot_row(ULONG id, const char *name)
{
    bfs_put("  #");
    bfs_putu64(id, 0);
    bfs_put("  ");
    bfs_putpad(name, 20);
    bfs_put("\n");
}

static void put_snapshot_count(int count)
{
    if (count == 0) {
        bfs_put("  (none)\n");
        return;
    }
    bfs_putnum(count);
    bfs_put(count == 1 ? " snapshot\n" : " snapshots\n");
}

static int snapshot_list(struct MsgPort *port, const char *drive, const char *name,
                         const char *option)
{
    char buffer[64];
    ULONG last_id = 0;
    int count = 0;

    if (name || option) {
        bfs_put("LIST accepts only a drive.\n");
        return 10;
    }
    bfs_put("Snapshots on ");
    bfs_put(drive);
    bfs_put("\n");
    while (1) {
        LONG result = DoPkt(port, BFS_ACTION_SNAPSHOT_LIST, BFS_CLI_PTR(buffer),
                            (LONG)sizeof(buffer), (LONG)last_id, 0, 0);
        ULONG next_id;
        ULONG snapshot_id;
        char *snapshot_name;
        int length = 0;

        if (!result) {
            LONG error = IoErr();
            if (error != 0) {
                PrintFault(error, DOS_CSTR("bfs"));
                return 20;
            }
            break;
        }
        next_id = (ULONG)IoErr();
        snapshot_name = buffer;
        while (length < 32 && snapshot_name[length]) length++;
        if (length == 0 || length >= 32 || next_id <= last_id) {
            bfs_put("Invalid snapshot list response.\n");
            return 20;
        }
        snapshot_id = bfs_load_be32(buffer + length + 1);
        if (snapshot_id != next_id) {
            bfs_put("Invalid snapshot list cursor.\n");
            return 20;
        }
        last_id = next_id;
        put_snapshot_row(snapshot_id, snapshot_name);
        count++;
    }
    put_snapshot_count(count);
    return 0;
}

static int snapshot_directory(struct MsgPort *port, const char *drive, int detailed,
                              const char *name, const char *option)
{
    bfs_bstr_t request = {0};
    char buffer[300];
    ULONG last_key = 0;
    int count = 0;
    int show_directories = 1;
    int show_files = 1;

    if (option) {
        if (bfs_equal_nocase(option, "dirs")) show_files = 0;
        else if (bfs_equal_nocase(option, "files")) show_directories = 0;
        else {
            bfs_put("Valid DIR and INSPECT options are DIRS and FILES.\n");
            return 10;
        }
    }
    if (!name || !name[0]) {
        bfs_put(detailed ? "INSPECT" : "DIR");
        bfs_put(" requires a snapshot name.\n");
        return 10;
    }
    if (bfs_contains_slash(name)) {
        bfs_put("Snapshot listings currently support the snapshot root only.\n");
        return 10;
    }
    if (!bfs_build_name_bstr(bfs_bstr_bytes(&request), name)) {
        bfs_put("Snapshot names must contain 1 to 31 bytes.\n");
        return 10;
    }

    bfs_put("Directory \"");
    bfs_put(name);
    bfs_put(":\" on ");
    bfs_put(drive);
    bfs_put("\n");
    while (1) {
        LONG result = DoPkt(port, BFS_ACTION_SNAPSHOT_SHOW, BFS_CLI_PTR(MKBADDR(bfs_bstr_bytes(&request))),
                            BFS_CLI_PTR(buffer), (LONG)sizeof(buffer), (LONG)last_key, 0);
        ULONG next_key;
        char type;
        UBYTE entry_length;
        char *entry_name;

        if (!result) {
            LONG error = IoErr();
            if (error != 0) {
                PrintFault(error, DOS_CSTR("bfs"));
                return 20;
            }
            break;
        }
        type = buffer[0];
        entry_length = (UBYTE)buffer[1];
        if (type != 'D' && type != 'F') {
            bfs_put("Invalid snapshot entry response.\n");
            return 20;
        }
        entry_name = buffer + 2;
        entry_name[entry_length] = 0;
        next_key = (ULONG)IoErr();
        if (next_key <= last_key) {
            bfs_put("Invalid snapshot listing cursor.\n");
            return 20;
        }
        last_key = next_key;
        if ((type == 'D' && !show_directories) || (type == 'F' && !show_files)) continue;

        if (detailed) {
            ULONG size_hi, size_lo, protection, days;
            bfs_putpad(entry_name, 26);
            size_hi = bfs_load_be32(buffer + BFS_SNAPSHOT_ENTRY_META_OFFSET);
            size_lo = bfs_load_be32(buffer + BFS_SNAPSHOT_ENTRY_META_OFFSET + 4);
            protection = bfs_load_be32(buffer + BFS_SNAPSHOT_ENTRY_META_OFFSET + 8);
            days = bfs_load_be32(buffer + BFS_SNAPSHOT_ENTRY_META_OFFSET + 12);
            if (type == 'D') bfs_put("       Dir  ");
            else bfs_putu64(((unsigned long long)size_hi << 32) | size_lo, 10);
            bfs_put("  ");
            put_protection(protection);
            bfs_put("  ");
            put_date(days);
            bfs_put("\n");
        } else {
            bfs_put("  ");
            bfs_putpad(entry_name, 24);
            if (type == 'D') bfs_put("(dir)");
            bfs_put("\n");
        }
        count++;
    }
    bfs_putnum(count);
    bfs_put(count == 1 ? " entry\n" : " entries\n");
    return 0;
}

static int snapshot_capability(struct MsgPort *port, ULONG required)
{
    bfs_snapshot_capability_t capability = {0, 0};
    if (!DoPkt(port, BFS_ACTION_SNAPSHOT_CAPABILITY, BFS_CLI_PTR(&capability),
               sizeof(capability), 0, 0, 0) ||
        capability.version != BFS_SNAPSHOT_STARTUP_VERSION ||
        (capability.flags & required) == 0) {
        bfs_put("This handler does not support BFS snapshot volumes.\n");
        return 20;
    }
    return 0;
}

static int snapshot_mount(struct MsgPort *port, const char *drive,
                          const char *name, const char *target)
{
    bfs_bstr_t request = {0};
    int result;

    if (!name || !target || !name[0] || !target[0]) {
        bfs_put("MOUNT requires DRIVE:, SNAPSHOT-NAME and TARGET:.\n");
        return 10;
    }
    if (!bfs_build_name_bstr(bfs_bstr_bytes(&request), name)) {
        bfs_put("Snapshot names must contain 1 to 31 bytes.\n");
        return 10;
    }
    result = snapshot_capability(port, BFS_SNAPSHOT_CAP_MOUNT_SOURCE);
    if (result) return result;
    if (!DoPkt(port, BFS_ACTION_SNAPSHOT_MOUNT,
               BFS_CLI_PTR(MKBADDR(bfs_bstr_bytes(&request))), BFS_CLI_PTR(target), 0, 0, 0)) {
        PrintFault(IoErr(), DOS_CSTR("bfs"));
        return 20;
    }
    bfs_note_mutation_completed();
    bfs_put("Mounted snapshot \"");
    bfs_put(name);
    bfs_put("\" from ");
    bfs_put(drive);
    bfs_put(" as ");
    bfs_put(target);
    bfs_put("\n");
    return 0;
}

static int snapshot_unmount(struct MsgPort *port, const char *target,
                            const char *name, const char *option)
{
    int result;
    if (name || option) {
        bfs_put("UNMOUNT accepts only a target drive.\n");
        return 10;
    }
    result = snapshot_capability(port, BFS_SNAPSHOT_CAP_MOUNTED_VIEW);
    if (result) return result;
    if (!DoPkt(port, ACTION_DIE, 0, 0, 0, 0, 0)) {
        PrintFault(IoErr(), DOS_CSTR("bfs"));
        return 20;
    }
    bfs_note_mutation_completed();
    bfs_put("Unmounted ");
    bfs_put(target);
    bfs_put("\n");
    return 0;
}

int bfs_snapshot_command(const char *operation, const char *drive,
                         const char *name, const char *option)
{
    struct MsgPort *port = DeviceProc(DOS_CSTR(drive));
    int result;

    if (!port) {
        bfs_put("Cannot find handler for ");
        bfs_put(drive);
        bfs_put("\n");
        return 20;
    }
    if (bfs_equal_nocase(operation, "create") || bfs_equal_nocase(operation, "delete")) {
        result = snapshot_create_or_delete(port, operation, name, option);
    } else if (bfs_equal_nocase(operation, "mount")) {
        result = snapshot_mount(port, drive, name, option);
    } else if (bfs_equal_nocase(operation, "unmount")) {
        result = snapshot_unmount(port, drive, name, option);
    } else if (bfs_equal_nocase(operation, "list")) {
        result = snapshot_list(port, drive, name, option);
    } else if (bfs_equal_nocase(operation, "dir")) {
        result = snapshot_directory(port, drive, 0, name, option);
    } else if (bfs_equal_nocase(operation, "inspect")) {
        result = snapshot_directory(port, drive, 1, name, option);
    } else {
        bfs_put("Unknown snapshot command: ");
        bfs_put(operation);
        bfs_put("\nValid: CREATE, DELETE, LIST, DIR, INSPECT, MOUNT, UNMOUNT\n");
        result = 10;
    }
    return result;
}
