/* SPDX-License-Identifier: MPL-2.0 */
/* The ring of the event trace (src/amiga/trace.c): sequence numbers, wrap-around,
 * loss detection and draining. The ring is plain C, so it runs on the host. */

#include <stddef.h>
#include "test_harness.h"
#include "../src/amiga/trace.c"

#define CAP 8u

static bfs_trace_record_t storage[CAP];

static bfs_trace_ring_t fresh(void)
{
    bfs_trace_ring_t ring;
    bfs_trace_ring_init(&ring, storage, CAP);
    return ring;
}

static void append_n(bfs_trace_ring_t *ring, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) bfs_trace_ring_append(ring)->event = BFS_TRACE_EV_VOLUME;
}

#define DRAIN_ROOM 16u /* records that the buffer of drain() holds; callers ask for at most so many */

/* Drain into a buffer of DRAIN_ROOM records and copy header and records out. The callers' record
 * arrays hold at least room records, and the count that is copied never exceeds room. */
static uint32_t drain(bfs_trace_ring_t *ring, bfs_trace_header_t *header, bfs_trace_record_t *records,
                      uint32_t room)
{
    char buffer[sizeof(bfs_trace_header_t) + DRAIN_ROOM * sizeof(bfs_trace_record_t)];
    uint32_t used, count;
    if (room > DRAIN_ROOM) room = DRAIN_ROOM;
    used = bfs_trace_ring_drain(ring, buffer, (uint32_t)sizeof(bfs_trace_header_t) +
                                              room * (uint32_t)sizeof(bfs_trace_record_t));
    memcpy(header, buffer, sizeof(*header)); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
    count = header->count < room ? header->count : room;
    memcpy(records, buffer + sizeof(*header), count * sizeof(bfs_trace_record_t)); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
    return used;
}

static void test_layout(void)
{
    TEST_ASSERT_EQ(sizeof(bfs_trace_record_t), 96);
    TEST_ASSERT_EQ(sizeof(bfs_trace_header_t), 32);
    TEST_ASSERT_EQ(offsetof(bfs_trace_record_t, pre), 40);
}

static void test_sequence_without_wrap(void)
{
    bfs_trace_ring_t ring = fresh();
    bfs_trace_header_t header;
    bfs_trace_record_t records[16];
    append_n(&ring, 5);
    TEST_ASSERT_EQ(drain(&ring, &header, records, 16),
                   sizeof(header) + 5 * sizeof(bfs_trace_record_t));
    TEST_ASSERT_EQ(header.magic, BFS_TRACE_MAGIC);
    TEST_ASSERT_EQ(header.count, 5);
    TEST_ASSERT_EQ(header.first_seq, 0);
    TEST_ASSERT_EQ(header.next_seq, 5);
    TEST_ASSERT_EQ(header.lost, 0);
    TEST_ASSERT_EQ(header.pending, 0);
    for (uint32_t i = 0; i < 5; i++) TEST_ASSERT_EQ(records[i].seq, i);
    /* Nothing new: an empty answer that still tells where the sequence is. */
    drain(&ring, &header, records, 16);
    TEST_ASSERT_EQ(header.count, 0);
    TEST_ASSERT_EQ(header.first_seq, 5);
    TEST_ASSERT_EQ(header.next_seq, 5);
}

static void test_small_buffer_leaves_pending(void)
{
    bfs_trace_ring_t ring = fresh();
    bfs_trace_header_t header;
    bfs_trace_record_t records[16];
    append_n(&ring, 6);
    drain(&ring, &header, records, 4);
    TEST_ASSERT_EQ(header.count, 4);
    TEST_ASSERT_EQ(header.pending, 2);
    drain(&ring, &header, records, 4);
    TEST_ASSERT_EQ(header.count, 2);
    TEST_ASSERT_EQ(header.first_seq, 4);
    TEST_ASSERT_EQ(header.pending, 0);
    TEST_ASSERT_EQ(records[1].seq, 5);
    /* A buffer too small for the header answers nothing. */
    char tiny[8];
    TEST_ASSERT_EQ(bfs_trace_ring_drain(&ring, tiny, sizeof(tiny)), 0);
}

static void test_wrap_with_regular_drains_loses_nothing(void)
{
    bfs_trace_ring_t ring = fresh();
    bfs_trace_header_t header;
    bfs_trace_record_t records[16];
    uint32_t expected = 0;
    for (int round = 0; round < 5; round++) {
        append_n(&ring, 6);
        drain(&ring, &header, records, 16);
        TEST_ASSERT_EQ(header.lost, 0);
        for (uint32_t i = 0; i < header.count; i++) TEST_ASSERT_EQ(records[i].seq, expected++);
    }
    TEST_ASSERT_EQ(expected, 30);
}

static void test_overflow_is_reported_as_a_gap(void)
{
    bfs_trace_ring_t ring = fresh();
    bfs_trace_header_t header;
    bfs_trace_record_t records[16];
    append_n(&ring, 13); /* 5 more than the ring holds */
    drain(&ring, &header, records, 16);
    TEST_ASSERT_EQ(header.lost, 5);
    TEST_ASSERT_EQ(header.count, CAP);
    TEST_ASSERT_EQ(header.first_seq, 5); /* the reader sees seq jump from 0 to 5 */
    TEST_ASSERT_EQ(header.next_seq, 13);
    for (uint32_t i = 0; i < CAP; i++) TEST_ASSERT_EQ(records[i].seq, 5 + i);
    /* Exactly full is not a loss. */
    bfs_trace_ring_t other = fresh();
    append_n(&other, CAP);
    drain(&other, &header, records, 16);
    TEST_ASSERT_EQ(header.lost, 0);
    TEST_ASSERT_EQ(header.count, CAP);
}

static void test_loss_counts_only_unread_records(void)
{
    bfs_trace_ring_t ring = fresh();
    bfs_trace_header_t header;
    bfs_trace_record_t records[16];
    append_n(&ring, 6);
    drain(&ring, &header, records, 4); /* reads seq 0..3, seq 4 and 5 stay unread */
    append_n(&ring, 8);                /* seq 6..13: overwrites 0..5, of which 4 and 5 unread */
    drain(&ring, &header, records, 16);
    TEST_ASSERT_EQ(header.lost, 2); /* seq 4 and 5, not the four records already read */
    TEST_ASSERT_EQ(header.first_seq, 6);
    TEST_ASSERT_EQ(header.count, CAP);
}

static void test_reset_restarts_the_sequence(void)
{
    bfs_trace_ring_t ring = fresh();
    bfs_trace_header_t header;
    bfs_trace_record_t records[16];
    append_n(&ring, 20);
    bfs_trace_ring_reset(&ring);
    append_n(&ring, 3);
    drain(&ring, &header, records, 16);
    TEST_ASSERT_EQ(header.lost, 0);
    TEST_ASSERT_EQ(header.first_seq, 0);
    TEST_ASSERT_EQ(header.count, 3);
    TEST_ASSERT_EQ(records[2].seq, 2);
}

static void test_latest_unread_allows_merging_only_before_the_drain(void)
{
    bfs_trace_ring_t ring = fresh();
    bfs_trace_header_t header;
    bfs_trace_record_t records[16];
    TEST_ASSERT(bfs_trace_ring_latest_unread(&ring) == NULL);
    append_n(&ring, 2);
    bfs_trace_record_t *latest = bfs_trace_ring_latest_unread(&ring);
    TEST_ASSERT(latest != NULL);
    TEST_ASSERT_EQ(latest->seq, 1);
    drain(&ring, &header, records, 16);
    TEST_ASSERT(bfs_trace_ring_latest_unread(&ring) == NULL);
}

TEST_SUITE_BEGIN("Trace ring")
    TEST_RUN(test_layout)
    TEST_RUN(test_sequence_without_wrap)
    TEST_RUN(test_small_buffer_leaves_pending)
    TEST_RUN(test_wrap_with_regular_drains_loses_nothing)
    TEST_RUN(test_overflow_is_reported_as_a_gap)
    TEST_RUN(test_loss_counts_only_unread_records)
    TEST_RUN(test_reset_restarts_the_sequence)
    TEST_RUN(test_latest_unread_allows_merging_only_before_the_drain)
TEST_SUITE_END()
