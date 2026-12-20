/* SPDX-License-Identifier: MPL-2.0 */
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/rdargs.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include "../../src/amiga/string.h"
#include "../../include/bfs_diagnostics.h"

char *strstr(const char *text, const char *needle);

/* "version N is too new" or "version N uses unsupported options" */
static void version_text(char *out, const char *prefix, LONG version, const char *suffix)
{
    while (*prefix) *out++ = *prefix++;
    char digits[12];
    int count = 0;
    do { digits[count++] = '0' + version % 10; version /= 10; } while (version);
    while (count) *out++ = digits[--count];
    while (*suffix) *out++ = *suffix++;
    *out = 0;
}

/* A caller can reuse its packet immediately after the reply. A subsequent
 * synchronous packet orders the check for duplicate replies or late writes
 * without requiring a sleep or a timing assumption. */
static BOOL check_reply_ownership(struct MsgPort *port)
{
    struct MsgPort *reply = CreateMsgPort();
    if (!reply) return FALSE;
    struct StandardPacket request;
    ULONG words[BFS_CHECK_REPORT_WORDS];
    memset(words, 0x55, sizeof(words));
    memset(&request, 0, sizeof(request));
    request.sp_Msg.mn_Node.ln_Name = (char *)&request.sp_Pkt;
    request.sp_Msg.mn_Length = sizeof(request);
    request.sp_Pkt.dp_Link = &request.sp_Msg;
    request.sp_Pkt.dp_Port = reply;
    request.sp_Pkt.dp_Type = BFS_ACTION_CHECK;
    request.sp_Pkt.dp_Arg1 = (LONG)words;
    request.sp_Pkt.dp_Arg2 = sizeof(words) - 1;
    PutMsg(port, &request.sp_Msg);
    WaitPort(reply);
    BOOL ok = GetMsg(reply) == &request.sp_Msg &&
              request.sp_Pkt.dp_Port == port && !request.sp_Pkt.dp_Res1 &&
              request.sp_Pkt.dp_Res2 == ERROR_BAD_NUMBER;
    /* The handler runs in another task. Force the sentinel writes and
     * reload both fields after the ordering packet has returned. */
    volatile struct DosPacket *returned = &request.sp_Pkt;
    returned->dp_Res1 = 123;
    returned->dp_Res2 = 456;
    LONG minimum = DoPkt(port, BFS_ACTION_CHECK_MINIMUM, 0, 0, 0, 0, 0);
    if (GetMsg(reply) || minimum <= 0) ok = FALSE;
    if (returned->dp_Res1 != 123 || returned->dp_Res2 != 456) ok = FALSE;
    const volatile ULONG *reply_words = words;
    for (unsigned i = 0; i < BFS_CHECK_REPORT_WORDS; ++i)
        if (reply_words[i] != 0x55555555UL) ok = FALSE;
    DeleteMsgPort(reply);
    return ok;
}

static BOOL write_diagnosis(const char *message)
{
    BPTR diagnosis = Open("SYS:diagnosis.txt", MODE_NEWFILE);
    if (!diagnosis) return FALSE;
    LONG length = 0;
    while (length < BFS_FORMAT_ERROR_MAX && message[length]) length++;
    BOOL ok = Write(diagnosis, (APTR)message, length) == length;
    if (!Close(diagnosis)) ok = FALSE;
    return ok;
}

/* expected is 0 for a compatible medium, otherwise the version on the
 * medium; supported is the version the driver under test implements. */
static BOOL check_format(LONG expected, LONG supported)
{
    struct DevProc *device = GetDeviceProc("DH1:", NULL);
    if (!device) return FALSE;
    struct MsgPort *port = device->dvp_Port;
    char message[BFS_FORMAT_ERROR_MAX];
    memset(message, 0x55, sizeof(message));
    LONG result = DoPkt(port, BFS_ACTION_FORMAT_ERROR, (LONG)message, 1, 0, 0, 0);
    BOOL ok = !result && IoErr() == ERROR_BAD_NUMBER && message[0] == 0x55;
    result = DoPkt(port, BFS_ACTION_FORMAT_ERROR, (LONG)message, sizeof(message), 0, 0, 0);
    ok = ok && IoErr() == 0 && message[sizeof(message) - 1] == 0;
    message[sizeof(message) - 1] = 0;
    if (expected) {
        /* A newer version, or unknown options on the supported version. */
        char needle[64];
        if (expected > supported)
            version_text(needle, "version ", expected, " is too new");
        else
            version_text(needle, "version ", expected, " uses unsupported options 0x80000000");
        ok = ok && result && strstr(message, needle);
        if (expected > supported) {
            version_text(needle, "supports version ", supported, ".");
            ok = ok && strstr(message, needle);
        }
        if (!write_diagnosis(message)) ok = FALSE;
        /* Refuse both ordinary access and explicit format without a requester. */
        BPTR file = Open("DH1:must-not-exist", MODE_NEWFILE);
        if (file) { Close(file); ok = FALSE; }
        else if (IoErr() != ERROR_NOT_IMPLEMENTED) ok = FALSE;
        UBYTE name[] = {4, 'T', 'e', 's', 't', 0};
        result = DoPkt(port, 1020, (LONG)MKBADDR(name), 0, 0, 0, 0);
        ok = ok && !result && IoErr() == ERROR_NOT_IMPLEMENTED;
        if (!Inhibit("DH1:", DOSTRUE)) ok = FALSE;
        result = DoPkt(port, BFS_ACTION_FORMAT_ERROR, (LONG)message, sizeof(message), 0, 0, 0);
        ok = ok && result && IoErr() == 0;
        if (!Inhibit("DH1:", DOSFALSE)) ok = FALSE;
    } else {
        ok = ok && !result && message[0] == 0;
        if (!check_reply_ownership(port)) ok = FALSE;
        BPTR root = Lock("DH1:", ACCESS_READ);
        if (!root) ok = FALSE;
        else UnLock(root);
    }
    FreeDeviceProc(device);
    return ok;
}

int main(void)
{
    struct Process *process = (struct Process *)FindTask(NULL);
    APTR old_window = process->pr_WindowPtr;
    process->pr_WindowPtr = (APTR)-1;
    LONG args[3] = {0, 0, 0};
    struct RDArgs *parsed = ReadArgs("EXPECT/N/A,AFTER_FORMAT/S,SUPPORTED/N/K", args, NULL);
    LONG supported = parsed && args[2] ? *(LONG *)args[2] : 3;
    BOOL ok = parsed && (args[1] != 0 || check_format(*(LONG *)args[0], supported));
    if (parsed) FreeArgs(parsed);
    BPTR result = Open("SYS:compatibility.result", MODE_NEWFILE);
    const char *text = ok ? "PASS\n" : "FAIL\n";
    BOOL recorded = result && Write(result, (APTR)text, 5) == 5;
    if (result && !Close(result)) recorded = FALSE;
    if (recorded) {
        BPTR marker = Open("SYS:compatibility.result.done", MODE_NEWFILE);
        if (marker) Close(marker);
    }
    process->pr_WindowPtr = old_window;
    return ok && recorded ? 0 : 20;
}
