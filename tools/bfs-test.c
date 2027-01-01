/* SPDX-License-Identifier: MPL-2.0 */

/*
 * BFS — Hardcore Integrity Test for AmigaOS
 *
 * Deterministic, self-verifying tests that exercise every filesystem
 * operation. Designed for CI: machine-readable PASS/FAIL output.
 *
 * Usage: bfs-test VOLUME=DH1:
 *
 * Cross-compile:
 *   m68k-amigaos-gcc -m68020 -Os -o bfs-test bfs-test.c
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/rdargs.h>
#include <dos/exall.h>
#include <stddef.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include "../src/amiga/dos_packets.h"
#include "../include/bfs_dos_name.h"
#include "snapshot_protocol.h"
#include "commit_protocol.h"
#ifdef BFS_TRACE_SCENARIOS
#include "../src/amiga/trace.h"
#endif

/* Native AROS passes pointer-sized packet arguments and NUL-terminated BSTRs
 * (AROS_FAST_BSTR); its 64-bit file calls live in dos64.library. */
#ifdef BFS_AROS
#include <aros/debug.h>
#include <dos/dos64.h>
#include <proto/dos64.h>
typedef SIPTR test_word_t;
struct Library *DOS64Base;
/* ExAll entries hold pointers, which are 8 bytes wide. */
#define EXALL_BUFFER __attribute__((aligned(8)))
#else
typedef LONG test_word_t;
#define EXALL_BUFFER
#endif
#define TEST_PTR(value) ((test_word_t)(value))

/* Request 32KB stack from AmigaOS */
LONG __stack = 32768;

/* ── Globals ───────────────────────────────────────────────── */

static char vol[64];       /* volume prefix, e.g. "DH1:" */
static char pathbuf[512];
static UBYTE *databuf;     /* 64KB work buffer (allocated) */
#define BUF_SIZE 65536

static int tests_run, tests_pass, tests_fail;
static BPTR logfh; /* log file handle (0 = no log) */
static BOOL serial_log; /* mirror the log to the debug console (AROS) */
static BOOL quick_mode;
/* The volume is mounted with Control = "LONGNAMES". */
static BOOL long_names_mode;
static BOOL io_failed, log_failed;
static char logpath[480];

/* ── Output ────────────────────────────────────────────────── */

static int tool_strlen(const char *s)
{
    int n = 0;
    while (s[n]) n++;
    return n;
}

static void tool_memcpy(void *dst, const void *src, int len)
{
    UBYTE *d = (UBYTE *)dst;
    const UBYTE *s = (const UBYTE *)src;
    while (len-- > 0) *d++ = *s++;
}

static int tool_memcmp(const void *left, const void *right, int len)
{
    const UBYTE *a = (const UBYTE *)left;
    const UBYTE *b = (const UBYTE *)right;
    while (len-- > 0) {
        if (*a != *b) return *a < *b ? -1 : 1;
        a++;
        b++;
    }
    return 0;
}

static void put(const char *s) { Write(Output(), (APTR)s, tool_strlen(s)); }

static void putnum(LONG n)
{
    char buf[12]; char *p = buf + sizeof(buf); *--p = 0;
    int neg = 0;
    ULONG magnitude;
    if (n < 0) {
        neg = 1;
        magnitude = (ULONG)(-(n + 1)) + 1u;
    } else {
        magnitude = (ULONG)n;
    }
    if (magnitude == 0) *--p = '0';
    while (magnitude > 0) {
        *--p = '0' + (magnitude % 10u);
        magnitude /= 10u;
    }
    if (neg) *--p = '-';
    put(p);
}

#ifdef BFS_AROS
/* Each log line goes to the debug console, which a QEMU run captures from the
 * serial port, as "BFS-LOG<TAB>line". A line is emitted whole, without a
 * task switch, so other debug output cannot split it. */
static char serial_line[601];
static int serial_len;

static void serial_emit(const char *prefix, const char *text)
{
    Forbid();
    bug("%s%s\n", prefix, text);
    Permit();
}

static void serial_put(const char *s)
{
    for (; *s; s++) {
        if (*s == '\n') {
            serial_line[serial_len] = 0;
            serial_emit("BFS-LOG\t", serial_line);
            serial_len = 0;
        } else if (serial_len < (int)sizeof(serial_line) - 1) {
            serial_line[serial_len++] = *s;
        }
    }
}
#endif

static void logput(const char *s)
{
    LONG len = tool_strlen(s);
    if (logfh && Write(logfh, (APTR)s, len) != len) log_failed = TRUE;
#ifdef BFS_AROS
    if (serial_log) serial_put(s);
#endif
}
static void lognum(LONG n)
{
    char buf[12]; char *p = buf + sizeof(buf); *--p = 0;
    int neg = 0;
    ULONG magnitude;
    if (n < 0) {
        neg = 1;
        magnitude = (ULONG)(-(n + 1)) + 1u;
    } else {
        magnitude = (ULONG)n;
    }
    if (magnitude == 0) *--p = '0';
    while (magnitude > 0) {
        *--p = '0' + (magnitude % 10u);
        magnitude /= 10u;
    }
    if (neg) *--p = '-';
    logput(p);
}

static void progress(LONG cur, LONG total)
{
    /* CI consumes the result file; console repaint traffic is disproportionately
     * expensive under FS-UAE and provides no machine-readable evidence. */
    if (logfh || serial_log) return;
    LONG pct = (cur * 100) / total;
    char bar[16] = "..........";
    LONG filled = pct / 10;
    LONG i; for (i = 0; i < filled; i++) bar[i] = '#';
    put("\r  ["); put(bar); put("] "); putnum(pct); put("%");
}

static void progress_done(void)
{
    if (!logfh && !serial_log) put("\r                        \r");
}

static void fail(const char *name, const char *detail)
{
    progress_done();
    tests_run++; tests_fail++;
    put("FAIL "); put(name); put(": "); put(detail); put("\n");
    logput("FAIL\t"); logput(name); logput("\t"); logput(detail); logput("\n");
}

static void pass(const char *name)
{
    if (io_failed) { fail(name, "short I/O or failed close"); return; }
    progress_done();
    tests_run++; tests_pass++;
    put("PASS "); put(name); put("\n");
    logput("PASS\t"); logput(name); logput("\n");
}

/* ── Path builder ──────────────────────────────────────────── */

static const char *vpath(const char *rel)
{
    char *p = pathbuf;
    char *end = pathbuf + sizeof(pathbuf) - 1;
    const char *s = vol;
    while (*s && p < end) *p++ = *s++;
    if (*s) return NULL;
    while (*rel && p < end) *p++ = *rel++;
    if (*rel) return NULL;
    *p = 0;
    return pathbuf;
}

/* ── Deterministic data ────────────────────────────────────── */

static ULONG xorshift(ULONG s)
{
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    return s;
}

static void fill(UBYTE *buf, ULONG size, ULONG seed)
{
    ULONG i;
    for (i = 0; i < size; i++) { seed = xorshift(seed); buf[i] = (UBYTE)seed; }
}

static ULONG checksum(const UBYTE *buf, ULONG size)
{
    ULONG crc = 0xDEADBEEF, i;
    for (i = 0; i < size; i++) crc = ((crc << 1) | (crc >> 31)) ^ buf[i];
    return crc;
}

/* ── File I/O ──────────────────────────────────────────────── */

static void write_exact(BPTR fh, const void *data, LONG size)
{
    if (Write(fh, (APTR)data, size) != size) io_failed = TRUE;
}

static void read_exact(BPTR fh, void *data, LONG size)
{
    if (Read(fh, data, size) != size) io_failed = TRUE;
}

static BOOL close_checked(BPTR fh)
{
    BOOL ok = Close(fh);
    if (!ok) io_failed = TRUE;
    return ok;
}

static BOOL write_seeded(const char *path, ULONG size, ULONG seed)
{
    BPTR fh = Open(path, MODE_NEWFILE);
    if (!fh) return FALSE;
    ULONG rem = size, total = size;
    ULONG st = seed;
    BOOL ok = TRUE;
    while (rem > 0 && ok) {
        ULONG chunk = (rem > BUF_SIZE) ? BUF_SIZE : rem;
        ULONG i;
        for (i = 0; i < chunk; i++) { st = xorshift(st); databuf[i] = (UBYTE)st; }
        if ((ULONG)Write(fh, databuf, chunk) != chunk) ok = FALSE;
        rem -= chunk;
        if (total > BUF_SIZE * 4) progress(total - rem, total);
    }
    if (!close_checked(fh)) ok = FALSE;
    if (total > BUF_SIZE * 4) progress_done();
    return ok;
}

static BOOL verify_seeded(const char *path, ULONG size, ULONG seed)
{
    BPTR fh = Open(path, MODE_OLDFILE);
    if (!fh) return FALSE;
    ULONG rem = size, total = size;
    ULONG st = seed;
    BOOL ok = TRUE;
    while (rem > 0 && ok) {
        ULONG chunk = (rem > BUF_SIZE) ? BUF_SIZE : rem;
        if ((ULONG)Read(fh, databuf, chunk) != chunk) { ok = FALSE; break; }
        ULONG i;
        for (i = 0; i < chunk; i++) {
            st = xorshift(st);
            if (databuf[i] != (UBYTE)st) { ok = FALSE; break; }
        }
        rem -= chunk;
        if (total > BUF_SIZE * 4) progress(total - rem, total);
    }
    if (!close_checked(fh)) ok = FALSE;
    if (total > BUF_SIZE * 4) progress_done();
    return ok;
}

/* ══════════════════════════════════════════════════════════════
 * TESTS
 * ══════════════════════════════════════════════════════════════ */

static void test_basic_file(void)
{
    const char *T = "basic_01";
    const char *p = vpath("basic.dat");
    fill(databuf, 1000, 0x12345678);
    ULONG crc = checksum(databuf, 1000);
    BPTR fh = Open(p, MODE_NEWFILE);
    if (!fh) { fail(T, "open"); return; }
    write_exact(fh, databuf, 1000); close_checked(fh);
    fh = Open(p, MODE_OLDFILE);
    if (!fh) { fail(T, "reopen"); return; }
    LONG got = Read(fh, databuf, 1000); close_checked(fh);
    if (got != 1000) { fail(T, "size"); goto clean; }
    if (checksum(databuf, 1000) != crc) { fail(T, "crc"); goto clean; }
    pass(T);
clean: DeleteFile(p);
}

static void test_large_file(void)
{
    const char *T = "large_02";
    const char *p = vpath("large.dat");
    ULONG size = 256 * 1024; /* 256KB */
    if (!write_seeded(p, size, 0xCAFEBABE)) { fail(T, "write"); return; }
    if (!verify_seeded(p, size, 0xCAFEBABE)) { fail(T, "verify"); DeleteFile(p); return; }
    DeleteFile(p);
    pass(T);
}

static void test_many_files(void)
{
    const char *T = "many_03";
    char rel[40];
    int i, count = quick_mode ? 16 : 200;
    BPTR lock = CreateDir(vpath("many"));
    if (!lock) { fail(T, "mkdir"); return; }
    UnLock(lock);

    for (i = 0; i < count; i++) {
        progress(i, count);
        char *p = rel; const char *s = "many/f";
        while (*s) *p++ = *s++;
        /* append number */
        if (i >= 100) *p++ = '0' + (i / 100);
        if (i >= 10) *p++ = '0' + ((i / 10) % 10);
        *p++ = '0' + (i % 10); *p = 0;

        fill(databuf, 64, 0xA000 + i);
        BPTR fh = Open(vpath(rel), MODE_NEWFILE);
        if (!fh) { fail(T, "write"); return; }
        write_exact(fh, databuf, 64); close_checked(fh);
    }

    for (i = 0; i < count; i++) {
        char *p = rel; const char *s = "many/f";
        progress(i, count);
        while (*s) *p++ = *s++;
        if (i >= 100) *p++ = '0' + (i / 100);
        if (i >= 10) *p++ = '0' + ((i / 10) % 10);
        *p++ = '0' + (i % 10); *p = 0;

        fill(databuf, 64, 0xA000 + i);
        ULONG crc = checksum(databuf, 64);
        BPTR fh = Open(vpath(rel), MODE_OLDFILE);
        if (!fh) { fail(T, "reopen"); return; }
        read_exact(fh, databuf, 64); close_checked(fh);
        if (checksum(databuf, 64) != crc) { fail(T, "crc"); return; }
    }

    for (i = 0; i < count; i++) {
        char *p = rel; const char *s = "many/f";
        while (*s) *p++ = *s++;
        if (i >= 100) *p++ = '0' + (i / 100);
        if (i >= 10) *p++ = '0' + ((i / 10) % 10);
        *p++ = '0' + (i % 10); *p = 0;
        DeleteFile(vpath(rel));
    }
    DeleteFile(vpath("many"));
    progress_done();
    pass(T);
}

static void test_deep_dirs(void)
{
    const char *T = "deep_04";
    char path[128];
    int i;

    for (i = 0; i < 10; i++) {
        char *p = path; const char *s = vol;
        while (*s) *p++ = *s++;
        int j;
        for (j = 0; j <= i; j++) { *p++ = 'd'; *p++ = '0' + j; if (j < i) *p++ = '/'; }
        *p = 0;
        BPTR lock = CreateDir(path);
        if (!lock) { fail(T, "mkdir"); return; }
        UnLock(lock);
    }

    /* Write at deepest level */
    {
        char *p = path; const char *s = vol; while (*s) *p++ = *s++;
        for (i = 0; i < 10; i++) { *p++ = 'd'; *p++ = '0' + i; *p++ = '/'; }
        const char *f = "leaf.txt"; while (*f) *p++ = *f++;
        *p = 0;
    }
    fill(databuf, 100, 0xDE3E);
    BPTR fh = Open(path, MODE_NEWFILE);
    if (!fh) { fail(T, "write"); return; }
    write_exact(fh, databuf, 100); close_checked(fh);

    ULONG crc = checksum(databuf, 100);
    fh = Open(path, MODE_OLDFILE);
    if (!fh) { fail(T, "read"); return; }
    read_exact(fh, databuf, 100); close_checked(fh);
    if (checksum(databuf, 100) != crc) { fail(T, "crc"); return; }

    /* Cleanup */
    DeleteFile(path);
    for (i = 9; i >= 0; i--) {
        char *p = path; const char *s = vol; while (*s) *p++ = *s++;
        int j;
        for (j = 0; j <= i; j++) { *p++ = 'd'; *p++ = '0' + j; if (j < i) *p++ = '/'; }
        *p = 0;
        DeleteFile(path);
    }
    pass(T);
}

static BPTR locate_relative(BPTR lock, const char *name)
{
    ULONG storage[65];
    UBYTE *bstr = (UBYTE *)storage;
    ULONG len = 0;
    while (len < 255 && name[len]) len++;
    bfs_dos_name_encode(bstr, sizeof(storage), (const UBYTE *)name, len);
    struct FileLock *base = BADDR(lock);
    return (BPTR)DoPkt(base->fl_Task, ACTION_LOCATE_OBJECT, TEST_PTR(lock),
                       TEST_PTR(MKBADDR(bstr)), SHARED_LOCK, 0, 0);
}

static BOOL check_relative_paths(BPTR child, BPTR expected)
{
    const char *paths[] = {"/leaf", "//path/leaf", ":path/leaf", "../leaf"};
    BOOL ok = SameLock(child, expected) == LOCK_SAME_VOLUME;
    unsigned i;
    for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        BPTR found = locate_relative(child, paths[i]);
        if (!found || SameLock(found, expected) != LOCK_SAME) ok = FALSE;
        if (found) UnLock(found);
    }
    const char *bad[] = {"missing//leaf", "/leaf/child"};
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        BPTR found = locate_relative(child, bad[i]);
        if (found || !IoErr()) ok = FALSE;
        if (found) UnLock(found);
    }
    return ok;
}

static BOOL check_empty_paths(BPTR child, BPTR parent, BPTR root)
{
    const char *paths[] = {"", "/", "//", ":"};
    BPTR expected[] = {child, parent, root, root};
    BOOL ok = TRUE;
    unsigned i;
    for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        BPTR found = locate_relative(child, paths[i]);
        if (!found || SameLock(found, expected[i]) != LOCK_SAME) ok = FALSE;
        if (found) UnLock(found);
    }
    return ok;
}

static void test_relative_paths(void)
{
    BPTR parent = CreateDir(vpath("path"));
    BPTR child = parent ? CreateDir(vpath("path/child")) : 0;
    BOOL ok = child && write_seeded(vpath("path/leaf"), 3, 17);
    BPTR expected = ok ? Lock(vpath("path/leaf"), SHARED_LOCK) : 0;
    ok = expected && check_relative_paths(child, expected);
    BPTR root = Lock(vol, SHARED_LOCK);
    ok = ok && root && check_empty_paths(child, parent, root);
    if (root) UnLock(root);
    if (expected) UnLock(expected);
    if (child) UnLock(child);
    if (parent) UnLock(parent);
    if (!DeleteFile(vpath("path/leaf"))) ok = FALSE;
    if (!DeleteFile(vpath("path/child"))) ok = FALSE;
    if (!DeleteFile(vpath("path"))) ok = FALSE;
    if (ok) pass("path_45");
    else fail("path_45", "parent traversal, volume prefix, or intermediate lookup error");
}

static void test_long_name(void)
{
    const char *T = "longname_05";
    char name[120];
    int i;
    for (i = 0; i < 107; i++) name[i] = 'A' + (i % 26);
    name[107] = 0;

    fill(databuf, 50, 0xF00D);
    BPTR fh = Open(vpath(name), MODE_NEWFILE);
    if (!fh) { fail(T, "write"); return; }
    write_exact(fh, databuf, 50); close_checked(fh);

    ULONG crc = checksum(databuf, 50);
    fh = Open(vpath(name), MODE_OLDFILE);
    if (!fh) { fail(T, "read"); return; }
    read_exact(fh, databuf, 50); close_checked(fh);
    if (checksum(databuf, 50) != crc) { fail(T, "crc"); goto cl; }
    pass(T);
cl: DeleteFile(vpath(name));
}

static void test_overwrite(void)
{
    const char *T = "overwrite_06";
    const char *p = vpath("over.dat");

    fill(databuf, 500, 0x1111);
    BPTR fh = Open(p, MODE_NEWFILE);
    if (!fh) { fail(T, "w1"); return; }
    write_exact(fh, databuf, 500); close_checked(fh);

    fill(databuf, 300, 0x2222);
    ULONG crc = checksum(databuf, 300);
    fh = Open(p, MODE_NEWFILE);
    if (!fh) { fail(T, "w2"); return; }
    write_exact(fh, databuf, 300); close_checked(fh);

    fh = Open(p, MODE_OLDFILE);
    if (!fh) { fail(T, "read"); return; }
    LONG got = Read(fh, databuf, 500); close_checked(fh);
    if (got != 300) { fail(T, "size"); goto cl; }
    if (checksum(databuf, 300) != crc) { fail(T, "crc"); goto cl; }
    pass(T);
cl: DeleteFile(p);
}

static void test_rename(void)
{
    const char *T = "rename_07";
    BPTR lock;
    char src[80], dst[80];

    lock = CreateDir(vpath("rsrc")); if (!lock) { fail(T, "mkdir1"); return; } UnLock(lock);
    lock = CreateDir(vpath("rdst")); if (!lock) { fail(T, "mkdir2"); return; } UnLock(lock);

    fill(databuf, 200, 0xBEEF);
    ULONG crc = checksum(databuf, 200);
    BPTR fh = Open(vpath("rsrc/mv.dat"), MODE_NEWFILE);
    if (!fh) { fail(T, "write"); return; }
    write_exact(fh, databuf, 200); close_checked(fh);

    /* Rename needs both paths stable because vpath() reuses one buffer. */
    { const char *s = vpath("rsrc/mv.dat"); char *d = src; while (*s) *d++ = *s++; *d = 0; }
    { const char *s = vpath("rdst/mv.dat"); char *d = dst; while (*s) *d++ = *s++; *d = 0; }
    if (!Rename(src, dst)) { fail(T, "rename"); return; }

    fh = Open(dst, MODE_OLDFILE);
    if (!fh) { fail(T, "read"); return; }
    read_exact(fh, databuf, 200); close_checked(fh);
    if (checksum(databuf, 200) != crc) { fail(T, "crc"); goto cl; }
    pass(T);
cl: DeleteFile(dst);
    DeleteFile(vpath("rdst"));
    DeleteFile(vpath("rsrc"));
}

static void test_fill_disk(void)
{
    const char *T = "fill_08";
    char rel[32];
    int i, total = 0, attempted = 0, file_count = quick_mode ? 4 : 10;
    const char *failure = NULL;
    BOOL cleanup_failed = FALSE;

    for (i = 0; i < file_count; i++) {
        progress(i, file_count);
        char *p = rel; *p++ = 'F';
        if (i >= 10) *p++ = '0' + (i / 10);
        *p++ = '0' + (i % 10); *p = 0;

        /* A short write can leave a partial file behind on a full volume. */
        attempted = i + 1;
        if (!write_seeded(vpath(rel), 64 * 1024, 0xF100 + i)) {
            failure = "write";
            break;
        }
        total++;
    }
    if (!failure && total < 3) failure = "too few";

    for (i = 0; !failure && i < total; i++) {
        char *p = rel; *p++ = 'F';
        if (i >= 10) *p++ = '0' + (i / 10);
        *p++ = '0' + (i % 10); *p = 0;

        if (!verify_seeded(vpath(rel), 64 * 1024, 0xF100 + i))
            failure = "verify";
    }

    for (i = 0; i < attempted; i++) {
        char *p = rel; *p++ = 'F';
        if (i >= 10) *p++ = '0' + (i / 10);
        *p++ = '0' + (i % 10); *p = 0;
        if (!DeleteFile(vpath(rel)) && IoErr() != ERROR_OBJECT_NOT_FOUND)
            cleanup_failed = TRUE;
    }
    if (cleanup_failed) failure = failure ? "write/cleanup" : "cleanup";
    if (failure) fail(T, failure); else pass(T);
}

static void test_alloc_cycles(void)
{
    const char *T = "cycles_09";
    char rel[16];
    int cycle, i;
    int cycle_count = quick_mode ? 2 : 5;
    int file_count = quick_mode ? 4 : 10;

    for (cycle = 0; cycle < cycle_count; cycle++) {
        progress(cycle, cycle_count);
        for (i = 0; i < file_count; i++) {
            char *p = rel; *p++ = 'c';
            int n = cycle * 20 + i;
            if (n >= 10) *p++ = '0' + (n / 10);
            *p++ = '0' + (n % 10); *p = 0;
            fill(databuf, 4096, 0xC100 + n);
            BPTR fh = Open(vpath(rel), MODE_NEWFILE);
            if (!fh) { fail(T, "write"); return; }
            write_exact(fh, databuf, 4096); close_checked(fh);
        }
        for (i = 0; i < file_count; i++) {
            char *p = rel; *p++ = 'c';
            int n = cycle * 20 + i;
            if (n >= 10) *p++ = '0' + (n / 10);
            *p++ = '0' + (n % 10); *p = 0;
            DeleteFile(vpath(rel));
        }
    }

    fill(databuf, 1000, 0xF14A1);
    BPTR fh = Open(vpath("final.dat"), MODE_NEWFILE);
    if (!fh) { fail(T, "final write"); return; }
    write_exact(fh, databuf, 1000); close_checked(fh);
    ULONG crc = checksum(databuf, 1000);
    fh = Open(vpath("final.dat"), MODE_OLDFILE);
    if (!fh) { fail(T, "final read"); return; }
    read_exact(fh, databuf, 1000); close_checked(fh);
    if (checksum(databuf, 1000) != crc) { fail(T, "crc"); goto cl; }
    pass(T);
cl: DeleteFile(vpath("final.dat"));
}

static void test_seek(void)
{
    const char *T = "seek_10";
    const char *p = vpath("seek.dat");
    if (!write_seeded(p, 10240, 0x5EEE)) { fail(T, "write"); return; }

    BPTR fh = Open(p, MODE_OLDFILE);
    if (!fh) { fail(T, "open"); return; }
    Seek(fh, 5000, OFFSET_BEGINNING);
    LONG got = Read(fh, databuf, 100); close_checked(fh);
    if (got != 100) { fail(T, "read"); goto cl; }

    /* Verify: regenerate expected data at offset 5000 */
    ULONG st = 0x5EEE;
    ULONG i;
    for (i = 0; i < 5100; i++) {
        st = xorshift(st);
        if (i >= 5000 && databuf[i - 5000] != (UBYTE)st) { fail(T, "data"); goto cl; }
    }
    pass(T);
cl: DeleteFile(p);
}

static void test_truncate(void)
{
    const char *T = "truncate_11";
    const char *p = vpath("trunc.dat");
    if (!write_seeded(p, 8192, 0x7777)) { fail(T, "write"); return; }

    BPTR fh = Open(p, MODE_READWRITE);
    if (!fh) { fail(T, "open"); return; }
    SetFileSize(fh, 2048, OFFSET_BEGINNING);
    close_checked(fh);

    fh = Open(p, MODE_OLDFILE);
    if (!fh) { fail(T, "reopen"); return; }
    LONG got = Read(fh, databuf, 8192); close_checked(fh);
    if (got != 2048) { fail(T, "size"); goto cl; }
    if (!verify_seeded(p, 2048, 0x7777)) { fail(T, "data"); goto cl; }
    pass(T);
cl: DeleteFile(p);
}

static void test_protect(void)
{
    const char *T = "protect_12";
    const char *p = vpath("prot.dat");
    fill(databuf, 10, 0xAAAA);
    BPTR fh = Open(p, MODE_NEWFILE);
    if (!fh) { fail(T, "write"); return; }
    write_exact(fh, databuf, 10); close_checked(fh);

    if (!SetProtection(p, FIBF_READ | FIBF_WRITE)) {
        fail(T, "set protection");
        goto cl;
    }

    BPTR lock = Lock(p, SHARED_LOCK);
    if (!lock) { fail(T, "lock"); goto cl; }
    struct FileInfoBlock *fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
    if (!fib) { UnLock(lock); fail(T, "fib"); goto cl; }
    if (!Examine(lock, fib)) {
        FreeDosObject(DOS_FIB, fib);
        UnLock(lock);
        fail(T, "examine");
        goto cl;
    }
    LONG prot = fib->fib_Protection;
    FreeDosObject(DOS_FIB, fib);
    UnLock(lock);

    if (!(prot & FIBF_READ) || !(prot & FIBF_WRITE)) { fail(T, "bits"); goto cl; }
    pass(T);
cl: DeleteFile(p);
}

static BOOL cstr_equal(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* The comment of name in the volume root as seen by ExNext. */
static BOOL exnext_comment(const char *name, const char *expected)
{
    BPTR lock = Lock(vol, SHARED_LOCK);
    struct FileInfoBlock *fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
    BOOL found = FALSE;
    if (lock && fib && Examine(lock, fib)) {
        while (!found && ExNext(lock, fib))
            found = cstr_equal(fib->fib_FileName, name) &&
                    cstr_equal(fib->fib_Comment, expected);
    }
    if (fib) FreeDosObject(DOS_FIB, fib);
    if (lock) UnLock(lock);
    return found;
}

static BOOL examine_comment(const char *p, const char *expected)
{
    BPTR lock = Lock(p, SHARED_LOCK);
    struct FileInfoBlock *fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
    BOOL ok = lock && fib && Examine(lock, fib) && cstr_equal(fib->fib_Comment, expected);
    if (fib) FreeDosObject(DOS_FIB, fib);
    if (lock) UnLock(lock);
    return ok;
}

/* ExamineFH reports the file's name as well as its comment. */
static BOOL examine_fh_comment(const char *p, const char *name, const char *expected)
{
    BPTR fh = Open(p, MODE_OLDFILE);
    struct FileInfoBlock *fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
    BOOL ok = fh && fib && ExamineFH(fh, fib) && cstr_equal(fib->fib_Comment, expected) &&
              cstr_equal(fib->fib_FileName, name);
    if (fib) FreeDosObject(DOS_FIB, fib);
    if (fh) Close(fh);
    return ok;
}

static void test_comment(void)
{
    const char *T = "comment_13";
    char p[128];
    const char *path = vpath("cmt.dat");
    if (!path || tool_strlen(path) >= (int)sizeof(p)) { fail(T, "path"); return; }
    for (int i = 0; (p[i] = path[i]) != 0; i++) {}
    fill(databuf, 10, 0xBBBB);
    BPTR fh = Open(p, MODE_NEWFILE);
    if (!fh) { fail(T, "write"); return; }
    write_exact(fh, databuf, 10); close_checked(fh);

    /* An object without a comment reports an empty one everywhere. */
    if (!examine_comment(p, "") || !exnext_comment("cmt.dat", "")) {
        fail(T, "empty");
        goto cl;
    }
    if (!SetComment(p, "BFS integrity test")) {
        fail(T, "set comment");
        goto cl;
    }
    if (!examine_comment(p, "BFS integrity test")) { fail(T, "examine"); goto cl; }
    if (!exnext_comment("cmt.dat", "BFS integrity test")) { fail(T, "exnext"); goto cl; }
    if (!examine_fh_comment(p, "cmt.dat", "BFS integrity test")) { fail(T, "examinefh"); goto cl; }

    /* 79 characters is the limit and survives unchanged; 80 is refused. */
    char longest[81];
    for (int i = 0; i < 80; i++) longest[i] = (char)('a' + i % 26);
    longest[80] = 0;
    if (SetComment(p, longest) || IoErr() != ERROR_COMMENT_TOO_BIG) {
        fail(T, "too big");
        goto cl;
    }
    longest[79] = 0;
    if (!SetComment(p, longest) || !examine_comment(p, longest) ||
        !exnext_comment("cmt.dat", longest)) {
        fail(T, "79 characters");
        goto cl;
    }

    /* An empty comment removes it. */
    if (!SetComment(p, "") || !examine_comment(p, "") || !exnext_comment("cmt.dat", "")) {
        fail(T, "clear");
        goto cl;
    }
    pass(T);
cl: DeleteFile(p);
}

/* ── Additional tests ──────────────────────────────────────── */

static void test_multiextent(void)
{
    const char *T = "multiext_14";
    const char *p = vpath("multi.dat");
    ULONG size = 1024 * 1024;
    if (!write_seeded(p, size, 0x1E14)) { fail(T, "write"); return; }
    if (!verify_seeded(p, size, 0x1E14)) { fail(T, "verify"); DeleteFile(p); return; }
    DeleteFile(p);
    pass(T);
}

static void test_append(void)
{
    const char *T = "append_15";
    const char *p = vpath("append.dat");
    fill(databuf, 1000, 0xAA01);
    ULONG crc1 = checksum(databuf, 1000);
    BPTR fh = Open(p, MODE_NEWFILE);
    if (!fh) { fail(T, "open1"); return; }
    write_exact(fh, databuf, 1000); close_checked(fh);
    fh = Open(p, MODE_READWRITE);
    if (!fh) { fail(T, "open2"); return; }
    Seek(fh, 0, OFFSET_END);
    fill(databuf, 500, 0xAA02);
    write_exact(fh, databuf, 500); close_checked(fh);
    fh = Open(p, MODE_OLDFILE);
    if (!fh) { fail(T, "open3"); return; }
    LONG got = Read(fh, databuf, 2000); close_checked(fh);
    if (got != 1500) { fail(T, "size"); DeleteFile(p); return; }
    if (checksum(databuf, 1000) != crc1) { fail(T, "data1"); DeleteFile(p); return; }
    DeleteFile(p);
    pass(T);
}

static void test_partial_rw(void)
{
    const char *T = "partial_16";
    const char *p = vpath("partial.dat");
    if (!write_seeded(p, 5000, 0x1616)) { fail(T, "write"); return; }
    BPTR fh = Open(p, MODE_OLDFILE);
    if (!fh) { fail(T, "open"); return; }
    Seek(fh, 2500, OFFSET_BEGINNING);
    LONG got = Read(fh, databuf, 100); close_checked(fh);
    if (got != 100) { fail(T, "read"); DeleteFile(p); return; }
    ULONG st = 0x1616; ULONG i;
    for (i = 0; i < 2600; i++) { st = xorshift(st); if (i >= 2500 && databuf[i-2500] != (UBYTE)st) { fail(T, "data"); DeleteFile(p); return; } }
    DeleteFile(p);
    pass(T);
}

static void test_many_dirents(void)
{
    const char *T = "manydir_17";
    char rel[32]; int i;
    int count = quick_mode ? 16 : 100;
    BPTR lock = CreateDir(vpath("bigdir"));
    if (!lock) { fail(T, "mkdir"); return; }
    UnLock(lock);
    for (i = 0; i < count; i++) {
        progress(i, count);
        char *p = rel; const char *s = "bigdir/e";
        while (*s) *p++ = *s++;
        if (i >= 10) *p++ = '0' + (i / 10);
        *p++ = '0' + (i % 10); *p = 0;
        fill(databuf, 32, 0xBD00 + i);
        BPTR fh = Open(vpath(rel), MODE_NEWFILE);
        if (!fh) { fail(T, "write"); return; }
        write_exact(fh, databuf, 32); close_checked(fh);
    }
    fill(databuf, 32, 0xBD00 + count - 1);
    ULONG crc = checksum(databuf, 32);
    { char *p = rel; const char *s = "bigdir/e"; int last = count - 1;
      while (*s) *p++ = *s++;
      if (last >= 10) *p++ = '0' + (last / 10);
      *p++ = '0' + (last % 10); *p = 0; }
    BPTR fh = Open(vpath(rel), MODE_OLDFILE);
    if (!fh) { fail(T, "reopen"); return; }
    read_exact(fh, databuf, 32); close_checked(fh);
    if (checksum(databuf, 32) != crc) { fail(T, "crc"); return; }
    for (i = 0; i < count; i++) {
        char *p = rel; const char *s = "bigdir/e";
        while (*s) *p++ = *s++;
        if (i >= 10) *p++ = '0' + (i / 10);
        *p++ = '0' + (i % 10); *p = 0;
        DeleteFile(vpath(rel));
    }
    DeleteFile(vpath("bigdir"));
    pass(T);
}

static void test_special_names(void)
{
    const char *T = "special_18";
    const char *names[] = {"hello world", "file.with.dots", "UPPER", "MiXeD", "a-b_c", NULL};
    int i;
    for (i = 0; names[i]; i++) {
        fill(databuf, 10, 0x5500 + i);
        BPTR fh = Open(vpath(names[i]), MODE_NEWFILE);
        if (!fh) { fail(T, "write"); return; }
        write_exact(fh, databuf, 10); close_checked(fh);
    }
    for (i = 0; names[i]; i++) {
        fill(databuf, 10, 0x5500 + i);
        ULONG crc = checksum(databuf, 10);
        BPTR fh = Open(vpath(names[i]), MODE_OLDFILE);
        if (!fh) { fail(T, "read"); return; }
        read_exact(fh, databuf, 10); close_checked(fh);
        if (checksum(databuf, 10) != crc) { fail(T, "crc"); return; }
        DeleteFile(vpath(names[i]));
    }
    pass(T);
}

static void test_nested_rename(void)
{
    const char *T = "nestrn_19";
    BPTR lock;
    lock = CreateDir(vpath("ra")); if (!lock) { fail(T, "mkdir1"); return; } UnLock(lock);
    lock = CreateDir(vpath("ra/rb")); if (!lock) { fail(T, "mkdir2"); return; } UnLock(lock);
    lock = CreateDir(vpath("rc")); if (!lock) { fail(T, "mkdir3"); return; } UnLock(lock);
    fill(databuf, 50, 0x1919);
    BPTR fh = Open(vpath("ra/rb/file.dat"), MODE_NEWFILE);
    if (!fh) { fail(T, "write"); return; }
    write_exact(fh, databuf, 50); close_checked(fh);
    char src[80], dst[80];
    { const char *s = vpath("ra/rb/file.dat"); char *d = src; while (*s) *d++ = *s++; *d = 0; }
    { const char *s = vpath("rc/moved.dat"); char *d = dst; while (*s) *d++ = *s++; *d = 0; }
    if (!Rename(src, dst)) { fail(T, "rename"); return; }
    ULONG crc = checksum(databuf, 50);
    fh = Open(dst, MODE_OLDFILE);
    if (!fh) { fail(T, "read"); return; }
    read_exact(fh, databuf, 50); close_checked(fh);
    if (checksum(databuf, 50) != crc) { fail(T, "crc"); return; }
    DeleteFile(dst); DeleteFile(vpath("rc")); DeleteFile(vpath("ra/rb")); DeleteFile(vpath("ra"));
    pass(T);
}

static void test_rmdir_notempty(void)
{
    const char *T = "rmdir_20";
    BPTR lock = CreateDir(vpath("notempty"));
    if (!lock) { fail(T, "mkdir"); return; } UnLock(lock);
    fill(databuf, 10, 0x2020);
    BPTR fh = Open(vpath("notempty/child.dat"), MODE_NEWFILE);
    if (!fh) { fail(T, "write"); return; }
    write_exact(fh, databuf, 10); close_checked(fh);
    BOOL del = DeleteFile(vpath("notempty"));
    if (del) { fail(T, "should fail"); return; }
    DeleteFile(vpath("notempty/child.dat"));
    DeleteFile(vpath("notempty"));
    pass(T);
}

static void test_extend(void)
{
    const char *T = "extend_21";
    const char *p = vpath("extend.dat");
    if (!write_seeded(p, 1024, 0xE121)) { fail(T, "write"); return; }
    BPTR fh = Open(p, MODE_READWRITE);
    if (!fh) { fail(T, "open"); return; }
    SetFileSize(fh, 8192, OFFSET_BEGINNING);
    close_checked(fh);
    fh = Open(p, MODE_OLDFILE);
    if (!fh) { fail(T, "reopen"); return; }
    Seek(fh, 0, OFFSET_END);
    LONG size = Seek(fh, 0, OFFSET_BEGINNING);
    close_checked(fh);
    if (size != 8192) { fail(T, "size"); DeleteFile(p); return; }
    if (!verify_seeded(p, 1024, 0xE121)) { fail(T, "data"); DeleteFile(p); return; }
    DeleteFile(p);
    pass(T);
}

static void test_reopen(void)
{
    const char *T = "reopen_22";
    const char *p = vpath("reopen.dat");
    int i;
    int count = quick_mode ? 3 : 10;
    for (i = 0; i < count; i++) {
        fill(databuf, 100, 0x2200 + i);
        ULONG crc = checksum(databuf, 100);
        BPTR fh = Open(p, MODE_NEWFILE);
        if (!fh) { fail(T, "write"); return; }
        write_exact(fh, databuf, 100); close_checked(fh);
        /* Verify immediately */
        fh = Open(p, MODE_OLDFILE);
        if (!fh) { fail(T, "reopen"); return; }
        read_exact(fh, databuf, 100); close_checked(fh);
        if (checksum(databuf, 100) != crc) {
            put("  CORRUPT at iteration "); putnum(i); put("\n");
            fail(T, "crc"); return;
        }
    }
    DeleteFile(p);
    pass(T);
}

static BOOL shared_open_modes(const char *path)
{
    BPTR first = Open(path, MODE_NEWFILE), second = 0;
    BOOL ok = FALSE;
    if (!first) return FALSE;
    do {
        if (Write(first, (APTR)"abcdef", 6) != 6) break;
        second = Open(path, MODE_OLDFILE);
        if (second || IoErr() != ERROR_OBJECT_IN_USE) break;
        BPTR lock = Lock(path, SHARED_LOCK);
        if (lock) { UnLock(lock); break; }
        if (IoErr() != ERROR_OBJECT_IN_USE) break;
        if (!Close(first)) { first = 0; break; }
        first = Open(path, MODE_OLDFILE);
        second = Open(path, MODE_READWRITE);
        if (!first || !second) break;
        if (Write(first, (APTR)"X", 1) != 1) break;
        if (Read(second, databuf, 6) != 6 || tool_memcmp(databuf, "Xbcdef", 6)) break;
        if (SetFileSize(second, 3, OFFSET_BEGINNING) != 3) break;
        if (Seek(first, 0, OFFSET_BEGINNING) < 0) break;
        if (Read(first, databuf, 6) != 3 || tool_memcmp(databuf, "Xbc", 3)) break;
        ok = TRUE;
    } while (0);
    if (first && !Close(first)) ok = FALSE;
    if (second && !Close(second)) ok = FALSE;
    if (!DeleteFile(path)) ok = FALSE;
    return ok;
}

static void test_shared_open_modes(void)
{
    if (shared_open_modes(vpath("shared-modes.dat"))) pass("sharing_39");
    else fail("sharing_39", "open mode, lock conflict, or shared inode state");
}

static BOOL protection_enforced(const char *path)
{
    BPTR fh = 0, probe = 0;
    BOOL ok = FALSE;
    if (!write_seeded(path, 16, 0x1234)) return FALSE;
    do {
        if (!SetProtection(path, FIBF_DELETE)) break;
        if (DeleteFile(path) || IoErr() != ERROR_DELETE_PROTECTED) break;
        probe = Open(path, MODE_NEWFILE);
        if (probe || IoErr() != ERROR_DELETE_PROTECTED) break;
        if (!SetProtection(path, FIBF_WRITE)) break;
        probe = Open(path, MODE_NEWFILE);
        if (probe || IoErr() != ERROR_WRITE_PROTECTED) break;
        fh = Open(path, MODE_OLDFILE);
        if (!fh || Read(fh, databuf, 16) != 16) break;
        if (Write(fh, databuf, 1) != -1 || IoErr() != ERROR_WRITE_PROTECTED) break;
        if (SetFileSize(fh, 0, OFFSET_BEGINNING) != -1 ||
            IoErr() != ERROR_WRITE_PROTECTED) break;
        if (!SetProtection(path, FIBF_READ)) break;
        if (Read(fh, databuf, 1) != -1 || IoErr() != ERROR_READ_PROTECTED) break;
        if (!close_checked(fh)) { fh = 0; break; }
        fh = 0;
        probe = Open(path, MODE_OLDFILE);
        if (probe || IoErr() != ERROR_READ_PROTECTED) break;
        if (!SetProtection(path, FIBF_ARCHIVE)) break;
        fh = Open(path, MODE_OLDFILE);
        if (!fh || Write(fh, databuf, 1) != 1) break;
        struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);
        if (!fib) break;
        BOOL cleared = ExamineFH(fh, fib) && !(fib->fib_Protection & FIBF_ARCHIVE);
        FreeDosObject(DOS_FIB, fib);
        if (!cleared) break;
        ok = TRUE;
    } while (0);
    if (probe && !close_checked(probe)) ok = FALSE;
    if (fh && !close_checked(fh)) ok = FALSE;
    if (!SetProtection(path, 0) || !DeleteFile(path)) ok = FALSE;
    return ok;
}

static void test_protection_enforced(void)
{
    if (protection_enforced(vpath("protected.dat"))) pass("protectio_40");
    else fail("protectio_40", "read/write/delete protection or archive flag");
}

static BOOL resize_preserves_positions(const char *path)
{
    BPTR first = 0, second = 0;
    BOOL ok = FALSE;
    if (!write_seeded(path, 16, 0x4321)) return FALSE;
    do {
        first = Open(path, MODE_OLDFILE);
        second = Open(path, MODE_READWRITE);
        if (!first || !second) break;
        if (Seek(first, 3, OFFSET_BEGINNING) != 0 ||
            Seek(second, 10, OFFSET_BEGINNING) != 0) break;
        if (SetFileSize(first, 32, OFFSET_BEGINNING) != 32 ||
            Seek(first, 0, OFFSET_CURRENT) != 3) break;
        if (SetFileSize(first, 2, OFFSET_BEGINNING) != 10 ||
            Seek(first, 0, OFFSET_CURRENT) != 3) break;
        if (!close_checked(second)) { second = 0; break; }
        second = 0;
        if (SetFileSize(first, 2, OFFSET_BEGINNING) != 2 ||
            Seek(first, 0, OFFSET_CURRENT) != 2) break;
        if (SetFileSize(first, -3, OFFSET_CURRENT) != -1 ||
            Seek(first, 0, OFFSET_CURRENT) != 2) break;
        ok = TRUE;
    } while (0);
    if (first && !close_checked(first)) ok = FALSE;
    if (second && !close_checked(second)) ok = FALSE;
    if (!DeleteFile(path)) ok = FALSE;
    return ok;
}

static void test_resize_positions(void)
{
    if (resize_preserves_positions(vpath("resize-positions.dat"))) pass("resizepos_41");
    else fail("resizepos_41", "position preservation or shared handle truncation");
}

#ifndef BFS_AROS
static BOOL send_packet64(BPTR file, LONG type, int64_t offset, LONG mode,
                           int64_t *result, LONG *error)
{
    struct FileHandle *fh = (struct FileHandle *)BADDR(file);
    struct MsgPort *reply = CreateMsgPort();
    if (!reply) return FALSE;
    struct { struct Message message; bfs_dos_packet64_t packet; } request = {0};
    request.message.mn_Node.ln_Name = (char *)&request.packet;
    request.message.mn_Length = sizeof(request);
    request.packet.link = &request.message;
    request.packet.port = reply;
    request.packet.type = type;
    request.packet.marker = BFS_DP64_INIT;
    request.packet.legacy_handle = fh->fh_Arg1;
    request.packet.handle = fh->fh_Arg1;
    request.packet.offset = offset;
    request.packet.mode = mode;
    request.packet.file_handle = fh;
    PutMsg(fh->fh_Type, &request.message);
    WaitPort(reply);
    BOOL ok = GetMsg(reply) == &request.message && request.packet.marker == BFS_DP64_INIT;
    *result = request.packet.result;
    *error = request.packet.error;
    DeleteMsgPort(reply);
    return ok;
}

static BOOL os4_packet_values(BPTR file)
{
    int64_t value = 0, large = (1LL << 32) + 123;
    LONG error = 0;
    if (!send_packet64(file, BFS_ACTION_GET_FILE_SIZE64, 0, 0, &value, &error) ||
        error || value != 16) return FALSE;
    if (!send_packet64(file, BFS_ACTION_CHANGE_FILE_SIZE64, large, OFFSET_BEGINNING,
                       &value, &error) || error || !value) return FALSE;
    if (!send_packet64(file, BFS_ACTION_GET_FILE_SIZE64, 0, 0, &value, &error) ||
        error || value != large) return FALSE;
    if (!send_packet64(file, BFS_ACTION_CHANGE_FILE_POSITION64, -1, OFFSET_END,
                       &value, &error) || error || !value) return FALSE;
    if (Write(file, (APTR)"X", 1) != 1) return FALSE;
    if (!send_packet64(file, BFS_ACTION_GET_FILE_POSITION64, 0, 0, &value, &error) ||
        error || value != large) return FALSE;
    if (!send_packet64(file, BFS_ACTION_CHANGE_FILE_POSITION64, INT64_MIN, OFFSET_CURRENT,
                       &value, &error) || !error || value) return FALSE;
    if (!send_packet64(file, BFS_ACTION_GET_FILE_POSITION64, 0, 0, &value, &error) ||
        error || value != large) return FALSE;
    if (!send_packet64(file, BFS_ACTION_CHANGE_FILE_POSITION64, -1, OFFSET_END,
                       &value, &error) || error || !value) return FALSE;
    return Read(file, databuf, 1) == 1 && databuf[0] == 'X';
}

#else
/* 64-bit AROS carries 64-bit values in the ordinary packet fields;
 * dos64.library offers the OS4-style calls on top of them. */
static BOOL os4_packet_values(BPTR file)
{
    QUAD large = (1LL << 32) + 123;
    if (!DOS64Base) return FALSE;
    if (GetFileSize64(file) != 16) return FALSE;
    if (!ChangeFileSize64(file, OFFSET_BEGINNING, large)) return FALSE;
    if (GetFileSize64(file) != large) return FALSE;
    if (!ChangeFilePosition64(file, OFFSET_END, -1)) return FALSE;
    if (Write(file, (APTR)"X", 1) != 1) return FALSE;
    if (GetFilePosition64(file) != large) return FALSE;
    if (ChangeFilePosition64(file, OFFSET_CURRENT, INT64_MIN)) return FALSE;
    if (GetFilePosition64(file) != large) return FALSE;
    if (!ChangeFilePosition64(file, OFFSET_END, -1)) return FALSE;
    return Read(file, databuf, 1) == 1 && databuf[0] == 'X';
}
#endif

static void test_os4_packets(void)
{
    const char *path = vpath("os4-packets.dat");
    BOOL ok = write_seeded(path, 16, 0x8976);
    BPTR file = ok ? Open(path, MODE_READWRITE) : 0;
    ok = file && os4_packet_values(file);
    if (file && !close_checked(file)) ok = FALSE;
    if (!DeleteFile(path)) ok = FALSE;
    if (ok) pass("os4pkt_42");
    else fail("os4pkt_42", "64-bit packet layout, result, or position");
}

#ifndef BFS_AROS
/* GCC 6 m68k cannot allocate registers when a DoPkt inline and quadword
 * comparisons are in the same expression. Keep that ABI boundary out of line. */
static LONG __attribute__((noinline)) send_morphos_packet(struct FileHandle *fh,
    LONG action, int64_t *offset, LONG mode, int64_t *value)
{
    return DoPkt(fh->fh_Type, action, fh->fh_Arg1,
                 (LONG)offset, mode, (LONG)value, 0);
}

static BOOL morphos_packet_values(BPTR file)
{
    struct FileHandle *fh = (struct FileHandle *)BADDR(file);
    int64_t offset = (1LL << 32) + 234, value = -1;
    if (!send_morphos_packet(fh, BFS_ACTION_SET_FILE_SIZE64,
                             &offset, OFFSET_BEGINNING, &value) || value != offset)
        return FALSE;
    offset = -1;
    if (!send_morphos_packet(fh, BFS_ACTION_SEEK64,
                             &offset, OFFSET_END, &value) || value != 0)
        return FALSE;
    if (Write(file, (APTR)"Y", 1) != 1) return FALSE;
    value = -99;
    if (send_morphos_packet(fh, BFS_ACTION_SEEK64,
                            NULL, OFFSET_CURRENT, &value) || IoErr() != ERROR_BAD_NUMBER || value != -99)
        return FALSE;
    offset = INT64_MIN;
    if (send_morphos_packet(fh, BFS_ACTION_SEEK64,
                            &offset, OFFSET_CURRENT, &value) || !IoErr() || value != -99)
        return FALSE;
    offset = -1;
    if (!send_morphos_packet(fh, BFS_ACTION_SEEK64,
                             &offset, OFFSET_END, &value) || value != (1LL << 32) + 234)
        return FALSE;
    return Read(file, databuf, 1) == 1 && databuf[0] == 'Y';
}

static BOOL examine_packet64(BPTR file, const char *path)
{
    struct FileHandle *fh = (struct FileHandle *)BADDR(file);
    struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);
    if (!fib) return FALSE;
    int64_t size = 0, blocks = 0;
    BOOL ok = DoPkt(fh->fh_Type, BFS_ACTION_EXAMINE_FH64, fh->fh_Arg1,
                    (LONG)MKBADDR(fib), 0, 0, 0);
    tool_memcpy(&size, fib->fib_Reserved, 8);
    tool_memcpy(&blocks, fib->fib_Reserved + 8, 8);
    ok = ok && size == (1LL << 32) + 234 && blocks == (size + 511) / 512 && !fib->fib_Size;
    BPTR lock = Lock(path, SHARED_LOCK);
    if (ok && lock) {
        ok = DoPkt(fh->fh_Type, BFS_ACTION_EXAMINE_OBJECT64, lock, (LONG)MKBADDR(fib), 0, 0, 0);
        tool_memcpy(&size, fib->fib_Reserved, 8);
        ok = ok && size == (1LL << 32) + 234;
    } else ok = FALSE;
    if (lock) UnLock(lock);
    if (DoPkt(fh->fh_Type, BFS_ACTION_QUERY_ATTR, 0, (LONG)fib, sizeof(*fib), 0, 0) ||
        IoErr() != ERROR_ACTION_NOT_KNOWN) ok = FALSE;
    FreeDosObject(DOS_FIB, fib);
    return ok;
}

#else
/* The MorphOS-style calls of dos64.library: positions and sizes beyond
 * 4 GiB, and 64-bit file sizes from a handle and from a lock. */
static BOOL morphos_packet_values(BPTR file)
{
    QUAD offset = (1LL << 32) + 234;
    if (!DOS64Base) return FALSE;
    if (SetFileSize64(file, OFFSET_BEGINNING, offset) != offset) return FALSE;
    if (Seek64(file, OFFSET_END, -1) != 0) return FALSE;
    if (Write(file, (APTR)"Y", 1) != 1) return FALSE;
    if (Seek64(file, OFFSET_CURRENT, INT64_MIN) != -1 || !IoErr()) return FALSE;
    if (Seek64(file, OFFSET_END, -1) != offset) return FALSE;
    return Read(file, databuf, 1) == 1 && databuf[0] == 'Y';
}

static BOOL examine_packet64(BPTR file, const char *path)
{
    static struct FileInfoBlock fib;
    QUAD size = (1LL << 32) + 234;
    BOOL ok = ExamineFH64(file, &fib, NULL) && fib.fib_Size64 == (UQUAD)size &&
              fib.fib_NumBlocks64 == (UQUAD)((size + 511) / 512);
    BPTR lock = ok ? Lock(path, SHARED_LOCK) : 0;
    if (!lock) return FALSE;
    ok = Examine64(lock, &fib, NULL) && fib.fib_Size64 == (UQUAD)size;
    UnLock(lock);
    return ok;
}
#endif

static void test_morphos_packets(void)
{
    const char *path = vpath("morphos-packets.dat");
    BOOL ok = write_seeded(path, 16, 0x7865);
    BPTR file = ok ? Open(path, MODE_READWRITE) : 0;
    ok = file && morphos_packet_values(file) && examine_packet64(file, path);
    if (file && !close_checked(file)) ok = FALSE;
    if (!DeleteFile(path)) ok = FALSE;
    if (ok) pass("mospkt_43");
    else fail("mospkt_43", "64-bit pointer arguments, result, or FIB layout");
}

static BOOL scan_exall_batches(BPTR lock, struct ExAllControl *control)
{
    /* Room for one entry with its comment, so the listing takes batches. */
    ULONG storage[16] EXALL_BUFFER;
    ULONG seen = 0, batches = 0;
    for (;;) {
        BOOL more = ExAll(lock, (struct ExAllData *)storage, sizeof(storage), ED_COMMENT, control);
        LONG error = IoErr();
        ULONG count = 0;
        struct ExAllData *entry = (struct ExAllData *)storage;
        while (entry && count < control->eac_Entries) {
            UBYTE *begin = (UBYTE *)storage, *end = begin + sizeof(storage);
            if ((UBYTE *)entry < begin || (UBYTE *)entry > end - sizeof(*entry) ||
                (UBYTE *)entry->ed_Name < begin || (UBYTE *)entry->ed_Name > end - 2 ||
                !entry->ed_Comment || (UBYTE *)entry->ed_Comment < begin ||
                (UBYTE *)entry->ed_Comment > end - 7) return FALSE;
            int bit = entry->ed_Name[0] == 'a' ? 1 : entry->ed_Name[0] == 'b' ? 2 : 0;
            if (!bit || entry->ed_Name[1] || (seen & bit) || entry->ed_Size != 3 ||
                tool_memcmp(entry->ed_Comment, "marker", 7)) return FALSE;
            seen |= bit;
            count++;
            entry = entry->ed_Next;
        }
        if (entry || count != control->eac_Entries) return FALSE;
        if (!more) return error == ERROR_NO_MORE_ENTRIES && seen == 3 && batches > 0;
        if (++batches > 10 || !count) return FALSE;
    }
}

static void test_exall_batches(void)
{
    const char *names[] = {"exall/a", "exall/b", "exall/skip"};
    BPTR lock = CreateDir(vpath("exall"));
    struct ExAllControl *control = AllocDosObject(DOS_EXALLCONTROL, NULL);
    BOOL ok = lock && control;
    char pattern[32];
    if (ok) ok = ParsePatternNoCase("(a|b)", pattern, sizeof(pattern)) >= 0;
    if (ok) control->eac_MatchString = pattern;
    int i;
    for (i = 0; i < 3 && ok; i++) {
        ok = write_seeded(vpath(names[i]), 3, 123);
        if (ok) ok = SetComment(vpath(names[i]), "marker");
    }
    if (ok) ok = scan_exall_batches(lock, control);
    if (control) FreeDosObject(DOS_EXALLCONTROL, control);
    if (lock) UnLock(lock);
    for (i = 0; i < 3; i++) if (!DeleteFile(vpath(names[i]))) ok = FALSE;
    if (!DeleteFile(vpath("exall"))) ok = FALSE;
    if (ok) pass("exall_44");
    else fail("exall_44", "control pointer, filtering, batches, or end-of-scan result");
}

static void test_diskfull(void)
{
    const char *T = "diskfull_23";
    const char *p = vpath("full.dat");
    BPTR fh = Open(p, MODE_NEWFILE);
    if (!fh) { fail(T, "open"); return; }
    LONG total = 0; int i;
    int chunks = quick_mode ? 32 : 160;
    /* Write ~20MB (leaves ~12MB free for COW overhead during delete) */
    for (i = 0; i < chunks; i++) {
        LONG w = Write(fh, databuf, BUF_SIZE);
        if (w <= 0) break;
        progress(i, chunks);
        total += w;
    }
    close_checked(fh);
    if (total == 0) { fail(T, "no write"); DeleteFile(p); return; }
    /* Delete must succeed even after large write */
    Printf("  deleting %lu KB...", (unsigned long)(total * 64));
    if (!DeleteFile(p)) { fail(T, "delete"); return; }
    Printf(" ok\n");
    /* Verify we can still create files after delete */
    fill(databuf, 10, 0x2323);
    fh = Open(vpath("after.dat"), MODE_NEWFILE);
    if (!fh) { fail(T, "after"); return; }
    write_exact(fh, databuf, 10); close_checked(fh);
    DeleteFile(vpath("after.dat"));
    pass(T);
}

static void test_persist(void)
{
    const char *T = "persist_24";
    const char *p = vpath("persist.dat");
    if (!write_seeded(p, 10000, 0x2424)) { fail(T, "write"); return; }
    if (!verify_seeded(p, 10000, 0x2424)) { fail(T, "verify"); DeleteFile(p); return; }
    DeleteFile(p);
    pass(T);
}

/* ── Edge case tests ───────────────────────────────────────── */

static void test_exact_block(void)
{
    const char *T = "block_25";
    const char *p = vpath("block.dat");
    if (!write_seeded(p, 4096, 0x2525)) { fail(T, "write"); return; }
    if (!verify_seeded(p, 4096, 0x2525)) { fail(T, "verify"); DeleteFile(p); return; }
    DeleteFile(p);
    pass(T);
}

/* An empty name is the directory itself, which cannot be opened as a file.
 * The AROS shell opens one for each blank script line. */
static BOOL refuses_empty_name(void)
{
    static const LONG modes[] = { MODE_OLDFILE, MODE_READWRITE, MODE_NEWFILE };
    for (ULONG i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        BPTR fh = Open(vpath(""), modes[i]);
        if (fh) {
            Close(fh);
            return FALSE;
        }
        if (IoErr() != ERROR_OBJECT_WRONG_TYPE) return FALSE;
    }
    return TRUE;
}

static void test_empty_file(void)
{
    const char *T = "empty_26";
    const char *p = vpath("empty.dat");
    BPTR fh = Open(p, MODE_NEWFILE);
    if (!fh) { fail(T, "create"); return; }
    close_checked(fh);
    fh = Open(p, MODE_OLDFILE);
    if (!fh) { fail(T, "open"); return; }
    LONG got = Read(fh, databuf, 100);
    close_checked(fh);
    if (got != 0) { fail(T, "size"); DeleteFile(p); return; }
    DeleteFile(p);
    if (!refuses_empty_name()) { fail(T, "empty name"); return; }
    pass(T);
}

/* Without LONGNAMES the handler refuses a new name longer than the 107 bytes
 * fib_FileName holds. */
static BOOL refuses_long_name(const char *name)
{
    BPTR fh = Open(vpath(name), MODE_NEWFILE);
    if (fh) {
        Close(fh);
        DeleteFile(vpath(name));
        return FALSE;
    }
    if (IoErr() != ERROR_INVALID_COMPONENT_NAME) return FALSE;
    BPTR lock = CreateDir(vpath(name));
    if (lock) {
        UnLock(lock);
        DeleteFile(vpath(name));
        return FALSE;
    }
    return IoErr() == ERROR_INVALID_COMPONENT_NAME;
}

static void test_max_name(void)
{
    const char *T = "maxname_27";
    /* AmigaOS limits full path to 255 chars. With "DH1:" prefix (4 chars),
     * max filename is 251. BFS internally supports 255. */
    char name[256];
    int i; for (i = 0; i < 251; i++) name[i] = 'a' + (i % 26);
    name[251] = 0;
    if (!long_names_mode) {
        if (!refuses_long_name(name)) { fail(T, "251-byte name accepted"); return; }
        name[108] = 0;
        if (!refuses_long_name(name)) { fail(T, "108-byte name accepted"); return; }
        pass(T);
        return;
    }
    fill(databuf, 10, 0x2727);
    BPTR fh = Open(vpath(name), MODE_NEWFILE);
    if (!fh) { fail(T, "write"); return; }
    write_exact(fh, databuf, 10); close_checked(fh);
    ULONG crc = checksum(databuf, 10);
    fh = Open(vpath(name), MODE_OLDFILE);
    if (!fh) { fail(T, "read"); return; }
    read_exact(fh, databuf, 10); close_checked(fh);
    if (checksum(databuf, 10) != crc) { fail(T, "crc"); DeleteFile(vpath(name)); return; }
    DeleteFile(vpath(name));
    pass(T);
}

static void test_single_entry_dir(void)
{
    const char *T = "singledir_28";
    BPTR lock = CreateDir(vpath("onedir"));
    if (!lock) { fail(T, "mkdir"); return; }
    UnLock(lock);
    fill(databuf, 10, 0x2828);
    BPTR fh = Open(vpath("onedir/only.dat"), MODE_NEWFILE);
    if (!fh) { fail(T, "write"); return; }
    write_exact(fh, databuf, 10); close_checked(fh);
    if (!DeleteFile(vpath("onedir/only.dat"))) { fail(T, "del file"); return; }
    if (!DeleteFile(vpath("onedir"))) { fail(T, "del dir"); return; }
    pass(T);
}

static void test_seek_past_end(void)
{
    const char *T = "seekend_29";
    const char *p = vpath("seekend.dat");
    fill(databuf, 100, 0x2929);
    BPTR fh = Open(p, MODE_NEWFILE);
    if (!fh) { fail(T, "write"); return; }
    write_exact(fh, databuf, 100); close_checked(fh);
    fh = Open(p, MODE_OLDFILE);
    if (!fh) { fail(T, "open"); return; }
    Seek(fh, 200, OFFSET_BEGINNING); /* past end */
    LONG got = Read(fh, databuf, 10);
    close_checked(fh);
    if (got != 0) { fail(T, "should be 0"); DeleteFile(p); return; }
    DeleteFile(p);
    pass(T);
}

static void test_sparse_write(void)
{
    const char *T = "sparse_30";
    const char *p = vpath("sparse.dat");
    BPTR fh = Open(p, MODE_NEWFILE);
    if (!fh) { fail(T, "open"); return; }
    /* Seek to offset 8192 and write there (creates a hole) */
    Seek(fh, 8192, OFFSET_BEGINNING);
    fill(databuf, 100, 0x3030);
    write_exact(fh, databuf, 100); close_checked(fh);
    /* Read back at offset 8192 */
    ULONG crc = checksum(databuf, 100);
    fh = Open(p, MODE_OLDFILE);
    if (!fh) { fail(T, "reopen"); return; }
    Seek(fh, 8192, OFFSET_BEGINNING);
    read_exact(fh, databuf, 100); close_checked(fh);
    if (checksum(databuf, 100) != crc) { fail(T, "crc"); DeleteFile(p); return; }
    DeleteFile(p);
    pass(T);
}

/* ── Stress tests ──────────────────────────────────────────── */

static void test_random_ops(void)
{
    const char *T = "randops_31";
    /* Pseudo-random create/delete/rename sequence */
    ULONG rng = 0x31313131;
    char names[20][8];
    int exists[20] = {0};
    int i, j;
    int name_count = quick_mode ? 8 : 20;
    int operation_count = quick_mode ? 16 : 60;
    for (i = 0; i < name_count; i++) {
        names[i][0] = 'r'; names[i][1] = '0' + (i/10); names[i][2] = '0' + (i%10); names[i][3] = 0;
    }
    for (j = 0; j < operation_count; j++) {
        rng = xorshift(rng);
        int idx = (rng >> 8) % name_count;
        int op = rng % 3;
        if (op == 0 && !exists[idx]) {
            fill(databuf, 50, rng);
            BPTR fh = Open(vpath(names[idx]), MODE_NEWFILE);
            if (fh) { write_exact(fh, databuf, 50); close_checked(fh); exists[idx] = 1; }
        } else if (op == 1 && exists[idx]) {
            DeleteFile(vpath(names[idx]));
            exists[idx] = 0;
        } else if (op == 2 && exists[idx]) {
            /* rename to a temp name and back */
            char src[80], dst[80];
            { const char *s = vpath(names[idx]); char *d = src; while (*s) *d++ = *s++; *d = 0; }
            { const char *s = vpath("_tmp_rn"); char *d = dst; while (*s) *d++ = *s++; *d = 0; }
            if (Rename(src, dst)) Rename(dst, src);
        }
        if (j % 8 == 0) progress(j, operation_count);
    }
    /* Cleanup */
    for (i = 0; i < name_count; i++) {
        if (exists[i]) DeleteFile(vpath(names[i]));
    }
    pass(T);
}

static void test_tiny_writes(void)
{
    const char *T = "tiny_32";
    const char *p = vpath("tiny.dat");
    BPTR fh = Open(p, MODE_NEWFILE);
    if (!fh) { fail(T, "open"); return; }
    int count = quick_mode ? 32 : 500;
    /* Write one byte per DOS packet. */
    ULONG st = 0x3232;
    int i;
    for (i = 0; i < count; i++) {
        st = xorshift(st);
        UBYTE b = (UBYTE)st;
        write_exact(fh, &b, 1);
    }
    close_checked(fh);
    /* Verify */
    fh = Open(p, MODE_OLDFILE);
    if (!fh) { fail(T, "reopen"); return; }
    LONG got = Read(fh, databuf, count); close_checked(fh);
    if (got != count) { fail(T, "size"); DeleteFile(p); return; }
    st = 0x3232;
    for (i = 0; i < count; i++) {
        st = xorshift(st);
        if (databuf[i] != (UBYTE)st) { fail(T, "data"); DeleteFile(p); return; }
    }
    DeleteFile(p);
    pass(T);
}

static void test_mixed_sizes(void)
{
    const char *T = "mixed_33";
    /* Alternate between large (64KB) and small (100B) files */
    int i;
    int count = quick_mode ? 4 : 10;
    for (i = 0; i < count; i++) {
        char rel[16]; rel[0] = 'm'; rel[1] = '0' + i; rel[2] = 0;
        ULONG sz = (i % 2 == 0) ? 65536 : 100;
        if (!write_seeded(vpath(rel), sz, 0x3300 + i)) { fail(T, "write"); return; }
        progress(i, count);
    }
    for (i = 0; i < count; i++) {
        char rel[16]; rel[0] = 'm'; rel[1] = '0' + i; rel[2] = 0;
        ULONG sz = (i % 2 == 0) ? 65536 : 100;
        if (!verify_seeded(vpath(rel), sz, 0x3300 + i)) { fail(T, "verify"); return; }
    }
    for (i = 0; i < count; i++) {
        char rel[16]; rel[0] = 'm'; rel[1] = '0' + i; rel[2] = 0;
        DeleteFile(vpath(rel));
    }
    pass(T);
}

/* ── Commit policy ─────────────────────────────────────────── */

/* The default policy commits from a timer; SYNC restores per-operation
 * commits. Files stay readable across mode changes and timed commits. */
static void test_commit_mode(void)
{
    const char *T = "commit_47";
    const char *p = vpath("commit.dat");
    struct MsgPort *port = DeviceProc(vol);
    if (!port) { fail(T, "no port"); return; }
    if (DoPkt(port, BFS_ACTION_COMMIT_MODE, BFS_COMMIT_MODE_QUERY, 0, 0, 0, 0) !=
        BFS_COMMIT_MODE_DELAYED) { fail(T, "default"); return; }
    if (!write_seeded(p, 5000, 0x4747)) { fail(T, "write delayed"); return; }
    if (DoPkt(port, BFS_ACTION_COMMIT_MODE, BFS_COMMIT_MODE_SYNC, 0, 0, 0, 0) !=
        BFS_COMMIT_MODE_SYNC) { fail(T, "sync"); DeleteFile(p); return; }
    if (!verify_seeded(p, 5000, 0x4747)) { fail(T, "verify sync"); DeleteFile(p); return; }
    if (DoPkt(port, BFS_ACTION_COMMIT_MODE, 7, 0, 0, 0, 0) != DOSFALSE ||
        IoErr() != ERROR_BAD_NUMBER) { fail(T, "invalid"); DeleteFile(p); return; }
    if (!write_seeded(p, 6000, 0x4848)) { fail(T, "write sync"); DeleteFile(p); return; }
    if (DoPkt(port, BFS_ACTION_COMMIT_MODE, BFS_COMMIT_MODE_DELAYED, 0, 0, 0, 0) !=
        BFS_COMMIT_MODE_DELAYED) { fail(T, "delayed"); DeleteFile(p); return; }
    if (!write_seeded(p, 7000, 0x4949)) { fail(T, "rewrite"); DeleteFile(p); return; }
    Delay(75); /* past the latest timed commit */
    if (!verify_seeded(p, 7000, 0x4949)) { fail(T, "verify timed"); DeleteFile(p); return; }
    DeleteFile(p);
    pass(T);
}

/* ── Snapshot tests (via DoPkt to handler) ─────────────────── */

static void test_snapshot_create_delete(void)
{
    const char *T = "snap_34";
    struct MsgPort *port = DeviceProc(vol);
    if (!port) { fail(T, "no port"); return; }

    /* Create snapshot */
    ULONG storage[9] = {0};
    UBYTE *bstr = (UBYTE *)storage;
    bfs_dos_name_encode(bstr, sizeof(storage), (const UBYTE *)"test_snap", 9);

    LONG res = DoPkt(port, BFS_ACTION_SNAPSHOT_CREATE, TEST_PTR(MKBADDR(bstr)), 0, 0, 0, 0);
    if (!res) { fail(T, "create"); return; }

    /* Verify exists */
    char lbuf[64];
    res = DoPkt(port, BFS_ACTION_SNAPSHOT_LIST, TEST_PTR(lbuf), (LONG)sizeof(lbuf), 0, 0, 0);
    if (!res) { fail(T, "list"); return; }

    /* Delete */
    res = DoPkt(port, BFS_ACTION_SNAPSHOT_DELETE, TEST_PTR(MKBADDR(bstr)), 0, 0, 0, 0);
    if (!res) { fail(T, "delete"); return; }

    pass(T);
}

/* Test that filesystem works after snapshot (has_snapshots=true).
 * Exercises COW + pending_frees + batch refcount filter. */
static void test_post_snapshot_cow(void)
{
    const char *T = "snapcow_35";
    const char *p = vpath("postcow.dat");
    /* Write 64KB to trigger multiple COW operations */
    if (!write_seeded(p, 65536, 0x3535)) { fail(T, "write"); return; }
    if (!verify_seeded(p, 65536, 0x3535)) { fail(T, "verify"); DeleteFile(p); return; }
    DeleteFile(p);
    /* Verify we can still create after delete (free tree intact) */
    if (!write_seeded(p, 1000, 0x3536)) { fail(T, "write2"); return; }
    DeleteFile(p);
    pass(T);
}

/* Test rapid open→write→close→open→read→verify cycles.
 * This is the DiskSpeed seek pattern that stalls with sync-on-close. */
static void test_rapid_rewrite(void)
{
    const char *T = "rapid_38";
    const char *p = vpath("rapid.dat");
    LONG i;

    LONG count = quick_mode ? 5 : 50;
    for (i = 0; i < count; i++) {
        /* Write pass */
        BPTR fh = Open(p, MODE_NEWFILE);
        if (!fh) { fail(T, "open-w"); return; }
        fill(databuf, 256, 0x3800 + i);
        write_exact(fh, databuf, 256);
        close_checked(fh);

        /* Read-back and verify */
        fh = Open(p, MODE_OLDFILE);
        if (!fh) { fail(T, "open-r"); return; }
        UBYTE rdbuf[256];
        LONG got = Read(fh, rdbuf, 256);
        close_checked(fh);
        if (got != 256) { fail(T, "short"); DeleteFile(p); return; }
        fill(databuf, 256, 0x3800 + i);
        if (tool_memcmp(databuf, rdbuf, 256) != 0) {
            fail(T, "verify");
            DeleteFile(p);
            return;
        }
    }
    DeleteFile(p);
    pass(T);
}

static void test_timestamp_on_create(void)
{
    const char *T = "time_35";
    const char *p = vpath("timed.dat");
    fill(databuf, 10, 0x3535);
    BPTR fh = Open(p, MODE_NEWFILE);
    if (!fh) { fail(T, "write"); return; }
    write_exact(fh, databuf, 10); close_checked(fh);

    /* Examine and check date is non-zero */
    BPTR lock = Lock(p, SHARED_LOCK);
    if (!lock) { fail(T, "lock"); DeleteFile(p); return; }
    struct FileInfoBlock *fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
    if (!fib) { UnLock(lock); fail(T, "fib"); DeleteFile(p); return; }
    if (!Examine(lock, fib)) {
        FreeDosObject(DOS_FIB, fib);
        UnLock(lock);
        fail(T, "examine");
        DeleteFile(p);
        return;
    }
    LONG days = fib->fib_Date.ds_Days;
    FreeDosObject(DOS_FIB, fib);
    UnLock(lock);

    if (days == 0) { fail(T, "date is zero"); DeleteFile(p); return; }
    DeleteFile(p);
    pass(T);
}

static void test_owner_uid_gid(void)
{
    const char *T = "owner_36";
    const char *p = vpath("owned.dat");
    fill(databuf, 10, 0x3636);
    BPTR fh = Open(p, MODE_NEWFILE);
    if (!fh) { fail(T, "write"); return; }
    write_exact(fh, databuf, 10); close_checked(fh);

    /* SetOwner not available as a simple DOS call, but we can verify
     * that Examine returns uid/gid fields (should be 0 for new files) */
    BPTR lock = Lock(p, SHARED_LOCK);
    if (!lock) { fail(T, "lock"); DeleteFile(p); return; }
    struct FileInfoBlock *fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
    if (!fib) { UnLock(lock); fail(T, "fib"); DeleteFile(p); return; }
    if (!Examine(lock, fib)) {
        FreeDosObject(DOS_FIB, fib);
        UnLock(lock);
        fail(T, "examine");
        DeleteFile(p);
        return;
    }
    /* UID/GID should be 0 for newly created files */
    UWORD uid = fib->fib_OwnerUID;
    UWORD gid = fib->fib_OwnerGID;
    FreeDosObject(DOS_FIB, fib);
    UnLock(lock);

    if (uid != 0 || gid != 0) { fail(T, "uid/gid not 0"); DeleteFile(p); return; }
    DeleteFile(p);
    pass(T);
}

/* ── Directory enumeration ──────────────────────────────── */

/* dir/item_NN for item i. */
static const char *item_path(const char *dir, int i)
{
    char rel[32]; char *p = rel;
    const char *s = dir;
    while (*s) *p++ = *s++;
    s = "/item_";
    while (*s) *p++ = *s++;
    *p++ = '0' + (i / 10); *p++ = '0' + (i % 10); *p = 0;
    return vpath(rel);
}

static BOOL make_items(const char *dir, int count)
{
    BPTR lock = CreateDir(vpath(dir));
    if (!lock) return FALSE;
    UnLock(lock);
    for (int i = 0; i < count; i++) {
        BPTR fh = Open(item_path(dir, i), MODE_NEWFILE);
        if (!fh) return FALSE;
        if (!close_checked(fh)) return FALSE;
    }
    return TRUE;
}

/* Remove what make_items left; items an enumeration deleted are gone. */
static BOOL remove_items(const char *dir, int count)
{
    for (int i = 0; i < count; i++) DeleteFile(item_path(dir, i));
    return DeleteFile(vpath(dir));
}

/* Parse the shared item_NN fixture name with a bounded index. */
static BOOL item_number(const char *name, int count, UBYTE *number)
{
    if (!name || tool_strlen(name) != 7 || tool_memcmp(name, "item_", 5) ||
        name[5] < '0' || name[5] > '9' || name[6] < '0' || name[6] > '9')
        return FALSE;
    int i = (name[5] - '0') * 10 + (name[6] - '0');
    if (i >= count) return FALSE;
    *number = (UBYTE)i;
    return TRUE;
}

/* Mark item_NN as seen; FALSE for any other name or a repeat. */
static BOOL mark_item(const char *name, int count, UBYTE *seen)
{
    UBYTE number;
    if (!item_number(name, count, &number) || seen[number]) return FALSE;
    seen[number] = 1;
    return TRUE;
}

static BOOL all_seen(const UBYTE *seen, int count)
{
    for (int i = 0; i < count; i++) if (!seen[i]) return FALSE;
    return TRUE;
}

/* ExNext over a subdirectory lists every file exactly once and nothing
 * else; enough files span several leaves and hash collisions. With
 * delete_each, every entry is deleted as soon as ExNext returns it, as a
 * recursive delete does, and the listing must still be complete. */
static BOOL exnext_items(const char *dir, int count, BOOL delete_each)
{
    UBYTE seen[64] = {0};
    BPTR lock = Lock(vpath(dir), SHARED_LOCK);
    struct FileInfoBlock *fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
    BOOL ok = lock && fib && Examine(lock, fib);
    while (ok && ExNext(lock, fib)) {
        ok = mark_item(fib->fib_FileName, count, seen);
        if (ok && delete_each) {
            int i = (fib->fib_FileName[5] - '0') * 10 + (fib->fib_FileName[6] - '0');
            ok = DeleteFile(item_path(dir, i));
        }
    }
    if (ok) ok = IoErr() == ERROR_NO_MORE_ENTRIES && all_seen(seen, count);
    if (fib) FreeDosObject(DOS_FIB, fib);
    if (lock) UnLock(lock);
    return ok;
}

static void test_exnext_complete(void)
{
    const char *T = "exnext_37";
    int count = quick_mode ? 16 : 50;
    BOOL ok = make_items("exdir", count) && exnext_items("exdir", count, FALSE);
    if (!remove_items("exdir", count)) ok = FALSE;
    if (ok) pass(T); else fail(T, "listing or cleanup");
}

static void test_exnext_delete(void)
{
    const char *T = "exnextdel_48";
    int count = quick_mode ? 16 : 50;
    BOOL ok = make_items("exdel", count) && exnext_items("exdel", count, TRUE);
    if (!remove_items("exdel", count)) ok = FALSE;
    if (ok) pass(T); else fail(T, "listing while deleting or cleanup");
}

/* ExNext reads ahead, but reports what is current: after the first entry,
 * every other item gets new protection bits and one of them grows through a
 * handle that stays open, and the rest of the listing shows both. */
static void test_exnext_fresh(void)
{
    const char *T = "exnextfresh_55";
    enum { COUNT = 20, GROWN = 300 };
    UBYTE seen[COUNT] = {0};
    if (!make_items("exfresh", COUNT)) { fail(T, "setup"); return; }
    BPTR lock = Lock(vpath("exfresh"), SHARED_LOCK);
    struct FileInfoBlock *fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
    const char *step = "first entry";
    UBYTE first = 0;
    BOOL ok = lock && fib && Examine(lock, fib) && ExNext(lock, fib) &&
              item_number(fib->fib_FileName, COUNT, &first);
    if (ok) seen[first] = 1;
    int grown = first == 0 ? 1 : 0;
    BPTR fh = 0;
    if (ok) {
        static UBYTE data[GROWN];
        step = "change the others";
        for (int i = 0; ok && i < COUNT; i++)
            if (i != first) ok = SetProtection(item_path("exfresh", i), FIBF_SCRIPT);
        fh = ok ? Open(item_path("exfresh", grown), MODE_OLDFILE) : 0;
        ok = fh && Write(fh, data, GROWN) == GROWN;
    }
    if (ok) step = "rest of the listing";
    while (ok && ExNext(lock, fib)) {
        UBYTE number;
        ok = mark_item(fib->fib_FileName, COUNT, seen) &&
             item_number(fib->fib_FileName, COUNT, &number) &&
             fib->fib_Protection == FIBF_SCRIPT &&
             fib->fib_Size == (number == grown ? GROWN : 0);
    }
    if (ok) ok = IoErr() == ERROR_NO_MORE_ENTRIES && all_seen(seen, COUNT);
    if (fh && !close_checked(fh)) ok = FALSE;
    if (fib) FreeDosObject(DOS_FIB, fib);
    if (lock) UnLock(lock);
    for (int i = 0; i < COUNT; i++) SetProtection(item_path("exfresh", i), 0);
    if (!remove_items("exfresh", COUNT)) ok = FALSE;
    if (ok) pass(T); else fail(T, step);
}

/* ExAll in small batches, deleting each batch before asking for the next,
 * returns every file once. */
static void test_exall_delete(void)
{
    const char *T = "exalldel_49";
    int count = quick_mode ? 16 : 50;
    UBYTE seen[64] = {0};
    ULONG storage[32] EXALL_BUFFER;
    int batches = 0;
    struct ExAllControl *control = AllocDosObject(DOS_EXALLCONTROL, NULL);
    BOOL ok = control && make_items("exalldel", count);
    BPTR lock = ok ? Lock(vpath("exalldel"), SHARED_LOCK) : 0;
    if (!lock) ok = FALSE;
    BOOL more = ok;
    while (ok && more) {
        more = ExAll(lock, (struct ExAllData *)storage, sizeof(storage), ED_NAME, control);
        LONG error = IoErr();
        struct ExAllData *entry = (struct ExAllData *)storage;
        for (ULONG n = 0; ok && n < control->eac_Entries; n++, entry = entry->ed_Next) {
            ok = entry && mark_item((const char *)entry->ed_Name, count, seen);
            if (ok) {
                int i = (entry->ed_Name[5] - '0') * 10 + (entry->ed_Name[6] - '0');
                ok = DeleteFile(item_path("exalldel", i));
            }
        }
        if (!more && error != ERROR_NO_MORE_ENTRIES) ok = FALSE;
        if (++batches > 64) ok = FALSE;
    }
    if (ok) ok = batches > 1 && all_seen(seen, count);
    if (lock) UnLock(lock);
    if (control) FreeDosObject(DOS_EXALLCONTROL, control);
    if (!remove_items("exalldel", count)) ok = FALSE;
    if (ok) pass(T); else fail(T, "batched listing while deleting or cleanup");
}

/* Save the directory's ExNext order as compact indices. ExAll has no
 * ordering promise of its own; this gives the mixed-call oracle one exact
 * reference sequence for both APIs. */
static BOOL exallpack_item_number(const char *name, UBYTE *number)
{
    return item_number(name, 40, number);
}

static BOOL exallpack_collect_order(BPTR lock, struct FileInfoBlock *fib,
                                    UBYTE order[40])
{
    UBYTE seen[40] = {0};
    ULONG count = 0;
    if (!Examine(lock, fib)) return FALSE;
    while (ExNext(lock, fib)) {
        UBYTE number;
        if (count >= 40 || !exallpack_item_number(fib->fib_FileName, &number) ||
            seen[number]) return FALSE;
        seen[number] = 1;
        order[count++] = number;
    }
    return IoErr() == ERROR_NO_MORE_ENTRIES && count == 40 && all_seen(seen, 40);
}

static BOOL exallpack_consume_number(UBYTE number, const UBYTE order[40],
                                    UBYTE seen[40], ULONG *position)
{
    if (*position >= 40 || order[*position] != number || seen[number]) return FALSE;
    seen[number] = 1;
    (*position)++;
    return TRUE;
}

/* Validate one packed ED_COMMENT batch, including pointer bounds before
 * following the variable-length list. */
static BOOL exallpack_check_batch(const UBYTE *storage, ULONG storage_size,
                                  struct ExAllControl *control,
                                  const UBYTE order[40], UBYTE seen[40],
                                  ULONG *position)
{
    const UBYTE *end = storage + storage_size;
    ULONG fixed_size = (ULONG)offsetof(struct ExAllData, ed_OwnerUID);
    ULONG entries = control->eac_Entries;
    if (*position > 40 || !entries || entries > 40 - *position) return FALSE;

    struct ExAllData *entry = (struct ExAllData *)storage;
    for (ULONG n = 0; n < entries; n++) {
        if (!entry || (const UBYTE *)entry < storage ||
            (const UBYTE *)entry > end - fixed_size) return FALSE;
        const UBYTE *name = (const UBYTE *)entry->ed_Name;
        const UBYTE *comment = (const UBYTE *)entry->ed_Comment;
        if (!name || name < storage || name > end - 8 ||
            !comment || comment < storage || comment >= end || comment[0] != 0 ||
            entry->ed_Type != ST_FILE || entry->ed_Size != 0) return FALSE;
        char bounded_name[8];
        for (int i = 0; i < 7; i++) bounded_name[i] = (char)name[i];
        bounded_name[7] = (char)name[7];
        UBYTE number;
        if (bounded_name[7] != 0 ||
            !exallpack_item_number(bounded_name, &number) ||
            !exallpack_consume_number(number, order, seen, position)) return FALSE;

        struct ExAllData *next = entry->ed_Next;
        if (n + 1 < entries) {
            if (!next || (const UBYTE *)next < storage ||
                (const UBYTE *)next > end - fixed_size) return FALSE;
        } else if (next) {
            return FALSE;
        }
        entry = next;
    }
    return entry == NULL && control->eac_LastKey == *position;
}

/* Preserve the original single-call packing regression alongside the mixed
 * continuation oracle. */
static BOOL exallpack_packed_oracle(BPTR lock, struct ExAllControl *control,
                                    const UBYTE order[40])
{
    static ULONG storage[1024] EXALL_BUFFER;
    UBYTE seen[40] = {0};
    ULONG position = 0;
    control->eac_MatchString = NULL;
    control->eac_MatchFunc = NULL;
    control->eac_LastKey = 0;
    BOOL more = ExAll(lock, (struct ExAllData *)storage, sizeof(storage),
                      ED_COMMENT, control);
    LONG error = IoErr();
    if (more) {
        ExAllEnd(lock, (struct ExAllData *)storage, sizeof(storage),
                 ED_COMMENT, control);
        return FALSE;
    }
    return error == ERROR_NO_MORE_ENTRIES && control->eac_Entries == 40 &&
           exallpack_check_batch((const UBYTE *)storage, sizeof(storage), control,
                                 order, seen, &position) &&
           position == 40 && all_seen(seen, 40);
}

/* On the same DOS lock, alternate bounded ExAll batches with ExNext. The
 * continuation key means "entries consumed": ExNext must return the first
 * item beyond the just-delivered ExAll batch. */
static BOOL exallpack_mixed_oracle(BPTR lock, struct ExAllControl *control,
                                   struct FileInfoBlock *fib,
                                   const UBYTE order[40], UBYTE seen[40],
                                   UBYTE *storage, ULONG storage_size,
                                   BOOL *exall_pending)
{
    ULONG position = 0, batches = 0, overflow_batches = 0;
    BOOL more;
    if (!Examine(lock, fib) || !ExNext(lock, fib)) return FALSE;
    UBYTE number;
    if (!exallpack_item_number(fib->fib_FileName, &number) ||
        !exallpack_consume_number(number, order, seen, &position) ||
        position != 1 || (ULONG)fib->fib_DiskKey != position) return FALSE;

    control->eac_MatchString = NULL;
    control->eac_MatchFunc = NULL;
    control->eac_LastKey = (ULONG)fib->fib_DiskKey;
    do {
        more = ExAll(lock, (struct ExAllData *)storage, storage_size,
                     ED_COMMENT, control);
        LONG error = IoErr();
        *exall_pending = more;
        batches++;
        if (control->eac_Entries == 0) {
            if (more || error != ERROR_NO_MORE_ENTRIES || position != 40 ||
                control->eac_LastKey != 40) return FALSE;
        } else if (!exallpack_check_batch(storage, storage_size, control,
                                          order, seen, &position)) {
            return FALSE;
        }
        if (!more) {
            if (error != ERROR_NO_MORE_ENTRIES || position != 40) return FALSE;
            break;
        }
        overflow_batches++;
        if (position >= 40) return FALSE;

        fib->fib_DiskKey = (LONG)control->eac_LastKey;
        if (!ExNext(lock, fib)) return FALSE;
        if (!exallpack_item_number(fib->fib_FileName, &number) ||
            !exallpack_consume_number(number, order, seen, &position) ||
            (ULONG)fib->fib_DiskKey != position) return FALSE;
        control->eac_LastKey = (ULONG)fib->fib_DiskKey;
    } while (batches <= 40);

    if (more || batches <= 1 || overflow_batches == 0 || !all_seen(seen, 40))
        return FALSE;
    fib->fib_DiskKey = (LONG)control->eac_LastKey;
    if (ExNext(lock, fib) || IoErr() != ERROR_NO_MORE_ENTRIES) return FALSE;
    return TRUE;
}

/* ExAll packs entries by the requested type and the real comment length,
 * so 40 entries without comments fit one 4 KiB call with ED_COMMENT. */
static void test_exall_packing(void)
{
    const char *T = "exallpack_50";
    struct ExAllControl *control = AllocDosObject(DOS_EXALLCONTROL, NULL);
    struct FileInfoBlock *fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
    static ULONG storage[32] EXALL_BUFFER;
    BOOL ok = control && fib && make_items("exallpack", 40);
    BPTR lock = ok ? Lock(vpath("exallpack"), SHARED_LOCK) : 0;
    if (!lock) ok = FALSE;
    BOOL exall_pending = FALSE;
    UBYTE order[40], seen[40] = {0};
    LONG original_size = 0, original_protection = 0, original_type = 0;
    UWORD original_uid = 0, original_gid = 0;
    struct DateStamp original_date = {0};
    if (ok) {
        ok = Examine(lock, fib);
        if (ok) {
            original_size = fib->fib_Size;
            original_protection = fib->fib_Protection;
            original_type = fib->fib_DirEntryType;
            original_uid = fib->fib_OwnerUID;
            original_gid = fib->fib_OwnerGID;
            original_date = fib->fib_Date;
        }
        if (ok) ok = exallpack_collect_order(lock, fib, order);
        if (ok) ok = exallpack_packed_oracle(lock, control, order);
        if (ok) ok = exallpack_mixed_oracle(lock, control, fib, order, seen,
                                            (UBYTE *)storage, sizeof(storage),
                                            &exall_pending);
        if (ok) {
            ok = Examine(lock, fib) && fib->fib_Size == original_size &&
                 fib->fib_Protection == original_protection &&
                 fib->fib_DirEntryType == original_type &&
                 fib->fib_OwnerUID == original_uid && fib->fib_OwnerGID == original_gid &&
                 fib->fib_Date.ds_Days == original_date.ds_Days &&
                 fib->fib_Date.ds_Minute == original_date.ds_Minute &&
                 fib->fib_Date.ds_Tick == original_date.ds_Tick;
        }
    }
    if (exall_pending && lock && control) {
        ExAllEnd(lock, (struct ExAllData *)storage, sizeof(storage),
                 ED_COMMENT, control);
    }
    if (fib) FreeDosObject(DOS_FIB, fib);
    if (lock) UnLock(lock);
    if (control) FreeDosObject(DOS_EXALLCONTROL, control);
    if (!remove_items("exallpack", 40)) ok = FALSE;
    if (ok) pass(T); else fail(T, "packed/mixed ExAll, ExNext continuation, or metadata");
}

/* MakeLink passes a soft link's target as a C string. ReadLink returns it
 * with its length, and -2 when the buffer has no room for the terminator. */
static void test_soft_link(void)
{
    const char *T = "softlink_51";
    static const char target[] = "Work:dir/target.txt";
    const LONG target_len = (LONG)sizeof(target) - 1;
    char link[96];
    const char *p = vpath("softlnk");
    if (!p) { fail(T, "path"); return; }
    tool_memcpy(link, p, tool_strlen(p) + 1);
    struct MsgPort *port = DeviceProc(vol);
    if (!port) { fail(T, "no port"); return; }
    if (!MakeLink(link, TEST_PTR(target), LINK_SOFT)) { fail(T, "make"); return; }

    BPTR root = Lock(vol, SHARED_LOCK);
    BOOL ok = root != 0;
    if (ok) {
        char buffer[64];
        LONG length = ReadLink(port, root, link, buffer, sizeof(buffer));
        ok = length == target_len && tool_memcmp(buffer, target, (int)sizeof(target)) == 0;
        if (ok) ok = ReadLink(port, root, link, buffer, (ULONG)target_len) == -2;
        UnLock(root);
    }
    if (!DeleteFile(link)) ok = FALSE;
    if (ok) pass(T); else fail(T, "read back the target");
}

/* vol followed by rel in dst; vpath returns a buffer the next call reuses. */
static BOOL volpath(char *dst, int size, const char *rel)
{
    const char *p = vpath(rel);
    int length = p ? tool_strlen(p) : 0;
    if (!p || length >= size) return FALSE;
    tool_memcpy(dst, p, length + 1);
    return TRUE;
}

/* The entry type ExNext reports for name in the volume root, 0 if absent. */
static LONG exnext_type(const char *name)
{
    BPTR lock = Lock(vol, SHARED_LOCK);
    struct FileInfoBlock *fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
    LONG type = 0;
    if (lock && fib && Examine(lock, fib)) {
        while (!type && ExNext(lock, fib))
            if (cstr_equal(fib->fib_FileName, name)) type = fib->fib_DirEntryType;
    }
    if (fib) FreeDosObject(DOS_FIB, fib);
    if (lock) UnLock(lock);
    return type;
}

/* Commit now: the emulator may stop before the delayed commit. */
static BOOL flush_volume(void)
{
    struct MsgPort *port = DeviceProc(vol);
    return port && DoPkt(port, ACTION_FLUSH, 0, 0, 0, 0, 0) == DOSTRUE;
}

/* dos.library follows soft links: a link inside a path and one at its end
 * make the handler report ERROR_IS_SOFT_LINK, ReadLink supplies the path
 * that replaces the link, and DOS retries. ExNext reports a link as
 * ST_SOFTLINK. */
static void test_soft_link_resolution(void)
{
    const char *T = "softresolve_52";
    char dir[96], file[96], dirlink[96], filelink[96], through[96];
    if (!volpath(dir, sizeof(dir), "sldir") || !volpath(file, sizeof(file), "sldir/data") ||
        !volpath(dirlink, sizeof(dirlink), "sldirlnk") ||
        !volpath(filelink, sizeof(filelink), "sllnk") ||
        !volpath(through, sizeof(through), "sldirlnk/data")) {
        fail(T, "path");
        return;
    }
    BPTR made = CreateDir(dir);
    if (!made) { fail(T, "mkdir"); return; }
    UnLock(made);

    /* A relative link to the directory, an absolute one to the file. */
    const char *step = "make";
    BOOL ok = write_seeded(file, 3000, 0x5252) &&
              MakeLink(dirlink, TEST_PTR("sldir"), LINK_SOFT) &&
              MakeLink(filelink, TEST_PTR(file), LINK_SOFT);
    if (ok) { step = "open through the directory link"; ok = verify_seeded(through, 3000, 0x5252); }
    if (ok) { step = "open the file link"; ok = verify_seeded(filelink, 3000, 0x5252); }
    if (ok) {
        step = "lock the file link";
        BPTR lock = Lock(filelink, SHARED_LOCK);
        struct FileInfoBlock *fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
        ok = lock && fib && Examine(lock, fib) && fib->fib_DirEntryType == ST_FILE &&
             cstr_equal(fib->fib_FileName, "data");
        if (fib) FreeDosObject(DOS_FIB, fib);
        if (lock) UnLock(lock);
    }
    if (ok) { step = "list the link"; ok = exnext_type("sldirlnk") == ST_SOFTLINK; }

    BOOL removed = DeleteFile(filelink);
    removed = DeleteFile(dirlink) && removed;
    removed = DeleteFile(file) && removed;
    removed = DeleteFile(dir) && removed;
    if (ok && !removed) { ok = FALSE; step = "cleanup"; }
    if (ok) pass(T); else fail(T, step);
}

/* A soft link made through dos.library survives a remount. softpersist_53
 * leaves a relative link to a file behind and softpersist_54 resolves and
 * removes it: in the full suite in the same boot, and run alone in a second
 * boot of the same image (emulator-test/softlink-remount.sh). */
static void test_soft_link_persist_make(void)
{
    const char *T = "softpersist_53";
    char dir[96], file[96], link[96];
    if (!volpath(dir, sizeof(dir), "slkeep") || !volpath(file, sizeof(file), "slkeep/data") ||
        !volpath(link, sizeof(link), "slkeeplnk")) {
        fail(T, "path");
        return;
    }
    BPTR made = CreateDir(dir);
    if (!made) { fail(T, "mkdir"); return; }
    UnLock(made);
    const char *step = "make";
    BOOL ok = write_seeded(file, 2000, 0x5353) &&
              MakeLink(link, TEST_PTR("slkeep/data"), LINK_SOFT);
    if (ok) { step = "open the link"; ok = verify_seeded(link, 2000, 0x5353); }
    if (ok) { step = "flush"; ok = flush_volume(); }
    if (ok) pass(T); else fail(T, step);
}

static void test_soft_link_persist_check(void)
{
    const char *T = "softpersist_54";
    char dir[96], file[96], link[96];
    if (!volpath(dir, sizeof(dir), "slkeep") || !volpath(file, sizeof(file), "slkeep/data") ||
        !volpath(link, sizeof(link), "slkeeplnk")) {
        fail(T, "path");
        return;
    }
    struct MsgPort *port = DeviceProc(vol);
    BPTR root = Lock(vol, SHARED_LOCK);
    const char *step = "read the link";
    BOOL ok = port && root;
    if (ok) {
        /* The relative target replaces the link after the volume prefix. */
        char buffer[96];
        LONG length = ReadLink(port, root, link, buffer, sizeof(buffer));
        ok = length == tool_strlen(file) &&
             tool_memcmp(buffer, file, tool_strlen(file) + 1) == 0;
    }
    if (root) UnLock(root);
    if (ok) { step = "open the link"; ok = verify_seeded(link, 2000, 0x5353); }
    if (ok) { step = "list the link"; ok = exnext_type("slkeeplnk") == ST_SOFTLINK; }
    BOOL removed = DeleteFile(link);
    removed = DeleteFile(file) && removed;
    removed = DeleteFile(dir) && removed;
    if (ok && !removed) { ok = FALSE; step = "cleanup"; }
    if (ok) pass(T); else fail(T, step);
}

/* ── Images written on Linux ───────────────────────────────── */

/* These tests run alone on an image that the Linux FUSE qualification wrote
 * (tests/fuse/test_fuse_mount.py); emulator-test/linux-exchange.sh boots it
 * and afterwards checks on the host what changed against the image as Linux
 * left it. */

/* Whether the file rel holds exactly the size bytes of expected. */
static BOOL file_equals(const char *rel, const void *expected, LONG size)
{
    const char *p = vpath(rel);
    BPTR fh = p ? Open(p, MODE_OLDFILE) : 0;
    if (!fh) return FALSE;
    BOOL ok = Read(fh, databuf, size + 1) == size && tool_memcmp(databuf, expected, size) == 0;
    if (!close_checked(fh)) ok = FALSE;
    return ok;
}

/* The number of entries ExNext lists in the directory rel, -1 on error. */
static LONG entry_count(const char *rel)
{
    const char *p = vpath(rel);
    BPTR lock = p ? Lock(p, SHARED_LOCK) : 0;
    struct FileInfoBlock *fib = (struct FileInfoBlock *)AllocDosObject(DOS_FIB, NULL);
    LONG count = -1;
    if (lock && fib && Examine(lock, fib)) {
        count = 0;
        while (ExNext(lock, fib)) count++;
        if (IoErr() != ERROR_NO_MORE_ENTRIES) count = -1;
    }
    if (fib) FreeDosObject(DOS_FIB, fib);
    if (lock) UnLock(lock);
    return count;
}

static BOOL name_absent(const char *rel)
{
    const char *p = vpath(rel);
    BPTR lock = p ? Lock(p, SHARED_LOCK) : 0;
    if (lock) { UnLock(lock); return FALSE; }
    return p && IoErr() == ERROR_OBJECT_NOT_FOUND;
}

/* rw/append holds 24 records from each of six concurrent writers,
 * interleaved but never merged. */
static BOOL append_records_intact(void)
{
    enum { WRITERS = 6, REPEAT = 24, RECORD = 10, SIZE = WRITERS * REPEAT * RECORD };
    const char *p = vpath("rw/append");
    BPTR fh = p ? Open(p, MODE_OLDFILE) : 0;
    if (!fh) return FALSE;
    BOOL ok = Read(fh, databuf, SIZE + 1) == SIZE;
    if (!close_checked(fh)) ok = FALSE;
    int counts[WRITERS] = {0};
    for (int at = 0; ok && at < SIZE; at += RECORD) {
        const UBYTE *r = databuf + at;
        ok = tool_memcmp(r, "worker-0", 8) == 0 && r[8] >= '0' && r[8] < '0' + WRITERS &&
             r[9] == '\n';
        if (ok) counts[r[8] - '0']++;
    }
    for (int w = 0; ok && w < WRITERS; w++) ok = counts[w] == REPEAT;
    return ok;
}

/* rw/durable-symlink holds the relative target "durable", which replaces the
 * link next to it. */
static BOOL linux_soft_link_resolves(void)
{
    char link[96], target[96], buffer[96];
    if (!volpath(link, sizeof(link), "rw/durable-symlink") ||
        !volpath(target, sizeof(target), "rw/durable"))
        return FALSE;
    struct MsgPort *port = DeviceProc(vol);
    BPTR root = Lock(vol, SHARED_LOCK);
    LONG length = port && root ? ReadLink(port, root, link, buffer, sizeof(buffer)) : -1;
    if (root) UnLock(root);
    return length == tool_strlen(target) && tool_memcmp(buffer, target, length + 1) == 0;
}

/* What the FUSE qualification left in the volume; NULL if all of it is
 * there, else the part that is not. */
static const char *linux_image_content(void)
{
    static const UBYTE durable[9] = { 'b', 'a', 's', 'e', 0, 0, 0, 0, 0 };
    char name[3 + 107 + 1], comment[79 + 1];
    tool_memcpy(name, "rw/", 3);
    for (int i = 0; i < 107; i++) name[3 + i] = 'n';
    name[110] = 0;
    for (int i = 0; i < 79; i++) comment[i] = 'c';
    comment[79] = 0;
    if (entry_count("") != 21 || entry_count("rw") != 17) return "listing";
    if (!file_equals("oracle.txt", "live contents", 13) ||
        !examine_comment(vpath("oracle.txt"), "fixture"))
        return "oracle.txt";
    if (!file_equals("rw/durable", durable, 9) || !file_equals("rw/durable-link", durable, 9) ||
        !examine_comment(vpath("rw/durable"), "M6 writable mount"))
        return "hard-linked file";
    if (!linux_soft_link_resolves()) return "soft link";
    if (!append_records_intact()) return "append records";
    if (!file_equals(name, "boundary", 8) || !examine_comment(vpath(name), comment))
        return "107-byte name";
    /* Linux stores case-name or CASE-NAME (see the FUSE case-only rename);
     * a third spelling finds either. */
    if (!file_equals("rw/Case-Name", "case", 4)) return "lookup under another case";
    if (!name_absent("rw/unlinked") || !name_absent("interrupted-orphan")) return "unlinked names";
    return NULL;
}

/* The changes that emulator-test/linux-exchange.py expects on the host. */
static const char *linux_image_changes(void)
{
    if (!write_seeded(vpath("rw/amiga-new"), 5000, 0x4C58)) return "write a new file";
    BPTR fh = Open(vpath("rw/positions"), MODE_OLDFILE);
    BOOL ok = fh && Seek(fh, 0, OFFSET_END) != -1 && Write(fh, (APTR)"ghi", 3) == 3;
    if (fh && !close_checked(fh)) ok = FALSE;
    if (!ok) return "extend a file";
    char from[96], to[96];
    if (!volpath(from, sizeof(from), "rw/open-target") ||
        !volpath(to, sizeof(to), "rw/amiga-renamed") || !Rename(from, to))
        return "rename";
    if (!DeleteFile(vpath("rw/removable-comment"))) return "delete";
    if (!SetComment(vpath("rw/mknod-file"), "amiga comment")) return "set a comment";
    BPTR dir = CreateDir(vpath("rw/amiga-dir"));
    if (!dir) return "create a directory";
    UnLock(dir);
    return flush_volume() ? NULL : "flush";
}

static void test_linux_image_read(void)
{
    const char *T = "linuxread_56";
    const char *step = linux_image_content();
    if (!step) step = linux_image_changes();
    if (step) fail(T, step); else pass(T);
}

/* In the interrupted image Linux left a file that it unlinked while it was
 * open. The writable mount reclaims it; the flush commits that. */
static void test_linux_image_reap(void)
{
    const char *T = "linuxreap_57";
    const char *step = linux_image_content();
    if (!step && !flush_volume()) step = "flush";
    if (step) fail(T, step); else pass(T);
}

/* The image after linuxread_56 changed it and another system wrote nothing
 * more: what one handler left must read the same through every other one. */
static const char *exchanged_image_content(void)
{
    if (entry_count("") != 21 || entry_count("rw") != 18) return "listing";
    if (!file_equals("oracle.txt", "live contents", 13)) return "oracle.txt";
    if (!verify_seeded(vpath("rw/amiga-new"), 5000, 0x4C58)) return "new file";
    if (!file_equals("rw/positions", "abcdefghi", 9)) return "extended file";
    if (!name_absent("rw/open-target") || !name_absent("rw/removable-comment")) return "old names";
    if (!examine_comment(vpath("rw/amiga-renamed"), "")) return "renamed file";
    if (!examine_comment(vpath("rw/mknod-file"), "amiga comment")) return "comment";
    if (entry_count("rw/amiga-dir") != 0) return "new directory";
    if (!linux_soft_link_resolves()) return "soft link";
    return append_records_intact() ? NULL : "append records";
}

static void test_exchanged_image(void)
{
    const char *T = "exchanged_58";
    const char *step = exchanged_image_content();
    if (step) fail(T, step); else pass(T);
}

/* ── Device faults and power cuts ──────────────────────────── */

/* emulator-test/aros-faults.py prepares the image with faultmake_70, injects
 * a fault into the disk of the next boot and names the test that states what
 * the guest must see. */
#define FAULT_FILE_SIZE 20000
#define FAULT_GOOD_SEED 0x7001
#define FAULT_BAD_SEED 0x7002

static BOOL fault_files_intact(void)
{
    return verify_seeded(vpath("fault-good"), FAULT_FILE_SIZE, FAULT_GOOD_SEED) &&
           verify_seeded(vpath("fault-bad"), FAULT_FILE_SIZE, FAULT_BAD_SEED);
}

static void test_fault_make(void)
{
    const char *T = "faultmake_70";
    BOOL ok = write_seeded(vpath("fault-good"), FAULT_FILE_SIZE, FAULT_GOOD_SEED) &&
              write_seeded(vpath("fault-bad"), FAULT_FILE_SIZE, FAULT_BAD_SEED) && flush_volume();
    /* Both superblocks shall describe a state that holds the files. */
    for (int i = 0; ok && i < 2; i++)
        ok = SetComment(vpath("fault-good"), i ? "" : "commit") && flush_volume();
    if (ok) pass(T); else fail(T, "prepare");
}

/* A fault that costs nothing: the files read back and the volume takes changes. */
static void test_fault_kept(void)
{
    const char *T = "faultkept_71";
    if (!fault_files_intact()) { fail(T, "files"); return; }
    BOOL ok = write_seeded(vpath("fault-new"), 9000, 0x7101) && flush_volume() &&
              verify_seeded(vpath("fault-new"), 9000, 0x7101) &&
              DeleteFile(vpath("fault-new")) && flush_volume();
    if (ok) pass(T); else fail(T, "change the volume");
}

/* One data block of fault-bad is unreadable: Read must report it and nothing
 * else on the volume may suffer. */
static void test_fault_read(void)
{
    const char *T = "faultread_72";
    BPTR fh = Open(vpath("fault-bad"), MODE_OLDFILE);
    if (!fh) { fail(T, "open"); return; }
    LONG got = Read(fh, databuf, FAULT_FILE_SIZE);
    LONG error = IoErr();
    Close(fh);
    if (got != -1 || error == 0) { fail(T, "the read error is not reported"); return; }
    if (!verify_seeded(vpath("fault-good"), FAULT_FILE_SIZE, FAULT_GOOD_SEED)) {
        fail(T, "another file");
        return;
    }
    BOOL ok = write_seeded(vpath("fault-new"), 9000, 0x7101) && flush_volume() &&
              verify_seeded(vpath("fault-new"), 9000, 0x7101);
    if (ok) pass(T); else fail(T, "change the volume");
}

/* The disk refuses writes or cache flushes: a flush must not report success,
 * neither the first one nor a later one. */
static void test_fault_commit(void)
{
    const char *T = "faultcommit_73";
    BPTR fh = Open(vpath("fault-new"), MODE_NEWFILE);
    if (fh) {
        fill(databuf, 9000, 0x7301);
        Write(fh, databuf, 9000);
        Close(fh);
    }
    for (int i = 0; i < 2; i++) {
        if (flush_volume()) { fail(T, "flush reports success"); return; }
        if (IoErr() == 0) { fail(T, "flush reports no error code"); return; }
    }
    pass(T);
}

/* The volume cannot be mounted safely, so nothing on it may be reachable. */
static void test_fault_unmounted(void)
{
    const char *T = "faultnomount_74";
    BPTR lock = Lock(vol, SHARED_LOCK);
    if (lock) { UnLock(lock); fail(T, "the volume is accessible"); return; }
    if (IoErr() == 0) { fail(T, "no error code"); return; }
    BPTR fh = Open(vpath("fault-new"), MODE_NEWFILE);
    if (fh) { Close(fh); fail(T, "a file can be created"); return; }
    pass(T);
}

#ifdef BFS_TRACE_SCENARIOS
/* ── Trace scenarios ───────────────────────────────────────── */
/* Scripted listings of the image that tools/bfs-trace-image.c makes, run
 * against the handler built with BFS_TRACE (make amiga-trace-handler). Each
 * scenario empties the trace, lists directories in a fixed order, changes the
 * volume in between and writes the trace to SYS:trace-NAME.bin. The classes
 * that follow from the plan's definitions are checked on the host against
 * emulator-test/trace-expectations.json by emulator-test/trace-scenarios.sh;
 * this guest checks only that every pass returned the entries it should, so
 * that a wrong expectation cannot hide behind a wrong listing. The volume is
 * flushed after every change, so that the delayed commit cannot move the
 * stamps of the trees between two passes. */

#define TRACE_EXALL_BYTES 4096
#define TRACE_SMALL_BYTES 200
#define TRACE_CHUNK_RECORDS 64

static ULONG trace_chunk[(BFS_TRACE_HEADER_BYTES + TRACE_CHUNK_RECORDS * BFS_TRACE_RECORD_BYTES) /
                         sizeof(ULONG)];
static ULONG trace_exall_buffer[TRACE_EXALL_BYTES / sizeof(ULONG)] EXALL_BUFFER;
/* The parsed match pattern: the control object keeps its address for the whole pass. */
static char trace_pattern_buffer[48];
static const char *trace_failure;

static void trace_note(const char *what)
{
    if (!trace_failure) trace_failure = what;
}

static BOOL trace_reset(void)
{
    struct MsgPort *port = DeviceProc(vol);
    trace_failure = NULL;
    return port && DoPkt(port, BFS_ACTION_TRACE_RESET, 0, 0, 0, 0, 0) == DOSTRUE;
}

/* Write everything the handler holds to SYS:trace-NAME.bin, answer by answer. The
 * file always holds at least one answer, which tells the host where the handler's
 * sequence stands. Release every lock on the volume before this. */
static BOOL trace_save(const char *name)
{
    char path[64] = "SYS:trace-";
    int length = tool_strlen(path);
    struct MsgPort *port = DeviceProc(vol);
    BOOL ok = port != NULL;
    if (tool_strlen(name) + 5 >= (int)sizeof(path) - length) return FALSE;
    tool_memcpy(path + length, name, tool_strlen(name));
    tool_memcpy(path + length + tool_strlen(name), ".bin", 5);
    BPTR file = ok ? Open(path, MODE_NEWFILE) : 0;
    if (!file) return FALSE;
    for (;;) {
        if (DoPkt(port, BFS_ACTION_TRACE_READ, TEST_PTR(trace_chunk), sizeof(trace_chunk), 0, 0, 0) !=
            DOSTRUE) {
            ok = FALSE;
            break;
        }
        const bfs_trace_header_t *header = (const bfs_trace_header_t *)trace_chunk;
        LONG bytes = (LONG)(BFS_TRACE_HEADER_BYTES + header->count * BFS_TRACE_RECORD_BYTES);
        if (Write(file, trace_chunk, bytes) != bytes) {
            ok = FALSE;
            break;
        }
        if (header->pending == 0) break;
    }
    if (!Close(file)) ok = FALSE;
    return ok;
}

static BPTR trace_lock(const char *rel)
{
    const char *path = vpath(rel);
    BPTR lock = path ? Lock(path, SHARED_LOCK) : 0;
    if (!lock) trace_note("lock");
    return lock;
}

/* One ExAll pass. buffer_bytes: how much of the buffer the calls may fill (a
 * small one makes several calls). pattern may be NULL. If calls_before_end is
 * not 0 the pass stops after that many calls; with end set it also says so with
 * ExAllEnd, as a client that is done with a listing does. */
static ULONG trace_exall(BPTR lock, ULONG buffer_bytes, const char *pattern, ULONG calls_before_end,
                         BOOL end, BOOL *complete)
{
    ULONG entries = 0, calls = 0;
    struct ExAllControl *control = AllocDosObject(DOS_EXALLCONTROL, NULL);
    BOOL more = TRUE;
    if (complete) *complete = FALSE;
    if (!control) {
        trace_note("allocation");
        return 0;
    }
    control->eac_LastKey = 0;
    if (pattern) {
        if (ParsePatternNoCase((STRPTR)pattern, (STRPTR)trace_pattern_buffer,
                               sizeof(trace_pattern_buffer)) < 0) {
            trace_note("pattern");
            FreeDosObject(DOS_EXALLCONTROL, control);
            return 0;
        }
        control->eac_MatchString = (STRPTR)trace_pattern_buffer;
    }
    while (more) {
        more = ExAll(lock, (struct ExAllData *)trace_exall_buffer, (LONG)buffer_bytes, ED_COMMENT,
                     control);
        calls++;
        if (!more && IoErr() != ERROR_NO_MORE_ENTRIES) {
            trace_note("ExAll error");
            break;
        }
        entries += control->eac_Entries;
        if (!more) {
            if (complete) *complete = TRUE;
            break;
        }
        if (calls_before_end && calls >= calls_before_end) break;
    }
    if (more && end)
        ExAllEnd(lock, (struct ExAllData *)trace_exall_buffer, (LONG)buffer_bytes, ED_COMMENT, control);
    FreeDosObject(DOS_EXALLCONTROL, control);
    return entries;
}

/* A pass of its own with the control object kept, so that a scenario can continue it. */
typedef struct {
    struct ExAllControl *control;
    ULONG entries;
    BOOL done;
} trace_open_pass_t;

static BOOL trace_open_pass_call(BPTR lock, trace_open_pass_t *pass, ULONG buffer_bytes)
{
    if (!pass->control) {
        pass->control = AllocDosObject(DOS_EXALLCONTROL, NULL);
        if (!pass->control) {
            trace_note("allocation");
            return FALSE;
        }
        pass->control->eac_LastKey = 0;
    }
    BOOL more = ExAll(lock, (struct ExAllData *)trace_exall_buffer, (LONG)buffer_bytes, ED_COMMENT,
                      pass->control);
    if (!more && IoErr() != ERROR_NO_MORE_ENTRIES) {
        trace_note("ExAll error");
        return FALSE;
    }
    pass->entries += pass->control->eac_Entries;
    pass->done = !more;
    return TRUE;
}

static void trace_open_pass_free(trace_open_pass_t *pass)
{
    if (pass->control) FreeDosObject(DOS_EXALLCONTROL, pass->control);
    pass->control = NULL;
}

static ULONG trace_exnext(BPTR lock)
{
    struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);
    ULONG entries = 0;
    if (!fib) {
        trace_note("allocation");
        return 0;
    }
    if (!Examine(lock, fib)) {
        trace_note("Examine");
    } else {
        while (ExNext(lock, fib)) entries++;
        if (IoErr() != ERROR_NO_MORE_ENTRIES) trace_note("ExNext error");
    }
    FreeDosObject(DOS_FIB, fib);
    return entries;
}

static void trace_expect(ULONG got, ULONG want, const char *pass)
{
    if (got != want) trace_note(pass);
}

/* A file opened for reading and closed: the counter of the bound rises, the trees do not. */
static void trace_read_one(const char *rel)
{
    char byte;
    BPTR file = Open(vpath(rel), MODE_OLDFILE);
    if (!file || Read(file, &byte, 1) != 1 || !Close(file)) trace_note("read a file");
}

static void trace_make_file(const char *rel, ULONG size)
{
    if (!write_seeded(vpath(rel), size, 0x7ACE) || !flush_volume()) trace_note("make a file");
}

static void trace_finish(const char *name)
{
    if (!trace_save(name)) trace_note("save the trace");
    if (trace_failure) fail(name, trace_failure);
    else pass(name);
}

#define TRACE_BEGIN(name) \
    const char *T = name; \
    if (!trace_reset()) { fail(T, "this is not the handler built with BFS_TRACE"); return; }

/* Thirteen passes: the scripted run of the hit-rate counter (the hand-written
 * expectations of hitrate-check.c). Two locks, a change, an abandoned pass, ExNext,
 * a read, another directory and a pattern. */
static void test_trace_thirteen(void)
{
    TRACE_BEGIN("trace13_60")
    BOOL complete;
    BPTR l1 = trace_lock("hrt"), l2, l3, l4;
    trace_expect(trace_exall(l1, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 12, "P1");
    trace_expect(trace_exall(l1, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 12, "P2");
    if (l1) UnLock(l1);
    l2 = trace_lock("hrt");
    trace_expect(trace_exall(l2, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 12, "P3");
    trace_make_file("hrt/extra", 10);
    trace_expect(trace_exall(l2, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 13, "P4");
    trace_expect(trace_exall(l2, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 13, "P5");
    ULONG some = trace_exall(l2, TRACE_SMALL_BYTES, NULL, 1, TRUE, &complete);
    if (some == 0 || some >= 13 || complete) trace_note("P6 should return some entries and not finish");
    trace_expect(trace_exall(l2, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 13, "P7");
    trace_expect(trace_exnext(l2), 13, "E1");
    trace_expect(trace_exnext(l2), 13, "E2");
    l3 = trace_lock("hrt");
    trace_expect(trace_exnext(l3), 13, "E3");
    trace_read_one("hrt/f01");
    trace_expect(trace_exall(l2, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 13, "P8");
    l4 = trace_lock("hrt2");
    trace_expect(trace_exall(l4, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 5, "P9");
    trace_expect(trace_exall(l2, TRACE_EXALL_BYTES, "f0#?", 0, FALSE, NULL), 9, "P10");
    if (l4) UnLock(l4);
    if (l3) UnLock(l3);
    if (l2) UnLock(l2);
    trace_finish(T);
}

/* Fourteen levels of directories: a lock on each, listed three times (new, other lock,
 * same lock), then ExNext on the first locks, then the parents back to the root. */
static BOOL trace_level_path(char *path, int size, int level)
{
    int n = 0, i;
    static const char root[] = "deep";
    for (i = 0; root[i]; i++) path[n++] = root[i];
    for (i = 1; i <= level; i++) {
        if (n + 4 >= size) return FALSE;
        path[n++] = '/';
        path[n++] = 'l';
        path[n++] = (char)('0' + i / 10);
        path[n++] = (char)('0' + i % 10);
    }
    path[n] = 0;
    return TRUE;
}

static void test_trace_deep(void)
{
    TRACE_BEGIN("tracedeep_61")
    BPTR first[15], second[15];
    char rel[96];
    int level;
    for (level = 1; level <= 14; level++) {
        if (!trace_level_path(rel, sizeof(rel), level)) trace_note("path");
        first[level] = trace_lock(rel);
    }
    for (level = 1; level <= 14; level++)
        trace_expect(trace_exall(first[level], TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL),
                     level < 14 ? 3 : 2, "first descent");
    for (level = 1; level <= 14; level++) {
        trace_level_path(rel, sizeof(rel), level);
        second[level] = trace_lock(rel);
    }
    for (level = 1; level <= 14; level++)
        trace_expect(trace_exall(second[level], TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL),
                     level < 14 ? 3 : 2, "second descent");
    for (level = 1; level <= 14; level++)
        trace_expect(trace_exall(second[level], TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL),
                     level < 14 ? 3 : 2, "third descent");
    for (level = 1; level <= 14; level++)
        trace_expect(trace_exnext(first[level]), level < 14 ? 3 : 2, "ExNext descent");
    for (level = 1; level <= 14; level++)
        trace_expect(trace_exnext(first[level]), level < 14 ? 3 : 2, "second ExNext descent");
    /* The parents back to the root, as a file browser goes up. */
    BPTR here = DupLock(first[14]);
    for (level = 14; level >= 1 && here; level--) {
        BPTR up = ParentDir(here);
        UnLock(here);
        here = up;
    }
    if (here) UnLock(here);
    for (level = 14; level >= 1; level--) {
        if (first[level]) UnLock(first[level]);
        if (second[level]) UnLock(second[level]);
    }
    trace_finish(T);
}

/* One folder of 600 entries: a listing that takes many calls, then ExNext's 600 calls. */
static void test_trace_flat(void)
{
    TRACE_BEGIN("traceflat_62")
    BPTR l1 = trace_lock("flat"), l2;
    trace_expect(trace_exall(l1, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 600, "ExAll 1");
    trace_expect(trace_exall(l1, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 600, "ExAll 2");
    trace_expect(trace_exnext(l1), 600, "ExNext 1");
    trace_expect(trace_exnext(l1), 600, "ExNext 2");
    l2 = trace_lock("flat");
    trace_expect(trace_exall(l2, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 600, "ExAll 3");
    if (l2) UnLock(l2);
    if (l1) UnLock(l1);
    trace_finish(T);
}

/* A folder that changes between the passes: a copy, a rename, a delete, a change in
 * another folder, and a change in the middle of a pass. */
static void test_trace_modify(void)
{
    TRACE_BEGIN("tracemod_63")
    char a[96], b[96];
    BPTR l = trace_lock("work");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 9, "P1");
    /* A copy of w01. */
    {
        BPTR in = Open(vpath("work/w01"), MODE_OLDFILE), out;
        LONG got = in ? Read(in, databuf, 64) : -1;
        if (in) Close(in);
        out = got > 0 ? Open(vpath("work/copy1"), MODE_NEWFILE) : 0;
        if (!out || Write(out, databuf, got) != got || !Close(out) || !flush_volume())
            trace_note("copy");
    }
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 10, "P2");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 10, "P3");
    if (!volpath(a, sizeof(a), "work/copy1") || !volpath(b, sizeof(b), "work/copy2") ||
        !Rename(a, b) || !flush_volume())
        trace_note("rename");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 10, "P4");
    if (!DeleteFile(vpath("work/copy2")) || !flush_volume()) trace_note("delete");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 9, "P5");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 9, "P6");
    trace_make_file("aside/other1", 10); /* another folder; the stamps cover the whole volume */
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 9, "P7");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 9, "P8");
    /* P9: the volume changes between two calls of one pass. */
    {
        trace_open_pass_t pass = {NULL, 0, FALSE};
        if (trace_open_pass_call(l, &pass, TRACE_SMALL_BYTES) && !pass.done) {
            trace_make_file("aside/other2", 10);
            while (!pass.done && trace_open_pass_call(l, &pass, TRACE_SMALL_BYTES)) {
            }
        }
        trace_expect(pass.entries, 9, "P9");
        trace_open_pass_free(&pass);
    }
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 9, "P10");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 9, "P11");
    if (l) UnLock(l);
    trace_finish(T);
}

/* Reading files raises the counter of the bound but not the stamps of the trees. */
static void test_trace_read(void)
{
    TRACE_BEGIN("traceread_64")
    BPTR l = trace_lock("hrt2");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 5, "P1");
    trace_read_one("hrt2/f01");
    trace_read_one("hrt2/f02");
    trace_read_one("hrt2/f01");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 5, "P2");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 5, "P3");
    trace_read_one("hrt2/f03");
    trace_expect(trace_exnext(l), 5, "E1");
    trace_expect(trace_exnext(l), 5, "E2");
    if (l) UnLock(l);
    trace_finish(T);
}

/* Passes with a match string. */
static void test_trace_pattern(void)
{
    TRACE_BEGIN("tracepat_65")
    BPTR l = trace_lock("mixed");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, "#?.txt", 0, FALSE, NULL), 4, "P1");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 10, "P2");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, "#?.iff", 0, FALSE, NULL), 3, "P3");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, "(a|c)#?", 0, FALSE, NULL), 7, "P4");
    if (l) UnLock(l);
    trace_finish(T);
}

/* A pass abandoned in each of the ways: ExAllEnd, a restart, UnLock of an ExAll pass,
 * UnLock of an ExNext pass. */
static void test_trace_abort(void)
{
    TRACE_BEGIN("traceabort_66")
    BOOL complete;
    BPTR l = trace_lock("hrt2"), l2, l3;
    ULONG some = trace_exall(l, TRACE_SMALL_BYTES, NULL, 1, TRUE, &complete);
    if (some == 0 || some >= 5 || complete) trace_note("P1 should return some entries and not finish");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 5, "P2");
    /* A restart: a new pass on the lock while the old one is open. */
    some = trace_exall(l, TRACE_SMALL_BYTES, NULL, 1, FALSE, &complete);
    if (some == 0 || some >= 5 || complete) trace_note("P3 should return some entries and not finish");
    trace_expect(trace_exall(l, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 5, "P4");
    /* UnLock in the middle of a pass. */
    some = trace_exall(l, TRACE_SMALL_BYTES, NULL, 1, FALSE, &complete);
    if (some == 0 || some >= 5 || complete) trace_note("P5 should return some entries and not finish");
    UnLock(l);
    l2 = trace_lock("hrt2");
    trace_expect(trace_exall(l2, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 5, "P6");
    /* ExNext abandoned by UnLock. */
    {
        struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);
        if (!fib || !Examine(l2, fib) || !ExNext(l2, fib) || !ExNext(l2, fib)) trace_note("ExNext");
        if (fib) FreeDosObject(DOS_FIB, fib);
    }
    UnLock(l2);
    l3 = trace_lock("hrt2");
    trace_expect(trace_exnext(l3), 5, "E1");
    if (l3) UnLock(l3);
    trace_finish(T);
}

/* ExAll and ExNext over one directory at the same time, through two locks. */
static void test_trace_mixed(void)
{
    TRACE_BEGIN("tracemix_67")
    BPTR la = trace_lock("hrt2"), lb = trace_lock("hrt2");
    trace_open_pass_t pass = {NULL, 0, FALSE};
    if (trace_open_pass_call(la, &pass, TRACE_SMALL_BYTES) && pass.done) trace_note("A1 ended early");
    trace_expect(trace_exnext(lb), 5, "E1");
    while (!pass.done && trace_open_pass_call(la, &pass, TRACE_SMALL_BYTES)) {
    }
    trace_expect(pass.entries, 5, "A1");
    trace_open_pass_free(&pass);
    trace_expect(trace_exall(la, TRACE_EXALL_BYTES, NULL, 0, FALSE, NULL), 5, "A2");
    trace_expect(trace_exnext(lb), 5, "E2");
    if (lb) UnLock(lb);
    if (la) UnLock(la);
    trace_finish(T);
}
#endif

/* ── Test table ────────────────────────────────────────────── */

typedef void (*test_fn)(void);
/* A BFS_IMAGE_TEST needs a prepared image and runs only when a filter term
 * names it exactly. */
static const struct { const char *name; test_fn fn; BOOL image_only; } all_tests[] = {
#define BFS_TEST(name, fn) {#name, fn, FALSE},
#define BFS_IMAGE_TEST(name, fn) {#name, fn, TRUE},
/* A trace scenario needs the handler built with BFS_TRACE and an image made by
 * tools/bfs-trace-image.c. It exists only in the guest built with
 * BFS_TRACE_SCENARIOS and runs only when a filter term names it exactly. */
#ifdef BFS_TRACE_SCENARIOS
#define BFS_TRACE_TEST(name, fn) {#name, fn, TRUE},
#else
#define BFS_TRACE_TEST(name, fn)
#endif
#include "bfs-test-cases.def"
#undef BFS_TEST
#undef BFS_IMAGE_TEST
#undef BFS_TRACE_TEST
    {NULL, NULL, FALSE}
};

static int filter_valid(const char *filter)
{
    int expect_term = 1;
    if (!filter || !filter[0]) return 1;
    for (; *filter; filter++) {
        if (*filter == '+') {
            if (expect_term) return 0;
            expect_term = 1;
        } else if ((*filter >= 'A' && *filter <= 'Z') ||
                   (*filter >= 'a' && *filter <= 'z') ||
                   (*filter >= '0' && *filter <= '9') ||
                   *filter == '_' || *filter == '-') {
            expect_term = 0;
        } else {
            return 0;
        }
    }
    return !expect_term;
}

static int filter_matches(const char *str, const char *filter)
{
    const char *start = filter;
    if (!filter || !filter[0]) return 1;
    while (1) {
        const char *end = start;
        while (*end && *end != '+') end++;
        const char *s;
        for (s = str; *s; s++) {
            const char *a = s, *b = start;
            while (b < end && *a == *b) { a++; b++; }
            if (b == end) return 1;
        }
        if (!*end) return 0;
        start = end + 1;
    }
}

/* Whether a term of filter is exactly str. */
static int filter_names(const char *str, const char *filter)
{
    const char *start = filter;
    if (!filter) return 0;
    while (*start) {
        const char *end = start;
        while (*end && *end != '+') end++;
        const char *a = str, *b = start;
        while (b < end && *a == *b) { a++; b++; }
        if (b == end && !*a) return 1;
        start = *end ? end + 1 : end;
    }
    return 0;
}

static int test_selected(int index, const char *filter)
{
#ifdef BFS_TRACE_SCENARIOS
    /* The term "traces" selects every trace scenario; their names start with "trace". */
    if (tool_memcmp(all_tests[index].name, "trace", 5) == 0 && filter_names("traces", filter)) return 1;
#endif
    if (all_tests[index].image_only) return filter_names(all_tests[index].name, filter);
    return filter_matches(all_tests[index].name, filter);
}

static BOOL log_completion(BOOL publish)
{
    char pending[512], complete[512];
    int len = tool_strlen(logpath);
    tool_memcpy(pending, logpath, len);
    tool_memcpy(complete, logpath, len);
    tool_memcpy(pending + len, ".done.tmp", 10);
    tool_memcpy(complete + len, ".done", 6);
    if (!publish) {
        if (!DeleteFile(pending) && IoErr() != ERROR_OBJECT_NOT_FOUND) return FALSE;
        if (!DeleteFile(complete) && IoErr() != ERROR_OBJECT_NOT_FOUND) return FALSE;
        return TRUE;
    }
    /* Publish only after both the result log and completion record close. */
    static const char record[] = "BFS-TEST-COMPLETE\t1\n";
    BPTR fh = Open(pending, MODE_NEWFILE);
    if (!fh) return FALSE;
    BOOL ok = Write(fh, (APTR)record, sizeof(record) - 1) == sizeof(record) - 1;
    if (!Close(fh)) ok = FALSE;
    return ok && Rename(pending, complete);
}

int main(void)
{
    struct Process *me = (struct Process *)FindTask(NULL);
    APTR oldwin = me->pr_WindowPtr;
    me->pr_WindowPtr = (APTR)-1;

    struct RDArgs *rdargs;
    test_word_t args[6] = {0, 0, 0, 0, 0, 0};
#ifdef BFS_AROS
    rdargs = ReadArgs("VOLUME/A,LOG/K,FILTER,QUICK/S,LONGNAMES/S,SERIAL/S", args, NULL);
#else
    rdargs = ReadArgs("VOLUME/A,LOG/K,FILTER,QUICK/S,LONGNAMES/S", args, NULL);
#endif
    if (!rdargs) {
        put("Usage: bfs-test VOLUME [LOG=path] [filter] [QUICK] [LONGNAMES]\n");
        put("  bfs-test DH1:                   (run all)\n");
        put("  bfs-test DH1: large             (run matching)\n");
        put("  bfs-test DH1: a+b               (run matching filters)\n");
        put("  bfs-test DH1: LOG=SYS:test.log  (CI mode)\n");
        put("  bfs-test DH1: LOG=SYS:x large   (both)\n");
        put("  bfs-test DH1: LONGNAMES         (DH1: mounted with LONGNAMES)\n");
#ifdef BFS_AROS
        put("  bfs-test DH1: SERIAL            (log to the debug console)\n");
#endif
        me->pr_WindowPtr = oldwin;
        return 5;
    }

    quick_mode = args[3] != 0;
    long_names_mode = args[4] != 0;
    serial_log = args[5] != 0;

    /* Validate and copy all ReadArgs-backed strings before FreeArgs. */
    const char *volume_arg = (const char *)args[0];
    int volume_len = tool_strlen(volume_arg);
    if (volume_len < 2 || volume_len >= (int)sizeof(vol) ||
        volume_arg[volume_len - 1] != ':') {
        put("Invalid VOLUME (expected e.g. DH1:, max 63 characters)\n");
        FreeArgs(rdargs);
        me->pr_WindowPtr = oldwin;
        return 5;
    }

    { const char *s = volume_arg; char *d = vol; while (*s) *d++ = *s++; *d = 0; }

    /* Open log file if specified. A requested but unavailable log is a CI
     * setup failure, not an invitation to continue without machine output. */
    logfh = 0;
    if (args[1]) {
        const char *requested_log = (const char *)args[1];
        int loglen = tool_strlen(requested_log);
        if (!loglen || loglen >= (int)sizeof(logpath)) {
            put("LOG path is too long or empty\n");
            FreeArgs(rdargs);
            me->pr_WindowPtr = oldwin;
            return 10;
        }
        tool_memcpy(logpath, requested_log, loglen + 1);
        if (!log_completion(FALSE)) {
            put("Cannot clear previous completion record\n");
            FreeArgs(rdargs);
            me->pr_WindowPtr = oldwin;
            return 10;
        }
        logfh = Open(logpath, MODE_NEWFILE);
        if (!logfh) {
            put("Cannot open requested LOG file\n");
            FreeArgs(rdargs);
            me->pr_WindowPtr = oldwin;
            return 10;
        }
    }

    /* Copy filter before FreeArgs invalidates the buffer */
    static char filterbuf[64];
    const char *filter = NULL;
    if (args[2]) {
        const char *s = (const char *)args[2]; char *d = filterbuf;
        if (tool_strlen(s) >= (int)sizeof(filterbuf)) {
            put("FILTER is too long (max 63 characters)\n");
            if (logfh) Close(logfh);
            FreeArgs(rdargs);
            me->pr_WindowPtr = oldwin;
            return 5;
        }
        if (!filter_valid(s)) {
            put("FILTER contains unsupported characters or empty terms\n");
            if (logfh) Close(logfh);
            FreeArgs(rdargs);
            me->pr_WindowPtr = oldwin;
            return 5;
        }
        while (*s && d < filterbuf + 63) *d++ = *s++;
        *d = 0;
        filter = filterbuf;
    }

    FreeArgs(rdargs);

#ifdef BFS_AROS
    DOS64Base = OpenLibrary("dos64.library", 0);
#endif
    databuf = AllocMem(BUF_SIZE, MEMF_PUBLIC);
    if (!databuf) {
        put("Out of memory\n");
        if (logfh) Close(logfh);
        me->pr_WindowPtr = oldwin;
        return 20;
    }

    put("=== BFS INTEGRITY TEST ===\n");
    put("Volume: "); put(vol); put("\n\n");
    logput("# BFS Test Log\n");
    logput(quick_mode ? "# PROFILE\tquick\n" : "# PROFILE\tfull\n");
    logput("# STATUS\tNAME\t[DETAIL]\n");

    int i;
    for (i = 0; all_tests[i].name; i++) {
        if (!test_selected(i, filter)) continue;
        int previous_run = tests_run, previous_fail = tests_fail;
        io_failed = FALSE;
        put(" RUN  "); put(all_tests[i].name); put("\n");
        logput("# RUN\t"); logput(all_tests[i].name); logput("\n");
        all_tests[i].fn();
        if (tests_run != previous_run + 1)
            fail(all_tests[i].name, "test did not report exactly one result");
        else if (io_failed && tests_fail == previous_fail)
            fail(all_tests[i].name, "late I/O failure after result");
    }

    put("\n=== RESULTS: ");
    putnum(tests_pass); put("/"); putnum(tests_run); put(" passed");
    if (tests_fail) { put(", "); putnum(tests_fail); put(" FAILED"); }
    put(" ===\n");

    /* Write summary to log */
    logput("# SUMMARY\t"); lognum(tests_pass); logput("\t");
    lognum(tests_run); logput("\t"); lognum(tests_fail); logput("\n");

    if (logfh) {
        if (!Close(logfh)) log_failed = TRUE;
        logfh = 0;
        if (!log_failed && !log_completion(TRUE)) log_failed = TRUE;
    }
#ifdef BFS_AROS
    /* The QEMU runner treats this line as the completion record. */
    if (serial_log && !log_failed) {
        serial_emit("BFS-DONE\t", "BFS-TEST-COMPLETE\t1");
    }
    if (DOS64Base) CloseLibrary(DOS64Base);
#endif
    me->pr_WindowPtr = oldwin;
    FreeMem(databuf, BUF_SIZE);
    return tests_fail || log_failed || !tests_run ? 5 : 0;
}
