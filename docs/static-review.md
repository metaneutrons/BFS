# Static-analysis review

Scope: PR #12, reviewed against the 34 added Codacy findings at commit
`5f6fa492280fa3f1bc9d73e6de0d060a61145978`. This document records dispositions,
not milestone acceptance or a claim that all possible defects have been found.

## Corrections

- Replace unbounded snapshot-name length checks with a bounded scan. A
  nonterminated maximum-sized name is rejected by create and lookup tests.
- Share mount/recovery initialization, separating namespace trees, refcounts
  and root validation. Recovery now applies the same inode-number validation.
- Separate pending-block reclamation into batch, shared-reference and range
  operations. Validate pending count against capacity and allocation arithmetic;
  a corrupt-count regression verifies rejection and the recovery latch.
- Separate extent rollback and snapshot reference restoration from their main
  operations; collect utilization counters in a context and use the existing
  child accessor. Split the large-reclamation test's repeated setup.

These address the one Flawfinder string finding and seven Lizard findings
(six function-length findings and the utilization walk's parameter count).
No project-wide metric threshold has been raised.

## Reviewed false positives

Eight bounded copies were independently reported by Flawfinder and Opengrep:

| Location | Bounds evidence |
| --- | --- |
| `btree.c`, two copies in `child_bounds` | `tree_shape_valid` bounds key size by `BFS_MAX_KEY_SIZE`; both destination arrays have that size; parents are validated before descent. |
| `fs.c`, pending-buffer growth | Old count is checked against old capacity; new slots exceed capacity; multiplication is checked before allocation. |
| `namespace.c`, deletion-vector growth | Count equals old capacity; checked doubling allocates the larger destination. |
| `namespace.c`, comment key | The 79-byte limit is checked before copying into an 80-byte destination and adding a terminator. |
| `txn.c`, reclamation batch | Count is checked against source capacity and `SIZE_MAX`; destination allocation and copy use the same size. |
| `test_cache.c`, two BIO transfers | The BIO contract supplies a full block; source/destination rows have exactly that size and the row index is checked. |

The block copies of B-tree entries in leaf and internal splits and in leaf
merges (`btree.c`) are annotated the same way: their counts come from validated
nodes and never exceed the node capacity, and source and destination are whole
node buffers of the tree.

Each copy has a local proof comment and call-scoped annotations. The Opengrep
annotation names only `c_buffer_rule-memcpy-CopyMemory`; other rules remain
enabled. Flawfinder's separate `execl` finding in `test_fsck.c` is also local:
the test executes a fixed build-directory binary with constant arguments and
without a shell, intentionally testing the actual fsck command.

Six Cppcheck header-member findings ignore implementation-file accesses:
`last_error`, allocator `error`, free-sink `reserve`, both
`recovery_generation` members and `has_snapshots`. Each declaration names its
consumer and suppresses only `unusedStructMember`. These fields must remain.

Three reported Cppcheck `redundantAssignment` findings in hardware-failure tests
miss reads through the installed BIO callbacks. Resetting the BIO or fault
countdown is required before verification/recovery. Matching restoration sites
are annotated individually; the fault injection is not removed. An equivalent
callback-related restoration in the corruption tests is documented likewise.

No analyzer, rule, source directory or security category has been disabled.
Changes to a guarded operation invalidate its recorded bounds proof and require
review of the annotation. Live Codacy results, local analyzer results and
regression evidence are recorded on the milestone issue, not inferred here.

## Additional fault-path review

- Partial writes previously generated a new checksum over retained corrupt
  bytes. Read and read-modify-write now share CRC validation. The regression
  fails before the fix and covers partial overwrite, truncation, unchanged
  mapping/data and a permitted full-block replacement.
- A persistent device failure could also break namespace rollback without
  latching an error. The pre-fix regression resumes with `recovery_error == 0`;
  the corrected path rejects subsequent mutations/sync and preserves the
  committed comment after remount.
- Failed extent-remap rollback marks ownership uncertain; callers must recover
  rather than free a replacement that may still be referenced. A persistent
  write-failure regression covers failed replacement and restoration inserts.

## Amiga integration review

PR #13 introduced 25 Codacy findings at `c722e8c`. Each is reviewed separately;
the quality threshold remains unchanged.

- Split path-directory traversal from BSTR decoding and result copying. During
  review, a failed parent lookup was found to fall back to the root silently.
  Only an explicit traversal above the root now stays at root; other lookup
  errors propagate. The guest `path_45` group exercises relative parent paths,
  volume-prefix reset, and missing/non-directory intermediates. It does not
  claim to inject device I/O faults into DOS path traversal.
- Move the ExAll match-pattern buffer into the owner of its control object, so
  the control never retains the address of an expired local array.
- The Python runner accepts a nonempty argv list, resolves the executable and
  calls it without a shell. Its command is an operator-controlled local CLI
  argument, never guest input. Call-scoped Bandit/Opengrep annotations record
  that intentional trust boundary. The aggregate test invokes the fixed script
  using `/bin/bash`; no command string is constructed.
- `amiga_bio.removable` is used by the device change-state check; its header-only
  unused-member finding is annotated individually.
- Eight newly reported handler copies have explicit bounds proofs: allocated
  BSTR length plus two bytes; 256-byte name destinations with uint8 lengths;
  bounded volume names; two FIB quadwords checked with a static assertion; and
  caller-owned MorphOS ABI quadwords. AmigaOS has no process memory isolation:
  packet callers must supply valid storage of the documented ABI size. The
  handler rejects absent and misaligned quadword pointers, but cannot prove
  that arbitrary caller addresses designate allocated memory.

All copy annotations apply only to Flawfinder's individual call and Opengrep's
`c_buffer_rule-memcpy-CopyMemory` rule. Cleanup functions in the optional emulator
launchers are invoked by their adjacent EXIT traps; local ShellCheck annotations
cover the old and new analyzer names for this indirect-call false positive.

## ExAll trace instrument

PR #117 added 28 Codacy findings at commit `6c84bacf`. Each is reviewed separately;
no threshold, analyzer, rule or directory is changed.

Corrected in the code, with no change of behaviour:

- `tools/exall_trace.py` held 636 lines of code and five functions over the length or
  complexity limits (`classify`, `simulate`, `parse_text`, `main` and `report`). It is now the command line over five modules (`exall_trace_format`, `_classify`,
  `_analysis`, `_report`, `_check`); no function has more than 28 lines. The output of every
  command over the 17 committed traces, the classes, the JSON and the comparisons, is
  byte-identical to the output before the split, and the golden traces are unchanged.
- One defect came to light in the split: a text trace with a word that is not `key=value`
  raised an uncaught `ValueError`. It is now a `TraceError` that names the line, with a test.
- The `assert` that checks the two struct sizes is an explicit check that raises at import.
- `main` of `bfs-trace-capture.c` (81 lines) is split into argument reading, the capture loop,
  the Workbench probes and the `.done` file; the longest function has 25 lines. The scope of
  `line` narrowed with it.
- The match pattern of `trace_exall` in `bfs-test.c` is a static buffer next to the ExAll
  buffer. Narrowing the scope of the local array, as Cppcheck suggested, would leave the
  control object with the address of an expired array for the rest of the pass.
- The three `strlen` calls in `bfs-trace-image.c` are a bounded scan (`strnlen` to
  `BFS_NAME_MAX`); a text without a terminator stops the build with `BFS_ERR_NAME_TOO_LONG`.
  The image is bit-identical to the one before.
- The test helper `Builder.call` lost its parameter `stamp_after`: its only user passed the
  default. The dummy secret of `test_fetch_amiga_assets.py` is drawn at random per run, which
  also makes the check that no value is printed independent of a constant.

Reviewed false positives, annotated per call or member:

| Location | Evidence |
| --- | --- |
| `trace.c`, header copy in `bfs_trace_ring_drain` | `bytes >= sizeof(header)` is checked on entry; the destination receives the header and nothing else. |
| `test_trace_ring.c`, two copies in `drain` | `room` is limited to `DRAIN_ROOM`, the capacity of the local buffer, and the record count to `room`; the callers' arrays hold at least `room` records. |
| `trace.h`, five members of `bfs_trace_ring_t` | The ring functions in `trace.c` read and write all of them; the header alone shows no access. Only `unusedStructMember` is suppressed, member by member. |

The copy annotations follow the rule above: Flawfinder's single call and Opengrep's
`c_buffer_rule-memcpy-CopyMemory` only.

## 68k PC profiler

Reviewed false positives, annotated per call:

| Location | Evidence |
| --- | --- |
| `pc-profile-report.py`, `subprocess.run` of `m68k-amigaos-nm` and `m68k-amigaos-objdump` | The executable comes from `shutil.which` for a fixed tool name; the arguments are a list (no shell) holding a fixed option and a file path the operator passed or the link map names. Opengrep's `dangerous-subprocess-use-tainted-env-args` and `dangerous-subprocess-use-audit` are suppressed on these two calls only, as in `release_integrity.py`. |
