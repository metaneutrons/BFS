# Contributing to BFS

## Development workflow

Create a focused branch from `main`. Use descriptive branch names such as `fix/cache-flush` or
`feat/fsck-repair`. Direct commits to `main` are intentionally blocked by the local hooks and by
GitHub's repository rules.

Install the local hooks and run the repository checks:

```sh
make setup
make repository-audit quality-gates
```

### Local Codacy check

Codacy blocks a pull request that adds a new issue. The pre-push hook approximates that gate
before the push: `tools/codacy-new-issues.py` exports each pushed commit and its merge base with
`origin/main`, analyzes the changed files in both with the Codacy Analysis CLI, and fails when the
commit adds a finding. Line numbers are ignored, so moved code does not count as new. Only
committed content is analyzed; uncommitted edits in the working tree have no effect. A run takes
about ten seconds.

Install the pinned CLI (`tools/codacy/package-lock.json`) and its analyzers once, with network
access:

```sh
make codacy-setup
```

The check then runs offline. `make codacy-check` runs it for `HEAD` by hand, and
`make codacy-check CODACY_BASE=<commit>` compares against another base. When the CLI is not set
up, the hook fails with a pointer to `make codacy-setup`. To push without the check, for example
on a machine without Node.js, skip only this command with `LEFTHOOK_EXCLUDE=codacy git push`
instead of `--no-verify`; the Codacy check in the pull request remains authoritative.

`.codacy/codacy.config.json` holds the local pattern set. It is the repository's configuration on
Codacy, fetched on 7 December 2026 with `codacy-analysis init --remote gh metaneutrons BFS` and an
API token (`CODACY_API_TOKEN` or a repository token in `CODACY_PROJECT_TOKEN`), with these local
deviations:

- RuboCop, Brakeman, PMD and ESLint are left out. The repository has no Java sources, its
  JavaScript lives only under the excluded qualification evidence, and its only Ruby file is a
  Homebrew formula; CLI 0.35.0 would also reinstall RuboCop on every run.
- Opengrep keeps only the rules for languages the repository contains (Python, C, shell, YAML,
  JSON, Ruby, Dockerfile, plus the generic and Codacy rule packs). The remaining rules cannot match
  and include C# rules that the local Opengrep cannot parse.
- The exclusions are the globs `**/release/**`, `docs/qualification/evidence/**` and
  `tools/codacy/package-lock.json` instead of the server's expanded list of ignored files. Codacy
  reports nothing under `tools/release`.
- `tools/codacy-new-issues.py` ignores `cppcheck_missingInclude`, `cppcheck_missingIncludeSystem`
  and `shellcheck_SC1091`, because only the changed files are exported and an include or sourced
  script outside them is missing locally.
- It compares file-level Lizard findings (`Lizard_file-…`) without the numbers in their message.
  The message states the file's current size, so every edit of a file above the threshold would
  otherwise count as new; Codacy keeps it as the same issue (#127 grew `src/core/dir.c` without a
  new finding). A function-level finding whose value changes still counts as new.
- Both sides are analyzed with the base commit's configuration, so a commit that relaxes or
  excludes a pattern cannot hide its own findings; the script says so when the configuration
  changes.

Known limits: findings that depend on files outside the exported set (cppcheck without an
unexported header's types or macros, checks that follow imports) can appear on Codacy only. A
branch stacked on another feature branch is compared with `origin/main`, so the lower branch's
findings count as new; pass `CODACY_BASE` to compare with the lower branch. Without forwarded
pre-push input the hook fails instead of passing.

After a pattern change on Codacy, refresh the file with the same command, `--dry-run` and the
deviations above. Codacy's public pull request issue list
(`/api/v3/analysis/organizations/gh/metaneutrons/repositories/BFS/pull-requests/<n>/issues`)
shows which patterns a server run raised and checks the local set against it.

The Amiga integration suite additionally requires FS-UAE and Internet access for its first,
checksum-verified AROS ROM download. Optional BFS/PFS3 benchmarks require legally obtained local
AmigaOS, PFS3, and DiskSpeed assets; see `emulator-test/README.md` for the local setup.

## Commits and pull requests

Substantial changes use a versioned plan in `docs/plans/`, linked to an epic and
milestone issues. Plans own requirements; issues own progress and acceptance
evidence. See [release readiness](docs/plans/release-readiness.md) and the
[format and cross-platform plan](docs/plans/cross-platform-development.md).

Commit messages and pull request titles must follow Conventional Commits. Accepted types are
`feat`, `fix`, `docs`, `style`, `refactor`, `perf`, `test`, `build`, `ci`, `chore`, and `revert`.
Use a lowercase optional scope, keep the subject at or below 100 characters, and mark breaking
changes with `!` plus a `BREAKING CHANGE:` footer.

Pull requests must explain the reason for the change, describe validation, and disclose any
remaining risk. All review conversations must be resolved before merging. The repository uses
squash merges, so the pull request title becomes the release-relevant commit subject on `main`.

Do not commit generated build output, downloaded tools, ROMs, Workbench files, or other binary
assets. CI downloads external tools by immutable identity and verifies them before use.
