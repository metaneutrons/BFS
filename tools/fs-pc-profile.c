/* SPDX-License-Identifier: MPL-2.0 */
/*
 * fs-pc-profile — statistical PC profiler for a filesystem handler
 *
 * Diagnostic guest tool for FS-UAE (68020+, AmigaOS 2.04+). A free CIA-B
 * timer, re-armed after each interrupt, raises level-6 interrupts while a
 * sampled window is open. A stub in the level-6 autovector records the
 * interrupted program counter whenever the handler process of DRIVE is the
 * running task in user mode, then continues into the original vector.
 * Supervisor-mode interrupts (exec's dispatcher and idle loop, nested
 * interrupt servers) are skipped: they would count as handler time although
 * the handler is not running. Only the workload is sampled, so the samples
 * show where the handler spends its time on it. Unsampled setup ends with
 * ACTION_FLUSH, as in fs-compare-bench.
 *
 * Usage: fs-pc-profile DRIVE: WORKLOAD OUTFILE
 *   WORKLOAD: exnext | create | delete | read | append4k | append1k
 *
 * OUTFILE (big endian): "BFSPCP01", the workload name in 16 bytes, then
 * samples, interrupts (sampled windows only), segment count and timer ticks,
 * then (start, size) per handler segment, then the sampled PCs. The host
 * script tools/pc-profile-report.py maps them to handler symbols. A sample
 * count of MAX_SAMPLES means the buffer filled and later windows went
 * unsampled.
 *
 * Never part of a release; the vector patch is only safe in an emulator run
 * that nothing else depends on.
 */
#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/interrupts.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <hardware/cia.h>
#include <resources/cia.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <string.h>

#define PATH_CAPACITY 96

static void copy_str(char *dst, const char *src, ULONG capacity)
{
    ULONG i = 0;
    while (src[i] && i + 1 < capacity) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

/* Length of a string in a PATH_CAPACITY buffer. */
static ULONG path_length(const char *text)
{
    ULONG length = 0;
    while (length < PATH_CAPACITY - 1 && text[length]) length++;
    return length;
}

/* Append to a PATH_CAPACITY buffer, truncating at its end. */
static void append_str(char *dst, const char *src)
{
    ULONG length = path_length(dst);
    copy_str(dst + length, src, PATH_CAPACITY - length);
}

#define MAX_SAMPLES   (256UL * 1024UL)
#define MAX_SEGMENTS  16
#define TIMER_TICKS   71u /* at most about 10 kHz of E clock (709379 Hz PAL) */

extern struct ExecBase *SysBase;
struct DosLibrary *DOSBase;

/* Shared with the vector stub; volatile because an interrupt writes them. */
volatile ULONG pc_target;  /* the sampled task, 0 while sampling is off */
volatile ULONG *pc_pos;
ULONG *pc_end;
volatile ULONG pc_interrupts;
ULONG pc_old_vector;

void pc_vector(void);
__asm__(
    "    .text\n"
    "    .even\n"
    "    .globl _pc_vector\n"
    "_pc_vector:\n"
    "    move.l  a0,-(sp)\n"
    "    move.l  d0,-(sp)\n"
    "    addq.l  #1,_pc_interrupts\n"
    "    move.l  4.w,a0\n"
    "    move.l  276(a0),d0\n"          /* SysBase->ThisTask */
    "    beq.s   1f\n"
    "    cmp.l   _pc_target,d0\n"
    "    bne.s   1f\n"
    "    btst    #5,8(sp)\n"           /* S bit of the stacked SR */
    "    bne.s   1f\n"
    "    move.l  _pc_pos,a0\n"
    "    cmp.l   _pc_end,a0\n"
    "    bcc.s   1f\n"
    "    move.l  10(sp),(a0)+\n"        /* frame: SR at 8(sp), PC at 10(sp) */
    "    move.l  a0,_pc_pos\n"
    "1:  move.l  (sp)+,d0\n"
    "    move.l  (sp)+,a0\n"
    "    move.l  _pc_old_vector,-(sp)\n"
    "    rts\n");

ULONG vbr_value;
static void read_vbr(void);
__asm__(
    "    .text\n"
    "    .even\n"
    "    .globl _read_vbr_super\n"
    "_read_vbr_super:\n"
    "    movec   vbr,d0\n"
    "    move.l  d0,_vbr_value\n"
    "    rte\n");
extern void read_vbr_super(void);
static void read_vbr(void)
{
    if (SysBase->AttnFlags & AFF_68010) {
        void (*fn)(void) = read_vbr_super;
        Supervisor((ULONG (*)(void))fn);
    } else {
        vbr_value = 0;
    }
}


/* ciab.resource calls; the NDK inline header of this toolchain lacks its
 * macros. LVOs: AddICRVector -6, RemICRVector -12, AbleICR -18. */
static struct Interrupt *cia_add(struct Library *res, WORD bit, struct Interrupt *in)
{
    register struct Library *a6 __asm__("a6") = res;
    register LONG d0 __asm__("d0") = bit;
    register struct Interrupt *a1 __asm__("a1") = in;
    __asm__ volatile("jsr -6(a6)" : "+r"(d0), "+r"(a1) : "r"(a6)
                     : "d1", "a0", "cc", "memory");
    return (struct Interrupt *)d0;
}

static void cia_remove(struct Library *res, WORD bit, struct Interrupt *in)
{
    register struct Library *a6 __asm__("a6") = res;
    register LONG d0 __asm__("d0") = bit;
    register struct Interrupt *a1 __asm__("a1") = in;
    __asm__ volatile("jsr -12(a6)" : "+r"(d0), "+r"(a1) : "r"(a6)
                     : "d1", "a0", "cc", "memory");
}

static void cia_able(struct Library *res, WORD mask)
{
    register struct Library *a6 __asm__("a6") = res;
    register LONG d0 __asm__("d0") = mask;
    __asm__ volatile("jsr -18(a6)" : "+r"(d0) : "r"(a6)
                     : "d1", "a0", "a1", "cc", "memory");
}

static struct Interrupt timer_interrupt;
static struct Library *CiabBase;
static WORD timer_bit = -1;

static void timer_arm(void)
{
    volatile struct CIA *ciab = (struct CIA *)0xbfd000;
    if (timer_bit == CIAICRB_TA) ciab->ciacra |= CIACRAF_LOAD | CIACRAF_START;
    else if (timer_bit == CIAICRB_TB) ciab->ciacrb |= CIACRBF_LOAD | CIACRBF_START;
}

static void timer_disarm(void)
{
    volatile struct CIA *ciab = (struct CIA *)0xbfd000;
    if (timer_bit == CIAICRB_TA) ciab->ciacra &= (UBYTE)~CIACRAF_START;
    else if (timer_bit == CIAICRB_TB) ciab->ciacrb &= (UBYTE)~CIACRBF_START;
}

/* Called by ciab.resource for every timer interrupt; the stub has sampled.
 * The timer runs one-shot and is re-armed only here, so the next interrupt
 * comes TIMER_TICKS after this one was served. A free-running timer at this
 * rate hung about half the FS-UAE boots: when the emulated CPU briefly got
 * fewer cycles, back-to-back interrupts left no time for tasks. Outside a
 * sampled window the timer stays off, so setup runs without interrupt load. */
static ULONG timer_server(void)
{
    if (pc_target) timer_arm();
    return 0;
}

static BOOL timer_start(void)
{
    volatile struct CIA *ciab = (struct CIA *)0xbfd000;
    CiabBase = OpenResource((STRPTR)CIABNAME);
    if (!CiabBase) return FALSE;
    timer_interrupt.is_Node.ln_Type = NT_INTERRUPT;
    timer_interrupt.is_Node.ln_Name = (char *)"fs-pc-profile";
    timer_interrupt.is_Code = (void (*)(void))timer_server;
    if (!cia_add(CiabBase, CIAICRB_TA, &timer_interrupt)) {
        timer_bit = CIAICRB_TA;
        ciab->ciacra &= (UBYTE)~(CIACRAF_START | CIACRAF_RUNMODE | CIACRAF_INMODE);
        ciab->ciatalo = (UBYTE)(TIMER_TICKS & 0xff);
        ciab->ciatahi = (UBYTE)(TIMER_TICKS >> 8);
        ciab->ciacra |= CIACRAF_RUNMODE | CIACRAF_LOAD;
    } else if (!cia_add(CiabBase, CIAICRB_TB, &timer_interrupt)) {
        timer_bit = CIAICRB_TB;
        ciab->ciacrb &= (UBYTE)~(CIACRBF_START | CIACRBF_RUNMODE | CIACRBF_INMODE0 |
                                 CIACRBF_INMODE1);
        ciab->ciatblo = (UBYTE)(TIMER_TICKS & 0xff);
        ciab->ciatbhi = (UBYTE)(TIMER_TICKS >> 8);
        ciab->ciacrb |= CIACRBF_RUNMODE | CIACRBF_LOAD;
    } else {
        return FALSE;
    }
    cia_able(CiabBase, (WORD)(CIAICRF_SETCLR | (1 << timer_bit)));
    return TRUE;
}

static void timer_stop(void)
{
    if (timer_bit < 0) return;
    cia_able(CiabBase, (WORD)(1 << timer_bit));
    timer_disarm();
    cia_remove(CiabBase, timer_bit, &timer_interrupt);
    timer_bit = -1;
}

static ULONG *vector_slot(void)
{
    return (ULONG *)(vbr_value + 0x78); /* level-6 autovector */
}

static void vector_install(void)
{
    read_vbr();
    Disable();
    pc_old_vector = *vector_slot();
    *vector_slot() = (ULONG)pc_vector;
    CacheClearU();
    Enable();
}

static void vector_remove(void)
{
    Disable();
    *vector_slot() = pc_old_vector;
    CacheClearU();
    Enable();
}

/* ── Handler identification ─────────────────────────────────── */

static ULONG segment_start[MAX_SEGMENTS];
static ULONG segment_size[MAX_SEGMENTS];
static ULONG segment_count;

static void note_seglist(BPTR seglist)
{
    while (seglist && segment_count < MAX_SEGMENTS) {
        ULONG *segment = (ULONG *)BADDR(seglist);
        segment_start[segment_count] = (ULONG)(segment + 1);
        segment_size[segment_count] = segment[-1] - 8;
        segment_count++;
        seglist = (BPTR)segment[0];
    }
}

static struct Task *handler_task(const char *drive)
{
    char name[32];
    ULONG length = 0;
    struct DosList *list;
    struct MsgPort *port;
    while (drive[length] && drive[length] != ':' && length < sizeof(name) - 1) {
        name[length] = drive[length];
        length++;
    }
    name[length] = 0;
    port = DeviceProc((STRPTR)drive);
    if (!port) return NULL;
    list = LockDosList(LDF_DEVICES | LDF_READ);
    list = FindDosEntry(list, (STRPTR)name, LDF_DEVICES);
    if (list) note_seglist(list->dol_misc.dol_handler.dol_SegList);
    UnLockDosList(LDF_DEVICES | LDF_READ);
    return (struct Task *)port->mp_SigTask;
}

/* ── Workloads ───────────────────────────────────────────────── */

#define SMALL_COUNT 40
#define SMALL_BYTES 1024
#define LIST_COUNT 1000

static UBYTE payload[4096];
static char drive_prefix[32];
static struct Task *target;

/* Opens or closes a sampled window. Closing clears the target first, so an
 * interrupt between the two steps does not re-arm the timer. */
static void sampling(BOOL on)
{
    if (on) {
        pc_target = (ULONG)target;
        timer_arm();
    } else {
        pc_target = 0;
        timer_disarm();
    }
}

static void path_of(char *out, const char *dir, const char *prefix, ULONG index)
{
    char digits[12];
    char *digit = digits + sizeof(digits) - 1;
    *digit = 0;
    do { *--digit = (char)('0' + index % 10); index /= 10; } while (index);
    copy_str(out, drive_prefix, PATH_CAPACITY);
    if (dir) { append_str(out, dir); append_str(out, "/"); }
    append_str(out, prefix);
    append_str(out, digit);
}

static BOOL write_file(const char *path, ULONG bytes)
{
    BPTR file = Open((STRPTR)path, MODE_NEWFILE);
    BOOL ok;
    if (!file) return FALSE;
    ok = Write(file, payload, (LONG)bytes) == (LONG)bytes;
    return Close(file) && ok;
}

/* Commit what the setup left pending, as fs-compare-bench does before its
 * listing phases, so the sampled workload starts from the same state. */
static BOOL flush_volume(void)
{
    struct MsgPort *port = DeviceProc((STRPTR)drive_prefix);
    return port && DoPkt(port, ACTION_FLUSH, 0, 0, 0, 0, 0);
}

static BOOL small_files(BOOL create, BOOL sampled)
{
    char path[PATH_CAPACITY];
    ULONG index;
    BOOL ok = TRUE;
    if (sampled) sampling(TRUE);
    for (index = 0; index < SMALL_COUNT && ok; index++) {
        path_of(path, NULL, "pcp_small", index);
        ok = create ? write_file(path, SMALL_BYTES) : DeleteFile((STRPTR)path) != 0;
    }
    sampling(FALSE);
    return ok;
}

static BOOL read_small(void)
{
    char path[PATH_CAPACITY];
    ULONG index;
    BOOL ok = TRUE;
    sampling(TRUE);
    for (index = 0; index < SMALL_COUNT && ok; index++) {
        BPTR file;
        path_of(path, NULL, "pcp_small", index);
        file = Open((STRPTR)path, MODE_OLDFILE);
        if (!file) { ok = FALSE; break; }
        ok = Read(file, payload, SMALL_BYTES) == SMALL_BYTES;
        Close(file);
    }
    sampling(FALSE);
    return ok;
}

static BOOL list_setup(void)
{
    char path[PATH_CAPACITY];
    ULONG index;
    BPTR lock;
    copy_str(path, drive_prefix, PATH_CAPACITY);
    append_str(path, "pcp_list");
    lock = CreateDir((STRPTR)path);
    if (!lock) return FALSE;
    UnLock(lock);
    for (index = 0; index < LIST_COUNT; index++) {
        path_of(path, "pcp_list", "entry", index);
        if (!write_file(path, 0)) return FALSE;
    }
    return TRUE;
}

static BOOL list_passes(ULONG passes)
{
    char path[PATH_CAPACITY];
    struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);
    BPTR lock;
    BOOL ok = TRUE;
    ULONG pass;
    copy_str(path, drive_prefix, PATH_CAPACITY);
    append_str(path, "pcp_list");
    lock = Lock((STRPTR)path, SHARED_LOCK);
    if (!lock || !fib) {
        if (lock) UnLock(lock);
        if (fib) FreeDosObject(DOS_FIB, fib);
        return FALSE;
    }
    sampling(TRUE);
    for (pass = 0; pass < passes && ok; pass++) {
        ULONG count = 0;
        ok = Examine(lock, fib) != 0;
        while (ok && ExNext(lock, fib)) count++;
        ok = ok && count == LIST_COUNT;
    }
    sampling(FALSE);
    UnLock(lock);
    FreeDosObject(DOS_FIB, fib);
    return ok;
}

static BOOL list_cleanup(void)
{
    char path[PATH_CAPACITY];
    ULONG index;
    BOOL ok = TRUE;
    for (index = 0; index < LIST_COUNT; index++) {
        path_of(path, "pcp_list", "entry", index);
        ok = DeleteFile((STRPTR)path) && ok;
    }
    copy_str(path, drive_prefix, PATH_CAPACITY);
    append_str(path, "pcp_list");
    return DeleteFile((STRPTR)path) && ok;
}

static BOOL append(ULONG step, ULONG total)
{
    char path[PATH_CAPACITY];
    BPTR file;
    ULONG done;
    BOOL ok = TRUE;
    copy_str(path, drive_prefix, PATH_CAPACITY);
    append_str(path, "pcp_append");
    file = Open((STRPTR)path, MODE_NEWFILE);
    if (!file) return FALSE;
    sampling(TRUE);
    for (done = 0; done < total && ok; done += step)
        ok = Write(file, payload, (LONG)step) == (LONG)step;
    sampling(FALSE);
    ok = Close(file) && ok;
    return DeleteFile((STRPTR)path) && ok;
}

static BOOL run(const char *workload)
{
    ULONG round;
    if (!strcmp(workload, "exnext")) {
        BOOL ok = list_setup() && flush_volume() && list_passes(40);
        return list_cleanup() && ok;
    }
    if (!strcmp(workload, "create") || !strcmp(workload, "delete") ||
        !strcmp(workload, "read")) {
        BOOL creating = !strcmp(workload, "create");
        BOOL deleting = !strcmp(workload, "delete");
        for (round = 0; round < 40; round++) {
            if (!small_files(TRUE, creating)) return FALSE;
            if (!creating && !flush_volume()) return FALSE;
            if (!strcmp(workload, "read") && !read_small()) return FALSE;
            if (!small_files(FALSE, deleting)) return FALSE;
        }
        return TRUE;
    }
    if (!strcmp(workload, "append4k")) {
        for (round = 0; round < 10; round++) if (!append(4096, 1024UL * 1024UL)) return FALSE;
        return TRUE;
    }
    if (!strcmp(workload, "append1k")) {
        for (round = 0; round < 20; round++) if (!append(1024, 256UL * 1024UL)) return FALSE;
        return TRUE;
    }
    return FALSE;
}

static BOOL save(const char *outfile, const char *workload, const ULONG *buffer,
                 ULONG samples)
{
    BPTR file = Open((STRPTR)outfile, MODE_NEWFILE);
    ULONG header[4];
    char name[16];
    ULONG i;
    BOOL ok;
    if (!file) return FALSE;
    memset(name, 0, sizeof(name));
    copy_str(name, workload, sizeof(name));
    ok = Write(file, (APTR)"BFSPCP01", 8) == 8 && Write(file, name, 16) == 16;
    header[0] = samples;
    header[1] = pc_interrupts;
    header[2] = segment_count;
    header[3] = TIMER_TICKS;
    ok = ok && Write(file, header, sizeof(header)) == sizeof(header);
    for (i = 0; ok && i < segment_count; i++) {
        ULONG pair[2];
        pair[0] = segment_start[i];
        pair[1] = segment_size[i];
        ok = Write(file, pair, sizeof(pair)) == sizeof(pair);
    }
    ok = ok && Write(file, (APTR)buffer, (LONG)(samples * 4)) ==
                   (LONG)(samples * 4);
    return Close(file) && ok;
}

int main(int argc, char **argv)
{
    ULONG *buffer;
    BOOL ok;
    ULONG samples;
    ULONG i;
    if (argc != 4) {
        PutStr((STRPTR)"Usage: fs-pc-profile DRIVE: WORKLOAD OUTFILE\n");
        return RETURN_FAIL;
    }
    DOSBase = (struct DosLibrary *)OpenLibrary((STRPTR)"dos.library", 37);
    if (!DOSBase) return RETURN_FAIL;
    copy_str(drive_prefix, argv[1], sizeof(drive_prefix));
    for (i = 0; i < sizeof(payload); i++) payload[i] = (UBYTE)(i * 7 + 3);
    target = handler_task(argv[1]);
    buffer = AllocVec(MAX_SAMPLES * 4, MEMF_ANY);
    if (target && !segment_count) {
        /* Without the seglist no sample can be attributed to the handler. */
        PutStr((STRPTR)"fs-pc-profile: no handler seglist; name the device (DH1:), "
                       "not a volume or assign\n");
        target = NULL;
    }
    if (!target || !buffer) {
        PutStr((STRPTR)"fs-pc-profile: no handler task or no memory\n");
        if (buffer) FreeVec(buffer);
        CloseLibrary((struct Library *)DOSBase);
        return RETURN_FAIL;
    }
    pc_pos = buffer;
    pc_end = buffer + MAX_SAMPLES;
    vector_install();
    if (!timer_start()) {
        vector_remove();
        PutStr((STRPTR)"fs-pc-profile: no free CIA-B timer\n");
        FreeVec(buffer);
        CloseLibrary((struct Library *)DOSBase);
        return RETURN_FAIL;
    }
    ok = run(argv[2]);
    sampling(FALSE);
    timer_stop();
    vector_remove();
    samples = (ULONG)(pc_pos - buffer);
    ok = save(argv[3], argv[2], buffer, samples) && ok;
    Printf((STRPTR)"fs-pc-profile %s %s: %s, %lu samples, %lu interrupts, %lu segments%s\n",
           (LONG)argv[1], (LONG)argv[2], (LONG)(ok ? "PASS" : "FAIL"), samples, pc_interrupts,
           segment_count, (LONG)(samples == MAX_SAMPLES ? ", BUFFER FULL" : ""));
    FreeVec(buffer);
    CloseLibrary((struct Library *)DOSBase);
    return ok ? RETURN_OK : RETURN_FAIL;
}
