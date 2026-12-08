"""Offline tests for fleet_ci.py (#1892 A, D, E; #1891 item 16) on GitHub responses recorded on
2026-11-30 (testdata/): master's runs, a successful Windows run's jobs, PR #1893's check rollup,
two red nightly job logs and CodeRabbit's comments.

    python -m unittest discover -s .claude/scripts -p "test_fleet*.py"
"""

from __future__ import annotations

import json
import sys
import tempfile
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fleet  # noqa: E402
import fleet_ci as ci  # noqa: E402

DATA = Path(__file__).resolve().parent / "testdata"
UTC = timezone.utc
LOCAL = timezone(timedelta(hours=1))
RUNS = json.loads((DATA / "gh_runs_master_2026-11-30.json").read_text(encoding="utf-8"))["workflow_runs"]
JOBS = json.loads((DATA / "gh_jobs_windows_success_2026-11-30.json").read_text(encoding="utf-8"))["jobs"]
PR1893 = json.loads((DATA / "gh_pr_1893_rollup_2026-11-30.json").read_text(encoding="utf-8"))
RABBIT = json.loads((DATA / "coderabbit_comments_2026-11.json").read_text(encoding="utf-8"))


def comments(pr: int) -> list[dict]:
    return [c for c in RABBIT if c["pr"] == pr]


class CiSectionTest(unittest.TestCase):
    """A: per open PR, the stage, the estimated finish from history medians and the cost of a push now."""

    def setUp(self):
        self.med = ci.medians(ci.job_samples("Windows", JOBS))

    def test_medians_from_a_recorded_run(self):
        self.assertEqual(self.med["Windows / build"], 42.6)
        self.assertEqual(set(self.med), {"Windows / build", "Windows / Windows tests 1/3", "Windows / Windows tests 2/3",
                                         "Windows / Windows tests 3/3", "Windows / Windows test shard coverage"})

    def test_pr_1893_at_08_40(self):
        now = datetime(2026, 11, 30, 7, 40, tzinfo=UTC)
        report = ci.pr_ci(PR1893["statusCheckRollup"], {**self.med, "Windows / build": 167.0}, now)
        self.assertEqual(len(report["running"]), 7)
        build = next(r for r in report["running"] if r["check"] == "Windows / build")
        self.assertEqual((build["elapsed"], build["median"], build["over"]), (73, 167.0, False))
        self.assertEqual(report["finish"], "2026-11-30T09:13:37+00:00", "06:26:37 start + 167 min")
        self.assertEqual(report["push_cost"], 73)
        self.assertIn("Sanitizers / TSan (Linux) tests 2/4", report["unknown"], "no history: said, not guessed")
        line = ci.ci_line("1893", report, LOCAL)
        self.assertIn("done ~10:13", line)
        self.assertIn("a push now throws away ~73 min", line)

    def test_past_its_median_is_said(self):
        report = ci.pr_ci(PR1893["statusCheckRollup"], self.med, datetime(2026, 11, 30, 8, 40, tzinfo=UTC))
        line = ci.ci_line("1893", report, LOCAL)
        self.assertNotIn("past its median", line.split(";")[1], "the longest has no median")
        build = next(r for r in report["running"] if r["check"] == "Windows / build")
        self.assertTrue(build["over"])

    def test_nothing_running_is_no_line(self):
        self.assertIsNone(ci.ci_line("1", ci.pr_ci([], {}, datetime.now(UTC)), LOCAL))

    def test_job_ref(self):
        self.assertEqual(ci.job_ref("https://github.com/o/r/actions/runs/46366347650/job/141672838261"), (46366347650, 141672838261))


class JobLogTest(unittest.TestCase):
    def test_step_timeout_from_the_lavapipe_nightly(self):
        parsed = ci.parse_job_log((DATA / "gh_job_log_lavapipe_timeout.txt").read_text(encoding="utf-8"))
        self.assertEqual(parsed["timeout"]["minutes"], 150)
        self.assertIsNone(parsed["infra"])
        self.assertEqual(ci.signatures(parsed), ["timeout Run the scene suite on the windowless Vulkan context (lavapipe)"])

    def test_compile_error_from_the_cross_vendor_nightly(self):
        parsed = ci.parse_job_log((DATA / "gh_job_log_msvc_compile_error.txt").read_text(encoding="utf-8"))
        self.assertEqual(parsed["compile"], ["OloEngine/tests/Rendering/ReflectionProbeDistanceFieldTest.cpp"])
        self.assertIsNone(parsed["infra"], "a compile error is never infrastructure")

    def test_tests_and_the_running_test_at_a_timeout(self):
        log = "\n".join([
            "2026-11-30T07:00:00.0Z [ RUN      ] A.Passes", "2026-11-30T07:00:01.0Z [       OK ] A.Passes (5 ms)",
            "2026-11-30T07:00:02.0Z [ RUN      ] B.Fails", "2026-11-30T07:00:03.0Z [  FAILED  ] B.Fails (9 ms)",
            "2026-11-30T07:00:04.0Z [ RUN      ] C.Hangs",
            "2026-11-30T07:30:00.0Z ##[error]The action 'Run tests' has timed out after 30 minutes.",
            "[  FAILED  ] 1 test, listed below:", "[  FAILED  ] B.Fails",
            "  12 - LuaSuite (Failed)", "FAIL: test_x (test_fleet.GateTest.test_x)", "ERROR: test_y (test_fleet.GateTest)"])
        parsed = ci.parse_job_log(log)
        self.assertEqual(parsed["tests"], ["B.Fails", "LuaSuite", "test_fleet.GateTest.test_x", "test_fleet.GateTest.test_y"])
        self.assertEqual(parsed["timeout"], {"step": "Run tests", "minutes": 30, "running": "C.Hangs"})

    def test_infrastructure_only_when_nothing_else_explains_it(self):
        self.assertEqual(ci.parse_job_log("##[error]The runner has received a shutdown signal.")["infra"], "runner lost")
        self.assertEqual(ci.parse_job_log("E: Failed to fetch https://packages.microsoft.com/x 403  Forbidden")["infra"],
                         "apt 403 (packages.microsoft.com)")
        self.assertIsNone(ci.parse_job_log("[  FAILED  ] A.B\nlost communication with the server")["infra"])


class CrossPrAndMasterTest(unittest.TestCase):
    """D: one row per failure that spans PRs, a red master, red nightlies."""

    def test_same_test_on_two_prs(self):
        rows = ci.cross_pr_rows({"#1893": ["test A.B", "test C.D"], "#1883": ["test A.B"], "master": ["compile X"]})
        self.assertEqual(rows, ["ci-cross-pr test A.B: failing on #1883, #1893; run one ci-triage pass and message every affected worker"])
        self.assertTrue(ci.cross_pr_rows({"master": ["test A.B"], "#1": ["test A.B"]})[0].startswith("ci-cross-pr test A.B: failing on master, #1"))

    def test_nightlies_red_two_nights_on_2026_11_30(self):
        records = {r["workflow"]: r for r in ci.nightly_rows(RUNS)}
        self.assertEqual(sorted(records), ["Cross-Vendor Conformance", "Vulkan Software Conformance"])
        vsc = records["Vulkan Software Conformance"]
        self.assertEqual(vsc["days"], ["2026-11-29", "2026-11-30"])
        self.assertEqual(vsc["first_red"]["head_sha"][:9], "a17717c29")
        self.assertNotIn("Dist archive", records, "green")
        self.assertNotIn("GPU Sanitizers (AMD, self-hosted)", records, "cancelled is not red")

    def test_master_red_leaves_the_nightlies_to_their_row(self):
        nightly = {r["workflow"] for r in ci.nightly_rows(RUNS)}
        rows = ci.master_red_rows(RUNS, nightly)
        self.assertEqual(len(rows), 1, rows)
        self.assertTrue(rows[0].startswith("master-red GPU Conformance (AMD showcase, weekly): the schedule run 46224717244"))
        self.assertEqual(len(ci.master_red_rows(RUNS, set())), 3)

    def test_a_red_push_names_the_last_green_sha(self):
        runs = [{"id": 2, "name": "Windows", "event": "push", "status": "completed", "conclusion": "failure",
                 "created_at": "2026-11-30T08:00:00Z", "head_sha": "bad0000000"},
                {"id": 1, "name": "Windows", "event": "push", "status": "completed", "conclusion": "success",
                 "created_at": "2026-11-30T06:00:00Z", "head_sha": "good000000"}]
        self.assertIn("or merge good00000 (its last green run)", ci.master_red_rows(runs, set())[0])

    def test_nightly_issue_body_carries_a_score_block(self):
        record = {r["workflow"]: r for r in ci.nightly_rows(RUNS)}["Cross-Vendor Conformance"]
        body = ci.nightly_issue_body(record, ["compile OloEngine/tests/Rendering/ReflectionProbeDistanceFieldTest.cpp"])
        self.assertIn("```olo-score", body)
        self.assertIn('areas: ["Tests/CI"]', body)
        self.assertIn("2026-11-29 and 2026-11-30", body)

    def test_infra_rerun_only_once_and_only_first_attempts(self):
        jobs = [{"run": 1, "infra": "runner lost"}, {"run": 2, "infra": "network"}, {"run": 3, "infra": None},
                {"run": 4, "infra": "network"}, {"run": 5, "infra": "network"}]
        runs = {1: {"status": "completed", "run_attempt": 1}, 2: {"status": "completed", "run_attempt": 2},
                3: {"status": "completed", "run_attempt": 1}, 4: {"status": "in_progress", "run_attempt": 1},
                5: {"status": "completed", "run_attempt": 1}}
        self.assertEqual([j["run"] for j in ci.rerun_candidates(jobs, runs, {"5": {}})], [1])


class CodeRabbitTest(unittest.TestCase):
    """E and #1891 item 16: the reset time lives in the edited MAIN comment, never in the reply."""

    def test_reset_from_the_main_comment(self):
        state = ci.coderabbit_state(comments(1873))
        self.assertEqual(state, {"state": "limited", "reset": "2026-11-28T17:36:07+00:00", "updated_at": "2026-11-28T17:16:07Z"})

    def test_the_reply_carries_no_time_and_is_not_the_main_comment(self):
        self.assertEqual(ci.coderabbit_state(comments(1883))["state"], "none")

    def test_too_many_files_and_billing_lines_ignored(self):
        state = ci.coderabbit_state(comments(1887))
        self.assertEqual((state["state"], state["files"]), ("skipped-files", 156))
        self.assertNotIn("billing", json.dumps(state).lower())

    def test_reviewed(self):
        self.assertEqual(ci.coderabbit_state(comments(1893))["state"], "reviewed")

    def test_unparseable_time_is_unknown_not_now(self):
        c = [{"user": {"login": "coderabbitai[bot]"}, "created_at": "2026-11-30T08:00:00Z", "updated_at": "2026-11-30T08:10:00Z",
              "body": "<!-- This is an auto-generated comment: summarize by coderabbit.ai -->\n"
                      "<!-- This is an auto-generated comment: rate limited by coderabbit.ai -->\nReview limit reached\n"
                      "Next included review available soon."}]
        self.assertEqual(ci.coderabbit_state(c), {"state": "limited", "reset": None, "updated_at": "2026-11-30T08:10:00Z"})
        hours = [{**c[0], "body": c[0]["body"].replace("soon.", "in 1 hour and 5 minutes.")}]
        self.assertEqual(ci.coderabbit_state(hours)["reset"], "2026-11-30T09:15:00+00:00")

    def test_every_cooldown_unit_counts_from_the_edit(self):
        """#1968: "59 seconds" read as an unknown reset and scheduled no slot. Seconds, minutes, hours
        and their joined forms each add to the edit time."""
        edited = "2026-12-07T00:40:12Z"
        for text, reset in [("Next included review available in 59 seconds.", "2026-12-07T00:41:11+00:00"),
                            ("Next included review available in 1 second.", "2026-12-07T00:40:13+00:00"),
                            ("**Next included review available in 1 minute.**", "2026-12-07T00:41:12+00:00"),
                            ("Next included review available in 38 minutes.", "2026-12-07T01:18:12+00:00"),
                            ("Next included review available in 1 hour.", "2026-12-07T01:40:12+00:00"),
                            ("Next included review available in 1 hour and 5 minutes.", "2026-12-07T01:45:12+00:00"),
                            ("Next included review available in 2 minutes and 30 seconds.", "2026-12-07T00:42:42+00:00"),
                            ("Next included review available in 1 hour, 2 minutes and 3 seconds.", "2026-12-07T01:42:15+00:00")]:
            with self.subTest(text=text):
                c = [{"user": {"login": "coderabbitai[bot]"}, "created_at": "2026-12-06T10:14:07Z", "updated_at": edited,
                      "body": f"<!-- auto-generated comment: summarize by coderabbit.ai -->\nReview limit reached\n{text}"}]
                self.assertEqual(ci.coderabbit_state(c), {"state": "limited", "reset": reset, "updated_at": edited})

    def test_a_missing_or_wordless_cooldown_stays_unknown(self):
        for text in ("Next included review available soon.", "Next included review available in a while.",
                     "Next included review available in 5 secondsish.", "Review limit reached."):
            with self.subTest(text=text):
                self.assertIsNone(ci.reset_delta(text))

    def test_1960s_seconds_refusal_schedules_its_slot(self):
        """The recorded #1960 main comment (edited 00:40:12Z, "59 seconds") and its reply: the repository
        reset is 00:41:11Z and `fleet.py coderabbit` gives the PR a slot there, not "reset time UNKNOWN"."""
        recorded = json.loads((DATA / "coderabbit_comments_2026-12-07.json").read_text(encoding="utf-8"))
        self.assertEqual(ci.coderabbit_state(recorded[1:])["state"], "none", "the reply names a time but is never read")
        state = ci.coderabbit_state(recorded)
        self.assertEqual(state, {"state": "limited", "reset": "2026-12-07T00:41:11+00:00", "updated_at": "2026-12-07T00:40:12Z"})
        self.assertEqual(ci.repo_reset({"1960": state})["reset"], "2026-12-07T00:41:11+00:00")
        now = datetime(2026, 12, 7, 0, 40, 30, tzinfo=UTC)
        plan = fleet.coderabbit_report({"prs": {"1960": {"checks": self.checks(), "coderabbit": state}}}, now)
        self.assertEqual(([(s["pr"], s["at"]) for s in plan["slots"]], plan["unknown"]),
                         ([("1960", "2026-12-07T00:41:11+00:00")], []))
        self.assertEqual(plan["lines"][0], "reset at 00:41:11 (00:41:11Z): main comment of #1960, edited 2026-12-07T00:40:12Z")
        self.assertTrue(fleet.coderabbit_report({"prs": {"1960": {"checks": self.checks(), "coderabbit": state}}},
                                                datetime(2026, 12, 7, 0, 41, 30, tzinfo=UTC))["rows"][0]
                        .startswith("coderabbit-due #1960"))

    PAUSED = json.loads((DATA / "coderabbit_comments_paused_2026-12.json").read_text(encoding="utf-8"))

    def test_a_paused_review_behind_the_head_gets_a_slot(self):
        """#1962 at 07:29:02Z: auto-review paused with "Latest commit, not reviewed". It read as
        `reviewed`, so fleet.py gave it no slot and the orchestrator found it by hand. It now waits for
        a trigger like a limited PR, names no reset, and does not decide the repository's reset."""
        behind = [c for c in self.PAUSED if c["pr"] == 1962]
        state = ci.coderabbit_state(behind)
        self.assertEqual((state["state"], state["unreviewed"], state["reset"]),
                         ("paused", "c935420519920836cbdcf2e260a06cfbeabac3ea", None))
        self.assertIsNone(ci.repo_reset({"1962": state}))
        now = datetime(2026, 12, 7, 10, 30, tzinfo=UTC)
        plan = fleet.coderabbit_report({"prs": {"1962": {"checks": self.checks(), "coderabbit": state}}}, now)
        self.assertEqual(([(s["pr"], s["at"]) for s in plan["slots"]], plan["unknown"]), ([("1962", now.isoformat())], []))
        self.assertTrue(plan["rows"][0].startswith("coderabbit-due #1962"), plan["rows"])

    def test_a_paused_review_caught_up_is_reviewed(self):
        """#1945 at 13:21:57Z: the paused block stays after a review, with only "Last reviewed commit":
        no slot, or every tick would trigger it again."""
        state = ci.coderabbit_state([c for c in self.PAUSED if c["pr"] == 1945])
        self.assertEqual(state["state"], "reviewed")
        plan = fleet.coderabbit_report({"prs": {"1945": {"checks": self.checks(), "coderabbit": state}}},
                                       datetime(2026, 12, 5, 14, 0, tzinfo=UTC))
        self.assertEqual((plan["slots"], plan["rows"]), ([], []))

    def test_a_triggered_paused_pr_waits_through_mid_review_edits_and_returns_after_the_gap(self):
        """A paused main comment is edited while its review runs, still naming the commit as not
        reviewed: that edit is no answer, so no second trigger. Still paused a full post gap after the
        trigger, the trigger got no review (refused in a reply only) and the PR is ready again."""
        state = {**ci.coderabbit_state([c for c in self.PAUSED if c["pr"] == 1962]), "updated_at": "2026-12-07T11:00:30Z"}
        prs = {"1962": {"checks": self.checks()}}
        posts = {"1962": "2026-12-07T11:00:00+00:00"}
        mid = ci.slot_plan(prs, {"1962": state}, None, datetime(2026, 12, 7, 11, 5, tzinfo=UTC), posts)
        self.assertEqual((mid["awaiting"], mid["slots"]), (["1962"], []), "an edit during the review is not its answer")
        after = ci.slot_plan(prs, {"1962": state}, None, datetime(2026, 12, 7, 12, 1, tzinfo=UTC), posts)
        self.assertEqual((after["awaiting"], [s["pr"] for s in after["slots"]]), ([], ["1962"]))
        limited = {"state": "limited", "reset": "2026-12-07T12:00:00+00:00", "updated_at": "2026-12-07T11:00:30Z"}
        refused = ci.slot_plan(prs, {"1962": limited}, ci.repo_reset({"1962": limited}), datetime(2026, 12, 7, 11, 5, tzinfo=UTC), posts)
        self.assertEqual(refused["awaiting"], [], "a limited edit after the trigger is its refusal: the answer")

    def test_only_the_paused_block_says_a_commit_is_owed(self):
        caught_up = [c for c in self.PAUSED if c["pr"] == 1945][0]
        quoted = {**caught_up, "body": caught_up["body"] + "\nWalkthrough quoting: Latest commit, not reviewed: abcdef1234567\n"}
        self.assertEqual(ci.coderabbit_state([quoted])["state"], "reviewed")

    def test_paused_prs_are_not_called_limited(self):
        state = ci.coderabbit_state([c for c in self.PAUSED if c["pr"] == 1962])
        plan = ci.slot_plan({"1962": {"checks": self.checks(failed=["build"])}}, {"1962": state}, None,
                            datetime(2026, 12, 7, 10, 30, tzinfo=UTC))
        self.assertIn("limited or paused, its head will change first: #1962 (failed: build)",
                      ci.coderabbit_lines(plan, datetime(2026, 12, 7, 10, 30, tzinfo=UTC), UTC))

    def checks(self, **kw):
        return {"success": ["a"], "pending": [], "failed": [], "other": [], **kw}

    def test_slots_45_min_apart_closest_to_merge_first_failed_heads_wait(self):
        limited = {"state": "limited", "reset": "2026-11-30T09:00:00+00:00", "updated_at": "2026-11-30T08:40:00Z"}
        prs = {"10": {"checks": self.checks(), "mergeable": "BLOCKED", "gate_missing": ["mergeable=BLOCKED", "1 unresolved thread(s)"]},
               "11": {"checks": self.checks(other=["CodeRabbit=NEUTRAL"]), "gate_missing": ["not SUCCESS: CodeRabbit=NEUTRAL"]},
               "12": {"checks": self.checks(pending=["build"])},
               "15": {"checks": self.checks(failed=["build"])},
               "13": {"checks": self.checks(), "files": 156},
               "14": {"checks": self.checks()}}
        states = {"10": limited, "11": limited, "12": limited, "13": limited, "14": {"state": "reviewed"},
                  "15": {**limited, "updated_at": "2026-11-30T08:30:00Z"}}
        plan = ci.slot_plan(prs, states, ci.repo_reset(states), datetime(2026, 11, 30, 8, 50, tzinfo=UTC))
        self.assertEqual([(s["pr"], s["at"]) for s in plan["slots"]],
                         [("11", "2026-11-30T09:00:00+00:00"), ("10", "2026-11-30T09:45:00+00:00"),
                          ("12", "2026-11-30T10:30:00+00:00")], "running CI ranks last but uses its slot")
        self.assertEqual(plan["ci_failed"], ["15 (failed: build)"], "a failed check means a fix push: no review of this head")
        self.assertTrue(plan["flags"][0].startswith("coderabbit-too-many-files #13: 156 changed files"))
        self.assertEqual(ci.coderabbit_due_rows(plan, datetime(2026, 11, 30, 8, 59, tzinfo=UTC)), plan["flags"])
        due = ci.coderabbit_due_rows(plan, datetime(2026, 11, 30, 9, 50, tzinfo=UTC))
        self.assertTrue(due[0].startswith("coderabbit-due #11"), "one trigger per tick, the earliest slot")
        lines = ci.coderabbit_lines(plan, datetime(2026, 11, 30, 8, 50, tzinfo=UTC), LOCAL)
        self.assertEqual(lines[0], "reset at 10:00:00 (09:00:00Z): main comment of #13, edited 2026-11-30T08:40:00Z",
                         "a tie: the highest PR; local time and Z")

    def test_repo_reset_takes_the_newest_edit(self):
        states = {"1": {"state": "limited", "reset": "2026-11-30T09:00:00+00:00", "updated_at": "2026-11-30T08:40:00Z"},
                  "2": {"state": "limited", "reset": "2026-11-30T10:00:00+00:00", "updated_at": "2026-11-30T09:20:00Z"}}
        self.assertEqual(ci.repo_reset(states)["from_pr"], "2")


class FindingsTest(unittest.TestCase):
    """E's learning loop: resolved findings counted by CodeRabbit's category and the code area."""

    THREADS = json.loads((DATA / "coderabbit_threads_2026-11.json").read_text(encoding="utf-8"))

    def test_the_tag_and_title_of_a_recorded_finding(self):
        f = ci.finding(self.THREADS[0]["body"])
        self.assertEqual((f["severity"], f["category"], f["effort"]), ("Minor", "Functional Correctness", "Quick win"))
        self.assertEqual(f["title"], "Do not show the GPU as free when status is unavailable.")
        self.assertIsNone(ci.finding("Thanks, fixed in abc123."))

    def test_recurring_on_three_prs(self):
        f = {"category": "Functional Correctness", "title": "t", "severity": "Minor", "effort": ""}
        rows = [(1, "OloEngine/src/OloEngine/Renderer/A.cpp", f), (2, "OloEngine/src/OloEngine/Renderer/B.cpp", f),
                (2, "OloEngine/src/OloEngine/Renderer/C.cpp", f), (3, "OloEngine/src/OloEngine/Renderer/D.cpp", f),
                (4, ".claude/scripts/fleet.py", f)]
        area = lambda p: "Renderer" if "/Renderer/" in p else None  # noqa: E731
        out = ci.recurring_findings(rows, area)
        self.assertEqual([(g["category"], g["area"], g["prs"], g["count"]) for g in out],
                         [("Functional Correctness", "Renderer", [1, 2, 3], 4)])
        report = ci.findings_report(rows, out, 7, 4)
        self.assertTrue(any(line.startswith("PROPOSE a .coderabbit.yaml path instruction or agent rule: Functional Correctness in Renderer")
                            for line in report))
        self.assertIn("no (category, area) on 3+ PRs", "\n".join(ci.findings_report(rows[:1], [], 7, 1)))


class StatusIntegrationTest(unittest.TestCase):
    """The CI and CODERABBIT sections in `status` from a snapshot carrying the recorded data."""

    def cur(self):
        rollup = [{k: i.get(k) for k in fleet.ROLLUP_KEEP} for i in PR1893["statusCheckRollup"]]
        return {"taken_at": "2026-11-30T07:40:00+00:00", "worktrees": {}, "holds": {}, "gpu": fleet.empty_gpu(),
                "builds_running": 0, "new_issues": [], "ready_to_launch": [], "errors": [], "master_runs": RUNS,
                "prs": {"1893": {"branch": "feature/m", "head": "x", "mergeable": "MERGEABLE", "threads": 0, "worktree": "m",
                                 "checks": fleet.summarize_checks(PR1893["statusCheckRollup"]), "rollup": rollup,
                                 "coderabbit": ci.coderabbit_state(comments(1893)), "files": 44, "gate_missing": []}},
                "ci_failures": [{"source": "master", "run": 46349426927, "job": 141619275111, "check": "Cross-Vendor Conformance / x",
                                 "tests": [], "compile": ["OloEngine/tests/Rendering/ReflectionProbeDistanceFieldTest.cpp"],
                                 "timeout": None, "infra": None},
                                {"source": "#1893", "run": 1, "job": 2, "check": "Windows / build", "tests": [],
                                 "compile": ["OloEngine/tests/Rendering/ReflectionProbeDistanceFieldTest.cpp"], "timeout": None, "infra": None},
                                {"source": "#1893", "run": 3, "job": 4, "check": "Sanitizers / x", "tests": [], "compile": [],
                                 "timeout": None, "infra": "runner lost"}]}

    def test_sections_and_rows(self):
        now = datetime(2026, 11, 30, 8, 40, tzinfo=LOCAL)
        payload = fleet.status_payload(None, self.cur(), {"holds": {}, "ci_reruns": {}}, now,
                                       med={"Windows / build": 167.0})
        text = fleet.format_status(payload)
        self.assertIn("CI:\n  #1893: 7 running, 0 queued", text)
        self.assertIn("CODERABBIT:\n  no limited PR: no reset pending", text)
        rows = payload["standing"]
        self.assertIn("ci-cross-pr compile OloEngine/tests/Rendering/ReflectionProbeDistanceFieldTest.cpp: failing on master, #1893; "
                      "run one ci-triage pass and message every affected worker", rows)
        self.assertTrue(any(r.startswith("nightly-red Vulkan Software Conformance: red on 2026-11-29 and 2026-11-30") for r in rows))
        self.assertTrue(any(r.startswith("ci-infra #1893 Sanitizers / x: infrastructure (runner lost)") for r in rows))
        logged = fleet.status_payload(None, self.cur(), {"holds": {}, "ci_reruns": {"3": {}}}, now)
        self.assertFalse(any(r.startswith("ci-infra") for r in logged["standing"]), "re-run once, then not again")
        self.assertIn("no CI history yet", "\n".join(logged["ci"]["lines"]))
        json.dumps(payload)

    def test_failed_logs_are_read_once_and_only_by_a_deep_gather(self):
        prs = {"1893": {"rollup": [{"name": "build", "workflowName": "Windows", "conclusion": "FAILURE",
                                    "detailsUrl": "https://github.com/o/r/actions/runs/7/job/8"}]}}
        calls = []

        def gh(args):
            calls.append(args)
            return "[  FAILED  ] A.B (3 ms)\n"

        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(fleet, "gh_call", gh):
            shallow, _ = fleet.gather_ci_failures(Path(tmp), "o/r", prs, [], deep=False)
            self.assertEqual((calls, shallow[0].get("pending_log")), ([], True))
            deep, _ = fleet.gather_ci_failures(Path(tmp), "o/r", prs, [], deep=True)
            self.assertEqual(deep[0]["tests"], ["A.B"])
            again, _ = fleet.gather_ci_failures(Path(tmp), "o/r", prs, [], deep=True)
            self.assertEqual(len(calls), 1, "a log is fetched once")
            self.assertEqual(again[0]["tests"], ["A.B"])

    def test_only_a_deep_gather_writes_the_cache_and_it_prunes(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            stale = {"run:1": [{"id": 9, "name": "x"}], "9": {"tests": [], "fetched_at": "2026-10-01T00:00:00+00:00"}}
            fleet.save(fdir / "ci_logs.json", stale)
            before = (fdir / "ci_logs.json").stat().st_mtime_ns
            with mock.patch.object(fleet, "gh_call", lambda args: self.fail("no fetch")):
                fleet.gather_ci_failures(fdir, "o/r", {}, [], deep=False)
            self.assertEqual((fdir / "ci_logs.json").stat().st_mtime_ns, before, "the mod's gather never writes it")
            with mock.patch.object(fleet, "gh_call", lambda args: self.fail("no fetch")):
                fleet.gather_ci_failures(fdir, "o/r", {}, [], deep=True)
            self.assertEqual(fleet.load(fdir / "ci_logs.json", None), {}, "a run gone from master's listing and a 2-month-old log go")


if __name__ == "__main__":
    unittest.main()
