# BFS ExAll trace: the instrument, the scenarios and the capture

Decision state: the measurement instrument for the hit-rate question of the
[ExAll result cache plan](../plans/bfs-exall-result-cache-v1.md) is built and checked. No
real-use data exists yet. The plan's definitions, decision rule and thresholds
are unchanged; they were accepted on 23 October 2026 and are fixed.

This replaces the first kit ([report](bfs-exall-hit-rate-measurement-2026-10-23.md)), which
counted inside the handler and delivered sums that could not be recomputed. How the trace works,
what it records and how it is classified is in [docs/exall-trace.md](../exall-trace.md); the
files of the checks are in
[the evidence directory](evidence/bfs-exall-trace-2026-12-01/).

## What was built

- `BFS_TRACE`: one 96-byte record per event in a ring, drained by two read-only packets. The
  handler decides nothing.
- A classifier on the host (`tools/exall_trace.py`) with 50 tests, among them golden traces with
  hand-derived expectations, including the thirteen passes of the first kit's scripted run.
- Eight scenarios as cases of `bfs-test`, run in FS-UAE on the AROS ROM as a step of the CI job
  `integration-test`, twice from scratch, with hand-derived expectations for every pass.
- One FS-UAE configuration generator for CI, scenarios and capture.
- An optional CI job for the same scenarios on a Kickstart from a private bucket.
- `make exall-capture`, a local capture with a Workbench from the AmigaOS 3.2 disks.

## What was checked, and the result

**Release builds are untouched.** `make release` on origin/main (`ba3bc5a3`) and on the branch gives
byte-identical `bfshandler.020`, `.030`, `.040`, `.060`, `.080`, `bfs` and `bfs-test`. The 68040
handler is `e2e274bb...`, the SHA-256 pinned since the bound. Main has not moved the handler.

**The scenarios give the classes derived from the plan.** All eight scenarios (120 passes in all)
match their expectations on the AROS ROM and on Kickstart 3.2. The expectations were written
before the first run. The first run matched seven of eight; the mismatch was my image, not an
expectation: the scenario that changes a folder wrote its changes into the folder another scenario
lists. The image got an empty folder for such changes, and no expectation was changed.

**Determinism, measured.**

- The image: built twice on an arm64 Mac and once on x86-64 Linux, the same SHA-256
  (`34f56c50...d98bc`). The tool writes through the core API with no clock and a fixed order.
- The traces: three runs of everything from scratch on AROS and two on Kickstart on the Mac, two
  each on the Linux machine: every trace has the same SHA-256 in every run, and the Mac and the
  Linux machine agree byte for byte, on both ROMs. That the emulator depends only on script and
  image is therefore measured for FS-UAE 3.2.35 on two operating systems and two processors, not
  assumed. It is not measured for the FS-UAE that Ubuntu's package manager installs in the CI job:
  the job compares two runs of its own, and the expectations are classes, which do not depend on
  the exact trace.
- The image after a run is not identical between runs. Two of 8,192 blocks differ, both nodes of a
  tree; in every record of a node the same 16-bit field differs by the same amount (100 units, two
  seconds of ticks), and the node's checksum with it. That is what a clock does: the guest's file
  times come from the emulated clock, which FS-UAE takes from the host. The trace does not depend
  on it, and no determinism of the image after a run is claimed.

**AROS against Kickstart.** The classes of all 120 passes are identical. The traces of the first
three scenarios (the thirteen passes, fourteen levels, 600 entries) are byte-identical. The packet
use differs in one scenario, which is a finding about the ROMs and not a failure: in `tracemod_63`,
the scenario that copies, renames and deletes files, AROS's dos.library makes 8 locks (three
`ParentDir`, two `DupLock`, three `Lock`) and releases them, where Kickstart makes one. I did not isolate
whether `Rename`, `DeleteFile` or both cause it; the creation of files in the first scenario does not.
The lock numbers of the later scenarios shift with it, which is why their hashes differ between the
ROMs.

**The capture route works, checked without the screen.** `make exall-capture CAPTURE_ARGS=--selftest`
boots a Workbench from the AmigaOS 3.2 CD image, lists a directory from the shell, has the Workbench
open a drawer through its ARexx port, ends the capture from the host and requires a valid,
complete trace with the Workbench program running and a complete pass over the drawer's twelve
entries. It passes with the final script (earlier runs failed for the reasons below). The Workbench did not start at
first. Logging the boot step by step showed three lines of the floppy startup sequence that cannot
work from a folder (`AddBuffers` on an empty `DF0:`, `CPU CHECKINSTALL`, `BindDrivers`), and the
display of the emulator, shown by running it inside a virtual X display on the Linux machine (FS-UAE's
screenshot key was pressed there; the image I read is a capture of that virtual display, which holds
nothing of any real screen), showed the last block: "Please insert a volume containing LIBS/workbench.library in any drive". Workbench
3.2 keeps only stubs of `icon.library` and `workbench.library` in the ROM; the Workbench disk does
not carry the libraries, the Install disk does. The first kit's Workbench most likely failed for the
same reason: with requesters suppressed it failed with "invalid resident library", and its minimal
system folder had neither library on disk.

## What the checks showed about the question

- The Workbench listed the drawer with `ExNext`, 12 entries and a final call, and made no ExAll
  call. One drawer is not evidence of real use. It is the reason to take the plan's reading
  rule 4 seriously (if ExNext lists at least 60 % of all entries, an ExAll cache serves the
  minority) before any real-use number is read.
- The first kit had found that none of the commands of its minimal system (`Dir`, `List`, `Copy`,
  `Delete` and the others) lists with ExAll. The Workbench is the other big client of directory
  listings, and in this one observation it does not use ExAll either.

## What I could not check

- **The GitHub jobs have not run.** The steps and the job `kickstart-lane` were checked with
  actionlint and by running their commands locally; the first real run is this pull request.
- **The bucket.** `tools/fetch-amiga-assets.sh` was tested against a stand-in on localhost: the
  request it signs (AWS4-HMAC-SHA256, region, the payload header), the hash check, the deleted
  partial file, that no value appears in any output. Whether Hetzner Object Storage accepts that
  request is not known until the variables exist. Credentials were not requested and not entered.
- **A key that can only read.** Whether Hetzner can restrict a key to GET on one bucket I do not
  know; if not, the bucket belongs in a project of its own.
- **The environment `amiga-assets`.** Its branch policy decides who gets the keys; the job runs on
  pushes to `main` and by hand only, because a pull request would be refused by a policy limited to
  `main`.
- **A human session.** The capture was run by its self-test, not by a person at the window.
  The Return-to-stop route is the one the self-test uses (the host makes the stop file), but
  nobody has pressed Return yet.
- **Other FS-UAE versions** (see above).

## Open points

- Whether keeping a licensed Kickstart ROM in a private bucket for the project's own tests is
  permitted is a legal question that is not decided here.
- Fabian uploads the files and sets the variables and secrets; see `emulator-test/README.md`,
  "Licensed files". `BFS_ASSETS_REQUIRED` should be set to `true` once the lane has run green.
- The Workbench ADFs of the AmigaOS 3.2 CD are not in the bucket. The capture reads them from
  `BFS_WORKBENCH_ISO` or `BFS_WORKBENCH_ADF_DIR`; pins for them can be added to
  `tools/amiga-assets.pins` when they are uploaded.

## Update, 2 December 2026

- The bucket is Cloudflare R2, not Hetzner Object Storage; the statements about Hetzner above
  are superseded. The environment `amiga-assets` exists with its variables and secrets, and the
  Kickstart ROM and the two Workbench disks are uploaded. The uploader read the disks back and
  checked them by SHA-256; I did not repeat that against the bucket.
- I checked the pins of the two disks against the CD image `AmigaOS3.2CD.iso`: `ADF/Workbench3.2.adf`
  and `ADF/Install3.2.adf` have the pinned SHA-256 and 901,120 bytes each. They are in
  `tools/amiga-assets.pins`, and `make exall-capture` fetches them when no ISO or folder is named.
- Not checked: a download from R2 itself. `tools/fetch-amiga-assets.sh` was run against a
  stand-in on localhost only, and I have no access values.
