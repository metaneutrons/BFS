/* SPDX-License-Identifier: MPL-2.0 */
#ifndef BFS_AMIGA_DMA_H
#define BFS_AMIGA_DMA_H

/* Small, SDK-independent DMA policy helpers. The classic Amiga build has a
 * 32-bit address space. AROS, MorphOS and host tests use uintptr_t. */
#include <stdbool.h>
#include <stdint.h>

#if defined(BFS_AMIGA) && !defined(BFS_AROS) && !defined(BFS_MORPHOS)
typedef uint32_t bfs_amiga_dma_addr_t;
#else
typedef uintptr_t bfs_amiga_dma_addr_t;
#endif

/* A missing mask is valid as configuration, but deliberately never grants
 * direct use of caller memory. An explicit zero mask is impossible to satisfy
 * and is rejected by the mount path. */
static inline bool bfs_amiga_dma_mask_valid(bool mask_present,
                                             bfs_amiga_dma_addr_t mask)
{
    if (!mask_present) return mask == 0;
    if (mask == 0) return false;

    bfs_amiga_dma_addr_t low_mask = mask & (bfs_amiga_dma_addr_t)0xFu;
    if (low_mask != 0xFu && low_mask != 0xEu && low_mask != 0xCu &&
        low_mask != 0x8u && low_mask != 0)
        return false;

    /* Amiga address masks describe one contiguous address window plus low-bit
     * alignment. Reject holes because checking only the final address would
     * otherwise miss a forbidden address crossed by one request. */
    bfs_amiga_dma_addr_t range_mask = mask | (bfs_amiga_dma_addr_t)0xFu;
    return (range_mask & (range_mask + 1u)) == 0;
}

static inline bool bfs_amiga_dma_span_valid(bfs_amiga_dma_addr_t start,
                                              uint32_t length)
{
    if (length == 0) return false;
    bfs_amiga_dma_addr_t delta = (bfs_amiga_dma_addr_t)(length - 1u);
    return start <= (bfs_amiga_dma_addr_t)-1 - delta;
}

static inline bfs_amiga_dma_addr_t bfs_amiga_dma_alignment(
    bfs_amiga_dma_addr_t mask)
{
    bfs_amiga_dma_addr_t alignment = 1;
    while ((mask & alignment) == 0 && alignment != 0)
        alignment <<= 1;
    return alignment;
}

/* Check a span against a mask that has already been validated. The low nibble
 * is allowed to vary across the transfer. */
static inline bool bfs_amiga_dma_span_in_mask(bfs_amiga_dma_addr_t mask,
                                               bfs_amiga_dma_addr_t start,
                                               uint32_t length)
{
    if (!bfs_amiga_dma_span_valid(start, length)) return false;
    bfs_amiga_dma_addr_t last =
        start + (bfs_amiga_dma_addr_t)(length - 1u);
    return (start & ~mask) == 0 &&
           (last & ~(mask | (bfs_amiga_dma_addr_t)0xFu)) == 0;
}

/* Check both the starting-address alignment bits and the complete address
 * window, including configuration validity. */
static inline bool bfs_amiga_dma_range_ok(bool mask_present,
                                           bfs_amiga_dma_addr_t mask,
                                           bfs_amiga_dma_addr_t start,
                                           uint32_t length)
{
    return mask_present && bfs_amiga_dma_mask_valid(mask_present, mask) &&
           bfs_amiga_dma_span_in_mask(mask, start, length);
}

/* MaxTransfer of the mountlist; 64-bit AROS accepts values above 4 GiB. */
static inline uint32_t bfs_amiga_dma_transfer_limit(uint64_t max_transfer)
{
    if (max_transfer == 0) return 0x1FE00;
    return max_transfer > UINT32_MAX ? UINT32_MAX : (uint32_t)max_transfer;
}

/* A zero result means no legal request can be made. A final request may be
 * shorter than the alignment quantum because its start remains aligned. */
static inline uint32_t bfs_amiga_dma_next_request(uint32_t remaining,
                                                   uint32_t max_transfer,
                                                   uint32_t sector_size,
                                                   bfs_amiga_dma_addr_t alignment)
{
    if (remaining == 0 || max_transfer == 0 || sector_size == 0 ||
        max_transfer < sector_size)
        return 0;
    if (remaining <= max_transfer) return remaining;

    uint32_t quantum = sector_size;
    if (alignment > quantum) {
        if (alignment > UINT32_MAX) return 0;
        quantum = (uint32_t)alignment;
    }
    uint32_t chunk = max_transfer - max_transfer % quantum;
    return chunk >= sector_size ? chunk : 0;
}

static inline bool bfs_amiga_dma_caller_buffer_ok(
    bool mask_present, bfs_amiga_dma_addr_t mask,
    bfs_amiga_dma_addr_t start, uint32_t length)
{
    /* No mask means the transport has no evidence that arbitrary caller memory
     * is DMA-safe, so use BufMemType for the bounce path. */
    return mask_present &&
           bfs_amiga_dma_range_ok(mask_present, mask, start, length);
}

#endif /* BFS_AMIGA_DMA_H */
