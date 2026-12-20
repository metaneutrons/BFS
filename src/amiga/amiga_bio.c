/* SPDX-License-Identifier: MPL-2.0 */
/*
 * BFS — AmigaOS block I/O backend
 *
 * Implements the bfs_bio_t interface for AmigaOS using trackdisk.device
 * compatible IORequests. Handles standard 32-bit offset commands as well
 * as 64-bit extensions (TD64 and NSD) for large partitions.
 *
 * Sector vs Block mapping:
 *   Amiga partitions use a native "sector size" (usually 512 bytes).
 *   BFS uses a "filesystem block size" (usually 4096 bytes).
 *   The bio layer handles the translation of block indices to byte offsets.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/io.h>
#include <dos/filehandler.h>
#include <devices/trackdisk.h>
#include <proto/exec.h>
#include <string.h>
#include "amiga_bio.h"
#ifdef BFS_PERF_PROBE
#include "perf_probe.h"
#endif

/* ── Constants for 64-bit extensions ───────────────────────── */

#ifndef IOERR_NOCMD
#define IOERR_NOCMD -3
#endif
#ifndef TD_READ64
#define TD_READ64  24
#define TD_WRITE64 25
#endif
#ifndef NSCMD_DEVICEQUERY
#define NSCMD_DEVICEQUERY 0x4000
#endif
#ifndef NSCMD_TD_READ64
#define NSCMD_TD_READ64  0xC000
#define NSCMD_TD_WRITE64 0xC001
#endif
#ifndef NSDEVTYPE_TRACKDISK
#define NSDEVTYPE_TRACKDISK 5
#endif

struct NSDeviceQueryResult {
    ULONG DevQueryFormat; ULONG SizeAvailable;
    UWORD DeviceType; UWORD DeviceSubType; UWORD *SupportedCommands;
};

/* Access modes detected at startup */
#define ACCESS_STD  1 /* Standard CMD_READ/WRITE (32-bit, max 4GB) */
#define ACCESS_TD64 2 /* TD64 extensions (TD_READ64/WRITE64) */
#define ACCESS_NSD  3 /* New Style Device extensions (NSCMD_TD_READ64/WRITE64) */

/* ── Implementation ────────────────────────────────────────── */

static uint64_t partition_size_bytes(const amiga_bio_t *ab)
{
    return ab->total_sectors * (uint64_t)ab->sector_size;
}

static bfs_err_t amiga_transfer_offset(const amiga_bio_t *ab,
                                       uint64_t relative_byte_off,
                                       uint32_t length, uint64_t *byte_off_out)
{
    uint64_t partition_bytes = partition_size_bytes(ab);
    if (relative_byte_off > partition_bytes ||
        length > partition_bytes - relative_byte_off ||
        relative_byte_off > UINT64_MAX - ab->partition_start_byte)
        return BFS_ERR_INVAL;

    uint64_t byte_off = ab->partition_start_byte + relative_byte_off;
    uint64_t io_end = byte_off + length;
    uint64_t part_end = ab->partition_start_byte + partition_bytes;
    if (io_end < byte_off || part_end < ab->partition_start_byte ||
        io_end > part_end ||
        (ab->access_mode == ACCESS_STD && io_end > (1ULL << 32)))
        return BFS_ERR_INVAL;

    *byte_off_out = byte_off;
    return BFS_OK;
}

static inline LONG amiga_do_transfer(amiga_bio_t *ab, struct IOExtTD *req,
                                     bool write, UBYTE *data,
                                     uint32_t length, uint64_t byte_off)
{
    if (write)
        req->iotd_Req.io_Command = (ab->access_mode == ACCESS_NSD) ? NSCMD_TD_WRITE64 :
                                   (ab->access_mode == ACCESS_TD64) ? TD_WRITE64 : CMD_WRITE;
    else
        req->iotd_Req.io_Command = (ab->access_mode == ACCESS_NSD) ? NSCMD_TD_READ64 :
                                   (ab->access_mode == ACCESS_TD64) ? TD_READ64 : CMD_READ;
    req->iotd_Req.io_Data = data;
    req->iotd_Req.io_Length = length;
    req->iotd_Req.io_Offset = (ULONG)byte_off;
    /* For 64-bit modes, upper 32 bits go into io_Actual. */
    if (ab->access_mode != ACCESS_STD)
        req->iotd_Req.io_Actual = (ULONG)(byte_off >> 32);

#ifdef BFS_PERF_PROBE
    BOOL data_io = bfs_perf_probe_data_depth != 0;
    if (write) {
        bfs_perf_probe_counters.bio_write_calls++;
        if (data_io) bfs_perf_probe_counters.data_write_calls++;
    } else {
        bfs_perf_probe_counters.bio_read_calls++;
        if (data_io) bfs_perf_probe_counters.data_read_calls++;
    }
    struct EClockVal started = {0};
    bfs_perf_probe_begin(&started);
#endif
    LONG io_error = DoIO((struct IORequest *)req);
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_end(write ? BFS_PERF_IO_WRITE : BFS_PERF_IO_READ,
                       data_io, &started);
#endif
    return io_error;
}

/* Execute a block-relative byte range, splitting it into sector-aligned
 * requests that respect both MaxTransfer and the DMA mask. */
static bfs_err_t amiga_transfer_range(amiga_bio_t *ab, bool write,
                                      uint64_t relative_byte_off,
                                      uint32_t length, UBYTE *data,
                                      bfs_amiga_dma_addr_t alignment,
                                      uint32_t *transferred)
{
    bfs_bio_t *bio = &ab->base;
    struct IOExtTD *req = ab->request;
    uint32_t completed = 0;

    if (transferred) *transferred = 0;
    if (write && ab->read_only) return BFS_ERR_UNSUPPORTED;
    if (!data || bio->block_size == 0 || length == 0 ||
        ab->sector_size == 0 ||
        !bfs_amiga_dma_span_valid((bfs_amiga_dma_addr_t)data, length))
        return BFS_ERR_INVAL;

    uint64_t byte_off;
    bfs_err_t offset_err = amiga_transfer_offset(ab, relative_byte_off,
                                                  length, &byte_off);
    if (offset_err != BFS_OK) return offset_err;

    while (completed < length) {
        uint32_t remaining = length - completed;
        uint32_t request_length = bfs_amiga_dma_next_request(
            remaining, ab->max_transfer, ab->sector_size, alignment);
        if (request_length == 0) return BFS_ERR_UNSUPPORTED;

        UBYTE *request_data = data + completed;
        bfs_amiga_dma_addr_t request_address =
            (bfs_amiga_dma_addr_t)request_data;
        if (ab->mask_present && !bfs_amiga_dma_span_in_mask(
                ab->mask, request_address, request_length))
            return BFS_ERR_UNSUPPORTED;

        uint64_t request_byte_off = byte_off + completed;

        LONG io_error = amiga_do_transfer(ab, req, write, request_data,
                                          request_length, request_byte_off);
        if (io_error || req->iotd_Req.io_Actual != request_length) {
            if (transferred) *transferred = completed;
            return BFS_ERR_IO;
        }
        completed += request_length;
    }
    if (transferred) *transferred = completed;
    return BFS_OK;
}

static bfs_err_t amiga_bounce(amiga_bio_t *ab,
                              bfs_amiga_dma_addr_t alignment,
                              UBYTE **buffer_out)
{
    if (!buffer_out || ab->base.block_size == 0) return BFS_ERR_INVAL;
    *buffer_out = NULL;
    if (ab->bounce && ab->bounce_size == ab->base.block_size) {
        *buffer_out = ab->bounce;
        return BFS_OK;
    }

    bfs_amiga_bio_release(ab);
    const bfs_amiga_dma_addr_t allocator_alignment = 4;
    uint64_t allocation_size = ab->base.block_size;
    bool needs_alignment = ab->mask_present && alignment > allocator_alignment;
    if (needs_alignment) allocation_size += alignment - 1u;
    if (alignment == 0 || allocation_size > UINT32_MAX)
        return BFS_ERR_UNSUPPORTED;

    UBYTE *allocation = AllocMem((ULONG)allocation_size, ab->buf_mem_type);
    if (!allocation) return BFS_ERR_NOMEM;

    bfs_amiga_dma_addr_t raw_address = (bfs_amiga_dma_addr_t)allocation;
    if (raw_address > (bfs_amiga_dma_addr_t)-1 - allocation_size) {
        FreeMem(allocation, (ULONG)allocation_size);
        return BFS_ERR_UNSUPPORTED;
    }
    bfs_amiga_dma_addr_t aligned_address = raw_address;
    if (needs_alignment) {
        if (raw_address > (bfs_amiga_dma_addr_t)-1 - (alignment - 1u)) {
            FreeMem(allocation, (ULONG)allocation_size);
            return BFS_ERR_UNSUPPORTED;
        }
        aligned_address = (raw_address + alignment - 1u) & ~(alignment - 1u);
    }

    bfs_amiga_dma_addr_t allocation_end =
        raw_address + (bfs_amiga_dma_addr_t)allocation_size;
    if (aligned_address < raw_address || aligned_address > allocation_end ||
        ab->base.block_size > allocation_end - aligned_address ||
        (ab->mask_present && !bfs_amiga_dma_span_in_mask(
            ab->mask, aligned_address, ab->base.block_size))) {
        FreeMem(allocation, (ULONG)allocation_size);
        return BFS_ERR_UNSUPPORTED;
    }

    ab->bounce = (UBYTE *)aligned_address;
    ab->bounce_size = ab->base.block_size;
    ab->bounce_allocation = allocation;
    ab->bounce_allocation_size = (ULONG)allocation_size;
    *buffer_out = ab->bounce;
    return BFS_OK;
}

/* *done counts the leading logical blocks whose full contents completed. */
static bfs_err_t amiga_blocks(bfs_bio_t *bio, bool write, bfs_blk_t blk,
                              uint32_t count, UBYTE *buf, uint32_t *done)
{
    amiga_bio_t *ab = (amiga_bio_t *)bio;
    const ULONG bs = bio->block_size;
    *done = 0;
    if (write && ab->read_only) return BFS_ERR_UNSUPPORTED;
    if (bs == 0 || count == 0 || blk >= bio->block_count ||
        count > bio->block_count - blk || ab->sector_size == 0 ||
        (ab->dma_block_size != bs && bs % ab->sector_size != 0) ||
        (count > 1 && count > 0xFFFFFFFFu / bs) || !buf)
        return BFS_ERR_INVAL;

    uint32_t total_length = count * bs;
    bfs_amiga_dma_addr_t caller_address = (bfs_amiga_dma_addr_t)buf;
    if (!bfs_amiga_dma_span_valid(caller_address, total_length))
        return BFS_ERR_INVAL;

    bfs_amiga_dma_addr_t alignment = ab->mask_present
                                         ? bfs_amiga_dma_alignment(ab->mask) : 1;
    if (bfs_amiga_dma_next_request(total_length, ab->max_transfer,
                                   ab->sector_size, alignment) == 0)
        return BFS_ERR_UNSUPPORTED;

    uint64_t relative_byte_off = (uint64_t)blk * bs;
    bool direct = bfs_amiga_dma_caller_buffer_ok(
        ab->mask_present, ab->mask, caller_address, total_length);
    if (direct) {
        uint32_t transferred = 0;
        bfs_err_t err = amiga_transfer_range(ab, write, relative_byte_off,
                                             total_length, buf, alignment,
                                             &transferred);
        *done = count == 1 ? (err == BFS_OK ? 1u : 0u) : transferred / bs;
        return err;
    }

    UBYTE *bounce = NULL;
    bfs_err_t bounce_err = amiga_bounce(ab, alignment, &bounce);
    if (bounce_err != BFS_OK) return bounce_err;
    for (uint32_t i = 0; i < count; i++) {
        UBYTE *user = buf + (size_t)i * bs;
        uint32_t transferred = 0;
        if (write) memcpy(bounce, user, bs); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
        bfs_err_t err = amiga_transfer_range(ab, write,
                                             relative_byte_off + (uint64_t)i * bs,
                                             bs, bounce, alignment, &transferred);
        if (err != BFS_OK) return err;
        if (!write) memcpy(user, bounce, bs); /* Flawfinder: ignore */ // nosemgrep: c_buffer_rule-memcpy-CopyMemory
        *done = i + 1;
    }
    return BFS_OK;
}

static bfs_err_t amiga_read(bfs_bio_t *bio, bfs_blk_t blk, void *buf)
{
    uint32_t done;
    return amiga_blocks(bio, false, blk, 1, (UBYTE *)buf, &done);
}

static bfs_err_t amiga_write(bfs_bio_t *bio, bfs_blk_t blk, const void *buf)
{
    uint32_t done;
    return amiga_blocks(bio, true, blk, 1, (UBYTE *)buf, &done);
}

static bfs_err_t amiga_read_blocks(bfs_bio_t *bio, bfs_blk_t blk, uint32_t count,
                                   void *buf)
{
    uint32_t done;
    return amiga_blocks(bio, false, blk, count, buf, &done);
}

static bfs_err_t amiga_write_blocks(bfs_bio_t *bio, bfs_blk_t blk, uint32_t count,
                                    const void *buf, uint32_t *written)
{
    return amiga_blocks(bio, true, blk, count, (UBYTE *)buf, written);
}

static bfs_err_t amiga_sync(bfs_bio_t *bio)
{
    amiga_bio_t *ab = (amiga_bio_t *)bio;
    struct IOExtTD *req = ab->request;

    if (ab->read_only) return BFS_ERR_UNSUPPORTED;
    /* Flush device buffers and ensure data is physically written */
    req->iotd_Req.io_Command = CMD_UPDATE;
    req->iotd_Req.io_Data = NULL;
    req->iotd_Req.io_Length = 0;
    req->iotd_Req.io_Offset = 0;
    req->iotd_Req.io_Actual = 0;
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_counters.bio_update_calls++;
    struct EClockVal started = {0};
    bfs_perf_probe_begin(&started);
#endif
    LONG io_error = DoIO((struct IORequest *)req);
#ifdef BFS_PERF_PROBE
    bfs_perf_probe_end(BFS_PERF_IO_UPDATE, FALSE, &started);
#endif
    if (io_error != 0)
        return BFS_ERR_IO;

    /* Turn off the floppy motor if applicable (standard Amiga behavior) */
    if (ab->removable) {
        req->iotd_Req.io_Command = TD_MOTOR;
        req->iotd_Req.io_Length = 0;
        DoIO((struct IORequest *)req);
    }

    return BFS_OK;
}

static void amiga_close(bfs_bio_t *bio) { (void)bio; }

static const bfs_bio_ops_t amiga_bio_ops = {
    .read_block = amiga_read,
    .write_block = amiga_write,
    .sync = amiga_sync,
    .close = amiga_close,
    .read_blocks = amiga_read_blocks,
    .write_blocks = amiga_write_blocks,
};

/* ── Hardware detection ────────────────────────────────────── */

/* Probe the device for 64-bit support. Checks NSD first, then TD64. */
static UWORD detect_access_mode(struct IOExtTD *req)
{
    /* 1. Try New Style Device (NSD) query */
    struct NSDeviceQueryResult nsdqr = {0};
    req->iotd_Req.io_Command = NSCMD_DEVICEQUERY;
    req->iotd_Req.io_Data = &nsdqr;
    req->iotd_Req.io_Length = sizeof(nsdqr);
    nsdqr.SizeAvailable = 0;
    nsdqr.DevQueryFormat = 0;

    if (DoIO((struct IORequest *)req) == 0 && nsdqr.SizeAvailable >= 16 &&
        nsdqr.DeviceType == NSDEVTYPE_TRACKDISK) {
        UWORD *cmds = nsdqr.SupportedCommands;
        if (cmds) {
            bool can_read = false, can_write = false;
            for (int i = 0; i < 256 && cmds[i]; i++) {
                if (cmds[i] == NSCMD_TD_READ64) can_read = true;
                if (cmds[i] == NSCMD_TD_WRITE64) can_write = true;
            }
            if (can_read && can_write) return ACCESS_NSD;
        }
    }

    /* 2. Try TD64 command (TD_READ64) with dummy params */
    req->iotd_Req.io_Command = TD_READ64;
    req->iotd_Req.io_Data = NULL;
    req->iotd_Req.io_Length = 0;
    req->iotd_Req.io_Offset = 0;
    req->iotd_Req.io_Actual = 0;
    if (DoIO((struct IORequest *)req) == 0 || req->iotd_Req.io_Error != IOERR_NOCMD) {
        return ACCESS_TD64;
    }

    /* 3. Fallback to standard 32-bit commands */
    return ACCESS_STD;
}

static bfs_err_t amiga_geometry_from_env(amiga_bio_t *ab, const struct DosEnvec *env)
{
    if (env->de_TableSize < DE_NUMBUFFERS ||
        env->de_SizeBlock < 128 || env->de_SizeBlock > BFS_MAX_BLOCK_SIZE / 4u ||
        (env->de_SizeBlock & (env->de_SizeBlock - 1u)) != 0 ||
        !env->de_Surfaces || !env->de_BlocksPerTrack ||
        env->de_HighCyl < env->de_LowCyl)
        return BFS_ERR_INVAL;

    uint32_t sector_size = (uint32_t)env->de_SizeBlock << 2;
    uint32_t max_transfer = env->de_TableSize >= DE_MAXTRANSFER && env->de_MaxTransfer
                                ? env->de_MaxTransfer : 0x1FE00;
    bool mask_present = env->de_TableSize >= DE_MASK;
    bfs_amiga_dma_addr_t mask = mask_present ? env->de_Mask : 0;
    if (max_transfer < sector_size ||
        !bfs_amiga_dma_mask_valid(mask_present, mask))
        return BFS_ERR_INVAL;

    uint64_t sectors_per_cyl = (uint64_t)env->de_Surfaces *
                               (uint64_t)env->de_BlocksPerTrack;
    if (sectors_per_cyl > UINT64_MAX / sector_size)
        return BFS_ERR_INVAL;
    uint64_t cylinder_bytes = sectors_per_cyl * sector_size;
    if ((uint64_t)env->de_HighCyl + 1u > UINT64_MAX / cylinder_bytes)
        return BFS_ERR_INVAL;

    /* Commit the geometry only after all validation has succeeded. */
    ab->total_sectors = ((uint64_t)env->de_HighCyl -
                         (uint64_t)env->de_LowCyl + 1u) * sectors_per_cyl;
    ab->partition_start_byte = (uint64_t)env->de_LowCyl * cylinder_bytes;
    ab->sector_size = sector_size;
    ab->max_transfer = max_transfer;
    ab->mask_present = mask_present;
    ab->mask = mask;
    return BFS_OK;
}

/* ── Public API ────────────────────────────────────────────── */

bfs_err_t bfs_amiga_bio_init(amiga_bio_t *ab, struct IOExtTD *request,
                        struct MsgPort *port, struct DosEnvec *env,
                        bool removable)
{
    if (!ab || !request || !port || !env)
        return BFS_ERR_INVAL;
    bfs_err_t geometry_err = amiga_geometry_from_env(ab, env);
    if (geometry_err != BFS_OK) return geometry_err;

    ab->base.ops = &amiga_bio_ops;
    ab->base.block_size = ab->sector_size;
    ab->dma_block_size = 0;
    /* Unrepresentable sector geometry stays inactive until filesystem probing. */
    ab->base.block_count = ab->total_sectors > UINT32_MAX ? 0 : (bfs_blk_t)ab->total_sectors;
    ab->request = request;
    ab->port = port;
    ab->removable = removable;
    ab->read_only = false;
    ab->buf_mem_type = env->de_TableSize >= DE_BUFMEMTYPE ? env->de_BufMemType
                                                          : MEMF_PUBLIC;
    ab->bounce = NULL;
    ab->bounce_size = 0;
    ab->bounce_allocation = NULL;
    ab->bounce_allocation_size = 0;

    /* Standard commands are both sufficient and most compatible below 4 GiB. */
    uint64_t partition_end = ab->partition_start_byte + partition_size_bytes(ab);
    if (partition_end >= ab->partition_start_byte && partition_end <= (1ULL << 32))
        ab->access_mode = ACCESS_STD;
    else
        ab->access_mode = detect_access_mode(request);
    if (partition_end > (1ULL << 32) && ab->access_mode == ACCESS_STD)
        return BFS_ERR_INVAL;
    return BFS_OK;
}

void bfs_amiga_bio_release(amiga_bio_t *ab)
{
    if (!ab) return;
    if (ab->bounce_allocation)
        FreeMem(ab->bounce_allocation, ab->bounce_allocation_size);
    ab->bounce = NULL;
    ab->bounce_size = 0;
    ab->bounce_allocation = NULL;
    ab->bounce_allocation_size = 0;
}

void bfs_amiga_bio_set_readonly(amiga_bio_t *ab, bool read_only)
{
    if (ab) ab->read_only = read_only;
}

bfs_err_t bfs_amiga_bio_set_blocksize(amiga_bio_t *ab, uint32_t fs_block_size)
{
    if (!ab) return BFS_ERR_INVAL;
    if (ab->sector_size == 0 || fs_block_size % ab->sector_size != 0)
        return BFS_ERR_INVAL;
    bfs_err_t err = bfs_bio_set_geometry(&ab->base, partition_size_bytes(ab),
                                         fs_block_size);
    if (err == BFS_OK) ab->dma_block_size = fs_block_size;
    return err;
}

bfs_err_t bfs_amiga_bio_probe_superblock(amiga_bio_t *ab, bfs_superblock_t *sb)
{
    if (!ab || !sb) return BFS_ERR_INVAL;
    ab->dma_block_size = 0;
    bfs_err_t err = bfs_sb_probe(&ab->base, partition_size_bytes(ab), sb);
    if (err == BFS_OK) {
        if (ab->base.block_size % ab->sector_size != 0)
            return BFS_ERR_INVAL;
        ab->dma_block_size = ab->base.block_size;
    }
    return err;
}

bool bfs_amiga_bio_format_replaceable(amiga_bio_t *ab)
{
    return ab && bfs_sb_replaceable(&ab->base, partition_size_bytes(ab));
}
