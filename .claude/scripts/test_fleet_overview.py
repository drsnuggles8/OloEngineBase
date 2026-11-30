"""Offline tests for fleet.py's overview, baseline worktrees and backlog (#1891 items 13-15).

    python -m unittest discover -s .claude/scripts -p "test_fleet*.py"
"""

from __future__ import annotations

import io
import subprocess
import sys
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fleet  # noqa: E402
import worktree_status as ws  # noqa: E402

FEATURES = ["foliage-cost-hybrid-tlas-gl-1870-1840", "groom-rest-strand-build-off-main-thread-1839",
            "groom-short-coat-ambient-depth-1815"]


class IssueNumbersTest(unittest.TestCase):
    def test_trailing_numbers(self):
        self.assertEqual(fleet.issue_numbers("fleet-orchestrator-ledger-ci-review-1890-1891-1892"), [1890, 1891, 1892])
        self.assertEqual(fleet.issue_numbers("OloEngine-1870-1840-before"), [1870, 1840])
        self.assertEqual(fleet.issue_numbers("dog-coat-ambient-depth-recook"), [])
        self.assertEqual(fleet.issue_numbers("feature/x-2d-shapes"), [], "a short number is not an issue")


class BaselineTest(unittest.TestCase):
    """Item 14: `OloEngine-<n>-before` worktrees showed as `none`; their cleanup lived in the orchestrator's head."""

    def test_parent_by_issue_numbers(self):
        self.assertEqual(fleet.baseline_parent("OloEngine-1870-1840-before", FEATURES), "foliage-cost-hybrid-tlas-gl-1870-1840")
        self.assertEqual(fleet.baseline_parent("OloEngine-1839-before", FEATURES), "groom-rest-strand-build-off-main-thread-1839")
        self.assertIsNone(fleet.baseline_parent("OloEngine-1660-before", FEATURES), "parent worktree gone")
        self.assertIsNone(fleet.baseline_parent("OloEngine-1839-after", FEATURES))

    def cur(self, parent_status: str | None):
        trees = {"OloEngine-1839-before": {"kind": "detached", "status": "incomplete-dirty", "session": None}}
        if parent_status:
            trees["groom-rest-strand-build-off-main-thread-1839"] = {"kind": "feature", "status": parent_status,
                                                                     "landed": "merged-pr #1899", "session": None}
        cur = {"worktrees": trees, "prs": {}}
        fleet.label_baselines(cur)
        return cur

    def test_label_and_session_line(self):
        cur = self.cur("incomplete-open-pr")
        cur["holds"] = {}
        self.assertEqual(cur["worktrees"]["OloEngine-1839-before"]["baseline_for"], "groom-rest-strand-build-off-main-thread-1839")
        self.assertIn("OloEngine-1839-before: baseline for groom-rest-strand-build-off-main-thread-1839", fleet.session_lines(cur))
        self.assertEqual(fleet.baseline_rows(cur, {}), [])

    def test_cleanup_row_when_the_parent_merged(self):
        rows = fleet.baseline_rows(self.cur("completed"), {})
        self.assertEqual(len(rows), 1)
        self.assertTrue(rows[0].startswith("baseline-cleanup OloEngine-1839-before: baseline for groom-rest-strand"), rows)
        self.assertIn("git worktree unlock", rows[0])

    def test_parent_gone_uses_its_pr_state_and_closed_is_not_merged(self):
        cur = self.cur(None)
        merged = fleet.baseline_rows(cur, {"OloEngine-1839-before": {"number": 1899, "state": "MERGED"}})
        self.assertTrue(merged[0].startswith("baseline-cleanup OloEngine-1839-before: its parent PR #1899 merged"))
        closed = fleet.baseline_rows(cur, {"OloEngine-1839-before": {"number": 1899, "state": "CLOSED"}})
        self.assertTrue(closed[0].startswith("baseline-orphan OloEngine-1839-before: its parent PR #1899 closed UNMERGED"))
        self.assertEqual(fleet.baseline_rows(cur, {"OloEngine-1839-before": {"number": 1899, "state": "OPEN"}}), [])


class OverviewTest(unittest.TestCase):
    def test_rows_and_phases(self):
        checks = lambda **kw: {"success": [], "pending": [], "failed": [], "other": [], **kw}  # noqa: E731
        cur = {"prs": {
            "1": {"checks": checks(success=["a", "b"], pending=["c"]), "mergeable": "MERGEABLE", "threads": 0},
            "2": {"checks": checks(success=["a"], failed=["lint"]), "mergeable": "MERGEABLE", "threads": 2},
            "3": {"checks": checks(success=["a"], other=["CodeRabbit=NEUTRAL"]), "mergeable": "MERGEABLE", "threads": 0},
            "4": {"checks": checks(success=["a"]), "mergeable": "MERGEABLE", "threads": 0, "gate": True},
            "5": {"checks": checks(success=["a"]), "mergeable": "CONFLICTING", "threads": None}},
            "worktrees": {
                "a-1001": {"kind": "feature", "open_pr": 1, "model": "claude-opus-5-5", "effort": "high", "session_state": "working"},
                "b-1002": {"kind": "feature", "open_pr": 2, "session_state": "idle"},
                "c-1003": {"kind": "feature", "open_pr": 3},
                "d-1004": {"kind": "feature", "open_pr": 4},
                "e-1005": {"kind": "feature", "open_pr": 5},
                "f-1006": {"kind": "feature", "status": "incomplete-standby"},
                "g-1007": {"kind": "feature", "status": "incomplete-standby", "session": {"status": "busy"}}}}
        rows = {r["worktree"]: r for r in fleet.overview_rows(cur)}
        self.assertEqual({k: r["phase"] for k, r in rows.items()},
                         {"a-1001": "CI running", "b-1002": "CI red", "c-1003": "review", "d-1004": "gate met (machine half)",
                          "e-1005": "conflict", "f-1006": "standby", "g-1007": "no PR"})
        self.assertEqual((rows["a-1001"]["passed"], rows["a-1001"]["running"], rows["a-1001"]["failed"]), (2, 1, 0))
        self.assertEqual(rows["a-1001"]["issues"], [1001])
        table = fleet.overview_table(list(rows.values()))
        self.assertIn("opus-5-5 high", table)
        self.assertIn("1/0/0 +1", table, "a NEUTRAL check is shown apart from the passed ones")
        self.assertRegex(table, r"e-1005 .* \?  +conflict", "an unknown thread count is ?, never 0")


class BacklogTest(unittest.TestCase):
    """Item 15: the registry rules of /start-work §2, and a failing source said out loud."""

    def test_in_flight_sources(self):
        claims = fleet.in_flight_numbers(
            ["fleet-orchestrator-ledger-ci-review-1890-1891-1892", "OloEngine-1839-before"],
            ["master", "origin/feature/foo-1700", "feature/bar-1701"],
            [{"number": 1893, "headRefName": "feature/x-1831", "title": "fix: y (#1836)",
              "body": "Builds on #1885 (merged).\nCloses #1874\nRefs: #1892"}],
            [1600])
        self.assertEqual(sorted(claims), [1600, 1700, 1701, 1831, 1836, 1839, 1874, 1890, 1891, 1892])
        self.assertNotIn(1885, claims, "a #N mentioned as context is not a claim")
        self.assertEqual(claims[1874], "PR #1893")
        self.assertEqual(claims[1600], "assigned")

    def test_a_failed_source_is_incomplete_not_empty(self):
        def fake_run_json(args, cwd=None):
            if "issue" in args:
                raise RuntimeError("gh: HTTP 502")
            return []

        out = io.StringIO()
        ran = []
        with (mock.patch.object(fleet.ws, "list_worktrees", lambda base: [ws.Worktree(path="C:/repos/x-1890", head="h", branch="feature/x-1890")]),
              mock.patch.object(fleet, "git_branches", lambda base: []), mock.patch.object(fleet, "run_json", fake_run_json),
              mock.patch.object(fleet.subprocess, "run", lambda cmd, **kw: ran.append(cmd) or subprocess.CompletedProcess(cmd, 0)),
              mock.patch("sys.stdout", out)):
            code = fleet.cmd_backlog(mock.Mock(include_milestone=False), "C:/repos/Base", "o/r")
        self.assertEqual(code, 3)
        self.assertIn("INCOMPLETE registry, this source failed: gh issue list --assignee *: gh: HTTP 502", out.getvalue())
        self.assertIn("INCOMPLETE registry, this source failed: gh issue list (milestones)", out.getvalue())
        self.assertEqual(ran[0][-3:], ["rank", "--exclude", "1890"])

    def run_backlog(self, include_milestone: bool) -> tuple[list[str], str]:
        def fake_run_json(args, cwd=None):
            if "milestone" in ",".join(args):
                return [{"number": 1753, "milestone": {"title": "KESTREL slice"}}, {"number": 1700, "milestone": None}]
            return []

        out, ran = io.StringIO(), []
        with (mock.patch.object(fleet.ws, "list_worktrees", lambda base: []), mock.patch.object(fleet, "git_branches", lambda base: []),
              mock.patch.object(fleet, "run_json", fake_run_json),
              mock.patch.object(fleet.subprocess, "run", lambda cmd, **kw: ran.append(cmd) or subprocess.CompletedProcess(cmd, 0)),
              mock.patch("sys.stdout", out)):
            self.assertEqual(fleet.cmd_backlog(mock.Mock(include_milestone=include_milestone), "C:/repos/Base", "o/r"), 0)
        return ran[0], out.getvalue()

    def test_milestone_issues_are_left_out_unless_asked(self):
        cmd, text = self.run_backlog(False)
        self.assertEqual(cmd[-2:], ["--exclude", "1753"])
        self.assertIn("milestone issues, excluded (1; --include-milestone keeps them): KESTREL slice", text)
        cmd, _ = self.run_backlog(True)
        self.assertEqual(cmd[-1], "rank")


if __name__ == "__main__":
    unittest.main()
