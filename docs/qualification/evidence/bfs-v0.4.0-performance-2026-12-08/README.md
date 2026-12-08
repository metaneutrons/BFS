# Evidence: BFS v0.4.0 performance series, 8 December 2026

- `results/`: the BFS and PFS3 result TSVs of all 32 starts, named
  `rel-<handler>-<round>-<order>.<fs>.tsv`. Every start passed
  `emulator-test/verify-bench-results.sh` in `compare` mode.
- `summarize.py`: computes the table of the report from `results/`.
- `summary.md`: its output.
- `source-identities.sha256`: the measured handlers and the guest benchmark.

ROM, Workbench and PFS3 files of the guest are licensed and not included.
