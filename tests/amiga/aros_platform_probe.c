/* SPDX-License-Identifier: MPL-2.0 */
/*
 * Guest side of emulator-test/aros-platform.py. It reports on the debug
 * console, which QEMU writes to COM1.
 *
 *   platform-probe memory  round trip from and to a buffer above 4 GiB
 *   platform-probe stack   run the test program, report the handler's stack use
 *   platform-probe reset   append numbered records until the machine resets
 *   platform-probe media   report each volume that appears in the drive
 */
#include <aros/debug.h>
#include <dos/dosextens.h>
#include <exec/memory.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <string.h>

#define RECORD_SIZE 16
#define BUFFER_SIZE (1024 * 1024)
#define FILL 0xA5A5A5A5A5A5A5A5UL
/* What a waiting task may still use below its saved stack pointer. */
#define LIVE_STACK 1024

static int memory_round_trip(void)
{
    UQUAD *out = AllocMem(BUFFER_SIZE, MEMF_PUBLIC);
    UQUAD *in = AllocMem(BUFFER_SIZE, MEMF_PUBLIC | MEMF_CLEAR);
    BPTR file = Open("BFS0:high-memory", MODE_NEWFILE);
    if (!out || !in || !file) return 20;
    for (ULONG i = 0; i < BUFFER_SIZE / sizeof(*out); i++) out[i] = i * 0x9E3779B97F4A7C15UL;
    BOOL ok = Write(file, out, BUFFER_SIZE) == BUFFER_SIZE;
    ok = Close(file) && ok;
    /* A remount drops the cache, so the data comes from the disk. */
    ok = ok && Inhibit("BFS0:", DOSTRUE) && Inhibit("BFS0:", DOSFALSE);
    file = Open("BFS0:high-memory", MODE_OLDFILE);
    ok = ok && file && Read(file, in, BUFFER_SIZE) == BUFFER_SIZE;
    if (file) Close(file);
    ok = ok && memcmp(in, out, BUFFER_SIZE) == 0;
    bug("PROBE\tmemory %p %p %s\n", out, in, ok ? "ok" : "bad");
    return 0;
}

static struct Task *handler_task(void)
{
    struct MsgPort *port = DeviceProc("BFS0:");
    return port ? (struct Task *)port->mp_SigTask : NULL;
}

static int stack_use(void)
{
    struct Task *task = handler_task();
    if (!task) return 20;
    UQUAD *lower = (UQUAD *)task->tc_SPLower;
    Forbid();
    UQUAD *end = (UQUAD *)(((IPTR)task->tc_SPReg - LIVE_STACK) & ~(IPTR)7);
    for (UQUAD *p = lower; p < end; p++) *p = FILL;
    Permit();
    LONG result = SystemTagList("C:bfs-test BFS0: SERIAL LONGNAMES", NULL);
    UQUAD *p = lower;
    while (p < end && *p == FILL) p++;
    bug("PROBE\tstack %ld %ld %ld\n", (long)((IPTR)task->tc_SPUpper - (IPTR)lower),
        (long)((IPTR)task->tc_SPUpper - (IPTR)p), (long)result);
    return 0;
}

static int write_until_reset(void)
{
    BPTR records = Open("BFS0:reset-records", MODE_NEWFILE);
    if (!records) return 20;
    char record[RECORD_SIZE + 1] = "REC 00000000 ok\n";
    for (ULONG sequence = 0;; sequence++) {
        for (int i = 11, rest = sequence; i >= 4; i--, rest >>= 4)
            record[i] = "0123456789abcdef"[rest & 15];
        if (Write(records, record, RECORD_SIZE) != RECORD_SIZE) return 20;
        /* Only a record whose Write returned is reported. */
        bug("PROBE\t%s", record);
    }
}

static int report_volumes(void)
{
    char last[32] = "";
    struct Process *me = (struct Process *)FindTask(NULL);
    me->pr_WindowPtr = (APTR)-1;
    for (int tick = 0; tick < 600; tick++) {
        struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);
        BPTR lock = Lock("BFS0:", ACCESS_READ);
        const char *name = "-";
        if (lock && fib && Examine(lock, fib)) name = (const char *)fib->fib_FileName;
        if (strcmp(name, last)) {
            strlcpy(last, name, sizeof(last));
            bug("PROBE\tvolume %s\n", last);
        }
        if (lock) UnLock(lock);
        FreeDosObject(DOS_FIB, fib);
        Delay(10);
    }
    return 0;
}

int main(int argc, char **argv)
{
    int result = 20;
    if (argc != 2) return result;
    switch (argv[1][0]) {
    case 'm': result = argv[1][2] == 'm' ? memory_round_trip() : report_volumes(); break;
    case 's': result = stack_use(); break;
    case 'r': result = write_until_reset(); break;
    }
    bug("PROBE\tend %d\n", result);
    return result;
}
