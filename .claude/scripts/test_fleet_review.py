"""Regression tests for the self-review findings on the #1890/#1891/#1892 branch: each pins one
failure scenario the review described, so the fix cannot quietly come undone.

    python -m unittest discover -s .claude/scripts -p "test_fleet*.py"
"""

from __future__ import annotations

import io
import json
import subprocess
import sys
import tempfile
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fleet  # noqa: E402
import fleet_ci as ci  # noqa: E402
import worktree_status as ws  # noqa: E402

DATA = Path(__file__).resolve().parent / "testdata"
RUNS = json.loads((DATA / "gh_runs_master_2026-11-30.json").read_text(encoding="utf-8"))["workflow_runs"]
LOCAL = timezone(timedelta(hours=1))
GROOM = "groom-short-coat-ambient-depth-1815"
GROOM_PATH = "C:/repos/OloEngine-groom-short-coat-ambient-depth-1815"


class ResumeSessionFlagTest(unittest.TestCase):
    def test_session_resolves_a_ledger_without_a_full_id(self):
        ledger = {"launches": {GROOM: {"session_id": "abad362d", "model": "m", "effort": "high"}}}
        plan = fleet.resume_plan(GROOM, ledger, [], GROOM_PATH, None, Path("/nonexistent"), "abad362d-042f-4b3c-a278-424f98a96584")
        self.assertEqual(plan["uuid"], "abad362d-042f-4b3c-a278-424f98a96584")

    def test_session_must_match_a_running_one(self):
        row = {"cwd": GROOM_PATH, "kind": "background", "id": "46c67165", "sessionId": "46c67165-x"}
        with self.assertRaisesRegex(ValueError, "is not the session running"):
            fleet.resume_plan(GROOM, {"launches": {GROOM: {"model": "m", "effort": "e"}}}, [row], GROOM_PATH, None,
                              Path("/nonexistent"), "abad362d-y")

    def test_session_with_held_for_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            fleet.save(Path(tmp) / "ledger.json", {"holds": {"a": {"paused": {"kind": "usage"}}}})
            args = mock.Mock(held_for="usage", session="u", slug=None)
            err = io.StringIO()
            with mock.patch.object(fleet, "fleet_dir", lambda base: Path(tmp)), mock.patch("sys.stderr", err):
                self.assertEqual(fleet.cmd_resume(args, "C:/repos/Base", "o/r"), 1)
            self.assertIn("cannot go with --held-for", err.getvalue())

    def test_held_for_never_hides_a_failure_behind_a_new_id(self):
        with tempfile.TemporaryDirectory() as tmp:
            fleet.save(Path(tmp) / "ledger.json", {"holds": {"a": {"paused": {"kind": "usage"}}, "b": {"paused": {"kind": "usage"}}}})
            codes = {"a": fleet.RESUMED_AS_NEW_ID, "b": 1}
            args = mock.Mock(held_for="usage", session=None)
            out = io.StringIO()
            with (mock.patch.object(fleet, "fleet_dir", lambda base: Path(tmp)),
                  mock.patch.object(fleet, "resume_one", lambda base, slug, a: codes[slug]), mock.patch("sys.stdout", out)):
                self.assertEqual(fleet.cmd_resume(args, "C:/repos/Base", "o/r"), 1)
            self.assertIn("b: FAILED (still paused)", out.getvalue())


class OrphanBaselineTest(unittest.TestCase):
    def test_a_numberless_baseline_matches_no_pr(self):
        snap_trees = [ws.Worktree(path="C:/repos/OloEngine-perf-before", head="h", branch=None)]
        snap_trees[0].kind = "detached"
        calls = []

        def run_json(args, cwd=None):
            calls.append(args)
            if args[:3] == ["gh", "pr", "list"] and "all" in args:
                return [{"number": 7, "headRefName": "feature/fleet-tooling", "state": "MERGED"}]
            return []

        with (mock.patch.object(fleet.ws, "list_worktrees", lambda base: snap_trees), mock.patch.object(fleet.ws, "classify", lambda *a: None),
              mock.patch.object(fleet, "run_json", run_json), mock.patch.object(fleet, "unresolved_threads", lambda *a: 0),
              mock.patch.object(fleet.ci, "master_runs", lambda gh, repo: []), mock.patch.object(fleet, "nightly_issues", lambda repo: []),
              mock.patch.object(fleet, "fleet_dir", lambda base: Path(tempfile.mkdtemp())),
              mock.patch.object(fleet, "activity_marker", lambda tree: "a")):
            snap = fleet.gather_remote("C:/repos/Base", "o/r", {}, None)
        self.assertEqual(snap["baseline_prs"], {})
        self.assertIsNone(snap["worktrees"]["OloEngine-perf-before"].get("baseline_for"))
        self.assertEqual(fleet.baseline_rows(snap, snap["baseline_prs"]), [])


class NightlyDedupeTest(unittest.TestCase):
    """The red-streak bot (scripts/nightly_red_streak.py) labels ci-nightly-red and names the workflow file."""

    def setUp(self):
        self.records = {r["workflow"]: r for r in ci.nightly_rows(RUNS)}

    def test_the_bots_issue_tracks_the_workflow(self):
        bot = {"number": 1900, "title": "CI: something has been red on 3 scheduled runs in a row",
               "body": "Workflow: cross-vendor.yml\n..."}
        self.assertEqual(ci.tracking_issue(self.records["Cross-Vendor Conformance"], [bot])["number"], 1900)
        self.assertIsNone(ci.tracking_issue(self.records["Vulkan Software Conformance"], [bot]))

    def test_rows_say_who_tracks_it_and_the_body_is_scored_right(self):
        cur = {"prs": {}, "ci_failures": [], "master_runs": RUNS,
               "nightly_issues": [{"number": 1900, "title": "t", "body": "cross-vendor.yml"}]}
        rows = fleet.ci_report(cur, {}, {}, datetime(2026, 11, 30, 9, tzinfo=LOCAL))["rows"]
        self.assertTrue(any(r.startswith("nightly-red Cross-Vendor Conformance") and r.endswith("#1900 tracks it") for r in rows), rows)
        self.assertTrue(any(r.startswith("nightly-red Vulkan Software Conformance") and "ci nightly --file" in r for r in rows))
        body = ci.nightly_issue_body(self.records["Vulkan Software Conformance"], [])
        self.assertIn("kano: table-stakes", body)
        path = ci.workflow_file(self.records["Vulkan Software Conformance"])
        self.assertTrue(path.endswith(".yml"), path)
        self.assertIn(f"(`{path}`)", body, "the file name the bot's tracking_issue match looks for")

    def test_unknown_issues_never_invite_a_duplicate(self):
        cur = {"prs": {}, "ci_failures": [], "master_runs": RUNS, "nightly_issues": None}
        rows = fleet.ci_report(cur, {}, {}, datetime(2026, 11, 30, 9, tzinfo=LOCAL))["rows"]
        self.assertTrue(all("files a scored issue" not in r for r in rows if r.startswith("nightly-red")))

    def test_green_again_recommends_closure(self):
        rows = ci.nightly_green_rows(RUNS, [{"number": 1901, "title": "Nightly red: Dist archive", "body": "dist-archive.yml"}])
        self.assertEqual(len(rows), 1)
        self.assertTrue(rows[0].startswith("nightly-green #1901: Dist archive was green"))
        self.assertIn("recommend closing #1901", rows[0])


class CiInfraAttemptTest(unittest.TestCase):
    def test_a_run_already_on_attempt_2_is_logged_as_skipped_and_its_row_clears(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            cur = {"ci_failures": [{"source": "#5", "run": 11, "job": 12, "check": "Sanitizers / x", "infra": "runner lost"}]}
            out = io.StringIO()
            with (mock.patch.object(fleet, "gh_call", lambda args: {"status": "completed", "run_attempt": 2}),
                  mock.patch("sys.stdout", out)):
                fleet.ci_rerun_infra(fdir, "o/r", cur, {}, apply=True)
            ledger = fleet.load_ledger(fdir)
            self.assertEqual(ledger["ci_reruns"]["11"]["skipped"], "attempt 2")
            rows = fleet.ci_report({**cur, "prs": {}}, ledger, {}, datetime(2026, 11, 30, 9, tzinfo=LOCAL))["rows"]
            self.assertFalse(any(r.startswith("ci-infra") for r in rows))


class MessageEvidencePromotionTest(unittest.TestCase):
    def test_a_promotion_by_someone_elses_release_is_not_the_worker_acting(self):
        sent = datetime(2026, 11, 30, 9, tzinfo=LOCAL)
        gpu = {"holder": {"slug": "b", "kind": "correctness", "minutes": 30, "since": (sent + timedelta(minutes=10)).isoformat(),
                          "queued_at": (sent - timedelta(minutes=30)).isoformat(),
                          "promoted_at": (sent + timedelta(minutes=10)).isoformat()}, "queue": []}
        msg = {"slug": "b", "text": "you are next", "sent_at": sent.isoformat(), "activity": "x"}
        text = fleet.message_evidence(msg, {"activity": "x"}, gpu, sent + timedelta(minutes=12))
        self.assertTrue(text.endswith("-> no sign yet"), text)


class PauseSharedCwdTest(unittest.TestCase):
    def test_the_background_worker_is_stopped_even_listed_before_an_interactive_window(self):
        rows = [{"cwd": "C:/repos/OloEngine-x", "kind": "background", "id": "bg", "name": "x"},
                {"cwd": "c:\\repos\\OloEngine-x", "kind": "interactive", "name": "window"}]
        trees = [ws.Worktree(path="C:/repos/OloEngine-x", head="h", branch="feature/x")]
        with mock.patch.object(fleet.ws, "list_worktrees", lambda base: trees):
            stop, skipped = fleet.pause_targets("C:/repos/Base", rows, None)
        self.assertEqual([s["id"] for _, _, s in stop], ["bg"])
        self.assertEqual(skipped, ["x: interactive session 'window': ask the user to stop it"])


class ExpiredNotesTest(unittest.TestCase):
    def test_a_crashed_pid_claim_says_so_in_the_events(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            since = fleet.local_now() - timedelta(minutes=5)
            gpu = {"holder": {"slug": "foliage", "kind": "correctness", "minutes": 60, "since": since.isoformat(),
                              "pid": 4242, "pid_start": "1"}, "queue": []}
            fleet.save(fdir / "ledger.json", {"holds": {}, "launches": {}, "gpu": gpu})
            args = mock.Mock(max_age=None, no_save=False, json=True)
            out = io.StringIO()
            with (mock.patch.object(fleet, "fleet_dir", lambda base: fdir), mock.patch.object(fleet, "process_alive", lambda p, s: False),
                  mock.patch.object(fleet, "gather_remote", lambda *a, **k: {"taken_at": fleet.now_iso(), "worktrees": {}, "prs": {},
                                                                              "errors": [], "ready_to_launch": [], "new_issues": []}),
                  mock.patch.object(fleet, "sessions", lambda: []), mock.patch.object(fleet, "common_dir", Path),
                  mock.patch.object(fleet, "builds_running", lambda cdir: 0),
                  mock.patch.object(fleet, "lock_status", lambda cdir: ({"slots": [], "queue": []}, None)),
                  mock.patch("sys.stdout", out), mock.patch("sys.stderr", io.StringIO())):
                fleet.cmd_status(args, "C:/repos/Base", "o/r")
            events = json.loads(out.getvalue())["events"]
            self.assertIn("gpu-auto-released foliage: its process 4242 exited", events)


class SecondReviewTest(unittest.TestCase):
    """The re-review of the fix commits: the findings command and the log cache."""

    TAG = ('<!-- coderabbit-ai-generated:v1 -->\n\n**<picture><img src="x"></picture> Minor** · **Functional Correctness**'
           ' · **Quick win**\n\n')

    def thread(self, title="**Fix it.**"):
        return {"isResolved": True, "path": "OloEngine/src/OloEngine/Renderer/A.cpp",
                "comments": {"nodes": [{"author": {"login": "coderabbitai"}, "body": self.TAG + title + "\n\nWhy."}]}}

    def test_threads_are_paged_and_a_failing_pr_is_said_not_fatal(self):
        pages = {None: {"nodes": [self.thread()] * 100, "pageInfo": {"hasNextPage": True, "endCursor": "c1"}},
                 "c1": {"nodes": [self.thread()] * 30, "pageInfo": {"hasNextPage": False}}}

        def gh(args):
            if args[:2] == ["pr", "list"]:
                return [{"number": 1}, {"number": 2}]
            if "n=2" in args:
                raise RuntimeError("gh api graphql failed: HTTP 502")
            after = next((a.split("=", 1)[1] for a in args if a.startswith("after=")), None)
            return {"data": {"repository": {"pullRequest": {"reviewThreads": pages[after]}}}}

        with mock.patch.object(fleet, "gh_call", gh):
            rows, read, errors = fleet.coderabbit_findings("o/r", 7)
        self.assertEqual((len(rows), read), (130, 1), "both pages of #1 counted")
        self.assertEqual(errors, ["#2: gh api graphql failed: HTTP 502"])

    def test_the_cli_exits_3_and_names_what_it_could_not_read(self):
        err, out = io.StringIO(), io.StringIO()
        with (mock.patch.object(fleet, "coderabbit_findings", lambda repo, days: ([], 4, ["#2: boom"])),
              mock.patch.object(fleet, "area_function", lambda base: ((lambda p: None), None)),
              mock.patch("sys.stdout", out), mock.patch("sys.stderr", err)):
            code = fleet.cmd_coderabbit(mock.Mock(action="findings", days=7, json=False), "C:/repos/Base", "o/r")
        self.assertEqual(code, 3)
        self.assertIn("INCOMPLETE: #2: boom", err.getvalue())

    def test_days_with_slots_is_refused(self):
        with mock.patch("sys.stderr", io.StringIO()):
            self.assertEqual(fleet.cmd_coderabbit(mock.Mock(action="slots", days=30, json=False, max_age=150), "B", "o/r"), 1)

    def test_a_title_is_never_taken_from_further_down(self):
        body = self.TAG + "Prose without a bold title.\n\n<details>\n**Prompt for AI agents**\n</details>"
        self.assertEqual(ci.finding(body)["title"], "")
        self.assertEqual(ci.finding(self.TAG + "**Fix it.**\n")["title"], "Fix it.")

    def test_a_failed_runs_listing_keeps_the_run_cache(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            fleet.save(fdir / "ci_logs.json", {"run:1": [{"id": 9, "name": "x"}]})
            with mock.patch.object(fleet, "gh_call", lambda args: self.fail("no fetch")):
                fleet.gather_ci_failures(fdir, "o/r", {}, [], deep=True, runs_known=False)
            self.assertIn("run:1", fleet.load(fdir / "ci_logs.json", {}))

    def test_the_report_names_the_threshold_used(self):
        self.assertIn("no (category, area) on 2+ PRs", "\n".join(ci.findings_report([], [], 7, 0, min_prs=2)))


if __name__ == "__main__":
    unittest.main()
