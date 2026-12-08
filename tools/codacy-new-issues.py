#!/usr/bin/env python3
# SPDX-License-Identifier: MPL-2.0
"""Report Codacy findings that a commit adds relative to its base.

The Codacy server gates pull requests on new issues. This script approximates
that gate locally with the pinned Codacy Analysis CLI from tools/codacy: it
exports the base and the head commit with `git archive`, analyzes the files
that changed between them in both snapshots, and reports every finding of the
head that the base does not have. Line numbers are ignored, so moved code does
not count as new.

The working tree is never analyzed; only committed content counts. As a
lefthook pre-push command (`--pre-push`) it reads the refs being pushed from
standard input and checks each pushed commit.

Exit status: 0 without new findings, 1 with new findings, 2 on a setup or
analysis error.
"""

from __future__ import annotations

import argparse
import collections
import concurrent.futures
import json
import os
import re
import shutil
import subprocess  # nosec B404 - runs git and the pinned Codacy CLI only
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CLI = ROOT / "tools" / "codacy" / "node_modules" / ".bin" / "codacy-analysis"
CONFIG = Path(".codacy") / "codacy.config.json"
SETTINGS = [str(CONFIG), ".codacy.yml"]
ZERO_SHA = "0" * 40
# File-level metric findings whose message carries the measured value.
FILE_METRIC_PREFIX = "Lizard_file-"
# Only the changed files are exported, so an include or a sourced script
# outside them is missing locally while Codacy sees the whole tree.
EXPORT_ARTIFACTS = frozenset({
    "cppcheck_missingInclude",
    "cppcheck_missingIncludeSystem",
    "shellcheck_SC1091",
})
SETUP_HINT = "run `make codacy-setup` once (needs network access)"


class CheckError(Exception):
    """A setup or analysis failure that is not a finding."""


def clean_env(**extra: str) -> dict[str, str]:
    """Return the environment without Git's repository variables.

    Git hooks run with GIT_DIR and related variables set. Inherited by
    `git init` in an export directory, they would reinitialize the real
    repository (and mark it bare); every child process therefore gets an
    environment without them and finds its repository from its directory.
    """
    env = {key: value for key, value in os.environ.items() if not key.startswith("GIT_")}
    env.update(extra)
    return env


def git(*args: str) -> str:
    """Run git in the repository root and return its standard output."""
    result = subprocess.run(  # nosec B603 B607 - fixed git argv from PATH, no shell
        ["git", *args], cwd=ROOT, env=clean_env(), check=True,
        capture_output=True, text=True,
    )
    return result.stdout


def changed_paths(base: str, head: str) -> list[tuple[str | None, str]]:
    """Return (base path or None, head path) for files added or modified."""
    pairs: list[tuple[str | None, str]] = []
    out = git("diff", "--name-status", "-M", "--diff-filter=ACMR", base, head)
    for line in out.splitlines():
        fields = line.split("\t")
        status = fields[0][:1]
        if status in ("R", "C"):
            pairs.append((fields[1], fields[2]))
        elif status == "A":
            pairs.append((None, fields[1]))
        else:
            pairs.append((fields[1], fields[1]))
    return pairs


def export_tree(commit: str, target: Path, paths: list[str]) -> None:
    """Materialize paths of a commit in target without touching the checkout.

    Only the analyzed files and the Codacy configuration are exported, which
    keeps the check fast. Findings that depend on files outside this set,
    such as unresolved includes, appear in base and head alike and cancel out.
    The CLI expects a Git repository, so the export gets an empty one.
    """
    target.mkdir(parents=True)
    present = git("ls-tree", "-r", "--name-only", commit, "--", *paths).split() if paths else []
    if present:
        archive = subprocess.run(  # nosec B603 B607 - fixed git argv from PATH, no shell
            ["git", "archive", "--format=tar", commit, "--", *present],
            cwd=ROOT, env=clean_env(), check=True, capture_output=True,
        )
        subprocess.run(  # nosec B603 B607 - tar from PATH with fixed argv
            ["tar", "-xf", "-"], cwd=target, env=clean_env(), input=archive.stdout,
            check=True,
        )
    subprocess.run(  # nosec B603 B607 - git from PATH with fixed argv
        ["git", "init", "--quiet"], cwd=target, env=clean_env(), check=True
    )
    if not (target / ".git").is_dir():
        raise CheckError(f"git init did not create a repository in {target}")


def analyze(tree: Path, files: list[str], config: Path) -> dict:
    """Run the Codacy CLI over files in tree and return its JSON report."""
    report = tree.parent / f"{tree.name}.json"
    argv = [
        str(CLI), "analyze", str(tree), "--files", *files,
        "--config-file", str(config), "--output-format", "json",
        "--output", str(report), "--fail-if-missing", "--parallel-tools", "4",
        "--no-log", "--no-update-notifier",
    ]
    result = run_cli(argv, tree)
    # The CLI exits 1 when it found issues and 2 on errors or missing tools.
    if result.returncode not in (0, 1) or not report.exists():
        raise CheckError(f"Codacy CLI failed in {tree.name} (exit {result.returncode}):\n"
                         f"{result.stderr}{result.stdout}")
    return json.loads(report.read_text(encoding="utf-8"))


def run_cli(argv: list[str], cwd: Path) -> subprocess.CompletedProcess:
    """Run the pinned Codacy CLI without its network update check."""
    # The argv starts with the pinned CLI path; callers pass fixed options and file names.
    return subprocess.run(  # nosec B603 # nosemgrep: python.lang.security.audit.dangerous-subprocess-use-audit.dangerous-subprocess-use-audit
        argv, cwd=cwd, env=clean_env(CODACY_DISABLE_UPDATE_CHECK="1"),
        capture_output=True, text=True,
    )


def provision(files: list[str]) -> None:
    """Install the configured analyzers, then verify that none is missing."""
    install = run_cli([str(CLI), "analyze", str(ROOT), "--files", *files,
                       "--install-dependencies", "--output", os.devnull,
                       "--no-log", "--no-update-notifier"], ROOT)
    if install.returncode not in (0, 1):
        raise CheckError(f"analyzer installation failed:\n{install.stderr}{install.stdout}")
    inspect = run_cli([str(CLI), "analyze", str(ROOT), "--inspect",
                       "--output-format", "json", "--no-update-notifier"], ROOT)
    if inspect.returncode != 0:
        raise CheckError(f"analyzer inspection failed:\n{inspect.stderr}")
    missing = [tool["toolId"] for tool in
               json.loads(inspect.stdout)["capability"]["unavailable"]]
    if missing:
        raise CheckError(f"analyzers still unavailable: {', '.join(missing)}")
    print("codacy: all configured analyzers are available")


def issue_key(issue: dict, rename: dict[str, str]) -> tuple[str, str, str, str]:
    """Identify a finding independently of its line number.

    A file-level Lizard finding states the file's current size ("File has 988
    lines of code"), so every edit of a large file would change its message.
    Codacy keeps it as the same issue (PR #127 grew such a file without a new
    finding), so its numbers are dropped from the key. Crossing into a higher
    band is a different pattern and still counts as new.
    """
    path = issue.get("filePath", "")
    pattern = issue.get("patternId", "")
    message = " ".join(str(issue.get("message", "")).split())
    if pattern.startswith(FILE_METRIC_PREFIX):
        message = re.sub(r"\d+", "#", message)
    return (issue.get("toolId", ""), pattern, rename.get(path, path), message)


def new_issues(base: list[dict], head: list[dict], rename: dict[str, str]) -> list[dict]:
    """Return head findings beyond the matching base findings (a multiset)."""
    remaining = collections.Counter(issue_key(item, rename) for item in base)
    added = []
    for item in head:
        if item.get("patternId") in EXPORT_ARTIFACTS:
            continue
        key = issue_key(item, {})
        if remaining[key] > 0:
            remaining[key] -= 1
        else:
            added.append(item)
    return added


def check_commit(base: str, head: str) -> list[dict]:
    """Analyze one commit against its base and return the new findings."""
    pairs = changed_paths(base, head)
    if not pairs:
        return []
    with tempfile.TemporaryDirectory(prefix="bfs-codacy-") as tmp:
        work = Path(tmp)
        base_files = [old for old, _ in pairs if old]
        head_files = [new for _, new in pairs]
        export_tree(base, work / "base", [*SETTINGS, *base_files])
        export_tree(head, work / "head", [*SETTINGS, *head_files])
        config = work / "head" / CONFIG
        if not config.exists():
            # Branches cut before the configuration existed use the checkout's.
            config = ROOT / CONFIG
        if not config.exists():
            raise CheckError(f"{CONFIG} is missing in {head} and in the checkout")
        jobs = {"head": (work / "head", head_files)}
        if base_files:
            jobs["base"] = (work / "base", base_files)
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            futures = {name: pool.submit(analyze, tree, files, config)
                       for name, (tree, files) in jobs.items()}
            reports = {name: future.result() for name, future in futures.items()}
    rename = {old: new for old, new in pairs if old and old != new}
    base_issues = reports.get("base", {}).get("issues", [])
    return new_issues(base_issues, reports["head"].get("issues", []), rename)


def merge_base(head: str, upstream: str) -> str:
    """Return the merge base of head and upstream."""
    return git("merge-base", head, upstream).strip()


def pushed_commits(stdin_text: str) -> list[str]:
    """Return the local commits named in pre-push standard input."""
    commits = []
    for line in stdin_text.splitlines():
        fields = line.split()
        if len(fields) == 4 and fields[1] != ZERO_SHA:
            commits.append(fields[1])
    return commits


def report(head: str, issues: list[dict]) -> None:
    """Print the new findings of one commit."""
    for item in sorted(issues, key=lambda i: (i.get("filePath", ""), i.get("line", 0))):
        print(f"{item.get('filePath')}:{item.get('line')}: [{item.get('toolId')}] "
              f"{item.get('message')} ({item.get('patternId')})")
    print(f"codacy: {len(issues)} new finding(s) in {head[:12]}")


def parse_args(argv: list[str]) -> argparse.Namespace:
    """Parse the command line."""
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--head", default="HEAD", help="commit to check (default HEAD)")
    parser.add_argument("--base", help="base commit (default: merge base with --upstream)")
    parser.add_argument("--upstream", default="origin/main",
                        help="branch the base is derived from (default origin/main)")
    parser.add_argument("--pre-push", action="store_true",
                        help="read pushed refs from standard input (lefthook pre-push)")
    parser.add_argument("--setup", nargs="+", metavar="FILE",
                        help="install the analyzers needed for these sample files and verify")
    return parser.parse_args(argv)


def run(args: argparse.Namespace) -> int:
    """Check the requested commits and return the exit status."""
    if not CLI.exists():
        raise CheckError(f"Codacy CLI not installed: {SETUP_HINT}")
    if args.setup:
        provision(args.setup)
        return 0
    heads = pushed_commits(sys.stdin.read()) if args.pre_push else [args.head]
    found = 0
    for head in heads:
        sha = git("rev-parse", "--verify", f"{head}^{{commit}}").strip()
        base = args.base or merge_base(sha, args.upstream)
        if base == sha:
            continue
        issues = check_commit(base, sha)
        found += len(issues)
        report(sha, issues)
    return 1 if found else 0


def main(argv: list[str]) -> int:
    """Entry point."""
    if shutil.which("git") is None:
        print("codacy: git is required", file=sys.stderr)
        return 2
    try:
        return run(parse_args(argv))
    except (CheckError, subprocess.CalledProcessError) as error:
        print(f"codacy: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
