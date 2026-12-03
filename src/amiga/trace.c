/* SPDX-License-Identifier: MPL-2.0 */
/* The ring of the event trace (BFS_TRACE). It holds records and sequence
 * numbers only and knows nothing of the handler, so a host test can run it. */
#include <string.h>
#include "trace.h"

void bfs_trace_ring_init(bfs_trace_ring_t *ring, bfs_trace_record_t *storage, uint32_t capacity)
{
    ring->storage = storage;
    ring->capacity = capacity;
    bfs_trace_ring_reset(ring);
}

void bfs_trace_ring_reset(bfs_trace_ring_t *ring)
{
    ring->next_seq = 0;
    ring->read_seq = 0;
    ring->lost = 0;
}

bfs_trace_record_t *bfs_trace_ring_append(bfs_trace_ring_t *ring)
{
    uint32_t seq = ring->next_seq++;
    bfs_trace_record_t *record = &ring->storage[seq % ring->capacity];
    /* The oldest record is overwritten once the ring is full. Records that the
     * reader has not taken are lost; the reader sees that as a gap. */
    if (seq >= ring->capacity && ring->read_seq <= seq - ring->capacity) {
        uint32_t oldest = seq - ring->capacity + 1;
        ring->lost += oldest - ring->read_seq;
        ring->read_seq = oldest;
    }
    memset(record, 0, sizeof(*record));
    record->seq = seq;
    return record;
}

bfs_trace_record_t *bfs_trace_ring_latest_unread(bfs_trace_ring_t *ring)
{
    if (ring->next_seq == 0 || ring->read_seq >= ring->next_seq) return NULL;
    return &ring->storage[(ring->next_seq - 1) % ring->capacity];
}

uint32_t bfs_trace_ring_drain(bfs_trace_ring_t *ring, void *buffer, uint32_t bytes)
{
    if (bytes < sizeof(bfs_trace_header_t)) return 0;
    uint32_t room = (bytes - (uint32_t)sizeof(bfs_trace_header_t)) / (uint32_t)sizeof(bfs_trace_record_t);
    uint32_t unread = ring->next_seq - ring->read_seq;
    uint32_t count = unread < room ? unread : room;
    bfs_trace_header_t header;
    header.magic = BFS_TRACE_MAGIC;
    header.version = BFS_TRACE_VERSION;
    header.record_bytes = (uint32_t)sizeof(bfs_trace_record_t);
    header.count = count;
    header.first_seq = ring->read_seq;
    header.next_seq = ring->next_seq;
    header.lost = ring->lost;
    header.pending = unread - count;
    /* bytes >= sizeof(header) is checked on entry; the header is copied whole. */
    memcpy(buffer, &header, sizeof(header)); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
    bfs_trace_record_t *out = (bfs_trace_record_t *)((char *)buffer + sizeof(header));
    for (uint32_t i = 0; i < count; i++)
        out[i] = ring->storage[(ring->read_seq + i) % ring->capacity];
    ring->read_seq += count;
    return (uint32_t)sizeof(header) + count * (uint32_t)sizeof(bfs_trace_record_t);
}
