# AROS x86_64 port audit (M8-A2)

Date: 2026-12-31. Audited code: BFS 0.5.0 plus the fix named below, against
AROS master `68ef5923b4` (`pc-x86_64`). This record covers the areas that
M8-A2 of the [plan](../plans/cross-platform-development.md) names. "Test"
names what exercises a statement in native AROS under QEMU; a statement
without a test rests on reading both sources.

## Result

One defect was found and fixed: the handler kept only the low 32 bits of
`MaxTransfer`. An entry such as `0x100000000` became zero and the volume did
not mount. Larger values are now limited to `0xFFFFFFFF`. No other violation
was found in the audited areas. The limits at the end remain.

## Findings by area

| Area | Finding | Test |
| --- | --- | --- |
| Pointer and packet widths | Packet arguments and results are read and written as `SIPTR`, `DosEnvec` fields as `IPTR`. The arguments narrowed to `LONG` are lengths, 32-bit seek offsets, modes and types; `Read64` and `Write64` of dos64.library send at most 1 GiB per packet. | `make aros-ci-test` |
| BPTR and BSTR | All conversions go through `BADDR`, `MKBADDR` and `bfs_dos_name.h`. AROS uses plain pointers and NUL-terminated names in packets, but length-prefixed names in a `FileInfoBlock`. | `path_45`, `maxname_27`, `exnext_37` |
| Alignment | `-Wcast-align=strict` reports four casts in the handler. Three take a packet from a message, one takes an ExAll entry, whose size is rounded to the pointer size. | `exallpack_50` |
| Byte order | On-disk fields pass through the `bfs_be*` helpers. Images written on AROS, Linux and m68k are readable by each other. | `make aros-exchange` |
| Startup and calling conventions | `startup_aros.c` replaces the m68k entry; `BFS_AROS` builds contain no m68k assembler or register binding. Interrupts use `AROS_INTH1`, which matches how `Cause()` and keyboard.device call them. | `keyboard_reset`, `media_change` |
| Stack | AROS gives a handler at least 40960 bytes, also when the mountlist asks for less. The integration test uses less than half of that. Snapshot volumes get 131072 bytes. | `default_stack` |
| Allocator | The core's heap is `AllocVec`; no C library has to be initialised. | `make aros-ci-test` |
| Locks | The core's locks are no-ops here. One process owns the filesystem state and handles packets, the commit timer, a disk change and a reset one after another in one loop; the interrupts only signal it. The suite passed on SMP with one and four CPUs. | `make aros-ci-test` with `--cpus` |
| DOS packets | The 64-bit packets match dos64.library. `ED_OWNER` and `ED_SIZE64` return `ERROR_BAD_NUMBER`, which the ExAll autodoc allows. | `mospkt_43`, `exall_44`, `owner_36` |
| DMA memory | `C:Mount` and `MakeDosNode()` add `MEMF_31BIT` to `BufMemType` for every mask below the full address range, so the bounce buffer satisfies the mask. Buffers above 4 GiB work directly and through the bounce buffer. | `high_memory` |
| 64-bit device I/O | A volume that starts at 5 GiB works on ahci.device and ata.device; no block at the start of the disk or 4 GiB below the volume was written. | `far_partition` |
| Flush | Each commit issues `CMD_UPDATE` and reports its error. | `make aros-fault-test` |
| Media change | trackdisk.device reports removal and insertion. The handler drops the old state, mounts the new floppy and writes nothing to it. | `media_change` |
| Warm reset | Ctrl-Amiga-Amiga commits delayed writes before the machine resets. As a control, stopping QEMU at the same point loses the file. | `keyboard_reset` |

The lower-case names with an underscore and no number are cases of
`make aros-platform-test`, those with a number are cases of the integration
test.

All platform cases passed on the normal build with one CPU and on the SMP build
with four.

## Rule for other callers

The no-op locks are safe only because of the single packet loop. A background
task or a second process that calls the core needs real locks and its own
qualification first.

## Limits

- Everything ran in QEMU. No claim is made for physical controllers.
- Only `trackdisk.device` is asked for disk-change notifications, as on the
  Amiga. Removing a medium in another drive is noticed only through I/O errors.
- Ctrl-Alt-Del on a PC keyboard and `C:Reboot` reset without calling the
  keyboard reset handlers. A write from the last second can then be lost, as
  after a power failure; the volume stays consistent.
- `AROS_ISO` and SDK are supplied by the caller. Pinning them is part of M8-A4.
