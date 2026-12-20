/* SPDX-License-Identifier: MPL-2.0 */
/* Exercise the production Amiga BIO down to individual Exec requests. */
#include "test_harness.h"
#include "amiga_bio.h"
#include <proto/exec.h>

static struct IOExtTD request;
static struct MsgPort port;
static amiga_bio_t device;
static unsigned calls, allocations, fail_at;
static ULONG allocated_size;
static unsigned char media[8192];
static unsigned char *expected;
static uint32_t bytes;
static bool invalid, refuse_allocation;

void *AllocMem(ULONG size, ULONG flags)
{
    if (flags != 7 || size > 4096 + 15 || refuse_allocation) return NULL;
    allocated_size = size;
    ++allocations;
    return malloc(size);
}

void FreeMem(void *memory, ULONG size)
{
    if (!allocations || size != allocated_size) invalid = true;
    --allocations;
    free(memory);
}

LONG DoIO(struct IORequest *req)
{
    ++calls;
    if (bytes > sizeof(media)) {
        invalid = true;
        return -1;
    }
    size_t buffer_offset = expected ? bytes : bytes % 4096;
    size_t buffer_remaining = expected ? sizeof(media) - buffer_offset
                                       : 4096 - buffer_offset;
    unsigned char *base = expected ? expected + buffer_offset
                                   : device.bounce + buffer_offset;
    if (req->io_Data != base || req->io_Offset != 8192 + bytes ||
        req->io_Length == 0 || req->io_Length > device.max_transfer ||
        req->io_Length % 512 || req->io_Length > sizeof(media) - bytes ||
        req->io_Length > buffer_remaining ||
        (device.mask_present && ((uintptr_t)base & ~device.mask))) {
        invalid = true;
        return -1;
    }
    req->io_Actual = req->io_Length;
    if (fail_at == calls) { --req->io_Actual; return 0; }
    if (req->io_Command == CMD_WRITE)
        memcpy(media + bytes, base, req->io_Length); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
    else if (req->io_Command == CMD_READ)
        memcpy(base, media + bytes, req->io_Length); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
    else return -1;
    bytes += req->io_Length;
    return 0;
}

static struct DosEnvec geometry(void)
{
    struct DosEnvec env = {
        .de_TableSize = DE_MASK, .de_SizeBlock = 128, .de_Surfaces = 1,
        .de_BlocksPerTrack = 16, .de_LowCyl = 1, .de_HighCyl = 1024,
        .de_BufMemType = 7, .de_MaxTransfer = 1100, .de_Mask = UINTPTR_MAX - 1
    };
    return env;
}

static void exercise_io(bool has_mask, bool odd)
{
    struct DosEnvec env = geometry();
    if (!has_mask) env.de_TableSize = DE_MAXTRANSFER;
    TEST_ASSERT_EQ(bfs_amiga_bio_init(&device, &request, &port, &env, false), BFS_OK);
    TEST_ASSERT_EQ(bfs_amiga_bio_set_blocksize(&device, 4096), BFS_OK);
    uint32_t storage[2049];
    unsigned char *data = (unsigned char *)storage + odd;
    expected = has_mask && !odd ? data : NULL;
    invalid = false;
    fail_at = calls = bytes = 0;
    for (unsigned i = 0; i < sizeof(media); ++i) data[i] = (unsigned char)(i + i / 1024);
    TEST_ASSERT_EQ(bfs_bio_write(&device.base, 0, data), BFS_OK);
    TEST_ASSERT_EQ(calls, 4);
    TEST_ASSERT_EQ(bfs_bio_write(&device.base, 1, data + 4096), BFS_OK);
    TEST_ASSERT_EQ(calls, 8);
    TEST_ASSERT_EQ(allocations, expected ? 0 : 1);
    TEST_ASSERT_EQ(memcmp(media, data, sizeof(media)), 0);
    calls = bytes = 0;
    memset(data, 0, sizeof(media));
    TEST_ASSERT_EQ(bfs_bio_read_blocks(&device.base, 0, 2, data), BFS_OK);
    TEST_ASSERT_EQ(memcmp(media, data, sizeof(media)), 0);
    calls = bytes = 0;
    fail_at = 6;
    uint32_t done;
    TEST_ASSERT_EQ(bfs_bio_write_blocks(&device.base, 0, 2, data, &done), BFS_ERR_IO);
    TEST_ASSERT_EQ(done, 1);
    TEST_ASSERT_EQ(calls, fail_at);
    bfs_amiga_bio_release(&device);
    TEST_ASSERT_EQ(allocations, 0);
    TEST_ASSERT(!invalid);
}

static void test_direct_and_bounce_requests(void)
{
    exercise_io(true, false);
    exercise_io(true, true);
    exercise_io(false, false);
}

static void test_reject_before_device_io(void)
{
    struct DosEnvec env = geometry();
    calls = 0;
    invalid = false;
    env.de_MaxTransfer = 511;
    TEST_ASSERT_EQ(bfs_amiga_bio_init(&device, &request, &port, &env, false), BFS_ERR_INVAL);
    env.de_MaxTransfer = 512;
    env.de_Mask = 0;
    TEST_ASSERT_EQ(bfs_amiga_bio_init(&device, &request, &port, &env, false), BFS_ERR_INVAL);
    env.de_Mask = 0xffe; /* no address can hold the entire block */
    TEST_ASSERT_EQ(bfs_amiga_bio_init(&device, &request, &port, &env, false), BFS_OK);
    TEST_ASSERT_EQ(bfs_amiga_bio_set_blocksize(&device, 4096), BFS_OK);
    TEST_ASSERT_EQ(bfs_bio_read(&device.base, 0, media), BFS_ERR_UNSUPPORTED);
    TEST_ASSERT_EQ(allocations, 0);
    refuse_allocation = true;
    TEST_ASSERT_EQ(bfs_bio_write(&device.base, 0, media), BFS_ERR_NOMEM);
    refuse_allocation = false;
    TEST_ASSERT_EQ(calls, 0);
    TEST_ASSERT(!invalid);
}

TEST_SUITE_BEGIN("Amiga device requests")
    TEST_RUN(test_direct_and_bounce_requests);
    TEST_RUN(test_reject_before_device_io);
TEST_SUITE_END()
