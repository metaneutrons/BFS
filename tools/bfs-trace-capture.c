/* SPDX-License-Identifier: MPL-2.0 */
/* bfs-trace-capture VOLUME OUTPUT [SECONDS] [WAIT=n]
 *
 * Drain the event trace of a handler built with BFS_TRACE into a file, for the
 * real-use capture of docs/exall-trace.md (emulator-test/exall-capture.sh).
 *
 *   VOLUME   the device of the BFS volume, for example DH1:
 *   OUTPUT   the file the answers of the handler are appended to, one after the other
 *   SECONDS  how often to ask (default 3)
 *
 * It asks until Ctrl-C or until OUTPUT.stop exists, then drains once more and writes
 * OUTPUT.done with the handler's last sequence number and the number of records it lost.
 * OUTPUT.status says what it saw: when it started, every drain that carried records,
 * and whether the Workbench screen was open and the Workbench program was running. Without OUTPUT.done the trace ends where
 * the last answer ended and whatever the handler recorded after that is missing; the
 * host marks such a trace invalid.
 *
 * Cross-compile as the other guests: m68k-amigaos-gcc -noixemul. */
#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/rdargs.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include "../src/amiga/trace.h"

struct IntuitionBase *IntuitionBase;

#define CHUNK_RECORDS 64
static ULONG chunk[(BFS_TRACE_HEADER_BYTES + CHUNK_RECORDS * BFS_TRACE_RECORD_BYTES) / sizeof(ULONG)];
static char output_path[200];

static int text_length(const char *s)
{
    int n = 0;
    while (s[n]) n++;
    return n;
}

static void number_text(ULONG value, char *out)
{
    char tmp[12];
    int n = 0, i = 0;
    do {
        tmp[n++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value);
    while (n) out[i++] = tmp[--n];
    out[i] = 0;
}

/* Append a line to OUTPUT.status; the file is closed again so the host can read it at any time. */
static void say(const char *what, ULONG a, ULONG b, BOOL with_numbers)
{
    char path[220], line[160], num[12];
    int n = 0, i;
    for (i = 0; output_path[i] && n < 200; i++) path[n++] = output_path[i];
    for (i = 0; ".status"[i]; i++) path[n++] = ".status"[i];
    path[n] = 0;
    BPTR file = Open(path, MODE_READWRITE);
    if (!file) return;
    Seek(file, 0, OFFSET_END);
    n = 0;
    for (i = 0; what[i] && n < 100; i++) line[n++] = what[i];
    if (with_numbers) {
        line[n++] = ' ';
        number_text(a, num);
        for (i = 0; num[i]; i++) line[n++] = num[i];
        line[n++] = ' ';
        number_text(b, num);
        for (i = 0; num[i]; i++) line[n++] = num[i];
    }
    line[n++] = '\n';
    Write(file, line, n);
    Close(file);
}

static BOOL exists(const char *suffix)
{
    char path[220];
    int n = 0, i;
    for (i = 0; output_path[i] && n < 200; i++) path[n++] = output_path[i];
    for (i = 0; suffix[i]; i++) path[n++] = suffix[i];
    path[n] = 0;
    BPTR lock = Lock(path, SHARED_LOCK);
    if (lock) UnLock(lock);
    return lock != 0;
}

static BOOL workbench_screen_open(void)
{
    if (!IntuitionBase) return FALSE;
    struct Screen *screen = LockPubScreen("Workbench");
    if (screen) UnlockPubScreen(NULL, screen);
    return screen != NULL;
}

/* The Workbench screen exists as soon as Intuition is up, long before LoadWB; the Workbench
 * program is what lists drawers, and it runs as a process of that name. */
static BOOL workbench_task_running(void)
{
    struct Task *task;
    Forbid();
    task = FindTask((STRPTR)"Workbench");
    Permit();
    return task != NULL;
}

/* Ask until nothing is pending, appending each answer that holds records. last_answer
 * ends the session: the final answer is written even if it holds none, so that the file
 * says where the handler's sequence stood. */
static BOOL drain(struct MsgPort *port, BPTR out, BOOL final_answer, ULONG *next_seq, ULONG *lost,
                  ULONG *carried)
{
    for (;;) {
        if (DoPkt(port, BFS_ACTION_TRACE_READ, (LONG)chunk, sizeof(chunk), 0, 0, 0) != DOSTRUE) return FALSE;
        const bfs_trace_header_t *header = (const bfs_trace_header_t *)chunk;
        LONG bytes = (LONG)(BFS_TRACE_HEADER_BYTES + header->count * BFS_TRACE_RECORD_BYTES);
        *next_seq = header->next_seq;
        *lost = header->lost;
        *carried += header->count;
        if (header->count > 0 || (final_answer && header->pending == 0)) {
            if (Write(out, chunk, bytes) != bytes) return FALSE;
        }
        if (header->pending == 0) break;
    }
    Flush(out);
    return TRUE;
}

int main(void)
{
    LONG args[3] = {0, 0, 0};
    struct RDArgs *rdargs = ReadArgs("VOLUME/A,OUTPUT/A,SECONDS/N", args, NULL);
    if (!rdargs) {
        static const char usage[] = "Usage: bfs-trace-capture VOLUME OUTPUT [SECONDS]\n";
        Write(Output(), (APTR)usage, (LONG)text_length(usage));
        return 5;
    }
    const char *volume = (const char *)args[0];
    int length = text_length((const char *)args[1]);
    LONG seconds = args[2] ? *(LONG *)args[2] : 3;
    if (length <= 0 || length > 150 || seconds < 1) {
        FreeArgs(rdargs);
        return 5;
    }
    {
        int i;
        for (i = 0; i <= length; i++) output_path[i] = ((const char *)args[1])[i];
    }
    struct MsgPort *port = DeviceProc((STRPTR)volume);
    FreeArgs(rdargs);
    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 36);
    BPTR out = Open(output_path, MODE_NEWFILE);
    if (!port || !out) {
        say("cannot start: no handler port or no output file", 0, 0, FALSE);
        if (out) Close(out);
        return 10;
    }
    say("capture started", 0, 0, FALSE);

    ULONG next_seq = 0, lost = 0, carried = 0;
    BOOL last_wb = FALSE, last_task = FALSE, first = TRUE, ok = TRUE;
    ULONG cycles = 0;
    for (;;) {
        BOOL wb = workbench_screen_open();
        BOOL task = workbench_task_running();
        if (first || wb != last_wb) say(wb ? "workbench screen open" : "workbench screen not open", 0, 0, FALSE);
        if (first || task != last_task)
            say(task ? "workbench program running" : "workbench program not running", 0, 0, FALSE);
        last_wb = wb;
        last_task = task;
        first = FALSE;
        ULONG before = carried;
        ok = drain(port, out, FALSE, &next_seq, &lost, &carried);
        if (!ok) {
            say("the handler does not answer the trace packet: is it the BFS_TRACE build?", 0, 0, FALSE);
            break;
        }
        if (carried != before) say("drained records, next sequence", carried - before, next_seq, TRUE);
        if (lost) say("records lost before they were read", lost, 0, TRUE);
        if (++cycles % 20u == 0) say("running, records so far and next sequence", carried, next_seq, TRUE);
        if ((SetSignal(0, 0) & SIGBREAKF_CTRL_C) || exists(".stop")) break;
        Delay((ULONG)seconds * 50u);
    }
    if (ok) {
        ok = drain(port, out, TRUE, &next_seq, &lost, &carried);
        if (ok) {
            char path[220], line[64], num[12];
            int n = 0, i;
            for (i = 0; output_path[i]; i++) path[n++] = output_path[i];
            for (i = 0; ".done"[i]; i++) path[n++] = ".done"[i];
            path[n] = 0;
            BPTR done = Open(path, MODE_NEWFILE);
            if (done) {
                n = 0;
                number_text(next_seq, num);
                for (i = 0; num[i]; i++) line[n++] = num[i];
                line[n++] = ' ';
                number_text(lost, num);
                for (i = 0; num[i]; i++) line[n++] = num[i];
                line[n++] = '\n';
                Write(done, line, n);
                Close(done);
            }
        }
    }
    Close(out);
    say(ok ? "capture stopped" : "capture failed", 0, 0, FALSE);
    if (IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
    return ok ? 0 : 10;
}
