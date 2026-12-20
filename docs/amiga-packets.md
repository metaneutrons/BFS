# AmigaDOS packet contracts

The assembler entry allocates and installs the handler stack before calling C.
The stack descriptor remains on the original stack, addressed through a
callee-preserved register, until return and restoration. Switching inside a C
function is invalid here: generated SP-relative locals otherwise refer outside
the new stack allocation. Allocation failure replies to the startup packet on
the original stack with `ERROR_NO_FREE_STORE`.

The handler uses classic DOS packets for ordinary file operations. Shared input
and read/write opens keep independent positions and observe completed changes
through the core's inode refresh. A new-file open is exclusive. Read, write and
delete protection bits are low-active, and content changes clear the archive bit.
Resizing preserves the caller's position except when truncation moves EOF below
it; other open handles constrain how far a file can shrink.

`ACTION_SAME_LOCK` returns DOSTRUE for the same object and DOSFALSE otherwise.
The LOCK_SAME/LOCK_SAME_VOLUME codes belong to the dos.library function, not
the packet. Empty final path components retain the resolved directory after
parent traversal or a volume-prefix reset, rather than reusing the base lock.

ExNext and ExAll list the members of a directory in key order (the order of
the name hashes). `fib_DiskKey` and `eac_LastKey` carry the number of entries
the enumeration has consumed, and the lock remembers the key position (hash
and ordinal) of the entry consumed last. When the number matches, the next
call continues after that position. A listing therefore takes linear time, and
deleting entries while it runs, as a recursive delete does, does not skip any
of the rest. Inside a group of names with equal hash, a name deleted and a new
one created during a paused listing can take the freed ordinal, so the new
name can be listed twice or not at all; this needs a hash collision within one
directory. The lock also keeps a
copy of the directory leaf it read last; while the directory tree is
unchanged, the next entries come from that copy without a descent from the
root. An ExAll entry holds the fields up to the requested type, as
dos.library lays them out, then the name and the actual comment; an entry
that does not fit the buffer is returned by the next call. ExAll gathers up
to 64 entries at a time, as many as their smallest size lets fit, reads their
inodes in ascending order, and then writes them in directory order; without
memory for that batch it reads entry by entry. ExNext gathers the entries of
its next calls in one scan, 8 at first and up to 32 while each batch is used
up, and serves them while the directory tree is unchanged. It reads their
inodes in one ascending batch as well and returns an entry's copy only while
the inode tree and its pending inodes are unchanged since; otherwise it reads
the inode again, so size, protection and date are current. A change to the directory tree discards the batch and halves the
next one, so a loop that deletes each entry it lists scans about as much as
one entry per call. ExAll on the same lock discards the batch. An entry
created during a listing may or may not appear. If the number does not match (a second
enumeration on the same lock) or the memory for the resume point is missing,
the handler counts entries from the start. ExamineFH reports the file name: an
object in use cannot be renamed, so the parent recorded at open still holds it.

64-bit DOS extensions have two distinct wire contracts. They must not be decoded
as pairs of ordinary packet arguments:

- MorphOS seek/resize use packets 26400/26401 with an input 64-bit pointer in
  argument 2, mode in argument 3, and output 64-bit pointer in argument 4.
  Success is a Boolean in `dp_Res1`, with `dp_Res2` carrying errors.
- MorphOS examine packets are 26408 (lock), 26409 (next) and 26410 (handle).
  Sizes and block counts occupy the first 16 reserved FIB bytes at offsets
  228 and 236. Packet 26407 is an attribute query, not an examine operation.
- OS4-style packets 8001 through 8004 use a separate 64-byte packet with an
  acknowledgement marker of -3, an error at offset 16, and a 64-bit result at
  offset 24. Change operations return a Boolean; getters return the value.

`src/amiga/dos_packets.h` asserts the m68k layout at compile time. Direct guest
packet tests cover the boundaries independently of the installed dos.library's
choice of protocol. This is wire-level testing under AROS, not qualification of
native MorphOS, OS4 or physical Apollo hardware.

## Soft links

`ACTION_MAKE_LINK` with `LINK_SOFT` takes the target in `dp_Arg3` as a pointer
to a NUL-terminated string, not as a BSTR; a hard link passes a lock there.
Targets hold 1 to 65535 bytes, the limit of the on-disk format.

The handler does not follow soft links itself. A soft link met as a directory
component of any path, and one named by `ACTION_LOCATE_OBJECT` or an open,
returns `ERROR_IS_SOFT_LINK`; dos.library then asks `ACTION_READ_LINK` for the
path that replaces the link and retries. Deleting, renaming, protecting or
commenting a path that ends in a soft link acts on the link itself. Examine,
ExNext and ExAll report a link as `ST_SOFTLINK`.

`ACTION_READ_LINK` takes the lock and the path of the failed request as a C
string. It builds the replacement as PFS3 does: the text before the link, the
target and the text after the link. A target containing `:` is absolute and
drops the text before the link, except that a target starting with `:` keeps
its volume or assign name. A target ending in `/` absorbs the slash that
follows the link, and otherwise a single trailing slash of the remaining text
is dropped. `dp_Res1` is the length of the result, -1 on error, or -2 if the
buffer cannot hold the result and its terminator, so that dos.library retries
with a larger buffer.

## Format diagnostics

`BFS_ACTION_FORMAT_ERROR` (3004) is a read-only BFS extension. Argument 1 is a
text-buffer pointer; argument 2 is its capacity, at least `BFS_FORMAT_ERROR_MAX`
(192 bytes). Invalid arguments return DOSFALSE / `ERROR_BAD_NUMBER` without
writing to the buffer. Otherwise the handler writes 192 bytes, including a
NUL-terminated diagnosis and zero padding. DOSTRUE means an incompatible
format was recognized; its secondary result is `BFS_FORMAT_REPLACEABLE` (1)
when the medium holds only older BFS formats, which `ACTION_FORMAT` replaces,
and 0 when `ACTION_FORMAT` refuses the medium. DOSFALSE / error 0 means no such
diagnosis exists. It is available before a successful mount and while
inhibited. Older handlers return `ERROR_ACTION_NOT_KNOWN`.

Ordinary packets still use the standard numeric `ERROR_NOT_IMPLEMENTED` for an
incompatible format. So does `ACTION_FORMAT`, unless the medium is replaceable
as defined in the [compatibility contract](format-compatibility.md#replacing-an-older-format).
Interactive callers additionally receive a one-time requester naming the
actual format version and supported version. The caller's
`pr_WindowPtr == -1` suppresses this requester. Unknown option bits are reported
separately from newer or older unsupported versions.

## Filesystem check

`BFS_ACTION_CHECK` (3005) is available only while BFS is mounted. Argument 1
points to four `ULONG` result words and argument 2 is the buffer capacity in
bytes, at least `BFS_CHECK_REPORT_WORDS * sizeof(ULONG)`. The result order is
structural errors, warnings, leaked blocks and repaired blocks. Invalid
arguments return DOSFALSE / `ERROR_BAD_NUMBER`; a handler or I/O failure
returns DOSFALSE with the translated DOS error.

The handler first commits outstanding delayed changes, then creates a
short-lived read-only mount over its cached block device, checks the committed
filesystem state and drops that mount. It never repairs data and does not
otherwise modify the handler's live mount. Packet
handling is serial, so ordinary filesystem I/O waits until the scan completes.
A failed mount, incomplete scan or failed teardown leaves all caller words
untouched. A completed scan can return DOSTRUE with structural errors in
word zero. Check the packet status before reading any words.

Before requesting the scan, the CLI queries `BFS_ACTION_CHECK_MINIMUM`
(3009, no arguments). Its positive primary result estimates the minimum
additional heap in bytes for the second mount, both applicable maps and
the optional data buffer. This query does no I/O and reserves no memory.
Namespace and tree workspace varies with the volume contents. A zero result
leaves the estimate unavailable, including with older handlers. The original
four-word CHECK protocol is unchanged.

The map budget defaults to 256 KiB combined. Define `BFS_CHECK_MAP_BYTES`
at build time to tune it. One block requires one byte without snapshots or
two bytes with snapshots. Large volumes repeat metadata walks per window.
Namespace checks run once per tree and data CRCs once per covered block
reference. The second mount, scratch space, namespace arrays and tree
buffers are additional costs. For large volumes, use the offline host
checker to avoid keeping the handler busy.
`bfs check DRIVE:` is the matching AmigaDOS command. Older handlers return
`ERROR_ACTION_NOT_KNOWN`.

## Commit policy

`BFS_ACTION_COMMIT_MODE` (3012) queries or changes when the handler commits.
Argument 1 is 0 to query, 1 for delayed commits (the default) or 2 for a
commit at every close and standalone metadata packet. Switching to 2 first
commits outstanding changes and fails with the translated DOS error if that
commit fails. Result 1 is the active mode after the request; any other
argument returns DOSFALSE / `ERROR_BAD_NUMBER`. The mode lasts until the
volume is mounted again; the Mountlist `Control` string `COMMIT=SYNC` selects
mode 2 at mount time. `bfs commit DRIVE: [SYNC|DELAYED]` is the matching
AmigaDOS command. Older handlers return `ERROR_ACTION_NOT_KNOWN`.

In delayed mode the handler commits 200 ms after the last packet and at the
latest one second after the timer was first armed, and before it replies to
`ACTION_FLUSH`, `ACTION_INHIBIT(DOSTRUE)`, `ACTION_WRITE_PROTECT(DOSTRUE)`,
`BFS_ACTION_CHECK`, snapshot creation and deletion, `ACTION_FORMAT` and
`ACTION_DIE`. Notifications are sent when a change completes, not when it is
committed. A keyboard reset handler commits before a warm reboot when
`keyboard.device` accepts it; until the machine resets, the handler then
commits every change before its reply. A disk change discards uncommitted changes, as
before.

## Snapshot volumes

The versioned snapshot-mount packet and private startup contract are specified
in [AmigaOS snapshot volumes](amiga-snapshot-volumes.md). The source handler
uses a pin to coordinate snapshot deletion and its own lifetime with each
mounted read-only view.

## References

- [AmigaOS SetProtection](https://developer.amigaos3.net/autodocs/dos.library/SetProtection.html)
- [AmigaOS SetFileSize](https://developer.amigaos3.net/autodocs/dos.library/SetFileSize.html)
- [AmigaOS MakeLink](https://developer.amigaos3.net/autodocs/dos.library/MakeLink.html)
- [AmigaOS ReadLink](https://developer.amigaos3.net/autodocs/dos.library/ReadLink.html)
- [AROS soft link resolution in Lock](https://github.com/aros-development-team/AROS/blob/master/rom/dos/lock.c)
- [PFS3 soft link paths](https://github.com/aros-development-team/AROS/blob/master/rom/filesys/pfs3/fs/directory.c)
- [AROS SameLock packet translation](https://github.com/aros-development-team/AROS/blob/master/rom/dos/samelock.c)
- [AROS DOS64 definitions](https://github.com/aros-development-team/AROS/blob/master/compiler/include/dos/dos64.h)
- [PFS3 OS4 packet handling](https://github.com/aros-development-team/AROS/blob/master/rom/filesys/pfs3/fs/dd_funcs.c)
- [WinUAE packet identifiers and FIB layout](https://github.com/tonioni/WinUAE/blob/master/filesys.cpp)
- [Free Pascal MorphOS packet bindings](https://gitlab.com/freepascal.org/fpc/source/-/blob/main/packages/morphunits/src/amigados.pas)
