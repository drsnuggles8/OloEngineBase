"""Offline tests for #1907: CodeRabbit slots planned from the measured review quota, and SKIPPED
checks counted as done. The data is recorded from the GitHub API on 2026-11-30 (testdata/):

- coderabbit_reviews_2026-11-30.json: CodeRabbit's reviews and main comments of 11 PRs, bodies
  trimmed to the marker and limit lines;
- gh_pr_1903_rollup_2026-11-30.json: #1903's check rollup at 100ad5d8c (30 SUCCESS, 3 SKIPPED,
  CodeRabbit NEUTRAL).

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
NOW = datetime(2026, 11, 30, 16, 1, tzinfo=timezone.utc)  # the recording; a gather's clock is pinned to it
RECORDED = json.loads((DATA / "coderabbit_reviews_2026-11-30.json").read_text(encoding="utf-8"))
PR1903 = json.loads((DATA / "gh_pr_1903_rollup_2026-11-30.json").read_text(encoding="utf-8"))


def at(hhmmss: str, day: int = 30) -> datetime:
    h, m, s = (int(x) for x in hhmmss.split(":"))
    return datetime(2026, 11, day, h, m, s, tzinfo=UTC)


def reviews(pr: int) -> list[dict]:
    return [r for r in RECORDED["reviews"] if r["pr"] == pr]


def state(pr: int) -> dict:
    return ci.coderabbit_state([c for c in RECORDED["comments"] if c["pr"] == pr])


def recorded_history(until: datetime) -> dict:
    """What a gather at `until` would have seen: every recorded review and refusal up to then."""
    times = {str(pr): [t for t in ci.review_times(reviews(pr)) if ci.parse_ts(t) <= until]
             for pr in {r["pr"] for r in RECORDED["reviews"]}}
    refusals = [r for pr in {c["pr"] for c in RECORDED["comments"]} if (r := ci.refusal(str(pr), state(pr)))
                and ci.parse_ts(r["at"]) <= until]
    return ci.merge_history({}, times, refusals, until)


class CiGreenTest(unittest.TestCase):
    """SKIPPED is done; CANCELLED and the rest still block. #1903's real rollup."""

    def test_success_plus_skipped_is_green(self):
        checks = fleet.summarize_checks(PR1903["statusCheckRollup"])
        self.assertEqual((len(checks["success"]), len(checks["other"])), (30, 4))
        self.assertIn("CodeRabbit=NEUTRAL", checks["other"])
        self.assertTrue(ci.ci_green(checks), "30 SUCCESS + 3 SKIPPED + CodeRabbit NEUTRAL is a green head")

    def test_success_plus_cancelled_is_not_green(self):
        rollup = [dict(i) for i in PR1903["statusCheckRollup"]]
        skipped = next(i for i in rollup if i.get("conclusion") == "SKIPPED")
        skipped["conclusion"] = "CANCELLED"
        self.assertFalse(ci.ci_green(fleet.summarize_checks(rollup)))

    def test_neutral_or_stale_from_another_check_still_blocks(self):
        for conclusion in ("NEUTRAL", "STALE"):
            rollup = [dict(i) for i in PR1903["statusCheckRollup"]]
            next(i for i in rollup if i.get("conclusion") == "SKIPPED")["conclusion"] = conclusion
            self.assertFalse(ci.ci_green(fleet.summarize_checks(rollup)), conclusion)

    def test_only_skipped_is_not_green(self):
        self.assertFalse(ci.ci_green({"success": [], "pending": [], "failed": [], "other": ["a=SKIPPED"]}))


class ReviewHistoryTest(unittest.TestCase):
    def test_thread_replies_and_batch_continuations_are_not_reviews(self):
        self.assertEqual(ci.review_times(reviews(1893)), ["2026-11-30T06:38:16Z", "2026-11-30T14:34:07Z"],
                         "the eight empty 10:19Z reviews are thread replies")
        self.assertEqual(ci.review_times(reviews(1900)),
                         ["2026-11-30T10:06:55Z", "2026-11-30T12:32:45Z", "2026-11-30T13:25:16Z"],
                         "10:08:04Z continues the 10:06:55Z review")

    def test_refusals_from_the_recorded_main_comments(self):
        self.assertEqual(ci.refusal("1903", state(1903)),
                         {"pr": "1903", "at": "2026-11-30T15:53:24+00:00", "reset": "2026-11-30T16:27:24+00:00"})
        self.assertEqual(ci.refusal("1893", state(1893))["reset"], "2026-11-30T15:22:45+00:00")
        self.assertIsNone(ci.refusal("1887", state(1887)), "too many files is not a quota refusal")

    def test_merge_keeps_a_refusal_its_pr_no_longer_shows_and_prunes_old_entries(self):
        now = at("16:00:00")
        first = ci.merge_history({}, {"1893": ["2026-11-30T14:34:07Z"]}, [ci.refusal("1903", state(1903))], now)
        again = ci.merge_history(first, {"1893": ["2026-11-30T14:34:07Z"]}, [], now)
        self.assertEqual(again, first, "the same review twice is one; a refusal stays once its comment changes")
        later = ci.merge_history(again, {}, [], now + timedelta(hours=49))
        self.assertEqual(later, {"reviews": [], "refusals": []})


class QuotaModelTest(unittest.TestCase):
    """2026-11-30: #1893's review ended 14:34:07Z and its next push was refused 38 s later with
    48 minutes (15:22:45Z). #1906's review ended 15:37:00Z; #1903's trigger at 15:53Z was refused
    with 34 minutes (16:27:24Z). The issue's "#1893 review at ~15:23Z" was that reset."""

    def test_fitted_from_four_refusals(self):
        model = ci.quota_model(recorded_history(at("16:00:00")))
        self.assertTrue(model["fitted"])
        self.assertEqual([(p["review_pr"], p["refusal_pr"], p["gap"]) for p in model["pairs"]],
                         [("1880", "1880", 55.1), ("1900", "1904", 47.1), ("1893", "1893", 48.6), ("1906", "1903", 50.4)])
        self.assertEqual(model["gap"], 56)
        self.assertEqual(model["rolling60"], 2, "printed as evidence: 12:32Z and 13:25Z both ended within an hour")

    def test_no_slot_before_the_reset_1903s_refusal_names(self):
        now = at("15:55:00")
        history = recorded_history(now)
        states = {"1903": state(1903)}
        prs = {"1903": {"checks": fleet.summarize_checks(PR1903["statusCheckRollup"])}}
        plan = ci.slot_plan(prs, states, ci.repo_reset(states), now, model=ci.quota_model(history))
        self.assertEqual([s["pr"] for s in plan["slots"]], ["1903"], "SKIPPED is done: green, first")
        slot = datetime.fromisoformat(plan["slots"][0]["at"])
        self.assertGreaterEqual(slot, at("16:27:24"))
        self.assertEqual(slot, at("16:27:24"), "the refusal is newer than every review: its reset is exact, "
                                               "not #1906's 15:37:00Z + 56 min")

    def test_after_1893s_review_no_slot_before_its_reset(self):
        now = at("14:40:00")  # #1893 reviewed at 14:34:07Z, its push refused until 15:22:45Z
        states = {"1904": {"state": "limited", "reset": "2026-11-30T13:19:53+00:00", "updated_at": "2026-11-30T12:32:53Z"},
                  "1893": state(1893)}
        green = {"checks": {"success": ["a"], "pending": [], "failed": [], "other": []}}
        plan = ci.slot_plan({"1893": green, "1904": green}, states, ci.repo_reset(states), now,
                            model=ci.quota_model(recorded_history(now)))
        first = datetime.fromisoformat(plan["slots"][0]["at"])
        self.assertGreaterEqual(first, at("15:22:45"))
        self.assertEqual(datetime.fromisoformat(plan["slots"][1]["at"]) - first, timedelta(minutes=56))

    def test_a_re_edited_limited_comment_is_set_aside_not_fitted(self):
        now = at("17:00:00")
        drifted = {"pr": "1904", "at": "2026-11-30T15:50:00+00:00", "reset": "2026-11-30T16:45:00+00:00"}  # 68 min after 15:37
        history = ci.merge_history(recorded_history(at("16:00:00")), {}, [drifted], now)
        model = ci.quota_model(history)
        self.assertEqual(model["gap"], 56, "one drifted pair does not inflate the gap")
        self.assertEqual([(p["refusal_pr"], p["review_pr"], p["gap"]) for p in model["outliers"]], [("1904", "1906", 68.0)])
        self.assertIn("set aside (over 60 min, not that review's window)", ci.model_line(model, LOCAL))

    def test_a_review_after_the_refusal_adds_the_gap_and_a_trigger_after_it_an_hour(self):
        model = ci.quota_model(recorded_history(at("16:00:00")))
        reset = {"reset": "2026-11-30T16:27:24+00:00", "updated_at": "2026-11-30T15:53:24Z", "from_pr": "1903"}
        later = {**model, "last_reviews": [{"pr": "1904", "at": "2026-11-30T16:40:00+00:00"}]}
        self.assertEqual(ci.first_slot(at("16:41:00"), reset, later, {}), at("17:36:00"), "16:40 + 56")
        self.assertEqual(ci.first_slot(at("16:28:00"), reset, model, {"1903": "2026-11-30T16:28:00+00:00"}),
                         at("17:28:00"), "the trigger started a review: an hour on")
        self.assertEqual(ci.first_slot(at("15:55:00"), reset, model, {"1903": "2026-11-30T15:50:00+00:00"}),
                         at("16:27:24"), "a trigger the refusal answered does not push the slot")

    def test_a_skipped_check_does_not_rank_a_pr_behind(self):
        green = {"checks": {"success": ["a"], "pending": [], "failed": [], "other": ["Steam=SKIPPED"]}}
        limited = {"state": "limited", "reset": "2026-11-30T09:00:00+00:00", "updated_at": "2026-11-30T08:40:00Z"}
        prs = {"10": {**green, "mergeable": "BLOCKED", "gate_missing": ["mergeable=BLOCKED"]},
               "11": {**green, "gate_missing": ["not SUCCESS: test (Linux, Debug)=SKIPPED"],
                      "checks": {**green["checks"], "other": ["test (Linux, Debug)=SKIPPED"]}},
               "12": {**green, "gate_missing": ["not SUCCESS: test (Linux, Debug)=STALE"],
                      "checks": {**green["checks"], "other": ["test (Linux, Debug)=STALE"]}}}
        plan = ci.slot_plan(prs, {"10": limited, "11": limited, "12": limited}, ci.repo_reset({"10": limited}), at("08:50:00"))
        self.assertEqual([s["pr"] for s in plan["slots"]], ["11", "10", "12"],
                         "a comma-named SKIPPED check is green and ranks first; a STALE one is not green, so last")

    def test_only_a_head_about_to_change_is_held(self):
        def pr(failed=(), rollup=None, mergeable="MERGEABLE"):
            entry = {"checks": {"success": ["a"], "pending": [], "failed": list(failed), "other": []}, "mergeable": mergeable}
            return {**entry, "rollup": rollup} if rollup is not None else entry
        prs = {"20": pr(failed=["Linux / build"], rollup=[{"name": "Linux / build", "conclusion": "FAILURE"}]),
               "21": pr(failed=["Linux / build"], rollup=[{"name": "Linux / build", "conclusion": "TIMED_OUT"}]),
               "22": pr(failed=["Windows / test"], rollup=[{"name": "Windows / test", "conclusion": "CANCELLED"}]),
               "23": pr(failed=["CodeRabbit"], rollup=[{"name": "CodeRabbit", "conclusion": "FAILURE"}]),
               "24": pr(mergeable="CONFLICTING"),
               "25": pr(),
               "26": pr(failed=["external/build"], rollup=[{"context": "external/build", "state": "ERROR"}]),
               "27": pr(failed=["external/build"], rollup=[{"name": None, "conclusion": None}])}
        limited = {"state": "limited", "reset": "2026-11-30T09:00:00+00:00", "updated_at": "2026-11-30T08:40:00Z"}
        plan = ci.slot_plan(prs, {n: limited for n in prs}, ci.repo_reset({"20": limited}), at("08:50:00"))
        self.assertEqual(plan["ci_failed"], ["20 (failed: Linux / build)", "24 (merge conflict)", "26 (failed: external/build)",
                                             "27 (failed: external/build)"],
                         "a StatusContext's state counts like a CheckRun's conclusion; a rollup from before it kept "
                         "`context` cannot place the name, so it still holds")
        self.assertEqual([s["pr"] for s in plan["slots"]], ["23", "25", "21", "22"],
                         "a re-run (TIMED_OUT, CANCELLED) keeps the head: last, not held; CodeRabbit's own check never holds")

    def test_malformed_history_records_are_dropped_not_fatal(self):
        bad = {"reviews": [{"pr": "1", "at": ""}, {"pr": "2", "at": "0001-01-01T00:00:00Z"}, {"pr": "3", "at": "soon"}, "x"],
               "refusals": [{"pr": "4", "at": "2026-11-30T15:00:00Z", "reset": None}, {"pr": "5"}]}
        self.assertEqual(ci.merge_history(bad, {}, [], at("16:00:00")), {"reviews": [], "refusals": []})
        self.assertEqual(ci.quota_model(bad)["gap"], 45)
        self.assertIsNone(ci.refusal("6", {"state": "limited", "reset": "2026-11-30T16:00:00+00:00", "updated_at": "0001-01-01T00:00:00Z"}))

    def test_the_gap_is_the_ceiling_of_the_exact_gap_and_the_cap_is_exact(self):
        def history(*resets):
            refusals = [{"pr": str(i), "at": f"2026-11-30T1{i}:30:00+00:00", "reset": r} for i, r in enumerate(resets)]
            reviews = {str(i): [f"2026-11-30T1{i}:00:00+00:00"] for i in range(len(resets))}
            return ci.merge_history({}, reviews, refusals, at("18:00:00"))
        model = ci.quota_model(history("2026-11-30T10:55:01+00:00", "2026-11-30T11:55:02+00:00"))
        self.assertEqual(([p["gap"] for p in model["pairs"]], model["gap"]), ([55.0, 55.0], 56), "55 min 2 s needs 56")
        model = ci.quota_model(history("2026-11-30T10:55:00+00:00", "2026-11-30T11:55:00+00:00", "2026-11-30T13:00:02+00:00"))
        self.assertEqual(([p["refusal_pr"] for p in model["outliers"]], model["gap"]), (["2"], 55),
                         "60 min 2 s is over the cap although it displays as 60.0")
        self.assertIn("#2's refusal 60.03 after #2", ci.model_line(model, LOCAL), "the set-aside evidence shows why")

    def test_thin_history_falls_back_to_45(self):
        history = ci.merge_history({}, {"1893": ["2026-11-30T14:34:07Z"]}, [ci.refusal("1893", state(1893))], at("15:00:00"))
        model = ci.quota_model(history)
        self.assertEqual((model["fitted"], model["gap"], len(model["pairs"])), (False, 45, 1))
        self.assertIn("the 45 min fallback (1 refusal(s) with a review before them; 2 fit one)", ci.model_line(model, LOCAL))
        empty = ci.quota_model({})
        self.assertEqual((empty["gap"], empty["rolling60"], empty["last_reviews"]), (45, 0, []))

    def test_lines_show_the_model_and_both_clocks(self):
        now = at("15:55:00")
        states = {"1903": state(1903)}
        prs = {"1903": {"checks": fleet.summarize_checks(PR1903["statusCheckRollup"])}}
        plan = ci.slot_plan(prs, states, ci.repo_reset(states), now, model=ci.quota_model(recorded_history(now)))
        lines = ci.coderabbit_lines(plan, now, LOCAL)
        self.assertEqual(lines[0], "reset at 17:27:24 (16:27:24Z): main comment of #1903, edited 2026-11-30T15:53:24Z")
        self.assertTrue(lines[1].startswith("model: one review per 56 min after the last one ends, from 4 refusal(s) "
                                            "(#1880 ended 08:24 (07:24Z), #1880's refusal named 09:19 (08:19Z): 55.1;"), lines[1])
        self.assertIn("observed: at most 2 review(s) ending in any rolling 60 min; last reviews "
                      "#1900 14:25 (13:25Z), #1893 15:34 (14:34Z), #1906 16:37 (15:37Z)", lines[1])
        self.assertEqual(lines[2], "slot #1903: `@coderabbitai review` at 17:27:24 (16:27:24Z)")
        due = ci.coderabbit_due_rows(plan, at("16:28:00"))
        self.assertTrue(due[0].endswith("the next slot is 60 min after the trigger"), due[0])


class GatherHistoryTest(unittest.TestCase):
    """Every gather reads open PRs' reviews and the recently merged PRs (each merged PR until its
    merge is an hour old, then never again), and saves what is new. Nothing here touches ledger.json."""

    def gh(self, calls):
        def call(args):
            calls.append(args)
            if args[:2] == ["pr", "list"]:
                return [{"number": 1906, "mergedAt": "2026-11-30T15:45:00Z"},
                        {"number": 1800, "mergedAt": "2026-10-01T00:00:00Z"}]
            path = args[-1]
            num = int(path.split("/")[-2])
            if "/reviews" in path:
                return [reviews(num)]  # --slurp: one list per page
            return [c for c in RECORDED["comments"] if c["pr"] == num]
        return call

    def test_every_gather_reads_a_merged_pr_once_and_saves(self):
        prs = {"1903": {"coderabbit": state(1903)}}
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            fleet.save(fdir / "ledger.json", {"holds": {}})
            ledger_before = (fdir / "ledger.json").read_bytes(), (fdir / "ledger.json").stat().st_mtime_ns
            calls, errors = [], []
            with mock.patch.object(fleet, "gh_call", self.gh(calls)):
                first = fleet.gather_coderabbit_history(fdir, "o/r", prs, errors, NOW)
            self.assertEqual(fleet.load(fdir / "coderabbit_history.json", {}), first, "saved when seen")
            self.assertEqual(errors, [])
            self.assertIn({"pr": "1906", "at": "2026-11-30T15:37:00+00:00"}, first["reviews"],
                          "a PR reviewed and merged between orchestrator ticks is still counted")
            self.assertNotIn("1800", {r["pr"] for r in first["reviews"]}, "merged before the 24 h window")
            self.assertEqual(first["merged_read"], {}, "merged 16 min ago: a late review can still post")
            self.assertIn({"pr": "1903", "at": "2026-11-30T15:53:24+00:00", "reset": "2026-11-30T16:27:24+00:00"},
                          first["refusals"])
            calls.clear()
            with mock.patch.object(fleet, "gh_call", self.gh(calls)):
                again = fleet.gather_coderabbit_history(fdir, "o/r", prs, errors, NOW)
            self.assertEqual(again, first)
            self.assertIn("repos/o/r/pulls/1906/reviews?per_page=100", [c[-1] for c in calls], "not settled: read again")
            with mock.patch.object(fleet, "gh_call", self.gh(calls)):
                settled = fleet.gather_coderabbit_history(fdir, "o/r", prs, errors, at("17:00:00"))
            self.assertEqual(settled["merged_read"], {"1906": "2026-11-30T15:45:00+00:00"}, "75 min after the merge")
            calls.clear()
            with mock.patch.object(fleet, "gh_call", self.gh(calls)):
                fleet.gather_coderabbit_history(fdir, "o/r", prs, errors, at("17:10:00"))
            self.assertEqual([c[-1] for c in calls if c[:2] != ["pr", "list"]],
                             ["repos/o/r/pulls/1903/reviews?per_page=100"], "a settled #1906 is not read again")
            self.assertEqual(errors, [])
            self.assertEqual(((fdir / "ledger.json").read_bytes(), (fdir / "ledger.json").stat().st_mtime_ns), ledger_before)

    def test_a_malformed_merged_read_is_dropped_not_fatal(self):
        with tempfile.TemporaryDirectory() as tmp:
            fleet.save(Path(tmp) / "coderabbit_history.json", {"reviews": [], "refusals": [], "merged_read": ["1906"]})
            with mock.patch.object(fleet, "gh_call", self.gh([])):
                history = fleet.gather_coderabbit_history(Path(tmp), "o/r", {}, [], NOW)
        self.assertEqual(history["merged_read"], {})
        self.assertIn({"pr": "1906", "at": "2026-11-30T15:37:00+00:00"}, history["reviews"])

    def test_a_text_answer_is_an_error_and_the_merged_pr_stays_unread(self):
        def gh(args):
            if args[:2] == ["pr", "list"]:
                return [{"number": 1906, "mergedAt": "2026-11-30T14:00:00Z"}]
            return "<html>502 Bad Gateway</html>"  # gh_call hands back text it cannot parse
        errors = []
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(fleet, "gh_call", gh):
            history = fleet.gather_coderabbit_history(Path(tmp), "o/r", {"1903": {"coderabbit": state(1903)}}, errors, NOW)
        self.assertEqual(history["merged_read"], {}, "settled, but not read: the next gather retries it")
        self.assertEqual(len(errors), 2, errors)
        self.assertTrue(all("not a list" in e for e in errors))

    def test_a_failing_call_is_an_error_not_a_crash(self):
        def gh(args):
            raise RuntimeError("gh api failed: 502")
        errors = []
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(fleet, "gh_call", gh):
            history = fleet.gather_coderabbit_history(Path(tmp), "o/r", {"1903": {"coderabbit": state(1903)}}, errors, NOW)
        self.assertEqual(len(history["refusals"]), 1, "the live refusal still counts")
        self.assertEqual(len(errors), 2, "the merged listing and #1903's reviews")

    def test_a_full_merged_listing_is_reported_as_truncated(self):
        full = [{"number": 1000 + i, "mergedAt": "2026-11-30T15:00:00Z"} for i in range(fleet.MERGED_LISTING_LIMIT)]

        def gh(args):
            return full if args[:2] == ["pr", "list"] else []
        errors = []
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(fleet, "gh_call", gh):
            fleet.gather_coderabbit_history(Path(tmp), "o/r", {}, errors, NOW)
        self.assertEqual(errors, [f"CodeRabbit history: the merged-PR listing hit its {fleet.MERGED_LISTING_LIMIT}-PR limit; "
                                  "some merged PRs' reviews may be missing"])

    def test_a_malformed_merged_row_is_an_error_not_a_crash(self):
        rows = ["x", {"number": 7}, {"number": 8, "mergedAt": "soon"}, {"number": 9, "mergedAt": "2026-11-30T15:00:00Z"}]
        calls = []

        def gh(args):
            calls.append(args)
            return rows if args[:2] == ["pr", "list"] else []
        errors = []
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(fleet, "gh_call", gh):
            fleet.gather_coderabbit_history(Path(tmp), "o/r", {}, errors, NOW)
        self.assertEqual(len(errors), 3, errors)
        self.assertTrue(all("without a readable number or mergedAt" in e for e in errors))
        self.assertEqual([c[-1] for c in calls[1:]][-1], "repos/o/r/pulls/9/reviews?per_page=100", "#9 is still read")


if __name__ == "__main__":
    unittest.main()
