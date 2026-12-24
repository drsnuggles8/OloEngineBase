"""Offline tests of .claude/hooks/claude-stop-check.py: what the end-of-turn check may leave out."""

from __future__ import annotations

import importlib.util
import io
import os
import shutil
import subprocess
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("claude_stop_check", REPO / ".claude/hooks/claude-stop-check.py")
check = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(check)

SUITE_FILE = {
    "kestrel-package-tests": "scripts/test_kestrel_package.py",
    "fleet-tests": ".claude/scripts/fleet.py",
    "stop-check-tests": ".claude/scripts/test_stop_check.py",
    "codex-adapter-tests": ".claude/mods/codex/codex.ts",
}

# Files a slow suite reads, seen by tracing its opens (2026-12-23). A suite whose `files:` pattern
# misses one of these is left out after a change that can break it.
READS = {
    "kestrel-package-tests": [
        "scripts/test_kestrel_package.py",
        "scripts/steam/Build-KestrelPlaytest.ps1",
        "scripts/steam/KestrelPackage.psm1",
        "scripts/steam/RunBenchmark.cmd",
    ],
    "fleet-tests": [
        ".claude/fleet/models.json",
        ".claude/scripts/fleet_gpu.py",
        ".claude/scripts/fleet_inbox_hook.py",
        ".claude/scripts/lock-status.ps1",
        ".claude/scripts/sync_umbrella_checklists.py",
        ".claude/scripts/test_fleet_gpu.py",
        ".claude/scripts/testdata/ledger_2026-11-30.json",
        ".claude/scripts/worktree_status.py",
        ".claude/skills/start-work/SKILL.md",
        "AGENTS.md",
        "docs/process/model-guidelines.md",
        "docs/process/stage-goals.md",
        "docs/process/task-loop.md",
    ],
    "stop-check-tests": [
        ".claude/hooks/claude-push-format-guard.py",
        ".claude/hooks/claude-stop-check.py",
        ".claude/scripts/test_stop_check.py",
        ".github/workflows/pre-commit.yml",
    ],
    "codex-adapter-tests": [
        ".claude/mods/codex/adapter.mts",
        ".claude/mods/codex/tests/adapter.test.ts",
        ".claude/mods/olo-command-guards/hooks/guards.ts",
    ],
}


class StopCheck(unittest.TestCase):
    template: Path

    @classmethod
    def setUpClass(cls) -> None:
        folder = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        cls.addClassCleanup(folder.cleanup)
        cls.template = cls.root = Path(folder.name).resolve()
        cls.make_repo(cls)

    def setUp(self) -> None:
        folder = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve() / "repo"
        shutil.copytree(self.template, self.root)
        self.runs: list[str] = []  # SKIP of every pre-commit run
        self.code = 0
        self.during = lambda: None

    real_run = staticmethod(subprocess.run)

    def make_repo(self) -> None:
        self.git(self, "init", "-q", "-b", "master")
        self.git(self, "config", "user.name", "t")
        self.git(self, "config", "user.email", "t@example.invalid")
        self.git(self, "config", "core.autocrlf", "false")
        self.write(self, check.CONFIG, (REPO / check.CONFIG).read_text(encoding="utf-8"))
        self.write(self, "main.cpp", "int a;\n")
        for name in SUITE_FILE.values():
            self.write(self, name, "1\n")
        self.commit(self)

    def git(self, *args: str) -> None:
        self.real_run(["git", *args], cwd=self.root, check=True, capture_output=True)

    def commit(self) -> None:
        for command in (["add", "-A"], ["commit", "-q", "-m", "c"]):
            self.real_run(["git", *command], cwd=self.root, check=True, capture_output=True)

    def write(self, name: str, text: str) -> None:
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8", newline="\n")

    def turn(self, **env: str) -> int:
        """One end of a turn. Returns how many times pre-commit ran."""

        def run(argv, **options):
            if argv[0] != "pre-commit":
                return self.real_run(argv, **options)
            self.assertEqual(argv[1:], ["run", "--all-files"])
            self.runs.append(options["env"].get("SKIP", ""))
            self.during()
            return subprocess.CompletedProcess(argv, self.code)

        before, real_which, here = len(self.runs), check.shutil.which, os.getcwd()
        clean = {k: v for k, v in os.environ.items() if k != "SKIP" and not k.startswith("GIT_")}
        os.chdir(self.root)
        try:
            with (
                mock.patch.dict(os.environ, {**clean, **env}, clear=True),
                mock.patch.object(check.subprocess, "run", run),
                mock.patch.object(check.shutil, "which", lambda n: n if n == "pre-commit" else real_which(n)),
                mock.patch.object(check, "tools_digest", lambda: self.tools),
                redirect_stdout(io.StringIO()),
            ):
                self.assertEqual(check.main(), self.code if len(self.runs) > before else 0)
        finally:
            os.chdir(here)
        return len(self.runs) - before

    tools = "t1"

    def test_an_unchanged_tree_runs_once(self) -> None:
        self.assertEqual([self.turn(), self.turn(), self.turn()], [1, 0, 0])
        self.assertEqual(self.runs, [""])

    def test_every_kind_of_change_runs_again(self) -> None:
        self.turn()
        changes = {
            "edited": lambda: self.write("main.cpp", "int b;\n"),
            "edited again, same status": lambda: self.write("main.cpp", "int c;\n"),
            "staged": lambda: self.git("add", "main.cpp"),
            "untracked": lambda: self.write("new dir/ä b.cpp", "int d;\n"),
            "untracked edited": lambda: self.write("new dir/ä b.cpp", "int e;\n"),
            "committed": self.commit,
            "deleted": lambda: (self.root / "main.cpp").unlink(),
            "merge base moved": lambda: self.git("update-ref", "refs/remotes/origin/master", "HEAD"),
        }
        for name, change in changes.items():
            with self.subTest(name):
                change()
                self.assertEqual([self.turn(), self.turn()], [1, 0])

    def test_a_change_taken_back_needs_no_run(self) -> None:
        self.turn()
        self.write("main.cpp", "int b;\n")
        self.write("main.cpp", "int a;\n")
        self.assertEqual(self.turn(), 0)

    def test_a_failed_run_never_counts_as_passed(self) -> None:
        self.code = 1
        self.assertEqual([self.turn(), self.turn()], [1, 1])
        self.code = 0
        self.assertEqual([self.turn(), self.turn()], [1, 0])

    def test_a_file_edited_during_the_run_is_checked_next_time(self) -> None:
        self.during = lambda: self.write("main.cpp", "int late;\n")
        self.turn()
        self.during = lambda: None
        self.assertEqual([self.turn(), self.turn()], [1, 0])

    def test_a_slow_suite_runs_only_when_its_files_changed(self) -> None:
        self.assertEqual(sorted(SUITE_FILE), sorted(check.SLOW_SUITES))
        self.turn()
        self.write("main.cpp", "int b;\n")
        self.turn()
        self.assertEqual(self.runs[-1], ",".join(check.SLOW_SUITES))
        for suite, name in SUITE_FILE.items():
            with self.subTest(suite):
                self.write(name, "2\n")
                self.turn()
                self.assertEqual(self.runs[-1].split(","), [s for s in check.SLOW_SUITES if s != suite])

    def test_a_slow_suites_pattern_names_every_file_it_reads(self) -> None:
        config = (REPO / check.CONFIG).read_text(encoding="utf-8")
        self.assertEqual(sorted(READS), sorted(check.SLOW_SUITES))
        for suite, names in READS.items():
            for name in names:
                with self.subTest(suite=suite, name=name):
                    self.assertRegex(name, check.suite_pattern(config, suite))

    def test_a_suite_skipped_for_several_turns_still_sees_its_change(self) -> None:
        self.turn()
        for text in ("int b;\n", "int c;\n"):
            self.write("main.cpp", text)
            self.turn()
        self.write(SUITE_FILE["fleet-tests"], "2\n")
        self.write("main.cpp", "int d;\n")
        self.turn()
        self.assertNotIn("fleet-tests", self.runs[-1])

    def test_a_suite_that_failed_runs_again_beside_an_unrelated_change(self) -> None:
        self.turn()
        self.write(SUITE_FILE["fleet-tests"], "broken\n")
        self.code = 1
        self.turn()
        self.write("main.cpp", "int b;\n")
        self.turn()
        self.assertNotIn("fleet-tests", self.runs[-1])

    def test_new_tools_or_a_new_config_run_every_suite(self) -> None:
        self.turn()
        self.tools = "t2"
        self.turn()
        self.assertEqual(self.runs, ["", ""])
        self.write(check.CONFIG, (self.root / check.CONFIG).read_text(encoding="utf-8") + "# x\n")
        self.turn()
        self.assertEqual(self.runs, ["", "", ""])

    def test_a_run_with_the_callers_own_skip_is_not_recorded(self) -> None:
        self.assertEqual(self.turn(SKIP="clang-format"), 1)
        self.assertEqual(self.turn(), 1)

    def test_when_in_doubt_everything_runs(self) -> None:
        self.turn()
        record = self.root / ".git" / check.RECORD
        good = record.read_text(encoding="utf-8")
        for broken in ("", "[]", "{}", '{"tree": 1}', good[:-9]):
            with self.subTest(broken[:12]):
                record.write_text(broken, encoding="utf-8")
                self.assertEqual(self.turn(), 1)
                self.assertEqual(self.runs[-1], "")
        self.write(check.CONFIG, "repos: []\n")
        self.assertEqual([self.turn(), self.turn()], [1, 1])

    def test_a_nested_repository_is_a_doubt(self) -> None:
        shutil.copytree(self.template, self.root / "nested")
        self.assertEqual([self.turn(), self.turn()], [1, 1])

    def test_a_push_and_ci_leave_nothing_out(self) -> None:
        guard = (REPO / ".claude/hooks/claude-push-format-guard.py").read_text(encoding="utf-8")
        workflow = (REPO / ".github/workflows/pre-commit.yml").read_text(encoding="utf-8")
        self.assertIn('["pre-commit", "run", "--all-files"]', guard)
        self.assertIn("pre-commit run --all-files", workflow)
        for text in (guard, workflow):
            self.assertNotIn("SKIP", text)
            self.assertNotIn("stop-check", text)


if __name__ == "__main__":
    unittest.main()
