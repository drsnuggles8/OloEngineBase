"""Offline tests for the fleet's model roster (#2099): .claude/fleet/models.json, fleet_roster.py,
and fleet_stages.py reading every model choice from it.

    python -m unittest discover -s .claude/scripts -p "test_fleet*.py"
"""

from __future__ import annotations

import ast
import copy
import io
import json
import os
import re
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fleet  # noqa: E402
import fleet_roster as fr  # noqa: E402
import fleet_stages as st  # noqa: E402

SCRIPTS = Path(__file__).resolve().parent
REAL = json.loads(fr.ROSTER_FILE.read_text(encoding="utf-8"))

# The measurements the routing tests compare, fixed here: `usage --models --write` refreshes the
# checked-in roster's from the live ledger, which would move what these tests assert.
FIXED_USAGE = {
    ("claude", "claude-opus-5-5"): {"high": {
        "samples": 29, "wall_h": 59.23, "pct_per_hour": 1.01, "solo_samples": 10, "solo_pct_per_hour": 0.9,
        "stages": {"A": {"runs": 1, "pct_per_run": 2.0, "wall_h_per_run": 0.84},
                   "D": {"runs": 22, "pct_per_run": 1.86, "wall_h_per_run": 1.75}}}},
    ("codex", "gpt-6.3-astra"): {"high": {
        "samples": 77, "wall_h": 47.48, "pct_per_hour": 2.32, "solo_samples": 23, "solo_pct_per_hour": 2.31,
        "stages": {"C": {"runs": 3, "pct_per_run": 1.0, "wall_h_per_run": 0.46}}}},
    ("agy", "gemini-4-neon"): {
        "high": {"samples": 31, "wall_h": 22.86, "pct_per_hour": 2.1, "solo_samples": 11, "solo_pct_per_hour": 1.73,
                 "stages": {"B": {"runs": 6, "pct_per_run": 1.0, "wall_h_per_run": 0.22}}},
        "medium": {"samples": 9, "wall_h": 13.72, "pct_per_hour": 0.8, "solo_samples": 0, "solo_pct_per_hour": None,
                   "stages": {"B": {"runs": 1, "pct_per_run": 0.0, "wall_h_per_run": 0.11}}}},
}


def measured() -> dict:
    """Keep the historical Claude default paired with its FIXED_USAGE samples."""
    data = copy.deepcopy(REAL)
    data["defaults"]["claude"]["model"] = "claude-opus-5-5"
    for m in data["models"]:
        rows = FIXED_USAGE.get((m["provider"], m["id"]))
        m["usage"] = {"by_effort": copy.deepcopy(rows)} if rows else {}
    return data


def model(**kw) -> dict:
    base = {"id": "m", "provider": "codex", "name": "M", "meter": "codex", "efforts": ["low", "medium", "high"],
            "effort_cap": "high", "status": "approved", "since": "2026-12-18", "reason": "", "stages": ["A"],
            "work": ["implement"], "guidelines": [{"rule": "r", "source": "https://example.com", "read": "2026-12-18"}]}
    return {**base, **kw}


class with_roster:
    """Run fleet_stages against another roster (a parsed copy of the real one, edited)."""

    def __init__(self, data: dict):
        self.roster = fr.parse_roster(data, "test-roster.json")

    def __enter__(self):
        self.patch = mock.patch.object(st, "_ROSTER", self.roster)
        self.patch.start()
        return self.roster

    def __exit__(self, *exc):
        self.patch.stop()


class RosterFileTest(unittest.TestCase):
    def test_the_checked_in_roster_parses_and_its_defaults_are_approved(self):
        roster = fr.load_roster()
        self.assertEqual(roster.default("claude"), ("claude-opus-5-6", "high"))
        self.assertEqual(roster.default("codex"), ("gpt-6.3-astra", "high"))
        for role in fr.AGY_ROLES:
            m, _ = roster.find("agy", roster.default("agy", role)[0])
            self.assertEqual(m.status, "approved", role)

    def test_claude_5_6_approval_and_doubled_limits(self):
        roster = fr.load_roster()
        for model_id in ("claude-opus-5-6", "claude-sonnet-5-6"):
            self.assertEqual(roster.check("claude", model_id).status, "approved", model_id)
        self.assertEqual(roster.review_claude_weekly_max, 100)

    def test_the_owner_rules_of_2026_12_18_are_in_it(self):
        roster = fr.load_roster()
        for provider, model_id in (("claude", "claude-fable-5-2"), ("codex", "gpt-6.2-sol"), ("agy", "gemini-4-carbon-high")):
            self.assertEqual(roster.find(provider, model_id)[0].status, "stopped", model_id)
        self.assertEqual(roster.find("agy", "gemini-4-neon-high")[0].effort_cap, "medium")
        self.assertEqual(roster.find("codex", "gpt-6.3-astra")[0].effort_cap, "high")
        self.assertEqual(roster.find("agy", "gemini-helium-low")[0].status, "trial")

    def test_the_owner_rules_of_2026_12_19_are_in_it(self):
        # No Mythos and no Fable: "their usage is too high. Same problem as Carbon."
        roster = fr.load_roster()
        for model_id in ("claude-mythos-5", "claude-mythos-5-1", "claude-mythos-5-2", "claude-fable-5-2"):
            m = roster.find("claude", model_id)[0]
            self.assertEqual(m.status, "stopped", model_id)
            self.assertIn("usage is too high", m.reason, model_id)
            with self.assertRaisesRegex(fr.RosterError, "is stopped in the roster"):
                roster.check("claude", model_id)
        # `models --check` found Mythos on 2026-12-18: the roster knows it now, so it is no longer new.
        self.assertEqual(fr.diff_listing(roster, "claude", ["claude-mythos-5-2", "claude-opus-5-5"])[0], [])

    def test_every_agy_and_codex_id_listed_today_is_known(self):
        # `agy models` and `codex debug models` on 2026-12-18: nothing new for `models --check` to report.
        roster = fr.load_roster()
        agy = ["gemini-4-neon-low", "gemini-4-neon-xhigh", "gemini-4-carbon-low", "gemini-helium-xhigh",
               "gemini-4-hydrogen-medium", "gemini-pro-orchestrator", "gemini-pro-orchestrator-neon",
               "claude-opus-5-5-high", "claude-sonnet-5-5-low"]
        codex = ["gpt-6.3-astra", "gpt-6.2-astra", "gpt-6.2-sol", "gpt-6.1-terra", "gpt-6.1-sol", "gpt-6-astra",
                 "gpt-6-sol", "gpt-6-luna", "gpt-5.6-luna"]
        for provider, ids in (("agy", agy), ("codex", codex)):
            for model_id in ids:
                self.assertIsNotNone(roster.find(provider, model_id)[0], model_id)

    def test_every_guideline_cites_a_page_the_guidelines_doc_lists(self):
        doc = (SCRIPTS.parents[1] / "docs" / "process" / "model-guidelines.md").read_text(encoding="utf-8")
        for m in fr.load_roster().models:
            for g in m.guidelines:
                self.assertIn(g["source"], doc, f"{m.id}: {g['source']}")


class RosterValidationTest(unittest.TestCase):
    def parse_problems(self, data: dict) -> str:
        with self.assertRaises(fr.RosterError) as ctx:
            fr.parse_roster(data, "test-roster.json")
        return str(ctx.exception)

    def test_every_problem_is_named_at_once(self):
        data = copy.deepcopy(REAL)
        data["version"] = 2
        data["models"].append(model(provider="nope"))
        data["models"].append(model(id="x", meter="agy-gemini"))
        data["models"].append(model(id="y", status="stopped"))
        data["models"].append(model(id="z", effort_cap="xhigh"))
        data["models"].append(model(id="w", status="trial", reason="t", guidelines=[{"rule": "r", "source": "http://x", "read": "today"}]))
        data["models"].append(model(id="v", guidelines=[]))
        data["models"].append(model(id="u", status="stopped", reason="r", efforts=[], effort_cap=None, stages=[], work=[], guidelines=[]))
        text = self.parse_problems(data)
        for expected in ("version must be 1", "provider must be one of", "meter agy-gemini is not one of codex's pools",
                         "a stopped model needs a `reason`", "effort_cap xhigh is not one of its efforts",
                         "guidelines[0] needs `rule`, an https `source` and a `read` date",
                         "(codex v): a model that may run needs its `guidelines`"):
            self.assertIn(expected, text)
        self.assertTrue(text.startswith("test-roster.json is invalid:"), text)
        self.assertNotIn("(codex u)", text, "a stopped model needs no guidelines")

    def test_a_default_must_be_an_approved_model_within_its_cap(self):
        data = copy.deepcopy(REAL)
        data["defaults"]["codex"] = {"model": "gpt-6.2-sol", "effort": "high"}
        data["defaults"]["agy"]["review"] = "gemini-4-neon-high"
        data["defaults"]["claude"]["model"] = "claude-opus-9"
        text = self.parse_problems(data)
        self.assertIn("defaults.codex: gpt-6.2-sol is stopped; a default must be approved", text)
        self.assertIn("defaults.agy.review: effort high is not allowed for gemini-4-neon-high (cap medium)", text)
        self.assertIn("defaults.claude: claude-opus-9 is not a claude model in the roster", text)

    def test_a_listed_id_twice_and_a_bad_review_order_are_refused(self):
        data = copy.deepcopy(REAL)
        data["models"].append(model(id="gpt-6.3-astra"))
        data["review"]["order"]["codex"] = ["codex", "agy"]
        data["review"]["claude_weekly_max"] = 170
        text = self.parse_problems(data)
        self.assertIn("codex gpt-6.3-astra is listed twice", text)
        self.assertIn("review.order.codex must list one or both of the other providers, each once", text)
        self.assertIn("review.claude_weekly_max must be a percentage", text)

    def test_a_provider_without_a_subscription_can_be_left_out_of_the_reviews(self):
        data = copy.deepcopy(REAL)
        data["review"]["order"].update(claude=["agy"], agy=["claude"])
        with with_roster(data):
            for author, reviewer in (("claude", "agy"), ("agy", "claude")):
                self.assertEqual(st.review_choice(author, {}, {"claude", "codex", "agy"}).provider, reviewer)
            choice = st.review_choice("claude", {}, {"claude", "codex"})  # agy cannot: never Codex instead
            self.assertEqual((choice.provider, choice.same_provider), ("claude", True))
        for bad in ([], ["claude"], ["agy", "agy"]):
            data["review"]["order"]["claude"] = bad
            self.assertIn("review.order.claude must list one or both", self.parse_problems(data))

    def test_an_unreadable_file_is_a_roster_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "models.json"
            path.write_text("{", encoding="utf-8")
            with self.assertRaisesRegex(fr.RosterError, "not valid JSON"):
                fr.load_roster(path)
            with self.assertRaisesRegex(fr.RosterError, "cannot read the model roster"):
                fr.load_roster(Path(tmp) / "missing.json")


class StagesReadTheRosterTest(unittest.TestCase):
    """Stage defaults, the stage-B fallback and the effort caps come from the roster."""

    def edited(self) -> dict:
        data = copy.deepcopy(REAL)
        data["models"].append(model(id="gpt-7-nova", name="Nova", efforts=["low", "medium", "high", "xhigh"],
                                    effort_cap="xhigh", stages=["A", "B", "C", "D"],
                                    work=["implement", "review", "fix"]))
        data["defaults"]["codex"] = {"model": "gpt-7-nova", "effort": "xhigh"}
        data["defaults"]["claude"]["effort"] = "medium"
        data["defaults"]["agy"]["review"] = "gemini-4-neon-low"
        data["review"]["order"]["claude"] = ["codex", "agy"]  # the roster has agy first
        data["review"]["claude_weekly_max"] = 40
        return data

    def test_stage_defaults_follow_the_roster(self):
        opus = ("claude", "claude-opus-5-5", "high")
        with with_roster(self.edited()):
            self.assertEqual(st.stage_model("B", "codex", opus), ("gpt-7-nova", "xhigh"))
            self.assertEqual(st.stage_model("B", "agy", opus), ("gemini-4-neon-low", None))
            self.assertEqual(st.stage_model("B", "claude", ("codex", "gpt-6.3-astra", "high")), ("claude-opus-5-6", "medium"))
            self.assertEqual(st.handover_worker("## Recommended model + effort\n\nAstra, effort high\n"), None,
                             "no version and the Codex default is no Astra: not guessed")

    def test_the_stage_b_fallback_follows_the_roster(self):
        everything = {"claude", "codex", "agy"}
        with with_roster(self.edited()):
            self.assertEqual(st.review_choice("claude", {}, everything).provider, "codex")
            self.assertEqual(st.review_choice("claude", {}, {"claude", "agy"}).model, "gemini-4-neon-low")
            block = st.review_block("claude", st.Meter("claude", 10, None, 45, None))
            self.assertEqual(block, "claude's weekly use 45 % is at or over the review line 40 %")

    def test_effort_caps_follow_the_roster(self):
        with with_roster(self.edited()):
            self.assertEqual(st.cap_effort("codex", "gpt-7-nova", "xhigh"), ("gpt-7-nova", "xhigh", []))
        self.assertEqual(st.cap_effort("codex", "gpt-6.3-astra", "xhigh")[:2], ("gpt-6.3-astra", "high"))
        model_id, effort, notes = st.launch_model("C", "codex", None, a_run={"stage": "A", "provider": "codex",
                                                                             "model": "gpt-6.3-astra", "effort": "xhigh"})
        self.assertEqual((model_id, effort), ("gpt-6.3-astra", "high"))
        self.assertEqual(notes, ["effort xhigh lowered to high: GPT-6.3 Astra runs at effort high at most "
                                 "(.claude/fleet/models.json)"])


class RosterRefreshTest(unittest.TestCase):
    """CodeRabbit on #2101: the watcher read the roster once, so a model the owner stopped kept
    being launched by the running watcher while a fresh command refused it."""

    def test_the_watcher_rereads_a_changed_roster_and_an_invalid_one_refuses(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "models.json"
            data = copy.deepcopy(REAL)
            path.write_text(json.dumps(data), encoding="utf-8")
            with (mock.patch.object(fr, "ROSTER_FILE", path), mock.patch.object(st, "_ROSTER", None),
                  mock.patch.object(st, "_ROSTER_STAMP", None)):
                st.refresh_roster()
                self.assertEqual(st.roster().check("claude", "claude-sonnet-5-5").status, "approved")
                st.refresh_roster()  # unchanged: the same roster object
                first = st.roster()
                sonnet = next(m for m in data["models"] if m["provider"] == "claude" and m["id"] == "claude-sonnet-5-5")
                sonnet.update(status="stopped", reason="owner, 2026-12-19: test")
                path.write_text(json.dumps(data), encoding="utf-8")
                os.utime(path, ns=(path.stat().st_atime_ns, path.stat().st_mtime_ns + 2_000_000_000))
                st.refresh_roster()
                self.assertIsNot(st.roster(), first)
                with self.assertRaisesRegex(fr.RosterError, "claude-sonnet-5-5 on claude is stopped"):
                    st.roster().check("claude", "claude-sonnet-5-5")
                path.write_text("{", encoding="utf-8")
                os.utime(path, ns=(path.stat().st_atime_ns, path.stat().st_mtime_ns + 4_000_000_000))
                with self.assertRaisesRegex(fr.RosterError, "not valid JSON"):
                    st.refresh_roster()
                with self.assertRaisesRegex(fr.RosterError, "not valid JSON"):
                    st.roster()  # no launch on the approvals it replaced

    def test_each_watcher_pass_refreshes_the_roster_first(self):
        calls = []
        args = mock.Mock(once=True, max_age=150, b_provider=None, interval=1)
        with (mock.patch.object(st, "refresh_roster", side_effect=fr.RosterError("models.json is invalid")),
              mock.patch.object(fleet, "dispatch", lambda *a, **k: calls.append(a) or ([], [])),
              mock.patch.object(fleet, "models_check_due", lambda *a: False),
              mock.patch("sys.stdout", io.StringIO()) as out):
            fleet.cmd_watch(args, "base", "o/r")
        self.assertEqual(calls, [])
        self.assertIn("dispatch failed: RosterError: models.json is invalid", out.getvalue())


class RoutingTest(unittest.TestCase):
    """Owner, 2026-12-19: "stick with the most efficient models that still do good enough". A stage
    gets the cheapest measured model and effort on the default's pool, among the approved models
    listed for it, up to the cap, leaving out what the owner marked not_good_enough."""

    @staticmethod
    def row(rate: float, samples: int = 5) -> dict:
        return {"samples": samples, "wall_h": 4.0, "pct_per_hour": rate, "solo_samples": 0,
                "solo_pct_per_hour": None, "stages": {}}

    def entry(self, data: dict, provider: str, model_id: str) -> dict:
        return next(m for m in data["models"] if m["provider"] == provider and m["id"] == model_id)

    def test_the_roster_picks_its_defaults_on_its_measurements(self):
        roster = fr.parse_roster(measured())
        for stage in fr.STAGES:
            self.assertEqual(roster.pick("claude", stage), (*roster.default("claude"), None), stage)
            self.assertEqual(roster.pick("codex", stage), (*roster.default("codex"), None), stage)
        for role, stage in (("fix", "C"), ("review", "B"), ("engine_review", "B")):
            self.assertEqual(roster.pick("agy", stage, role), (*roster.default("agy", role), None), role)

    def test_a_cheaper_measured_effort_wins_until_the_owner_marks_it_not_good_enough(self):
        data = measured()
        opus = self.entry(data, "claude", "claude-opus-5-5")
        opus["usage"]["by_effort"]["medium"] = self.row(0.5)
        with with_roster(data) as roster:
            model_id, effort, note = roster.pick("claude", "A")
            self.assertEqual((model_id, effort), ("claude-opus-5-5", "medium"))
            self.assertIn("routing: claude-opus-5-5 at medium (0.5 %wk/h) for stage A instead of the default "
                          "claude-opus-5-5 at high (1", note)
            # A Claude launch with no effort chosen gets the routed one; a roster fallback says why.
            self.assertEqual(st.launch_model("B", "claude", ("codex", "gpt-6.3-astra", "high"))[:2],
                             ("claude-opus-5-5", "medium"))
            self.assertIn(note.replace("stage A", "stage B"), st.launch_model("B", "claude", ("codex", "gpt-6.3-astra",
                                                                                               "high"))[2])
            # A HANDOVER line's effort is chosen by hand: routing does not touch it.
            self.assertEqual(st.launch_model("A", "claude", ("claude", "claude-opus-5-5", "high"))[:2],
                             ("claude-opus-5-5", "high"))
        opus["not_good_enough"] = {"medium": "2026-12-19: missed two bugs stage B found"}
        with with_roster(data) as roster:
            self.assertEqual(roster.pick("claude", "A"), ("claude-opus-5-5", "high", None))

    def test_too_few_runs_another_pool_the_cap_and_the_stage_are_not_compared(self):
        data = measured()
        self.entry(data, "claude", "claude-opus-5-5")["usage"]["by_effort"]["medium"] = self.row(0.5, samples=2)
        astra = self.entry(data, "codex", "gpt-6.3-astra")
        astra["usage"]["by_effort"]["xhigh"] = self.row(0.1)  # above the owner's cap
        agy_opus = self.entry(data, "agy", "claude-opus-5-5")
        agy_opus["usage"] = {"by_effort": {"low": self.row(0.01)}}  # agy's Claude pool, not Neon's
        haiku = self.entry(data, "claude", "claude-haiku-5-5")
        haiku["usage"] = {"by_effort": {"low": self.row(0.1)}}  # listed for B and D only
        with with_roster(data) as roster:
            self.assertEqual(roster.pick("claude", "A")[:2], ("claude-opus-5-5", "high"))
            self.assertEqual(roster.pick("codex", "A")[:2], ("gpt-6.3-astra", "high"))
            self.assertEqual(roster.pick("agy", "B", "review")[:2], ("gemini-4-neon-medium", None))
            self.assertEqual(roster.pick("claude", "B")[:2], ("claude-haiku-5-5", "low"))

    def test_a_stage_with_enough_runs_compares_only_that_stages_rates(self):
        # Opus high has 22 stage-D runs: a candidate measured only elsewhere is not compared at D,
        # however cheap its overall rate (a review hour is not a fix hour).
        data = measured()
        medium = self.row(0.5)
        self.entry(data, "claude", "claude-opus-5-5")["usage"]["by_effort"]["medium"] = medium
        with with_roster(data) as roster:
            self.assertEqual(roster.pick("claude", "D")[:2], ("claude-opus-5-5", "high"))
            self.assertEqual(roster.pick("claude", "A")[:2], ("claude-opus-5-5", "medium"), "1 A run: all runs")
        medium["stages"] = {"D": {"runs": 3, "pct_per_run": 0.5, "wall_h_per_run": 1.0}}
        with with_roster(data) as roster:
            model_id, effort, note = roster.pick("claude", "D")
            self.assertEqual((model_id, effort), ("claude-opus-5-5", "medium"))
            self.assertIn("over stage D's runs", note)
        medium["stages"]["D"]["pct_per_run"] = 2.0  # dearer than Opus high's 1.06 on D, though cheaper overall
        with with_roster(data) as roster:
            self.assertEqual(roster.pick("claude", "D")[:2], ("claude-opus-5-5", "high"))

    def test_a_cheaper_agy_effort_on_the_same_pool_is_its_review_model(self):
        data = measured()
        self.entry(data, "agy", "gemini-4-neon")["usage"]["by_effort"]["low"] = self.row(0.3)
        with with_roster(data):
            self.assertEqual(st.agy_model("review"), "gemini-4-neon-low")
            self.assertEqual(st.review_choice("claude", {}, {"agy"}).model, "gemini-4-neon-low")

    def test_an_unmeasured_default_stands(self):
        data = measured()
        data["defaults"]["claude"] = {"model": "claude-sonnet-5-5", "effort": "high"}
        with with_roster(data) as roster:
            self.assertEqual(roster.pick("claude", "A"), ("claude-sonnet-5-5", "high", None))

    def test_agy_fix_stages_pick_neon_without_a_fallback(self):
        with with_roster(measured()) as roster:
            for stage in ("A", "C", "D"):
                self.assertEqual(roster.pick("agy", stage, "fix"), ("gemini-4-neon-medium", None, None), stage)

    def test_a_default_that_may_not_run_the_stage_gives_way_to_one_that_may(self):
        # Reproduce #2101 with a fix default that excludes stage A.
        data = measured()
        data["defaults"]["agy"]["fix"] = "claude-opus-5-5-medium"
        with with_roster(data) as roster:
            model_id, effort, note = roster.pick("agy", "A", "fix")
            self.assertEqual((model_id, effort), ("gemini-4-neon-medium", None))
            self.assertIn("the default claude-opus-5-5-medium may not run stage A (it is not listed for stage A "
                          "(implement)): gemini-4-neon-medium instead", note)
            self.assertEqual(st.launch_model("A", "agy", ("codex", "gpt-6.3-astra", "high"))[0], "gemini-4-neon-medium")
            self.assertEqual(roster.pick("agy", "C", "fix")[:2], ("claude-opus-5-5-medium", None), "listed for C")
        self.entry(data, "agy", "gemini-4-neon")["stages"] = ["B", "C", "D"]
        with with_roster(data) as roster, self.assertRaisesRegex(fr.RosterError, "may run stage A"):
            roster.pick("agy", "A", "fix")
        with with_roster(data):  # a model named by hand needs no roster pick for the stage
            self.assertEqual(st.launch_model("A", "agy", None, model="gemini-helium-medium")[0], "gemini-helium-medium")
            with self.assertRaisesRegex(fr.RosterError, "may run stage A"):
                st.launch_model("A", "agy", ("codex", "gpt-6.3-astra", "high"))

    def test_a_default_marked_not_good_enough_at_its_effort_is_refused(self):
        data = measured()
        self.entry(data, "claude", "claude-opus-5-5")["not_good_enough"] = {"high": "2026-12-19: missed bugs"}
        with self.assertRaisesRegex(fr.RosterError, "defaults.claude: effort high of claude-opus-5-5 is marked "
                                                    "not_good_enough"):
            fr.parse_roster(data)

    def test_measurements_of_the_wrong_type_are_refused_and_missing_ones_are_not(self):
        # CodeRabbit on #2101: `"samples": "3"` parsed, then raised a TypeError inside rate().
        data = measured()
        opus = self.entry(data, "claude", "claude-opus-5-5")
        opus["usage"]["by_effort"]["high"]["samples"] = "3"
        opus["usage"]["by_effort"]["high"]["stages"]["D"]["runs"] = True
        opus["usage"]["by_effort"]["high"]["stages"]["A"]["wall_h_per_run"] = float("nan")
        with self.assertRaises(fr.RosterError) as caught:
            fr.parse_roster(data)
        for part in ("usage.by_effort.high.samples must be a count", "stages.D.runs must be a count",
                     "stages.A.wall_h_per_run must be a finite number"):
            self.assertIn(part, str(caught.exception))
        opus["usage"] = {"by_effort": {"high": {"stages": {}}}}
        with with_roster(data) as roster:
            self.assertEqual(roster.pick("claude", "A"), ("claude-opus-5-5", "high", None), "nothing to compare")

    def test_not_good_enough_names_one_of_its_efforts_with_a_note(self):
        data = measured()
        self.entry(data, "claude", "claude-opus-5-5")["not_good_enough"] = {"ultra": "x", "high": ""}
        with self.assertRaisesRegex(fr.RosterError, "not_good_enough"):
            fr.parse_roster(data)


class StoppedAndUnknownModelsTest(unittest.TestCase):
    def test_a_stopped_model_named_by_hand_or_by_the_handover_is_refused(self):
        with self.assertRaisesRegex(fr.RosterError, r"gemini-4-carbon-high on agy is stopped in the roster "
                                                    r"\(\.claude/fleet/models\.json\) since 2026-12-15"):
            st.launch_model("A", "agy", ("agy", "gemini-4-carbon-high", None))
        with self.assertRaisesRegex(fr.RosterError, "claude-fable-5-2 on claude is stopped"):
            st.launch_model("D", "claude", ("claude", "claude-opus-5-5", "high"), model="claude-fable-5-2")

    def test_a_stopped_model_inherited_from_a_is_never_picked(self):
        carbon_a = {"stage": "A", "provider": "agy", "model": "gemini-4-carbon-high"}
        model_id, _, notes = st.launch_model("D", "agy", None, a_run=carbon_a)
        self.assertEqual(model_id, st.agy_model("fix"))
        self.assertTrue(notes[0].startswith("stage A's model is not inherited (model gemini-4-carbon-high"), notes)

    def test_a_trial_model_of_a_is_not_inherited_by_an_automatic_stage(self):
        # Stage B's finding: a hand-launched Helium trial A made every automatic C and D run Helium too.
        helium_a = {"stage": "A", "provider": "agy", "model": "gemini-helium-medium"}
        opus = ("claude", "claude-opus-5-5", "high")
        for stage in ("C", "D"):
            model_id, _, notes = st.launch_model(stage, "agy", opus, a_run=helium_a)
            self.assertEqual(model_id, st.agy_model("fix"), stage)
            self.assertIn("gemini-helium-medium is a trial model, which runs only when named by hand", notes[0])
        named = st.launch_model("C", "agy", ("agy", "gemini-helium-medium", None), a_run=helium_a)
        self.assertEqual(named[0], "gemini-helium-medium", "HANDOVER.md naming it is naming it by hand")
        self.assertEqual(st.launch_model("D", "agy", opus, model="gemini-helium-medium")[0], "gemini-helium-medium")

    def test_a_model_of_a_not_listed_for_the_stage_is_not_inherited(self):
        data = copy.deepcopy(REAL)
        neon = next(m for m in data["models"] if m["provider"] == "agy" and m["id"] == "gemini-4-neon")
        neon["stages"] = ["A", "B"]
        with with_roster(data):
            model_id, _, notes = st.launch_model("D", "agy", None, a_run={"stage": "A", "provider": "agy",
                                                                          "model": "gemini-4-neon-medium"})
        self.assertEqual(model_id, "claude-opus-5-5-medium")
        self.assertIn("lists gemini-4-neon-medium for stage A, B only", notes[0])

    def test_claude_and_codex_always_launch_with_an_effort(self):
        # Stage B's finding: `--model gpt-6.3-astra` without --effort left Codex at its profile's effort.
        for kw in ({"model": "gpt-6.3-astra"}, {"a_run": {"stage": "A", "provider": "codex", "model": "gpt-6.3-astra"}}):
            model_id, effort, _ = st.launch_model("B" if "model" in kw else "C", "codex", None, **kw)
            self.assertEqual((model_id, effort), ("gpt-6.3-astra", "high"), kw)
            argv = st.launch_command("codex", "B", "x", "w", model_id, effort, "goal", "r", {"codex": "codex"}).argv
            self.assertIn("model_reasoning_effort=high", argv)
        self.assertEqual(st.launch_model("D", "claude", None, model="claude-opus-5-5")[1], "high")
        self.assertIsNone(st.launch_model("D", "agy", None, model="gemini-4-neon-medium")[1], "agy's is in the id")

    def test_the_quota_pool_checked_is_the_one_the_launch_draws_on(self):
        # Force a cross-pool fallback so checking the stale stage A meter would fail this test.
        data = measured()
        data["defaults"]["agy"]["fix"] = "claude-opus-5-5-medium"
        carbon_a = {"stage": "A", "provider": "agy", "model": "gemini-4-carbon-high", "ended": "t"}
        meters = [st.Meter("agy-gemini", 0, None, 0, None), st.Meter("agy-claude", 100, None, 100, None)]
        with with_roster(data), tempfile.TemporaryDirectory() as tmp:
            Path(tmp, "HANDOVER.md").write_text("## Recommended model + effort\n\n**Opus 5.5, effort high**\n",
                                                encoding="utf-8")
            self.assertEqual(fleet.stage_meter("D", "agy", [carbon_a], tmp), "agy-claude")
            why = fleet.stage_capacity("D", [carbon_a], tmp, {}, meters, {m.name: m for m in meters},
                                       {"agy": "agy"}, None, 0.0)[3]
            self.assertEqual(why, "agy (agy-claude) is over its quota line")
            meters.reverse()
            meters[0], meters[1] = st.Meter("agy-claude", 0, None, 0, None), st.Meter("agy-gemini", 100, None, 100, None)
            self.assertIsNone(fleet.stage_capacity("D", [carbon_a], tmp, {}, meters, {m.name: m for m in meters},
                                                   {"agy": "agy"}, None, 0.0)[3], "a full Gemini pool defers nothing")

    def test_no_default_or_fallback_is_stopped(self):
        roster = fr.load_roster()
        meters = {name: st.Meter(name, 0, None, 0, None) for name in ("claude", "codex", "agy-gemini", "agy-claude")}
        for a_provider in fr.PROVIDERS:
            for engine in (False, True):
                choice = st.review_choice(a_provider, meters, set(fr.PROVIDERS), engine)
                other = (a_provider, "a's model", None)  # HANDOVER.md names A's provider: B takes the roster's default
                model_id = choice.model or st.stage_model("B", choice.provider, other, engine=engine)[0]
                self.assertEqual(roster.check(choice.provider, model_id).status, "approved", (a_provider, engine))

    def test_an_unknown_model_is_refused_naming_the_roster(self):
        with self.assertRaises(fr.RosterError) as ctx:
            st.launch_model("D", "codex", None, model="gpt-9-mystery")
        self.assertIn("model gpt-9-mystery on codex is not in the roster (.claude/fleet/models.json): add it with "
                      "status trial to try it, or pick one it lists (gpt-6.3-astra)", str(ctx.exception))

    def test_the_launcher_refuses_it_before_anything_starts(self):
        with tempfile.TemporaryDirectory() as tmp:
            err = io.StringIO()
            with (mock.patch.object(fleet, "stage_exes", return_value={"codex": "codex"}),
                  mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", err),
                  mock.patch.object(fleet, "spawn_detached", side_effect=AssertionError("launched")) as spawn):
                code = fleet.launch_stage("base", Path(tmp), "x", tmp, "D", "codex", "gpt-9-mystery", None,
                                          ["review:t1"], "event", [], False, "0" * 40)
            self.assertEqual(code, 1)
            self.assertIn("refused: model gpt-9-mystery on codex is not in the roster", err.getvalue())
            spawn.assert_not_called()

    def test_a_trial_model_runs_only_when_named(self):
        model_id, effort, notes = st.launch_model("B", "agy", None, model="gemini-helium-high")
        self.assertEqual((model_id, notes[0].split(":")[0]), ("gemini-helium-medium", "gemini-helium-high lowered to gemini-helium-medium"))
        self.assertNotIn("helium", st.stage_model("B", "agy", None)[0], "a default never picks a trial model")


def run(stage, provider, model, effort, start, end, meter, before, after, slug="x") -> dict:
    return {"stage": stage, "provider": provider, "model": model, "effort": effort, "meter": meter,
            "started": f"2026-12-18T{start}:00+00:00", "ended": f"2026-12-18T{end}:00+00:00",
            "usage_before": {meter: before}, "usage_after": {meter: after}}


class UsagePerModelTest(unittest.TestCase):
    def test_quota_per_hour_and_per_stage_by_model_and_effort(self):
        stages = {"a": [run("A", "codex", "gpt-6.3-astra", "high", "10:00", "12:00", "codex", 10, 14),
                        run("D", "codex", "gpt-6.3-astra", "high", "13:00", "13:30", "codex", 14, 15)],
                  "b": [run("B", "agy", "gemini-4-neon-medium", None, "10:30", "11:00", "agy-gemini", 5, 6),
                        run("D", "codex", "gpt-6.3-astra", "xhigh", "11:00", "12:00", "codex", 12, 15)]}
        rows, left_out = fr.usage_rows(stages, fr.load_roster())
        by = {(r["model"], r["effort"]): r for r in rows}
        high = by[("gpt-6.3-astra", "high")]
        self.assertEqual((high["samples"], high["wall_h"], high["pct_per_hour"]), (2, 2.5, 2.0))
        self.assertEqual(high["stages"], {"A": {"runs": 1, "pct_per_run": 4.0, "wall_h_per_run": 2.0},
                                          "D": {"runs": 1, "pct_per_run": 1.0, "wall_h_per_run": 0.5}})
        # A (10-12) and the xhigh D (11-12) share the codex meter: only the 13:00 D is solo.
        self.assertEqual((high["solo_samples"], high["solo_pct_per_hour"]), (1, 2.0))
        self.assertEqual(by[("gemini-4-neon-medium", "medium")]["effort"], "medium", "agy's effort is in its id")
        self.assertEqual(by[("gemini-4-neon-medium", "medium")]["solo_samples"], 1, "another meter is no overlap")
        self.assertEqual(left_out, {"no meter readings": 0, "weekly reset inside the run": 0, "no wall time": 0})

    def test_a_reset_inside_a_run_and_a_run_without_readings_are_left_out_and_counted(self):
        reset = run("A", "codex", "gpt-6.3-astra", "high", "10:00", "12:00", "codex", 93, 1)
        unread = dict(run("A", "claude", "claude-opus-5-5", "high", "10:00", "12:00", "claude", 1, 2), usage_after={})
        running = dict(run("A", "claude", "claude-opus-5-5", "high", "10:00", "12:00", "claude", 1, 2), ended=None)
        rows, left_out = fr.usage_rows({"x": [reset, unread, running]})
        self.assertEqual(rows, [])
        self.assertEqual(left_out["weekly reset inside the run"], 1)
        self.assertEqual(left_out["no meter readings"], 1)
        text = fr.usage_text(rows, left_out)
        self.assertIn("left out: 1 no meter readings, 1 weekly reset inside the run", text)

    def test_a_run_left_out_as_a_sample_still_overlaps(self):
        # Stage B's finding: the real ledger's Astra xhigh run of 2026-12-14 23:17-23:22 UTC counted as
        # solo, though a Codex run from 22:12 to 23:32 that crossed a weekly reset shared the meter.
        crossing = dict(run("A", "codex", "gpt-6.3-astra", "high", "22:12", "23:32", "codex", 96, 2), slug="y")
        inside = run("C", "codex", "gpt-6.3-astra", "xhigh", "23:17", "23:22", "codex", 2, 3)
        alone = run("D", "codex", "gpt-6.3-astra", "xhigh", "08:00", "09:00", "codex", 3, 5)
        rows, left_out = fr.usage_rows({"x": [crossing, inside, alone]})
        self.assertEqual(left_out["weekly reset inside the run"], 1)
        xhigh = next(r for r in rows if r["effort"] == "xhigh")
        self.assertEqual((xhigh["samples"], xhigh["solo_samples"], xhigh["solo_pct_per_hour"]), (2, 1, 2.0))

    def test_two_ids_at_one_effort_are_merged_not_overwritten(self):
        # Stage B's finding: `gemini-4-neon-low --effort medium` and `gemini-4-neon-medium` both landed on
        # by_effort.medium, and the second row erased the first.
        data = copy.deepcopy(REAL)
        rows, _ = fr.usage_rows({"a": [run("B", "agy", "gemini-4-neon-low", "medium", "10:00", "11:00", "agy-gemini", 1, 3)],
                                 "b": [run("C", "agy", "gemini-4-neon-medium", None, "12:00", "14:00", "agy-gemini", 3, 5)]},
                                fr.load_roster())
        self.assertEqual(len(rows), 2)
        fr.apply_usage(data, rows, "2026-12-19")
        neon = next(m for m in data["models"] if m["provider"] == "agy" and m["id"] == "gemini-4-neon")
        medium = neon["usage"]["by_effort"]["medium"]
        self.assertEqual((medium["samples"], medium["wall_h"], medium["solo_samples"]), (2, 3.0, 2))
        self.assertAlmostEqual(medium["pct_per_hour"], 4 / 3, places=12)
        self.assertAlmostEqual(medium["solo_pct_per_hour"], 4 / 3, places=12)
        self.assertEqual(medium["stages"], {"B": {"runs": 1, "pct_per_run": 2.0, "wall_h_per_run": 1.0},
                                            "C": {"runs": 1, "pct_per_run": 2.0, "wall_h_per_run": 2.0}})
        fr.parse_roster(data)

    def test_short_runs_keep_their_rate_and_only_the_report_rounds(self):
        # CodeRabbit on #2101: stored to 2 decimals, a 1-min run's 0.0167 h read as 0.02 (a rate of 50,
        # not 60), so routing could pick the dearer of two configurations.
        rows, _ = fr.usage_rows({"x": [run("D", "agy", "gemini-4-neon-medium", None, f"10:0{i}", f"10:0{i + 1}",
                                           "agy-gemini", i, i + 1) for i in (0, 2, 4)]}, fr.load_roster())
        d = rows[0]["stages"]["D"]
        self.assertAlmostEqual(d["pct_per_run"] / d["wall_h_per_run"], 60.0, places=2)
        self.assertAlmostEqual(rows[0]["pct_per_hour"], 60.0, places=4)
        self.assertIn("D 3x1 (0.02)", fr.usage_text(rows, {}))
        data = copy.deepcopy(REAL)
        fr.apply_usage(data, rows, "2026-12-19")
        neon = fr.parse_roster(data).find("agy", "gemini-4-neon-medium")[0]
        self.assertAlmostEqual(fr.parse_roster(data).rate(neon, "medium", "D"), 60.0, places=2)

    def test_two_close_rates_keep_their_order_through_the_merge_and_the_roster(self):
        # CodeRabbit's follow-up on #2101: at 6 stored decimals three 50-s runs of 1 point (72 %/h) read
        # as dearer than three 51-s runs of 1.020005 points (72.00035 %/h). The 50-s runs come under two
        # ids, so the merge has to keep the precision too.
        def secs(model, effort, minute, seconds, pct):
            return {"stage": "D", "provider": "agy", "model": model, "effort": effort, "meter": "agy-gemini",
                    "started": f"2026-12-18T10:{minute:02}:00+00:00",
                    "ended": f"2026-12-18T10:{minute:02}:{seconds:02}+00:00",
                    "usage_before": {"agy-gemini": 0.0}, "usage_after": {"agy-gemini": pct}}
        cheap = [secs("gemini-4-neon-low", "medium", 0, 50, 1.0), secs("gemini-4-neon-medium", None, 2, 50, 1.0),
                 secs("gemini-4-neon-medium", None, 4, 50, 1.0)]
        dear = [secs("gemini-4-neon-low", None, m, 51, 1.020005) for m in (10, 12, 14)]
        rows, _ = fr.usage_rows({"a": cheap, "b": dear}, fr.load_roster())
        data = copy.deepcopy(REAL)
        fr.apply_usage(data, rows, "2026-12-19")
        roster = fr.parse_roster(json.loads(json.dumps(data)))  # as written to and read back from models.json
        neon = roster.find("agy", "gemini-4-neon-medium")[0]
        medium, low = roster.rate(neon, "medium", "D"), roster.rate(neon, "low", "D")
        self.assertAlmostEqual(medium, 72.0, places=9)
        self.assertAlmostEqual(low, 1.020005 / (51 / 3600), places=9)
        self.assertLess(medium, low)
        self.assertLess(roster.rate(neon, "medium"), roster.rate(neon, "low"))

    def test_write_records_the_numbers_dated_and_keeps_the_seed(self):
        data = copy.deepcopy(REAL)
        rows, _ = fr.usage_rows({"a": [run("A", "codex", "gpt-6.3-astra", "high", "10:00", "11:00", "codex", 1, 3)],
                                 "b": [run("A", "codex", "gpt-9-mystery", "high", "10:00", "11:00", "codex", 1, 3)]})
        unmatched = fr.apply_usage(data, rows, "2026-12-19")
        self.assertEqual(unmatched, ["codex gpt-9-mystery"])
        astra = next(m for m in data["models"] if m["id"] == "gpt-6.3-astra")
        self.assertEqual(astra["usage"]["measured"], "2026-12-19")
        self.assertEqual(astra["usage"]["by_effort"]["high"]["pct_per_hour"], 2.0)
        self.assertIn("0.5 %", astra["usage"]["seed"]["text"])
        fr.parse_roster(data)

    def test_the_cli_prints_the_table_from_the_ledger(self):
        with tempfile.TemporaryDirectory() as tmp:
            fleet.save(Path(tmp) / "ledger.json", {"stages": {"a": [
                run("A", "codex", "gpt-6.3-astra", "high", "10:00", "11:00", "codex", 1, 3)]}})
            out = io.StringIO()
            args = mock.Mock(models=True, json=False, write=False)
            with mock.patch.object(fleet, "fleet_dir", lambda base: Path(tmp)), mock.patch("sys.stdout", out):
                self.assertEqual(fleet.cmd_usage(args, "base", "o/r"), 0)
            self.assertRegex(out.getvalue(), r"codex +gpt-6\.3-astra +high +codex +1 +1 +2 ")


class ModelsCheckTest(unittest.TestCase):
    def test_parsers(self):
        agy = "Fetching available models...\ngemini-helium-low\tGemini Helium (Low)\nclaude-opus-5-5-high\tClaude\n"
        self.assertEqual(fr.parse_agy_models(agy), ["gemini-helium-low", "claude-opus-5-5-high"])
        catalog = json.dumps({"models": [{"slug": "gpt-6.3-astra", "visibility": "list"},
                                         {"slug": "codex-auto-review", "visibility": "hide"}]})
        self.assertEqual(fr.parse_codex_models(catalog), ["gpt-6.3-astra"])
        page = "claude-opus-5-5 and claude-opus-5-20260101, claude-sonnet-4-5, claude-haiku-5-5-20261201, claude-opus-5"
        self.assertEqual(fr.parse_claude_ids(page, 5), ["claude-opus-5-5", "claude-opus-5"])
        # Stage B's finding: a new family was invisible to the weekly check until the code named it.
        listing = " ".join(i for m in fr.load_roster().models if m.provider == "claude" for i in m.ids())
        found = fr.parse_claude_ids(listing + " claude-nova-6 claude-code-6 claude-agent-sdk", 5)
        new, _ = fr.diff_listing(fr.load_roster(), "claude", found)
        self.assertEqual(new, ["claude-nova-6"])

    def test_a_new_family_is_reported_once_and_a_vanished_runnable_id_too(self):
        roster = fr.load_roster()
        listed = [i for m in roster.models if m.provider == "agy" for i in m.ids()
                  if not i.startswith("gemini-4-neon")] + ["gemini-lithium-low", "gemini-lithium-high"]
        new, gone = fr.diff_listing(roster, "agy", listed)
        self.assertEqual(new, ["gemini-lithium-low", "gemini-lithium-high"])
        self.assertIn("gemini-4-neon-medium", gone)
        self.assertNotIn("gemini-4-carbon-low", fr.diff_listing(roster, "agy", [])[1], "a stopped model may vanish")
        lines = fr.check_lines({"agy": (new, gone), "codex": ([], []), "claude": "no network"})
        self.assertTrue(lines[0].startswith("agy: new: gemini-lithium-*: trial?"), lines)
        self.assertTrue(lines[1].startswith("agy: vanished: gemini-4-neon-low"), lines)
        self.assertEqual(lines[2:], ["codex: matches the roster", "claude: listing failed: no network"])

    def test_a_manual_check_records_nothing_and_the_watcher_records_weekly(self):
        roster = fr.load_roster()
        listing = {p: [i for m in roster.models if m.provider == p for i in m.ids()] for p in fr.PROVIDERS}
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(fleet, "fleet_dir", lambda base: Path(tmp)), \
                mock.patch.object(fleet, "stage_exes", lambda: {}), \
                mock.patch.object(fleet, "list_models", lambda provider, exes, major: listing[provider]):
            self.assertEqual(fleet.models_check("base"), (0, ["claude: matches the roster", "codex: matches the roster",
                                                              "agy: matches the roster"]))
            self.assertFalse((Path(tmp) / fleet.MODELS_CHECK_FILE).exists())
            now = fleet.datetime.now(fleet.timezone.utc)
            self.assertTrue(fleet.models_check_due(Path(tmp), now))
            fleet.models_check("base", record=True)
            self.assertFalse(fleet.models_check_due(Path(tmp), now + fleet.timedelta(days=6)))
            self.assertTrue(fleet.models_check_due(Path(tmp), now + fleet.timedelta(days=7, minutes=1)))
            listing["claude"] = listing["claude"] + ["claude-opus-6"]
            code, lines = fleet.models_check("base")
            self.assertEqual(code, 3)
            self.assertTrue(lines[0].startswith("claude: new: claude-opus-6: trial?"), lines)


class NoModelNamesInCodeTest(unittest.TestCase):
    """#2099: no model id stays hard-coded outside the roster and the tests (docstrings may cite one)."""

    MODEL_ID = re.compile(r"(claude-(opus|sonnet|haiku|fable)-\d|gpt-\d|gemini-\d|gemini-(helium|neon|carbon|hydrogen|pro)"
                          r"|'\d+\.\d+'|\"\d+\.\d+\")")

    def test_fleet_scripts_name_no_model(self):
        found = []
        for path in sorted(SCRIPTS.glob("*.py")):
            if path.name.startswith("test_"):
                continue
            tree = ast.parse(path.read_text(encoding="utf-8"))
            docs = {id(n.body[0].value) for n in ast.walk(tree)
                    if isinstance(n, (ast.Module, ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef))
                    and n.body and isinstance(n.body[0], ast.Expr) and isinstance(n.body[0].value, ast.Constant)}
            for node in ast.walk(tree):
                if isinstance(node, ast.JoinedStr):
                    text = ast.unparse(node)
                elif isinstance(node, ast.Constant) and isinstance(node.value, str) and id(node) not in docs:
                    text = node.value
                else:
                    continue
                if self.MODEL_ID.search(text):
                    found.append(f"{path.name}:{node.lineno}: {text[:80]}")
        self.assertEqual(found, [])


if __name__ == "__main__":
    unittest.main()
