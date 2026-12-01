/* SPDX-License-Identifier: MPL-2.0 */
/* Event trace of a debug build of the handler (BFS_TRACE).
 *
 * The handler writes one fixed-size record for each event that a listing
 * cache would have to know about: ExAll and ExNext calls, the creation and
 * release of locks, every packet that can change the volume, a remount, and
 * an ExAll pass that ends early. A record holds a sequence number and no
 * clock, lock numbers and directory inode numbers and no names or addresses,
 * and the stamps of the directory and inode trees. The host classifies the
 * trace afterwards (tools/exall_trace.py), so one trace answers every
 * question about the plan's hit-rate measurement and no decision is made in
 * the handler. See docs/plans/bfs-exall-result-cache-v1.md, section
 * "Hit-rate measurement", and docs/exall-trace.md.
 *
 * The records are kept in a ring. A reader that falls behind loses the oldest
 * records; the sequence numbers show the gap, which makes the trace invalid.
 * A trace is never silently wrong.
 *
 * This header is shared by the handler, the guest tests and the host test of
 * the ring. All fields are 32-bit words in the byte order of the machine that
 * wrote them (big-endian on the Amiga); the host reads them big-endian. */
#ifndef BFS_AMIGA_TRACE_H
#define BFS_AMIGA_TRACE_H

#include <stdint.h>

/* Read-only packets: neither traced nor counted as volume changes. */
#define BFS_ACTION_TRACE_READ  3030 /* arg1: buffer, arg2: its size in bytes */
#define BFS_ACTION_TRACE_RESET 3031 /* empties the ring, restarts the sequence at 0 */

#define BFS_TRACE_MAGIC        0x54524345u /* "TRCE" */
#define BFS_TRACE_VERSION      1u
#define BFS_TRACE_CAPACITY     4096u       /* records in the ring */

enum {
    BFS_TRACE_EV_EXALL = 1,     /* one ExAll call */
    BFS_TRACE_EV_EXNEXT = 2,    /* one ExNext call */
    BFS_TRACE_EV_EXALL_END = 3, /* ExAllEnd: the pass of the lock is abandoned */
    BFS_TRACE_EV_LOCK_NEW = 4,
    BFS_TRACE_EV_LOCK_FREE = 5,
    BFS_TRACE_EV_VOLUME = 6,    /* packets that can change the volume, merged when equal */
    BFS_TRACE_EV_REMOUNT = 7    /* the volume was mounted again; no lock existed */
};

/* flags of a call record */
#define BFS_TRACE_CALL_START   0x0001u /* eac_LastKey or fib_DiskKey was 0 */
#define BFS_TRACE_CALL_DONE    0x0002u /* the call reported that no entries remain */
#define BFS_TRACE_CALL_PATTERN 0x0004u /* ExAll with a match string */
/* flags of a lock record */
#define BFS_TRACE_LOCK_DIR       0x0001u
#define BFS_TRACE_LOCK_EXCLUSIVE 0x0002u

/* The volume state that the listing read-ahead compares, as the candidate
 * cache would: root and generation of the directory tree, the recovery
 * generation, root and generation of the inode tree, the pending-inode
 * version (ExNextBatchCurrent, ExNextInode in handler.c). */
#define BFS_TRACE_STAMP_WORDS 7u

typedef struct {
    uint32_t seq;
    uint16_t event;
    uint16_t flags;
    int32_t packet;   /* dp_Type of the packet that caused the event */
    uint32_t lock;    /* lock number, never an address; 0: none */
    uint32_t lock2;   /* LOCK_NEW: the lock the packet named (0: none or the root) */
    uint32_t dir;     /* inode number of the directory, or of the object locked */
    uint32_t entries; /* calls: entries returned */
    int32_t error;    /* calls: dp_Res2 of the reply */
    uint32_t changes; /* volume-change packet counter, after the event */
    uint32_t repeat;  /* VOLUME: how many equal packets this record stands for */
    uint32_t pre[BFS_TRACE_STAMP_WORDS];  /* stamps before the call; 0 for other events */
    uint32_t post[BFS_TRACE_STAMP_WORDS]; /* stamps after the call or packet */
} bfs_trace_record_t;

#define BFS_TRACE_RECORD_BYTES 96u
_Static_assert(sizeof(bfs_trace_record_t) == BFS_TRACE_RECORD_BYTES,
               "the record layout is part of the trace format");

/* Answer of BFS_ACTION_TRACE_READ: this header, then count records. */
typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t record_bytes;
    uint32_t count;       /* records following the header */
    uint32_t first_seq;   /* sequence number of the first of them */
    uint32_t next_seq;    /* sequence number the next event will get */
    uint32_t lost;        /* records overwritten before they were read, since the reset */
    uint32_t pending;     /* records that did not fit this buffer */
} bfs_trace_header_t;

#define BFS_TRACE_HEADER_BYTES 32u
_Static_assert(sizeof(bfs_trace_header_t) == BFS_TRACE_HEADER_BYTES,
               "the header layout is part of the trace format");

/* The ring. storage is supplied by the caller (the handler allocates it). */
typedef struct {
    /* Every member is read and written by the ring functions in trace.c; the header alone
     * shows no access. */
    // cppcheck-suppress unusedStructMember
    bfs_trace_record_t *storage;
    // cppcheck-suppress unusedStructMember
    uint32_t capacity;
    // cppcheck-suppress unusedStructMember
    uint32_t next_seq;  /* sequence number of the next record */
    // cppcheck-suppress unusedStructMember
    uint32_t read_seq;  /* sequence number of the next record to hand out */
    // cppcheck-suppress unusedStructMember
    uint32_t lost;
} bfs_trace_ring_t;

void bfs_trace_ring_init(bfs_trace_ring_t *ring, bfs_trace_record_t *storage, uint32_t capacity);
/* Empty the ring and restart the sequence at 0. */
void bfs_trace_ring_reset(bfs_trace_ring_t *ring);
/* A zeroed record with its sequence number, written to the ring. The pointer
 * is valid until the next call. */
bfs_trace_record_t *bfs_trace_ring_append(bfs_trace_ring_t *ring);
/* The latest record if the reader has not taken it yet, else NULL. */
bfs_trace_record_t *bfs_trace_ring_latest_unread(bfs_trace_ring_t *ring);
/* Copy the header and as many unread records as fit into buffer. Returns the
 * bytes written (at least the header), or 0 if the buffer cannot hold the
 * header. */
uint32_t bfs_trace_ring_drain(bfs_trace_ring_t *ring, void *buffer, uint32_t bytes);

#endif
