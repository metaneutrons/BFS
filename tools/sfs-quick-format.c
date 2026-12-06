/* SPDX-License-Identifier: MPL-2.0 */
/* Quick-format an SFS volume without a console, for emulator-test/fs-matrix.sh.
 *
 * Usage: sfs-quick-format DRIVE: NAME [NORECYCLED]
 *
 * SmartFilesystem does not answer ACTION_FORMAT, which C:Format sends, and
 * its own SFSformat only formats after RETURN on an interactive console.
 * This program sends SFS's format packet itself while the drive is
 * inhibited. Interface values: ACTION_SFS_FORMAT is the SFS packet base
 * 0xF00000 + 103; its tag list takes the volume name (TAG_USER + 1) and the
 * no-Recycled switch (TAG_USER + 2), as SFS 1.279 documents them.
 */
#include <exec/types.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <utility/tagitem.h>
#include <proto/dos.h>
#include <proto/exec.h>

#define ACTION_SFS_FORMAT (0xF00000L + 103L)
#define SFS_FORMAT_NAME (TAG_USER + 1UL)
#define SFS_FORMAT_NORECYCLED (TAG_USER + 2UL)

static BOOL text_equal(const char *left, const char *right)
{
    while (*left && *left == *right) {
        left++;
        right++;
    }
    return *left == *right;
}

int main(int argc, char **argv)
{
    struct DevProc *process;
    struct MsgPort *port;
    struct TagItem tags[3];
    LONG ok;

    if (argc < 3 || argc > 4 || (argc == 4 && !text_equal(argv[3], "NORECYCLED"))) {
        PutStr("Usage: sfs-quick-format DRIVE: NAME [NORECYCLED]\n");
        return 20;
    }
    /* GetDeviceProc starts the handler if the drive was not used yet. */
    process = GetDeviceProc(argv[1], NULL);
    if (!process) {
        PrintFault(IoErr(), "sfs-quick-format: drive");
        return 20;
    }
    port = process->dvp_Port;

    tags[0].ti_Tag = SFS_FORMAT_NAME;
    tags[0].ti_Data = (ULONG)argv[2];
    tags[1].ti_Tag = argc == 4 ? SFS_FORMAT_NORECYCLED : TAG_IGNORE;
    tags[1].ti_Data = TRUE;
    tags[2].ti_Tag = TAG_END;
    tags[2].ti_Data = 0;

    if (!DoPkt(port, ACTION_INHIBIT, DOSTRUE, 0, 0, 0, 0)) {
        PrintFault(IoErr(), "sfs-quick-format: inhibit");
        FreeDeviceProc(process);
        return 20;
    }
    ok = DoPkt(port, ACTION_SFS_FORMAT, (LONG)tags, 0, 0, 0, 0);
    if (!ok) PrintFault(IoErr(), "sfs-quick-format: format");
    DoPkt(port, ACTION_INHIBIT, DOSFALSE, 0, 0, 0, 0);
    FreeDeviceProc(process);
    if (!ok) return 20;
    PutStr("sfs-quick-format: done\n");
    return 0;
}
