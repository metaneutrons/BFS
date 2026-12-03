# ExAll event trace evidence

The results of building and checking the trace instrument of
[docs/exall-trace.md](../../../exall-trace.md), for the report
[bfs-exall-trace-2026-12-01.md](../../bfs-exall-trace-2026-12-01.md). Nothing here is evidence of
real use: the scenarios are scripted, and the one capture is a self-test.

- `release-identity.txt`: the release binaries of origin/main and of the branch, byte for byte,
  and the SHA-256 of the trace handler and guest all runs used. Checked at `a3b56c65`; later
  commits touch only documentation and evidence.
- `aros-mac/`, `kickstart-mac/`: `emulator-test/trace-scenarios.sh --repeat 3` (AROS) and
  `--repeat 2` (Kickstart 3.2, 47.102) on an arm64 Mac, FS-UAE 3.2.35. `summary.txt` is the
  script's own account; `run1/` holds the decoded traces (`*.trace`), the classification
  (`*.report.txt`), the comparison with the hand-written expectations (`*.check.txt`) and the
  guest's log; every run has `SHA256SUMS` (the raw traces) and `image.sha256` (the image the
  runs started from, then the image after the run).
- `aros-cachy/`, `kickstart-cachy/`: the same on an x86-64 Linux machine, FS-UAE 3.2.35 inside
  Xvfb, `--repeat 2`, with the same handler and guest binaries and the same ROMs. Only the
  hashes are kept; the traces are the Mac's byte for byte.
- `compare-aros-kickstart.txt`: `exall_trace.py compare` of the two ROMs.
- `capture-selftest/`: the trace of `make exall-capture CAPTURE_ARGS=--selftest`: a Workbench
  booted from the disks of the AmigaOS 3.2 CD, a directory listed from the shell and a drawer
  opened through the Workbench.

The ROMs and disks are not here. The Kickstart is the file with SHA-256
`68f9d3a36c2866d054f41c29b600618642a4807dfb6bca7354d4879a36c9aa7c`; the AROS ROMs are the ones
`tools/install-aros-rom.sh` pins.
