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
        row = {"cwd": GROOM_PATH, "kind": "background", "id": "46c67165", "sessionId": "46c67165-fd78-4a91-8f55-e644f59294ad"}
        with self.assertRaisesRegex(ValueError, "is not the session running"):
            fleet.resume_plan(GROOM, {"launches": {GROOM: {"model": "m", "effort": "e"}}}, [row], GROOM_PATH, None,
                              Path("/nonexistent"), "abad362d-042f-4b3c-a278-424f98a96584")

    def test_a_short_session_is_refused(self):
        with self.assertRaisesRegex(ValueError, "not a full session UUID"):
            fleet.resume_plan(GROOM, {"launches": {GROOM: {"model": "m", "effort": "e"}}}, [], GROOM_PATH, None,
                              Path("/nonexistent"), "abad362d")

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


def at(hour: int, minute: int = 0) -> datetime:
    return datetime(2026, 11, 29, hour, minute, tzinfo=LOCAL)


class CodeRabbitPr1900Test(unittest.TestCase):
    """CodeRabbit's review of PR #1900: one scenario per finding that changed code."""

    # --- GPU renewals (fleet_gpu) ---
    def test_a_holder_cannot_defer_a_renewal_into_timing(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 30, at(15))
        code, message = fleet.gpu_claim(gpu, "pso", "timing", 30, at(15), not_before_at=at(23))
        self.assertEqual(code, fleet.GPU_REFUSED)
        self.assertIn("a renewal takes effect now", message)
        self.assertEqual(gpu["holder"]["kind"], "correctness")
        self.assertEqual(fleet.gpu_claim(gpu, "pso", "timing", 30, at(15))[0], fleet.GPU_REFUSED, "daytime timing, now")

    def test_a_renewal_cannot_break_a_share(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "a", "correctness", 60, at(23, 30), shareable=True)
        fleet.gpu_claim(gpu, "b", "correctness", 60, at(23, 30), shareable=True)
        self.assertEqual(fleet.gpu_claim(gpu, "b", "timing", 30, at(23, 40))[0], fleet.GPU_REFUSED)
        self.assertEqual(fleet.gpu_claim(gpu, "a", "correctness", 30, at(23, 40))[0], fleet.GPU_REFUSED, "non-shareable")
        self.assertEqual(fleet.gpu_claim(gpu, "a", "correctness", 90, at(23, 40), shareable=True)[0], fleet.GPU_GRANTED)
        self.assertEqual((gpu["holder"]["slug"], gpu["co_holder"]["kind"]), ("a", "correctness"))

    # --- master and the nightlies (fleet_ci) ---
    def wf_run(self, id_, name, day, conclusion, event="schedule", hour="04"):
        return {"id": id_, "name": name, "path": f".github/workflows/{name.lower()}.yml", "event": event, "status": "completed",
                "conclusion": conclusion, "created_at": f"2026-11-{day}T{hour}:00:00Z", "head_sha": f"{id_:09d}", "head_branch": "master"}

    def test_timed_out_is_red(self):
        runs = [self.wf_run(2, "Nightly", "30", "timed_out"), self.wf_run(1, "Nightly", "29", "timed_out")]
        self.assertEqual([r["workflow"] for r in ci.nightly_rows(runs)], ["Nightly"])
        self.assertTrue(ci.master_red_rows([self.wf_run(3, "Windows", "30", "timed_out", "push")], set())[0].startswith("master-red Windows"))

    def test_first_red_follows_the_nightly_results(self):
        runs = [self.wf_run(4, "N", "30", "failure", hour="06"), self.wf_run(3, "N", "30", "success", hour="04"),
                self.wf_run(2, "N", "29", "failure"), self.wf_run(1, "N", "28", "success")]
        self.assertEqual(ci.nightly_rows(runs)[0]["first_red"]["id"], 2, "yesterday's red started the streak")

    def test_trackers_match_the_exact_workflow(self):
        issue = {"title": ci.nightly_title("Vulkan Software Conformance"), "body": "vulkan software conformance"}
        self.assertTrue(ci.tracks(issue, "Vulkan Software Conformance", "vulkan-sw.yml"))
        self.assertFalse(ci.tracks(issue, "Vulkan", "vulkan.yml"))
        self.assertTrue(ci.tracks({"title": "t", "body": "Workflow: gpu-conformance-amd.yml."}, "X", "gpu-conformance-amd.yml"))
        self.assertFalse(ci.tracks({"title": "t", "body": "gpu-conformance-amd.yml.bak"}, "X", "gpu-conformance-amd.yml"))

    # --- CodeRabbit (fleet_ci) ---
    LIMITED = ("<!-- This is an auto-generated comment: summarize by coderabbit.ai -->\n"
               "<!-- This is an auto-generated comment: rate limited by coderabbit.ai -->\nReview limit reached\n")

    def comment(self, updated, text):
        return [{"user": {"login": "coderabbitai[bot]"}, "created_at": "2026-11-30T08:00:00Z", "updated_at": updated,
                 "body": self.LIMITED + text}]

    def test_a_malformed_edit_time_is_an_unknown_reset(self):
        state = ci.coderabbit_state(self.comment("not-a-time", "Next included review available in 20 minutes."))
        self.assertEqual((state["state"], state["reset"]), ("limited", None))

    def test_the_newest_limited_comment_decides_and_unknown_schedules_nothing(self):
        states = {"1": {"state": "limited", "reset": "2026-11-30T09:00:00+00:00", "updated_at": "2026-11-30T08:40:00Z"},
                  "2": {"state": "limited", "reset": None, "updated_at": "2026-11-30T08:50:00Z"}}
        reset = ci.repo_reset(states)
        self.assertEqual((reset["from_pr"], reset["reset"]), ("2", None))
        prs = {n: {"checks": {"success": ["a"], "pending": [], "failed": [], "other": []}} for n in states}
        now = datetime(2026, 11, 30, 9, 30, tzinfo=timezone.utc)
        plan = ci.slot_plan(prs, states, reset, now)
        self.assertEqual((plan["slots"], plan["unknown"]), ([], ["1", "2"]))
        self.assertEqual(ci.coderabbit_due_rows(plan, now), [])
        self.assertIn("reset time UNKNOWN", ci.coderabbit_lines(plan, now, LOCAL)[0])

    def test_recorded_posts_keep_45_min_and_wait_for_an_answer(self):
        limited = {"state": "limited", "reset": "2026-11-30T09:00:00+00:00", "updated_at": "2026-11-30T08:40:00Z"}
        states = {"10": limited, "11": limited}
        prs = {n: {"checks": {"success": ["a"], "pending": [], "failed": [], "other": []}} for n in states}
        now = datetime(2026, 11, 30, 9, 10, tzinfo=timezone.utc)
        plan = ci.slot_plan(prs, states, ci.repo_reset(states), now, {"10": "2026-11-30T09:00:00+00:00"})
        self.assertEqual(plan["awaiting"], ["10"], "posted after its last limited edit: not due again")
        self.assertEqual([(s["pr"], s["at"]) for s in plan["slots"]], [("11", "2026-11-30T09:45:00+00:00")])

    # --- fleet.py ---
    def test_message_evidence_needs_a_view_after_the_note_and_keeps_gpu_evidence(self):
        sent = datetime(2026, 11, 30, 9, 2, tzinfo=LOCAL)
        msg = {"slug": "w", "text": "t", "sent_at": sent.isoformat(), "activity": "B"}
        old_view = (sent - timedelta(minutes=2)).isoformat()
        self.assertIn("unknown (the view predates the message)", fleet.message_evidence(msg, {"activity": "A"}, None, sent, old_view))
        gpu = {"holder": {"slug": "w", "kind": "correctness", "minutes": 5, "since": sent.isoformat(),
                          "promoted_at": sent.isoformat(), "acked_at": (sent + timedelta(minutes=1)).isoformat()}, "queue": []}
        text = fleet.message_evidence(msg, {"activity": ""}, gpu, sent + timedelta(minutes=3))
        self.assertIn("acted: GPU ledger action; worktree comparison unknown", text)

    def test_a_paused_standby_worktree_gets_the_resume_row(self):
        cur = {"taken_at": "2026-11-30T09:00:00+00:00", "prs": {}, "ready_to_launch": [],
               "worktrees": {"x": {"kind": "feature", "status": "incomplete-standby", "session": None}}}
        ledger = {"holds": {"x": {"after_prs": [], "note": "paused: usage", "paused": {"reason": "usage", "at": "09:00"}}}}
        rows = fleet.standing_items(cur, ledger, datetime(2026, 11, 30, 10, tzinfo=LOCAL))
        self.assertTrue(rows[0].startswith("paused x: usage"), rows)

    def test_an_ambiguous_baseline_parent_is_a_question(self):
        cur = {"worktrees": {"OloEngine-1839-before": {"kind": "detached", "session": None}}}
        rows = fleet.baseline_rows(cur, {"OloEngine-1839-before": {"state": "AMBIGUOUS", "number": None,
                                                                   "candidates": ["#1 feature/a-1839 (MERGED)", "#2 feature/b-1839 (CLOSED)"]}})
        self.assertTrue(rows[0].startswith("baseline-orphan OloEngine-1839-before: its issue numbers match several branches"))

    def test_log_downloads_count_failures_and_kept_runs_keep_their_logs(self):
        prs = {"1": {"rollup": [{"name": f"j{i}", "workflowName": "W", "conclusion": "FAILURE",
                                 "detailsUrl": f"https://github.com/o/r/actions/runs/7/job/{i}"} for i in range(8)]}}
        calls = []

        def gh(args):
            calls.append(args)
            raise RuntimeError("HTTP 502")

        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(fleet, "gh_call", gh):
            fleet.gather_ci_failures(Path(tmp), "o/r", prs, [], deep=True)
        self.assertEqual(len(calls), ci.NEW_LOGS_PER_GATHER)
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            fleet.save(fdir / "ci_logs.json", {"run:5": [{"id": 9, "name": "x"}], "9": {"tests": ["A.B"]}})
            with mock.patch.object(fleet, "gh_call", lambda args: self.fail("no fetch")):
                fleet.gather_ci_failures(fdir, "o/r", {}, [], deep=True, runs_known=False)
            self.assertIn("9", fleet.load(fdir / "ci_logs.json", {}), "a kept run's log is kept")

    def test_resume_aborts_when_the_running_session_does_not_stop(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            fleet.save(fdir / "ledger.json", {"holds": {GROOM: {"paused": {"kind": "usage"}}}, "launches": {GROOM: {
                "session_uuid": "46c67165-fd78-4a91-8f55-e644f59294ad", "model": "m", "effort": "high"}}})
            row = {"id": "46c67165", "sessionId": "46c67165-fd78-4a91-8f55-e644f59294ad", "cwd": GROOM_PATH, "kind": "background"}
            calls = []
            clock = iter(range(0, 10_000, 30))
            with (mock.patch.object(fleet, "fleet_dir", lambda base: fdir),
                  mock.patch.object(fleet, "worktree_for", lambda base, slug: ws.Worktree(path=GROOM_PATH, head="h", branch=f"feature/{GROOM}")),
                  mock.patch.object(fleet, "sessions", lambda: [row]), mock.patch.object(fleet, "claude_exe", lambda: "claude"),
                  mock.patch.object(fleet, "claude_command", lambda cmd, **kw: calls.append(cmd) or subprocess.CompletedProcess(cmd, 1, "", "no")),
                  mock.patch.object(fleet.time, "sleep", lambda s: None), mock.patch.object(fleet.time, "monotonic", lambda: next(clock)),
                  mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO())):
                code = fleet.resume_one("C:/repos/Base", GROOM, mock.Mock(prompt=None, prompt_file=None, dry_run=False, session=None))
            self.assertEqual(code, 1)
            self.assertEqual([c[1] for c in calls], ["stop"], "never resumed")
            self.assertIn(GROOM, fleet.load_ledger(fdir)["holds"], "the hold stays")

    def test_backlog_says_when_a_listing_hits_its_limit(self):
        out = io.StringIO()
        with (mock.patch.object(fleet.ws, "list_worktrees", lambda base: []), mock.patch.object(fleet, "git_branches", lambda base: []),
              mock.patch.object(fleet, "run_json", lambda args, cwd=None: [{"number": i, "headRefName": "x", "title": "", "body": ""}
                                                                            for i in range(500)] if args[1] == "pr" else []),
              mock.patch.object(fleet.subprocess, "run", lambda cmd, **kw: subprocess.CompletedProcess(cmd, 0)),
              mock.patch("sys.stdout", out)):
            self.assertEqual(fleet.cmd_backlog(mock.Mock(include_milestone=True), "B", "o/r"), 3)
        self.assertIn("gh pr list: 500 rows, the listing's limit", out.getvalue())

    def test_failed_reruns_and_issue_creates_exit_nonzero(self):
        with tempfile.TemporaryDirectory() as tmp:
            cur = {"ci_failures": [{"source": "#5", "run": 11, "job": 12, "check": "c", "infra": "runner lost"}]}
            with (mock.patch.object(fleet, "gh_call", lambda args: {"status": "completed", "run_attempt": 1}),
                  mock.patch.object(fleet.ws, "run", lambda *a, **k: subprocess.CompletedProcess(a, 1, "", "denied")),
                  mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO())):
                self.assertEqual(fleet.ci_rerun_infra(Path(tmp), "o/r", cur, {}, apply=True), 1)
            cur = {"base": tmp, "ci_failures": [], "master_runs": [self.wf_run(2, "N", "30", "failure"), self.wf_run(1, "N", "29", "failure")]}
            with (mock.patch.object(fleet, "nightly_issues", lambda repo: []), mock.patch.object(fleet, "fleet_dir", lambda base: Path(tmp)),
                  mock.patch.object(fleet.ws, "run", lambda *a, **k: subprocess.CompletedProcess(a, 1, "", "denied")),
                  mock.patch("sys.stdout", io.StringIO())):
                self.assertEqual(fleet.ci_nightly("o/r", cur, True), 1)

    def test_pid_zero_is_refused_not_ignored(self):
        args = mock.Mock(estimate=None, minutes=30, not_before=None, pid=0, shareable=False, kind="correctness", ready=None)
        with self.assertRaisesRegex(ValueError, "--pid 0: no such process"):
            fleet.claim_options(args, datetime(2026, 11, 30, 9, tzinfo=LOCAL))


class CodeRabbitFollowUpTest(unittest.TestCase):
    """CodeRabbit's follow-ups on the #1900 replies."""

    def test_a_view_from_the_same_moment_as_the_note_is_no_evidence(self):
        sent = datetime(2026, 11, 30, 9, 2, 0, 500000, tzinfo=LOCAL)
        msg = {"slug": "w", "text": "t", "sent_at": sent.isoformat(), "activity": "B"}
        self.assertIn("unknown (the view predates the message)",
                      fleet.message_evidence(msg, {"activity": "A"}, None, sent, sent.isoformat()), "equal is not after")
        later = (sent + timedelta(microseconds=1)).isoformat()
        self.assertIn("acted: worktree changed", fleet.message_evidence(msg, {"activity": "A"}, None, sent, later))

    def test_a_failed_stop_aborts_even_when_the_session_is_gone(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            fleet.save(fdir / "ledger.json", {"holds": {GROOM: {"paused": {"kind": "usage"}}}, "launches": {GROOM: {
                "session_uuid": "46c67165-fd78-4a91-8f55-e644f59294ad", "model": "m", "effort": "high"}}})
            row = {"id": "46c67165", "sessionId": "46c67165-fd78-4a91-8f55-e644f59294ad", "cwd": GROOM_PATH, "kind": "background"}
            listings = iter([[row]])  # listed for the plan, gone after the stop
            calls = []
            with (mock.patch.object(fleet, "fleet_dir", lambda base: fdir),
                  mock.patch.object(fleet, "worktree_for", lambda base, slug: ws.Worktree(path=GROOM_PATH, head="h", branch=f"feature/{GROOM}")),
                  mock.patch.object(fleet, "sessions", lambda: next(listings, [])), mock.patch.object(fleet, "claude_exe", lambda: "claude"),
                  mock.patch.object(fleet, "claude_command", lambda cmd, **kw: calls.append(cmd) or subprocess.CompletedProcess(cmd, 1, "", "no")),
                  mock.patch.object(fleet.time, "sleep", lambda s: None),
                  mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO())):
                code = fleet.resume_one("C:/repos/Base", GROOM, mock.Mock(prompt=None, prompt_file=None, dry_run=False, session=None))
            self.assertEqual(code, 1)
            self.assertEqual([c[1] for c in calls], ["stop"], "never resumed")
            self.assertIn(GROOM, fleet.load_ledger(fdir)["holds"])


class CodeRabbitRound2Test(unittest.TestCase):
    """CodeRabbit's second review of #1900 (860983ffd)."""

    FULL = "46c67165-fd78-4a91-8f55-e644f59294ad"

    def two_status_calls(self, launch: dict) -> dict:
        """status sees the session, records its full id; the next status reads the ledger again."""
        ledger = {"launches": {GROOM: dict(launch)}}
        cur = {"worktrees": {GROOM: {"session": {"kind": "background", "uuid": self.FULL}}}}
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            fleet.save(fdir / "ledger.json", ledger)
            fleet.record_session_ids(fdir, fleet.session_id_updates(cur, ledger))
            return fleet.load_ledger(fdir)["launches"][GROOM]

    def test_the_same_sessions_full_id_keeps_its_model(self):
        after = self.two_status_calls({"session_id": "46c67165", "model": "claude-fable-5-2", "effort": "high"})
        self.assertEqual((after["session_uuid"], after["model"], after["effort"]), (self.FULL, "claude-fable-5-2", "high"))
        self.assertTrue(fleet.launch_matches(after, {"uuid": self.FULL}))
        cur = {"worktrees": {GROOM: {"kind": "feature", "session": {"status": "busy"}, "model": after["model"]}}}
        self.assertEqual(fleet.capacity(cur)["load"], 3.0, "still a Fable worker, weight 3")

    def test_a_different_session_drops_the_old_model(self):
        after = self.two_status_calls({"session_id": "abad362d", "model": "claude-fable-5-2", "effort": "high"})
        self.assertEqual(after["session_uuid"], self.FULL)
        self.assertNotIn("model", after)
        self.assertIn("adopted_at", after)

    def test_pause_adopting_a_different_session_drops_the_old_model(self):
        launch = {"session_id": "abad362d", "model": "claude-fable-5-2", "effort": "high"}
        fleet.record_session(launch, self.FULL)
        self.assertNotIn("model", launch)
        same = {"session_id": "46c67165", "model": "claude-opus-5-5", "effort": "high"}
        fleet.record_session(same, self.FULL)
        self.assertEqual(same["model"], "claude-opus-5-5")

    def test_a_malformed_edit_time_with_a_recorded_post_waits_not_crashes(self):
        states = {"1": {"state": "limited", "reset": None, "updated_at": "garbage"}}
        prs = {"1": {"checks": {"success": ["a"], "pending": [], "failed": [], "other": []}}}
        plan = ci.slot_plan(prs, states, ci.repo_reset(states), datetime(2026, 11, 30, 9, tzinfo=timezone.utc),
                            {"1": "2026-11-30T08:00:00+00:00"})
        self.assertEqual((plan["awaiting"], plan["slots"]), (["1"], []))

    def test_finish_is_written_in_the_local_zone(self):
        rollup = [{"__typename": "CheckRun", "name": "build", "workflowName": "Windows", "status": "IN_PROGRESS",
                   "startedAt": "2026-11-30T08:00:00Z"}]
        report = ci.pr_ci(rollup, {"Windows / build": 73.6}, datetime(2026, 11, 30, 9, 30, tzinfo=LOCAL))
        self.assertEqual(report["finish"], "2026-11-30T10:13:36+01:00", "08:00Z + 73.6 min, shown as the local 10:13")


class SessionProvenanceEndToEndTest(unittest.TestCase):
    """Two full saving `cmd_status` calls, and `cmd_pause` whose stop fails, through the commands."""

    FULL = "46c67165-fd78-4a91-8f55-e644f59294ad"

    def status(self, fdir: Path) -> dict:
        snap = {"taken_at": fleet.now_iso(), "sampled_from": fleet.local_now().isoformat(), "prs": {}, "closed_prs": {},
                "errors": [], "ready_to_launch": [], "new_issues": [],
                "worktrees": {GROOM: {"path": GROOM_PATH, "branch": f"feature/{GROOM}", "kind": "feature",
                                      "status": "incomplete-dirty", "activity": "a", "open_pr": None}}}
        row = {"id": "46c67165", "sessionId": self.FULL, "cwd": GROOM_PATH, "kind": "background", "status": "busy",
               "name": GROOM}
        out = io.StringIO()
        with (mock.patch.object(fleet, "fleet_dir", lambda base: fdir),
              mock.patch.object(fleet, "gather_remote", lambda *a, **k: json.loads(json.dumps(snap))),
              mock.patch.object(fleet, "sessions", lambda: [row]), mock.patch.object(fleet, "common_dir", Path),
              mock.patch.object(fleet, "builds_running", lambda cdir: 0),
              mock.patch.object(fleet, "lock_status", lambda cdir: ({"slots": [], "queue": []}, None)),
              mock.patch("sys.stdout", out), mock.patch("sys.stderr", io.StringIO())):
            fleet.cmd_status(mock.Mock(max_age=None, no_save=False, json=True), "C:/repos/Base", "o/r")
        return json.loads(out.getvalue())

    def ledger_with(self, fdir: Path, launch: dict) -> None:
        fleet.save(fdir / "ledger.json", {"holds": {}, "launches": {GROOM: launch}})

    def test_the_same_session_keeps_its_model_across_two_saving_statuses(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            self.ledger_with(fdir, {"session_id": "46c67165", "model": "claude-fable-5-2", "effort": "high"})
            first, second = self.status(fdir), self.status(fdir)
            self.assertEqual(fleet.load_ledger(fdir)["launches"][GROOM]["session_uuid"], self.FULL, "the first call backfilled it")
            for payload in (first, second):
                self.assertEqual((payload["capacity"]["load"], payload["capacity"]["unknown_model"]), (3.0, []))

    def test_a_different_session_is_unknown_on_both_statuses(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            self.ledger_with(fdir, {"session_id": "abad362d", "model": "claude-fable-5-2", "effort": "high"})
            first, second = self.status(fdir), self.status(fdir)
            for payload in (first, second):
                self.assertEqual((payload["capacity"]["load"], payload["capacity"]["unknown_model"]), (1.0, [GROOM]))
            self.assertNotIn("model", fleet.load_ledger(fdir)["launches"][GROOM])

    def test_pause_whose_stop_fails_leaves_no_borrowed_model(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            self.ledger_with(fdir, {"session_id": "abad362d", "model": "claude-fable-5-2", "effort": "high"})
            row = {"id": "46c67165", "sessionId": self.FULL, "cwd": GROOM_PATH, "kind": "background", "name": GROOM}
            trees = [ws.Worktree(path=GROOM_PATH, head="h", branch=f"feature/{GROOM}")]
            err = io.StringIO()
            with (mock.patch.object(fleet, "fleet_dir", lambda base: fdir), mock.patch.object(fleet, "sessions", lambda: [row]),
                  mock.patch.object(fleet.ws, "list_worktrees", lambda base: trees), mock.patch.object(fleet, "claude_exe", lambda: "claude"),
                  mock.patch.object(fleet, "claude_command", lambda cmd, **kw: subprocess.CompletedProcess(cmd, 1, "", "denied")),
                  mock.patch.object(fleet, "git_last_commit", lambda path: "abc subject"),
                  mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", err)):
                code = fleet.cmd_pause(mock.Mock(all=False, slug=GROOM, reason="usage", kind="usage", handoff_file=None), "B", "o/r")
            self.assertEqual(code, 1)
            self.assertIn("`claude stop` failed", err.getvalue())
            launch = fleet.load_ledger(fdir)["launches"][GROOM]
            self.assertEqual(launch["session_uuid"], self.FULL)
            self.assertNotIn("model", launch, "the old launch's model described another session")
            payload = self.status(fdir)  # the session still runs: it is counted, its model unknown
            self.assertEqual((payload["capacity"]["load"], payload["capacity"]["unknown_model"]), (1.0, [GROOM]))


class ThirdReviewTest(unittest.TestCase):
    """The review of the CodeRabbit-fix commit."""

    def test_a_page_without_a_new_cursor_is_an_error_not_a_loop(self):
        page = {"data": {"repository": {"pullRequest": {"reviewThreads": {"nodes": [], "pageInfo": {"hasNextPage": True, "endCursor": None}}}}}}
        with mock.patch.object(fleet, "gh_call", lambda args: page), self.assertRaisesRegex(RuntimeError, "without a new cursor"):
            fleet.pr_threads("o/r", 1)
        with mock.patch.object(fleet, "gh_call", lambda args: "not json"), self.assertRaisesRegex(RuntimeError, "no JSON object"):
            fleet.pr_threads("o/r", 1)

    def test_exactly_the_cap_is_complete(self):
        def gh(args):
            if args[:2] == ["pr", "list"]:
                self.assertEqual(args[args.index("--limit") + 1], str(fleet.FINDINGS_PR_LIMIT + 1))
                return [{"number": i} for i in range(fleet.FINDINGS_PR_LIMIT)]
            return {"data": {"repository": {"pullRequest": {"reviewThreads": {"nodes": [], "pageInfo": {}}}}}}

        with mock.patch.object(fleet, "gh_call", gh):
            _, read, errors = fleet.coderabbit_findings("o/r", 7)
        self.assertEqual((read, errors), (fleet.FINDINGS_PR_LIMIT, []))

    def test_days_must_be_positive(self):
        for days in (0, -3):
            with mock.patch("sys.stderr", io.StringIO()) as err:
                self.assertEqual(fleet.cmd_coderabbit(mock.Mock(action="findings", days=days, json=False), "B", "o/r"), 1)
            self.assertIn("at least one day", err.getvalue())

    def test_a_title_with_a_star_or_at_the_end_is_kept(self):
        tag = "**<picture></picture> Minor** · **Functional Correctness** · **Quick win**\n\n"
        self.assertEqual(ci.finding(tag + "**Use `a*b` here.**")["title"], "Use `a*b` here.")

    def test_a_failed_runs_listing_keeps_master_logs_and_still_prunes_stale_pr_logs(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            fleet.save(fdir / "ci_logs.json", {"run:5": [{"id": 9, "name": "x"}], "9": {"tests": ["A.B"]}, "77": {"tests": ["C.D"]}})
            with mock.patch.object(fleet, "gh_call", lambda args: self.fail("no fetch")):
                fleet.gather_ci_failures(fdir, "o/r", {}, [], deep=True, runs_known=False)
            kept = fleet.load(fdir / "ci_logs.json", {})
            self.assertIn("run:5", kept)
            self.assertIn("9", kept, "a cached master run's log survives the outage")
            self.assertNotIn("77", kept, "a PR job's log no current failure needs is judged as usual")

    def test_a_graphql_error_or_a_missing_pr_is_an_error_not_zero_threads(self):
        for reply in ({"data": {"repository": None}, "errors": [{"message": "Could not resolve"}]},
                      {"data": {"repository": {"pullRequest": None}}}):
            with mock.patch.object(fleet, "gh_call", lambda args, r=reply: r), self.assertRaises(RuntimeError):
                fleet.pr_threads("o/r", 1)

    def test_a_non_list_listing_is_reported_and_the_cap_keeps_the_newest(self):
        with mock.patch.object(fleet, "gh_call", lambda args: "warning: text"), self.assertRaisesRegex(RuntimeError, "no JSON array"):
            fleet.coderabbit_findings("o/r", 7)
        base = datetime(2026, 11, 1, tzinfo=timezone.utc)  # unique merge times, listed in a shuffled order
        listed = [{"number": i, "mergedAt": (base + timedelta(minutes=(i * 37) % 301)).strftime("%Y-%m-%dT%H:%M:%SZ")}
                  for i in range(fleet.FINDINGS_PR_LIMIT + 1)]
        seen = []

        def gh(args):
            if args[:2] == ["pr", "list"]:
                return listed
            seen.append(int(next(a for a in args if a.startswith("n=")).split("=")[1]))
            return {"data": {"repository": {"pullRequest": {"reviewThreads": {"nodes": [], "pageInfo": {}}}}}}

        with mock.patch.object(fleet, "gh_call", gh):
            _, read, errors = fleet.coderabbit_findings("o/r", 30)
        oldest = min(listed, key=lambda pr: pr["mergedAt"])["number"]
        self.assertEqual(read, fleet.FINDINGS_PR_LIMIT)
        self.assertNotIn(oldest, seen, "the PR left out is an oldest-merged one")
        self.assertTrue(errors and errors[0].startswith("more than"))

    def test_a_title_stops_at_its_closing_bold(self):
        tag = "**<picture></picture> Minor** · **Functional Correctness** · **Quick win**\n\n"
        self.assertEqual(ci.finding(tag + "**Guard:** check **null**\n")["title"], "")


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
