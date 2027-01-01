/* SPDX-License-Identifier: MPL-2.0 */

#include "test_harness.h"
#include "../src/amiga/amiga_dma.h"

static void test_absent_and_explicit_zero_masks_are_distinct(void)
{
    TEST_ASSERT(bfs_amiga_dma_mask_valid(false, 0));
    TEST_ASSERT(!bfs_amiga_dma_mask_valid(true, 0));
    TEST_ASSERT(!bfs_amiga_dma_caller_buffer_ok(false, 0, 0x2000, 4096));
    TEST_ASSERT(!bfs_amiga_dma_caller_buffer_ok(true, 0, 0x2000, 4096));
}

static void test_mask_shape_and_dma_range(void)
{
    const bfs_amiga_dma_addr_t mask = (bfs_amiga_dma_addr_t)0x7FFFFFFEu;
    TEST_ASSERT(bfs_amiga_dma_mask_valid(true, mask));
    TEST_ASSERT(!bfs_amiga_dma_mask_valid(true,
        (bfs_amiga_dma_addr_t)0x7FFFFFDAu));

    TEST_ASSERT(bfs_amiga_dma_range_ok(true, mask, 0x2000, 4096));
    TEST_ASSERT(!bfs_amiga_dma_range_ok(true, mask, 0x2001, 4096));
    TEST_ASSERT(bfs_amiga_dma_range_ok(true, mask, 0x7FFFFFFE, 2));
    TEST_ASSERT(!bfs_amiga_dma_range_ok(true, mask, 0x7FFFFFFE, 4));
}

static void test_address_span_overflow_is_rejected(void)
{
    bfs_amiga_dma_addr_t last = (bfs_amiga_dma_addr_t)-1;
    TEST_ASSERT(bfs_amiga_dma_span_valid(0x1000, 4096));
    TEST_ASSERT(!bfs_amiga_dma_span_valid(0x1000, 0));
    TEST_ASSERT(bfs_amiga_dma_span_valid(last - 3u, 4));
    TEST_ASSERT(!bfs_amiga_dma_span_valid(last - 3u, 8));
}

static void test_mask_alignment_is_derived_from_low_bits(void)
{
    TEST_ASSERT_EQ(bfs_amiga_dma_alignment((bfs_amiga_dma_addr_t)0x7FFFFFFEu), 2);
    TEST_ASSERT_EQ(bfs_amiga_dma_alignment((bfs_amiga_dma_addr_t)0xFFFFFFFCu), 4);
    TEST_ASSERT_EQ(bfs_amiga_dma_alignment((bfs_amiga_dma_addr_t)0xFFFFFFF0u), 16);
}

static void test_max_transfer_is_respected_in_sector_units(void)
{
    TEST_ASSERT_EQ(bfs_amiga_dma_next_request(4096, 1024, 512, 2), 1024);
    TEST_ASSERT_EQ(bfs_amiga_dma_next_request(4096, 1536, 512, 16), 1536);
    TEST_ASSERT_EQ(bfs_amiga_dma_next_request(4096, 1000, 512, 16), 512);
    TEST_ASSERT_EQ(bfs_amiga_dma_next_request(4096, 511, 512, 2), 0);
    TEST_ASSERT_EQ(bfs_amiga_dma_next_request(4096, 512, 512, 1024), 0);
    TEST_ASSERT_EQ(bfs_amiga_dma_next_request(512, 512, 512, 1024), 512);
    TEST_ASSERT_EQ(bfs_amiga_dma_next_request(0, 512, 512, 2), 0);
}

static void test_wide_max_transfer_is_clamped(void)
{
    TEST_ASSERT_EQ(bfs_amiga_dma_transfer_limit(0), 0x1FE00);
    TEST_ASSERT_EQ(bfs_amiga_dma_transfer_limit(0x200000), 0x200000);
    TEST_ASSERT_EQ(bfs_amiga_dma_transfer_limit(UINT32_MAX), UINT32_MAX);
    TEST_ASSERT_EQ(bfs_amiga_dma_transfer_limit(UINT64_C(0x100000000)), UINT32_MAX);
}

TEST_SUITE_BEGIN("Amiga DMA policy")
    TEST_RUN(test_absent_and_explicit_zero_masks_are_distinct);
    TEST_RUN(test_mask_shape_and_dma_range);
    TEST_RUN(test_address_span_overflow_is_rejected);
    TEST_RUN(test_mask_alignment_is_derived_from_low_bits);
    TEST_RUN(test_max_transfer_is_respected_in_sector_units);
    TEST_RUN(test_wide_max_transfer_is_clamped);
TEST_SUITE_END()
