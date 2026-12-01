# SPDX-License-Identifier: MPL-2.0
"""The trace of the BFS handler as data: the binary answers of BFS_ACTION_TRACE_READ
(src/amiga/trace.h) and the lossless text form that the evidence files use.

Part of tools/exall_trace.py. A trace with a gap, a loss or a truncated answer is
invalid: decoding records the problem and the classifier refuses the trace.
"""
from dataclasses import dataclass, field
from pathlib import Path
import struct

# ── Trace format (src/amiga/trace.h) ─────────────────────────────────────────

MAGIC = 0x54524345
VERSION = 1
HEADER = struct.Struct(">8I")
# seq, event, flags, packet, lock, lock2, dir, entries, error, changes, repeat, then
# the stamps before and after: dir root, dir generation, recovery generation (high,
# low), inode root, inode generation, pending-inode version.
RECORD = struct.Struct(">IHHiIIIIiII14I")
STAMP_WORDS = 7
if HEADER.size != 32 or RECORD.size != 96:
    raise RuntimeError("the struct formats do not match the 32-byte header and the "
                       "96-byte record of src/amiga/trace.h")

EVENTS = {1: "exall", 2: "exnext", 3: "exall_end", 4: "lock_new", 5: "lock_free",
          6: "volume", 7: "remount"}
EVENT_CODES = {name: code for code, name in EVENTS.items()}
CALL_FLAGS = {0x1: "start", 0x2: "done", 0x4: "pattern"}
LOCK_FLAGS = {0x1: "dir", 0x2: "excl"}
FLAG_BITS = {name: bit for table in (CALL_FLAGS, LOCK_FLAGS) for bit, name in table.items()}
NUMBER_FIELDS = ("packet", "lock", "lock2", "dir", "entries", "error", "changes", "repeat")

ERROR_NO_MORE_ENTRIES = 232


class TraceError(Exception):
    pass


@dataclass(frozen=True)
class Record:
    seq: int
    event: str
    flags: frozenset = frozenset()
    packet: int = 0
    lock: int = 0
    lock2: int = 0
    dir: int = 0
    entries: int = 0
    error: int = 0
    changes: int = 0
    repeat: int = 0
    pre: tuple = (0,) * STAMP_WORDS
    post: tuple = (0,) * STAMP_WORDS


@dataclass
class Trace:
    records: list
    problems: list = field(default_factory=list)

    @property
    def valid(self):
        return not self.problems


def flag_names(event, bits):
    table = LOCK_FLAGS if event.startswith("lock") else CALL_FLAGS
    names = {name for bit, name in table.items() if bits & bit}
    if bits & ~sum(table):
        raise TraceError(f"unknown flag bits {bits:#x} on a {event} record")
    return frozenset(names)


def _read_header(data, offset):
    """(count, first_seq, next_seq, lost, pending) of the chunk that starts at offset."""
    magic, version, record_bytes, count, first_seq, next_seq, lost, pending = \
        HEADER.unpack_from(data, offset)
    if magic != MAGIC or version != VERSION or record_bytes != RECORD.size:
        raise TraceError(f"not a version {VERSION} trace chunk at byte {offset}")
    return count, first_seq, next_seq, lost, pending


def _record_from(fields):
    seq, event, flags, packet, lock, lock2, directory, entries, error, changes, repeat = \
        fields[:11]
    if event not in EVENTS:
        raise TraceError(f"unknown event {event} at sequence {seq}")
    name = EVENTS[event]
    return Record(seq, name, flag_names(name, flags), packet, lock, lock2, directory, entries,
                  error, changes, repeat, tuple(fields[11:11 + STAMP_WORDS]),
                  tuple(fields[11 + STAMP_WORDS:]))


def _decode_records(data, offset, count, first_seq, problems):
    """The records of one chunk; a sequence number that does not follow is a problem."""
    records = []
    for index in range(count):
        record = _record_from(RECORD.unpack_from(data, offset + index * RECORD.size))
        if record.seq != first_seq + index:
            problems.append(f"sequence {record.seq} where {first_seq + index} belongs")
        records.append(record)
    return records


def _ending_problems(chunks, last, expected_seq):
    """What the end of the trace shows: no answer, records left unread, or records
    after the last drain that never reached the file."""
    if not chunks:
        return ["the trace holds no answer of the handler at all"]
    next_seq, pending = last
    if pending:
        return [f"the last answer left {pending} records unread"]
    if next_seq != expected_seq:
        return [f"the handler is at sequence {next_seq} but the trace ends at "
                f"{expected_seq}: records after the last drain are missing"]
    return []


def decode_binary(data):
    """The chunks of BFS_ACTION_TRACE_READ answers, one after the other."""
    records, problems = [], []
    offset, expected_seq, chunks, last = 0, None, 0, None
    while offset < len(data):
        if len(data) - offset < HEADER.size:
            problems.append(f"truncated header at byte {offset}")
            break
        count, first_seq, next_seq, lost, pending = _read_header(data, offset)
        offset += HEADER.size
        chunks += 1
        truncated = len(data) - offset < count * RECORD.size
        if truncated:
            problems.append(f"truncated chunk {chunks}: {count} records announced")
            count = (len(data) - offset) // RECORD.size
        if lost:
            problems.append(f"the handler lost {lost} records before they were read "
                            f"(chunk {chunks})")
        if expected_seq is not None and first_seq != expected_seq:
            problems.append(f"gap before sequence {first_seq}: expected {expected_seq}")
        records.extend(_decode_records(data, offset, count, first_seq, problems))
        offset += count * RECORD.size
        expected_seq = first_seq + count
        last = (next_seq, pending)
        if truncated:
            break
    problems.extend(_ending_problems(chunks, last, expected_seq))
    return Trace(records, problems)


def encode_binary(records, next_seq=None):
    """One chunk for the records, the inverse of decode_binary (used by tests)."""
    first = records[0].seq if records else 0
    nxt = first + len(records) if next_seq is None else next_seq
    out = bytearray(HEADER.pack(MAGIC, VERSION, RECORD.size, len(records), first, nxt, 0, 0))
    for r in records:
        bits = sum(FLAG_BITS[name] for name in r.flags)
        out += RECORD.pack(r.seq, EVENT_CODES[r.event], bits, r.packet, r.lock, r.lock2, r.dir,
                           r.entries, r.error, r.changes, r.repeat, *r.pre, *r.post)
    return bytes(out)


# ── Text form: the interchange and evidence format ───────────────────────────
# One event per line, key=value fields; stamps as seven dotted numbers. Binary
# traces are not committed (the repository audit forbids binaries); this text is
# lossless and what the golden tests and the evidence files use.

TEXT_HEADER = "# bfs-exall-trace 1"
INVALID_PREFIX = "# INVALID: "


def stamp_text(stamp):
    return ".".join(str(word) for word in stamp)


def format_text(trace):
    lines = [TEXT_HEADER]
    for problem in trace.problems:
        lines.append(f"{INVALID_PREFIX}{problem}")
    for r in trace.records:
        parts = [f"seq={r.seq}", f"ev={r.event}"]
        if r.flags:
            parts.append("flags=" + ",".join(sorted(r.flags)))
        for key in NUMBER_FIELDS:
            value = getattr(r, key)
            if value or key in ("lock", "dir"):
                parts.append(f"{key}={value}")
        if any(r.pre):
            parts.append("pre=" + stamp_text(r.pre))
        if any(r.post):
            parts.append("post=" + stamp_text(r.post))
        lines.append(" ".join(parts))
    return "\n".join(lines) + "\n"


def parse_stamp(text):
    if "." not in text:  # shorthand for hand-written traces: one number for every word
        return (int(text),) * STAMP_WORDS
    words = tuple(int(word) for word in text.split("."))
    if len(words) != STAMP_WORDS:
        raise TraceError(f"a stamp has {STAMP_WORDS} words: {text}")
    return words


def _split_fields(line):
    fields = {}
    for part in line.split():
        key, separator, value = part.partition("=")
        if not separator:
            raise TraceError(f"not a key=value field: {part}")
        fields[key] = value
    return fields


def _parse_flags(names):
    flags = frozenset(filter(None, names.split(",")))
    for name in flags:
        if name not in FLAG_BITS:
            raise TraceError(f"unknown flag {name}")
    return flags


def _record_values(line, default_seq):
    """The constructor arguments of the Record that one text line stands for."""
    fields = _split_fields(line)
    event = fields.pop("ev")
    if event not in EVENT_CODES:
        raise TraceError(f"unknown event {event}")
    values = {"seq": default_seq, "event": event}
    if "seq" in fields:
        values["seq"] = int(fields.pop("seq"))
    values["flags"] = _parse_flags(fields.pop("flags", ""))
    for key in NUMBER_FIELDS:
        if key in fields:
            values[key] = int(fields.pop(key))
    for key in ("pre", "post"):
        if key in fields:
            values[key] = parse_stamp(fields.pop(key))
    if fields:
        raise TraceError("unknown field " + ", ".join(sorted(fields)))
    return values


def parse_text(text):
    lines = text.splitlines()
    if not lines or lines[0] != TEXT_HEADER:
        raise TraceError("not a bfs-exall-trace text, the first line must be " + TEXT_HEADER)
    records, problems = [], []
    for number, line in enumerate(lines[1:], 2):
        if not line.strip():
            continue
        if line.startswith("#"):
            if line.startswith(INVALID_PREFIX):
                problems.append(line[len(INVALID_PREFIX):])
            continue
        try:
            values = _record_values(line, len(records))
        except (KeyError, ValueError, TraceError) as error:
            raise TraceError(f"line {number}: {error}") from error
        records.append(Record(**values))
    return Trace(records, problems)


def load(path):
    data = Path(path).read_bytes()
    if data.startswith(TEXT_HEADER.encode("ascii")):
        return parse_text(data.decode("ascii"))
    return decode_binary(data)
