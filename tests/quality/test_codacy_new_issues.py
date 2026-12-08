# SPDX-License-Identifier: MPL-2.0
"""Positive and counter probes for the comparison in tools/codacy-new-issues.py."""

import importlib.util
import os
from pathlib import Path
import subprocess  # nosec B404 - runs git for the export probes
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("codacy_new_issues",
                                              ROOT / "tools/codacy-new-issues.py")
CHECK = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(CHECK)


def finding(path, line, pattern="Prospector_pyflakes", message="f-string is missing placeholders"):
    return {"toolId": "Prospector", "patternId": pattern, "filePath": path,
            "line": line, "message": message}


def git_in(cwd, *args):
    subprocess.run(["git", *args], cwd=cwd, check=True, capture_output=True)  # nosec B603 B607


class NewIssueTests(unittest.TestCase):
    def test_finding_only_in_head_is_new(self):
        added = CHECK.new_issues([], [finding("a.py", 3)], {})
        self.assertEqual([finding("a.py", 3)], added)

    def test_moved_finding_is_not_new(self):
        self.assertEqual([], CHECK.new_issues([finding("a.py", 3)], [finding("a.py", 9)], {}))

    def test_second_identical_finding_is_new(self):
        head = [finding("a.py", 3), finding("a.py", 7)]
        self.assertEqual([finding("a.py", 7)], CHECK.new_issues([finding("a.py", 3)], head, {}))

    def test_renamed_file_keeps_its_findings(self):
        added = CHECK.new_issues([finding("old.py", 3)], [finding("new.py", 3)],
                                 {"old.py": "new.py"})
        self.assertEqual([], added)

    def test_changed_message_is_new(self):
        base = [finding("a.c", 1, "Lizard_nloc-medium", "f has 51 NLOC")]
        head = [finding("a.c", 1, "Lizard_nloc-medium", "f has 60 NLOC")]
        self.assertEqual(head, CHECK.new_issues(base, head, {}))

    def test_changed_file_size_is_not_new(self):
        message = "File has {} lines of code (threshold: 500)"
        base = [finding("a.c", 1, "Lizard_file-nloc-medium", message.format(977))]
        head = [finding("a.c", 1, "Lizard_file-nloc-medium", message.format(988))]
        self.assertEqual([], CHECK.new_issues(base, head, {}))

    def test_file_size_crossing_into_a_higher_band_is_new(self):
        base = [finding("a.c", 1, "Lizard_file-nloc-medium", "File has 990 lines of code")]
        head = [finding("a.c", 1, "Lizard_file-nloc-critical", "File has 1010 lines of code")]
        self.assertEqual(head, CHECK.new_issues(base, head, {}))

    def test_file_size_finding_in_a_new_file_is_new(self):
        head = [finding("b.c", 1, "Lizard_file-nloc-medium", "File has 600 lines of code")]
        self.assertEqual(head, CHECK.new_issues([], head, {}))

    def test_missing_file_findings_of_the_partial_export_are_ignored(self):
        head = [finding("run.sh", 4, "shellcheck_SC1091", "Not following: lib.sh"),
                finding("a.c", 2, "cppcheck_missingInclude", "Include file not found")]
        self.assertEqual([], CHECK.new_issues([], head, {}))

    def test_message_whitespace_is_ignored(self):
        base = [finding("a.py", 1, message="line  too\nlong")]
        head = [finding("a.py", 1, message="line too long")]
        self.assertEqual([], CHECK.new_issues(base, head, {}))


class PrePushInputTests(unittest.TestCase):
    def test_pushed_commits_skip_deleted_refs(self):
        zero = CHECK.ZERO_SHA
        text = (f"refs/heads/a {'1' * 40} refs/heads/a {zero}\n"
                f"(delete) {zero} refs/heads/b {'2' * 40}\n")
        self.assertEqual(["1" * 40], CHECK.pushed_commits(text))

    def test_malformed_lines_are_ignored(self):
        self.assertEqual([], CHECK.pushed_commits("garbage\n\n"))

    def test_empty_input_is_an_error(self):
        """Counter-probe: a hook runner that drops stdin must not pass the check."""
        with self.assertRaises(CHECK.CheckError):
            CHECK.pushed_commits("")


class ConfigurationTests(unittest.TestCase):
    def write(self, path, text):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    def test_base_configuration_wins_over_a_relaxed_head(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            self.write(work / "base" / CHECK.CONFIG, "strict")
            self.write(work / "head" / CHECK.CONFIG, "relaxed")
            self.assertEqual(work / "base" / CHECK.CONFIG, CHECK.select_config(work))

    def test_branch_without_base_configuration_uses_the_head(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            self.write(work / "head" / CHECK.CONFIG, "new")
            self.assertEqual(work / "head" / CHECK.CONFIG, CHECK.select_config(work))


class ExportTests(unittest.TestCase):
    def test_hook_environment_cannot_reach_the_real_repository(self):
        """Counter-probe for git init inheriting a worktree's GIT_DIR from a hook.

        With the inherited variable, git init reinitializes the shared
        repository and writes core.bare = true into its configuration.
        """
        with tempfile.TemporaryDirectory() as tmp:
            main = Path(tmp) / "main"
            git_in(None, "init", "--quiet", str(main))
            git_in(main, "-c", "user.name=probe", "-c", "user.email=probe@example.invalid",
                   "commit", "--quiet", "--allow-empty", "-m", "probe")
            git_in(main, "worktree", "add", "--quiet", "--detach", str(Path(tmp) / "wt"))
            config = main / ".git" / "config"
            before = config.read_text(encoding="utf-8")
            target = Path(tmp) / "export"
            hook_env = {"GIT_DIR": str(main / ".git" / "worktrees" / "wt")}
            with mock.patch.dict(os.environ, hook_env):
                self.assertNotIn("GIT_DIR", CHECK.clean_env())
                CHECK.export_tree("HEAD", target, [])
            self.assertEqual(before, config.read_text(encoding="utf-8"))
            self.assertTrue((target / ".git").is_dir())

    def test_export_contains_only_the_requested_paths(self):
        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp) / "export"
            CHECK.export_tree("HEAD", target, ["Makefile", "missing-file"])
            names = sorted(p.name for p in target.iterdir() if p.name != ".git")
            self.assertEqual(["Makefile"], names)


class UnusualNameTests(unittest.TestCase):
    NAMES = ["with space.py", "umlaut-\u00e4.py"]

    def test_changed_paths_and_export_keep_names_exactly(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            git_in(None, "init", "--quiet", str(repo))
            commit = ["-c", "user.name=probe", "-c", "user.email=probe@example.invalid",
                      "commit", "--quiet", "-m"]
            (repo / "old name.py").write_text("x = 1\n", encoding="utf-8")
            git_in(repo, "add", "-A")
            git_in(repo, *commit, "base")
            git_in(repo, "mv", "old name.py", "new name.py")
            for name in self.NAMES:
                (repo / name).write_text("y = 2\n", encoding="utf-8")
            git_in(repo, "add", "-A")
            git_in(repo, *commit, "head")
            with mock.patch.object(CHECK, "ROOT", repo):
                pairs = CHECK.changed_paths("HEAD~1", "HEAD")
                target = Path(tmp) / "export"
                CHECK.export_tree("HEAD", target, [new for _, new in pairs])
            expected = [("old name.py", "new name.py")] + [(None, name) for name in self.NAMES]
            self.assertCountEqual(expected, pairs)
            exported = sorted(p.name for p in target.iterdir() if p.name != ".git")
            self.assertEqual(sorted(["new name.py", *self.NAMES]), exported)


if __name__ == "__main__":
    unittest.main()
