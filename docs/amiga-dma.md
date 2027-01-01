# Amiga DMA and transfer limits

The Amiga BIO applies one DMA policy to single-block and multi-block reads and
writes. Before each device request it checks the byte range, the partition
boundary, the standard-command 32-bit boundary, `MaxTransfer`, and the buffer
address against the configured `Mask`. Requests are split into native-sector
units when the transfer limit is smaller than the BIO range. A `MaxTransfer`
smaller than one native sector is rejected during BIO initialization. On
64-bit AROS a value above `0xFFFFFFFF` counts as `0xFFFFFFFF`.

`Mask` presence is distinct from its value. When the Mountlist does not include
the field, BFS always uses a one-block bounce buffer allocated with
`BufMemType`. Caller memory is not assumed to be DMA-safe. An explicitly
present zero mask is invalid because no usable buffer address can satisfy it.
Malformed non-contiguous masks are also rejected because an endpoint-only
range check cannot prove that the entire transfer avoids a mask hole.

When a nonzero mask is present, a caller buffer that satisfies the full-range
check is used directly, including for a single-block operation. Otherwise BFS
allocates a bounce buffer with `BufMemType`, aligns it when possible, and checks
the complete usable block against the mask before retaining it. If that memory
does not satisfy the mask, the operation fails with `BFS_ERR_UNSUPPORTED`.
Allocation failure remains `BFS_ERR_NOMEM`. The allocation is bounded to at
most twice the current filesystem block size when alignment slack is needed.

The host regression test `tests/test_amiga_dma.c` covers mask presence, explicit
zero, mask shape, address-range overflow, alignment, and request sizing. It
tests the policy helpers. `tests/test_amiga_bio.c` also compiles the production
backend against a host Exec model and checks request addresses, lengths,
offsets, partial completion, bounce reuse and allocation failures. Physical-controller
qualification is still needed for a controller with a restrictive DMA address
window and for a controller that supplies only a memory-type guarantee.
