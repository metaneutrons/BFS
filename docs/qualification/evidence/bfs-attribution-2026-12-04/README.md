# Attribution evidence, 4 December 2026

Raw records of the attribution of `main` (`aabb2212`) in a Lima VM on the Mac.
See the [report](../../bfs-attribution-2026-12-04.md) and the
[scope](PILOT_SCOPE.md), which was fixed before each run.

## Layout

- `results/` is run 1: parts `rel` (8 starts, `attr-rel-*`) and `deep` (4
  starts, `attr-deep-*`), both complete and used, and `split` rounds 1 to 3
  (`attr-split-*`). Start 15 (`attr-split-3-bfs-first`) was rejected by the
  verifier; the series stopped there as the scope says, so part `splitd` never
  ran. The failed start and starts 13 and 14 are kept as a record and are not
  evaluated.
- `results2/` is run 2: parts `split` and `splitd` as new starts. `attempts.tsv`
  lists every attempt; the accepted ones are the directories directly in
  `results2/`, the rejected ones are unchanged in `results2/rejected/`.
  `calibration.tsv` has the host-speed workload before and after each attempt.
- `run-profile.sh` (run 1), `run-profile-2.sh` (run 2) and `launch-lima.sh`
  (stages the workspace in the VM). `run-profile.sh` and `run-profile-2.sh`
  were compared byte for byte (SHA-256) with the copies that ran in the VM.
- `runner-console.log`, `runner2-console.log`: the START, PASS and REJECTED
  lines of the two runs. `formatter-build.log`: the build of the host formatter
  in the VM; `results/formatter-identity.sha256` has its hash.
- `summarize.py` verifies every evaluated start with the strict repository
  verifier and writes `summary.json` and `tables.md`. It takes parts `rel` and
  `deep` from `results/` and the accepted starts of `split` and `splitd` from
  `results2/`.

## Retention

Each start keeps its protocols (`system/Results`), the receipts, RDB and
startup records and the logs. Format logs are kept as verified base64 text
(`encode-format-logs.py`). Not kept: licensed assets, the Kickstart ROM, PFS3,
all executables, the emulator configuration and the HDF images. The ROM,
PFS3 and the handlers are identified by hash in `results/input-identities.sha256`
and `results2/input-identities.sha256`.

The VM workspace held the `git archive` of `aabb2212` without
`docs/qualification` (368 files), listed in `source-identities.sha256`.
`results/source-check.before.log` and `results2/source-check.post.log` have
the checks before run 1 and after run 2. Run 1 stopped before its own final
check, so `results/checks-after-run2.log` repeats the check of the inputs and
the source after run 2: all 7 input hashes and all 368 source files match.
Run 1 does not have `input-check.post.log` and `source-check.post.log` for the
same reason.

The VM is `bfs-bench` (Lima 2.3.0, `vz`, Ubuntu 24.04 arm64). It was stopped
and not deleted after the runs.

From the repository root:

```sh
python3 docs/qualification/evidence/bfs-attribution-2026-12-04/summarize.py
```

The verifier needs `rg` and a Python of 3.11 or later in the path. Verify all
retained files from this directory with `shasum -a 256 -c SHA256SUMS`.
