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

`.codacy/codacy.config.json` holds the local pattern set. It starts from the tools and patterns of
Codacy's default coding standard (`codacy-analysis init --default`), which is the standard this
repository uses on Codacy. The repository's exact pattern list needs an API token
(`init --remote`), so the set was calibrated on 7 December 2026 against the 569 findings that
Codacy's public issue search reports for `main`. Patterns that report findings locally but none on
Codacy are disabled (among them `Lizard_ccn-minor`, `cppcheck_missingInclude`, pydocstyle and
pycodestyle), and patterns Codacy reports that the default lacks are enabled
(`Lizard_nloc-medium`, the Flawfinder and Opengrep `memcpy` rules). RuboCop, Brakeman, PMD and
ESLint are left out: the repository has no Ruby, Java or JavaScript sources beyond a Homebrew
formula, and CLI 0.35.0 reinstalls RuboCop on every run. A finding the server would raise for a
pattern without any occurrence on `main` can therefore still be missed locally. Codacy does not
analyze `**/release/**` (it reports nothing under `tools/release`), so the local set excludes it
too; the patterns Codacy raised on the pull request that introduced this check (Bandit B404 and
B607, Opengrep `dangerous-subprocess-use-audit`) are enabled. Codacy's public pull request issue
list (`/api/v3/analysis/organizations/gh/metaneutrons/repositories/BFS/pull-requests/<n>/issues`)
shows which patterns a server run raised and is the input for further calibration.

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
