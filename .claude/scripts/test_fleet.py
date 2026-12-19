"""Offline tests for fleet.py and the worktree_status.py gate it builds on.

The gate decides what /cleanup-worktree deletes and the fleet decides what /orchestrate
launches, so their pure decisions are pinned here. Run:
    python -m unittest discover -s .claude/scripts -p test_fleet.py
"""

from __future__ import annotations

import io
import json
import os
import subprocess
import sys
import tempfile
import time
import unittest
from contextlib import ExitStack
from unittest import mock
from datetime import datetime, timedelta, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fleet  # noqa: E402
import worktree_status as ws  # noqa: E402

REPO = Path(__file__).resolve().parents[2]


def tree(**kw) -> ws.Worktree:
    base = {"path": "C:/repos/OloEngine-x", "head": "abc", "branch": "feature/x"}
    base.update({k: kw.pop(k) for k in list(kw) if k in base})
    t = ws.Worktree(**base)
    for k, v in kw.items():
        setattr(t, k, v)
    return t


class GateTest(unittest.TestCase):
    def test_scaffolded_never_started_worktree_is_standby_not_completed(self):
        # The bug this status exists for: on a master commit, only HANDOVER.md changed, no PR.
        t = tree(landed="ancestor", has_handover=True, ever_had_pr=False)
        self.assertEqual(ws.decide_status(t), "incomplete-standby")

    def test_pr_less_feature_branch_without_handover_is_standby_too(self):
        t = tree(landed="ancestor", has_handover=False, ever_had_pr=False)
        self.assertEqual(ws.decide_status(t), "incomplete-standby")

    def test_merged_task_is_completed(self):
        t = tree(landed="ancestor", has_handover=True, ever_had_pr=True)
        self.assertEqual(ws.decide_status(t), "completed")

    def test_stage_handoff_files_are_disposable(self):
        # #2048: a merged worktree holding only its STATE.md read as incomplete-dirty (#2042's).
        for name in ("HANDOVER.md", "STATE.md", "FINDINGS.md"):
            self.assertTrue(any(p.search(name) for p in ws.DISPOSABLE), name)
        # A trailing newline: `--porcelain -z` passes the name unquoted, and `$` matches before it.
        for name in ("notes/STATE.md", "STATE.md.bak", "src/FINDINGS.md", "STATE.md\n", "HANDOVER.md\n",
                     "FINDINGS.md\n"):
            self.assertFalse(any(p.search(name) for p in ws.DISPOSABLE), name)

    def test_dirty_beats_everything(self):
        t = tree(landed="ancestor", ever_had_pr=False, wip_files=[" M a.cpp"])
        self.assertEqual(ws.decide_status(t), "incomplete-dirty")

    def test_open_pr(self):
        t = tree(landed="", ever_had_pr=True, open_pr=12)
        self.assertEqual(ws.decide_status(t), "incomplete-open-pr")

    def test_other_branch_without_pr_is_judged_by_landing_alone(self):
        t = tree(branch="renovate/foo", kind="other", landed="ancestor", ever_had_pr=False)
        self.assertEqual(ws.decide_status(t), "completed")

    def test_pushed_but_no_pr_is_unmerged(self):
        t = tree(landed="", ever_had_pr=True)
        self.assertEqual(ws.decide_status(t), "incomplete-unmerged")


class HandoverParsingTest(unittest.TestCase):
    def test_model_and_effort(self):
        text = "## Recommended model + effort\n\n**Opus 5.5, effort high**: because.\n"
        self.assertEqual(fleet.parse_model_effort(text), ("claude-opus-5-5", "high"))
        self.assertEqual(fleet.parse_model_effort("**Fable 5.2, effort medium**"), ("claude-fable-5-2", "medium"))

    def test_missing_line_is_none_not_a_default(self):
        self.assertIsNone(fleet.parse_model_effort("Use a strong model."))

    def test_goal_has_one_source_in_start_work(self):
        text = (REPO / fleet.START_WORK_SKILL).read_text(encoding="utf-8")
        goal = fleet.extract_goal(text)
        self.assertIsNotNone(goal, "start-work SKILL.md must hold exactly one /goal line")
        self.assertIn("Phase 6 exit gate", goal)

    def test_two_goal_lines_are_ambiguous(self):
        self.assertIsNone(fleet.extract_goal("/goal a\n/goal b\n"))

    def test_launch_id(self):
        self.assertEqual(fleet.parse_launch_id("backgrounded · eca39275 · fleet-smoke\n"), "eca39275")


class ChecksAndGateTest(unittest.TestCase):
    ROLLUP = [
        {"__typename": "CheckRun", "name": "build", "status": "COMPLETED", "conclusion": "SUCCESS"},
        {"__typename": "CheckRun", "name": "tests", "status": "IN_PROGRESS", "conclusion": ""},
        {"__typename": "CheckRun", "name": "lint", "status": "COMPLETED", "conclusion": "FAILURE"},
        {"__typename": "CheckRun", "name": "CodeRabbit", "status": "COMPLETED", "conclusion": "NEUTRAL"},
        {"__typename": "StatusContext", "context": "sonar", "state": "SUCCESS"},
    ]

    def test_summarize(self):
        c = fleet.summarize_checks(self.ROLLUP)
        self.assertEqual(c["success"], ["build", "sonar"])
        self.assertEqual(c["pending"], ["tests"])
        self.assertEqual(c["failed"], ["lint"])
        self.assertEqual(c["other"], ["CodeRabbit=NEUTRAL"])

    def test_neutral_is_not_success(self):
        pr = {"mergeable": "MERGEABLE", "threads": 0,
              "checks": {"success": ["a"], "pending": [], "failed": [], "other": ["CodeRabbit=NEUTRAL"]}}
        met, missing = fleet.gate_status(pr)
        self.assertFalse(met)
        self.assertIn("CodeRabbit=NEUTRAL", missing[0])

    def test_unknown_thread_count_is_not_zero(self):
        pr = {"mergeable": "MERGEABLE", "threads": None,
              "checks": {"success": ["a"], "pending": [], "failed": [], "other": []}}
        self.assertEqual(fleet.gate_status(pr), (False, ["thread count unknown"]))

    def test_gate_met(self):
        pr = {"mergeable": "MERGEABLE", "threads": 0,
              "checks": {"success": ["a"], "pending": [], "failed": [], "other": []}}
        self.assertEqual(fleet.gate_status(pr), (True, []))


class HoldAndQuietTest(unittest.TestCase):
    def test_hold_clears_only_when_every_pr_merged(self):
        hold = {"after_prs": [1824, 1828]}
        self.assertFalse(fleet.hold_cleared(hold, {1828}))
        self.assertTrue(fleet.hold_cleared(hold, {1824, 1828}))

    def test_note_only_hold_never_clears_by_itself(self):
        self.assertFalse(fleet.hold_cleared({"after_prs": [], "note": "quiet GPU"}, {1, 2}))

    def test_quiet_counts_only_idle_and_untouched(self):
        prev = {"activity": "a", "quiet_ticks": 2, "session": {"status": "idle"}}
        self.assertEqual(fleet.next_quiet_ticks(prev, {"activity": "a", "session": {"status": "idle"}}), 3)
        self.assertEqual(fleet.next_quiet_ticks(prev, {"activity": "b", "session": {"status": "idle"}}), 0)
        self.assertEqual(fleet.next_quiet_ticks(prev, {"activity": "a", "session": {"status": "busy"}}), 0)


class DiffTest(unittest.TestCase):
    def snap(self, **kw):
        s = {"worktrees": {}, "prs": {}, "ready_to_launch": [], "builds_running": 0, "new_issues": []}
        s.update(kw)
        return s

    def pr(self, **kw):
        p = {"branch": "feature/x", "head": "aaa", "mergeable": "MERGEABLE", "threads": 0, "gate": False,
             "checks": {"success": [], "pending": [], "failed": [], "other": []}}
        p.update(kw)
        return p

    def test_no_change_is_no_events(self):
        s = self.snap(prs={"1": self.pr()})
        self.assertEqual(fleet.diff_events(s, s), [])

    def test_first_run_is_a_baseline(self):
        self.assertTrue(fleet.diff_events(None, self.snap())[0].startswith("baseline"))

    def test_push_failure_and_gate(self):
        prev = self.snap(prs={"1": self.pr()})
        failed = {"success": [], "pending": [], "failed": ["lint"], "other": []}
        cur = self.snap(prs={"1": self.pr(head="bbb", checks=failed, gate=True)})
        events = fleet.diff_events(prev, cur)
        self.assertTrue(any(e.startswith("pr-push #1") for e in events))
        self.assertIn("pr-check-failed #1: lint", events)
        self.assertIn("pr-gate #1: MET", events)

    def test_merge_and_hold_clear(self):
        prev = self.snap(prs={"1": self.pr()})
        cur = self.snap(closed_prs={"1": "MERGED"}, ready_to_launch=["l"])
        events = fleet.diff_events(prev, cur)
        self.assertIn("pr-left-open #1 (feature/x): now MERGED", events)
        self.assertIn("ready-to-launch l: its hold cleared", events)


LOCAL = timezone(timedelta(hours=1))  # an injected local zone: the rule is local wall-clock time


def at(hour: int, minute: int = 0, day: int = 29) -> datetime:
    return datetime(2026, 11, day, hour, minute, tzinfo=LOCAL)


class GpuWindowTest(unittest.TestCase):
    def test_timing_edges_23_00_and_08_00(self):
        # A one-minute run isolates the start edges; the end edge is the next test.
        for when, allowed in ((at(22, 59), False), (at(23, 0), True), (at(7, 59), True), (at(8, 0), False)):
            gpu = fleet.empty_gpu()
            code, message = fleet.gpu_claim(gpu, "foliage", "timing", 1, when)
            self.assertEqual(code, fleet.GPU_GRANTED if allowed else fleet.GPU_REFUSED, f"{when:%H:%M}: {message}")
            self.assertEqual(gpu["holder"] is not None, allowed)

    def test_timing_run_must_end_by_08_00(self):
        self.assertEqual(fleet.gpu_claim(fleet.empty_gpu(), "f", "timing", 45, at(7, 15))[0], fleet.GPU_GRANTED)
        code, message = fleet.gpu_claim(fleet.empty_gpu(), "f", "timing", 180, at(7, 55))
        self.assertEqual(code, fleet.GPU_REFUSED)
        self.assertIn("would run past 08:00; next allowed start 2026-11-29 23:00", message)
        self.assertEqual(fleet.gpu_claim(fleet.empty_gpu(), "f", "timing", 540, at(23, 0))[0], fleet.GPU_GRANTED)
        self.assertIn("longer than the whole", fleet.gpu_claim(fleet.empty_gpu(), "f", "timing", 541, at(23, 0))[1])
        # A queued night claim that no longer fits stays queued for the next night.
        gpu = {"holder": None, "queue": [{"slug": "f", "kind": "timing", "minutes": 60, "queued_at": at(6).isoformat()}]}
        self.assertIsNone(fleet.promote(gpu, at(7, 30)))
        self.assertEqual(fleet.gpu_schedule(gpu, at(7, 30))[0][1], at(23, 0))

    def test_refusal_names_the_next_allowed_start(self):
        code, message = fleet.gpu_claim(fleet.empty_gpu(), "foliage", "timing", 45, at(8, 0))
        self.assertEqual(code, fleet.GPU_REFUSED)
        self.assertIn("next allowed start 2026-11-29 23:00", message)

    def test_correctness_allowed_at_noon(self):
        gpu = fleet.empty_gpu()
        self.assertEqual(fleet.gpu_claim(gpu, "pso", "correctness", 70, at(12))[0], fleet.GPU_GRANTED)
        self.assertEqual(gpu["holder"]["slug"], "pso")

    def test_second_claim_queues_and_release_promotes(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 30, at(12))
        code, message = fleet.gpu_claim(gpu, "mirrored", "correctness", 15, at(12, 5))
        self.assertEqual(code, fleet.GPU_QUEUED)
        self.assertIn("#1 behind pso", message)
        self.assertEqual(fleet.gpu_claim(gpu, "mirrored", "correctness", 20, at(12, 6))[0], fleet.GPU_QUEUED)
        self.assertEqual(len(gpu["queue"]), 1, "a repeated claim updates its queue entry, it does not add one")
        self.assertIn("mirrored now holds it", fleet.gpu_release(gpu, "pso", at(12, 30))[1])
        self.assertEqual((gpu["holder"]["slug"], gpu["holder"]["minutes"], gpu["holder"]["since"]),
                         ("mirrored", 20, at(12, 30).isoformat()))
        self.assertEqual(gpu["queue"], [])
        self.assertIn("the box is free", fleet.gpu_release(gpu, "mirrored", at(12, 50))[1])
        self.assertIsNone(gpu["holder"])

    def test_holder_reclaim_is_granted_not_queued(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 30, at(12))
        code, message = fleet.gpu_claim(gpu, "pso", "correctness", 60, at(12, 40))
        self.assertEqual(code, fleet.GPU_GRANTED)
        # 60 more minutes from now, the start kept (so no released/claimed events): ends 13:40.
        self.assertEqual((gpu["holder"]["minutes"], gpu["holder"]["since"]), (100, at(12).isoformat()))
        self.assertIn("until ~13:40", message)
        self.assertEqual(fleet.gpu_standing(gpu, at(13, 0)), [])

    def test_queued_reclaim_on_a_free_box_is_granted(self):
        gpu = {"holder": None, "queue": [{"slug": "foo", "kind": "timing", "minutes": 45, "queued_at": at(6).isoformat()}]}
        code, message = fleet.gpu_claim(gpu, "foo", "correctness", 20, at(14))
        self.assertEqual(code, fleet.GPU_GRANTED, message)
        self.assertEqual((gpu["holder"]["slug"], gpu["queue"]), ("foo", []))
        self.assertEqual(fleet.gpu_events(fleet.empty_gpu(), gpu), ["gpu-claimed foo: correctness, 20 min"])

    def test_daytime_release_skips_a_queued_timing_claim(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 600, at(23, 30, day=28))
        fleet.gpu_claim(gpu, "foliage", "timing", 45, at(23, 40, day=28))
        fleet.gpu_claim(gpu, "mirrored", "correctness", 15, at(7, 0))
        fleet.gpu_release(gpu, "pso", at(9, 0))
        self.assertEqual(gpu["holder"]["slug"], "mirrored")
        self.assertEqual([e["slug"] for e in gpu["queue"]], ["foliage"])
        fleet.gpu_release(gpu, "mirrored", at(9, 15))
        self.assertIsNone(gpu["holder"], "a timing claim is not promoted in the daytime")
        self.assertIsNone(fleet.promote(gpu, at(22, 59)))
        self.assertEqual(fleet.promote(gpu, at(23, 0))["slug"], "foliage")

    def test_release_from_the_queue_and_unknown_slug(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 30, at(12))
        fleet.gpu_claim(gpu, "x", "correctness", 30, at(12))
        self.assertIn("left the GPU queue", fleet.gpu_release(gpu, "x", at(12, 1))[1])
        self.assertEqual(gpu["holder"]["slug"], "pso")
        self.assertIn("had no GPU claim", fleet.gpu_release(gpu, "nobody", at(12, 1))[1])

    def test_schedule_follows_promote_a_timing_claim_waits_for_23_00(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 70, at(12))
        gpu["queue"].append({"slug": "foliage", "kind": "timing", "minutes": 45, "queued_at": at(6).isoformat()})
        code, message = fleet.gpu_claim(gpu, "render-scale", "correctness", 30, at(12, 5))
        self.assertIn("#2 behind pso", message)
        self.assertIn("estimated start ~2026-11-29 13:10", message)
        (first, start1), (second, start2) = fleet.gpu_schedule(gpu, at(12, 10))
        # render-scale is queued behind foliage, but promote() takes it at 13:10 in the daytime.
        self.assertEqual((first["slug"], start1), ("render-scale", at(13, 10)))
        self.assertEqual((second["slug"], start2), ("foliage", at(23, 0)))
        fleet.gpu_release(gpu, "pso", at(13, 10))
        self.assertEqual(gpu["holder"]["slug"], "render-scale", "the schedule's prediction is what promote does")

    def test_stale_claim_is_a_standing_row(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 30, at(12))
        self.assertEqual(fleet.gpu_standing(gpu, at(12, 30)), [])
        rows = fleet.gpu_standing(gpu, at(13, 10))
        self.assertEqual(len(rows), 1)
        self.assertTrue(rows[0].startswith("gpu-overdue pso: correctness claim of 30 min is 40 min over"), rows[0])
        self.assertIn("OVERDUE by 40 min", fleet.gpu_lines(gpu, at(13, 10))[0])

    def test_events_claim_queue_release_promotion(self):
        empty = fleet.empty_gpu()
        held = fleet.empty_gpu()
        fleet.gpu_claim(held, "pso", "correctness", 30, at(12))
        self.assertEqual(fleet.gpu_events(empty, held), ["gpu-claimed pso: correctness, 30 min"])
        queued = json.loads(json.dumps(held))
        fleet.gpu_claim(queued, "x", "correctness", 15, at(12, 1))
        self.assertEqual(fleet.gpu_events(held, queued), ["gpu-queued x: correctness, 15 min"])
        promoted = json.loads(json.dumps(queued))
        fleet.gpu_release(promoted, "pso", at(12, 20))
        self.assertEqual(fleet.gpu_events(queued, promoted),
                         ["gpu-released pso (correctness)", "gpu-promoted x: correctness, 15 min"])
        self.assertEqual(fleet.gpu_events(None, None), [])
        self.assertEqual(fleet.gpu_events(held, held), [])


FIXTURE = Path(__file__).resolve().parent / "testdata" / "claude_agents_2026-11-29.json"
WAITING_FIXTURE = Path(__file__).resolve().parent / "testdata" / "claude_agents_2026-11-29-waiting.json"


class SessionStateTest(unittest.TestCase):
    """From `claude agents --json` recorded on 2026-11-29 (testdata/), plus the usage-limit row."""

    def setUp(self):
        self.rows = {r["name"]: r for r in json.loads(FIXTURE.read_text(encoding="utf-8"))}

    def test_waiting_for_input_is_blocked(self):
        raw = self.rows["render-scale-probe-followups-1822-1823-1834"]
        self.assertNotIn("status", raw, "the recorded shape: no status key, state blocked")
        self.assertEqual(fleet.session_status(raw), "blocked")

    def test_usage_limit_idle_but_blocked_is_blocked(self):
        raw = self.rows["groom-short-coat-ambient-depth-1815"]
        self.assertEqual((raw["status"], raw["state"]), ("idle", "blocked"))
        self.assertEqual(fleet.session_status(raw), "blocked")

    def test_waiting_for_input_shapes_recorded_at_13_02(self):
        rows = json.loads(WAITING_FIXTURE.read_text(encoding="utf-8"))
        by_name = {r["name"]: r for r in rows}
        background = by_name["render-scale-probe-followups-1822-1823-1834"]
        interactive = by_name["orchestrator"]
        self.assertEqual((background["status"], background["state"], background["waitingFor"]), ("waiting", "blocked", "input needed"))
        self.assertEqual((interactive["status"], interactive.get("state")), ("waiting", None))
        self.assertEqual(fleet.session_status(background), "blocked")
        self.assertEqual(fleet.session_status(interactive), "blocked", "an interactive prompt has no state key")
        self.assertEqual(fleet.session_record(background)["waiting_for"], "input needed")

    def test_a_blocked_session_wins_over_a_sibling_in_the_same_cwd(self):
        blocked = dict(self.rows["groom-short-coat-ambient-depth-1815"])
        idle = {**blocked, "name": "sibling", "id": "0000aaaa", "status": "idle", "state": "idle"}
        snap = {"taken_at": "2026-11-29T11:00:00+00:00", "prs": {}, "errors": [], "worktrees": {
            "groom": {"path": "C:/repos/OloEngine-groom-short-coat-ambient-depth-1815", "branch": "feature/groom",
                      "kind": "feature", "status": "incomplete-dirty", "activity": "a", "open_pr": None}}}
        with (mock.patch.object(fleet, "common_dir", Path),
              mock.patch.object(fleet, "builds_running", lambda cdir: 0),
              mock.patch.object(fleet, "lock_status", lambda cdir: ({"slots": [], "queue": []}, None))):
            for order in ([blocked, idle], [idle, blocked]):
                cur = fleet.attach_local(json.loads(json.dumps(snap)), "C:/repos/Base", {}, None, order)
                self.assertEqual(cur["worktrees"]["groom"]["session"]["id"], "5c1d7e20")

    def test_a_hold_beside_a_live_session_is_shown_and_flagged(self):
        cur, ledger = self.snapshot()
        hold = {"after_prs": [1824, 1828], "note": ""}
        cur["holds"]["foliage-cost-hybrid-tlas-gl-1870-1840"] = hold
        ledger["holds"]["foliage-cost-hybrid-tlas-gl-1870-1840"] = hold
        self.assertIn("foliage-cost-hybrid-tlas-gl-1870-1840: working (background 'foliage-cost-hybrid-tlas-gl-1870-1840'); "
                      "also held, waits for #1824, #1828", fleet.session_lines(cur))
        self.assertTrue(any(r.startswith("stale-hold foliage-cost-hybrid-tlas-gl-1870-1840: a session runs")
                            for r in fleet.standing_items(cur, ledger, at(12))))

    def test_cwd_keys_match_across_hosts(self):
        # claude writes `c:\\repos\\X` or `C:\\repos\\X`, git writes `C:/repos/X`; Linux CI must agree.
        self.assertEqual(fleet.norm("c:\\repos\\OloEngine-x"), fleet.norm("C:/repos/OloEngine-x"))
        self.assertEqual(fleet.norm("C:\\repos\\OloEngine-x\\"), fleet.norm("C:/repos/OloEngine-x"))

    def test_working_and_interactive(self):
        self.assertEqual(fleet.session_status(self.rows["foliage-cost-hybrid-tlas-gl-1870-1840"]), "busy")
        self.assertEqual(fleet.session_status(self.rows["oloengine-strand-cache-coat-budget-1660-fe"]), "busy")
        self.assertEqual(fleet.session_status(self.rows["oloengine-pso-pass-declarations-skip-dra-49"]), "idle")

    def snapshot(self):
        worktrees = {}
        for slug in ("render-scale-probe-followups-1822-1823-1834", "foliage-cost-hybrid-tlas-gl-1870-1840",
                     "groom-short-coat-ambient-depth-1815", "pso-pass-declarations-skip-draw-1669-1651", "idle-standby"):
            worktrees[slug] = {"path": f"C:/repos/OloEngine-{slug}", "branch": f"feature/{slug}", "kind": "feature",
                               "status": "incomplete-dirty", "activity": "a", "open_pr": None}
        worktrees["idle-standby"]["status"] = "incomplete-standby"
        snap = {"taken_at": "2026-11-29T11:00:00+00:00", "worktrees": worktrees, "prs": {}, "errors": []}
        live = list(self.rows.values())
        ledger = {"holds": {"idle-standby": {"after_prs": [1883], "note": ""}}, "gpu": fleet.empty_gpu()}
        with (mock.patch.object(fleet, "common_dir", Path),
              mock.patch.object(fleet, "builds_running", lambda cdir: 0),
              mock.patch.object(fleet, "lock_status", lambda cdir: ({"slots": [], "queue": []}, None))):
            return fleet.attach_local(snap, "C:/repos/Base", ledger, None, live), ledger

    def test_blocked_rows_on_the_first_tick(self):
        cur, ledger = self.snapshot()
        standing = fleet.standing_items(cur, ledger, at(12))
        blocked = [s for s in standing if s.startswith("blocked ")]
        self.assertEqual(len(blocked), 2, standing)
        self.assertIn("`claude attach 6401246d`", " ".join(blocked))
        self.assertIn("`claude attach 5c1d7e20`", " ".join(blocked))

    def test_session_lines(self):
        cur, _ = self.snapshot()
        lines = fleet.session_lines(cur)
        self.assertIn("foliage-cost-hybrid-tlas-gl-1870-1840: working (background 'foliage-cost-hybrid-tlas-gl-1870-1840')", lines)
        self.assertIn("idle-standby: held, waits for #1883", lines)
        self.assertIn("pso-pass-declarations-skip-draw-1669-1651: idle (interactive "
                      "'oloengine-pso-pass-declarations-skip-dra-49')", lines)
        self.assertTrue(any(line.startswith("render-scale-probe-followups-1822-1823-1834: blocked") and
                            "claude attach 6401246d" in line for line in lines))
        self.assertEqual(cur["worktrees"]["idle-standby"]["session_state"], "held")


class StatusPayloadTest(unittest.TestCase):
    def cur(self, gpu):
        return {"taken_at": "2026-11-29T11:00:00+00:00", "worktrees": {}, "prs": {}, "ready_to_launch": [],
                "builds_running": 1, "new_issues": [], "holds": {}, "gpu": gpu, "errors": []}

    def test_json_schema(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 70, at(12))
        fleet.gpu_claim(gpu, "foliage", "correctness", 45, at(12))
        payload = fleet.status_payload(self.cur(fleet.empty_gpu()), self.cur(gpu), {"gpu": gpu}, at(12, 10))
        self.assertEqual(set(payload), {"version", "now", "previous", "events", "standing", "sessions", "gpu",
                                        "gpu_next", "snapshot", "capacity", "ci", "coderabbit"})
        self.assertEqual(payload["version"], fleet.STATUS_JSON_VERSION)
        self.assertEqual(payload["gpu_next"][0]["slug"], "foliage")
        self.assertEqual(payload["gpu_next"][0]["start"], at(13, 10).isoformat())
        self.assertIn("gpu-claimed pso: correctness, 70 min", payload["events"])
        json.dumps(payload)  # serialisable

    def test_text_keeps_the_old_sections_first(self):
        payload = fleet.status_payload(self.cur(fleet.empty_gpu()), self.cur(fleet.empty_gpu()), {}, at(12))
        text = fleet.format_status(payload).splitlines()
        self.assertEqual(text[0], "fleet @ 2026-11-29T11:00:00+00:00  (previous: 2026-11-29T11:00:00+00:00)  builds running: 1")
        self.assertEqual(text[1:6], ["EVENTS: none (NO CHANGE)", "STANDING: none", "SESSIONS: none", "GPU:", "  holder: none (free)"])
        self.assertEqual(text[6], "CAPACITY:")


class DegradedStatusTest(unittest.TestCase):
    """gh offline: the mod's `status --max-age` falls back and says so; the orchestrator's call fails."""

    def run_status(self, fdir: Path, max_age):
        args = mock.Mock(max_age=max_age, no_save=True, json=True)

        def offline(*a, **k):
            raise RuntimeError("gh pr list --head feature/x --state all failed: not logged in")

        local = {"taken_at": "2026-11-29T11:00:00+00:00", "worktrees": {"x": {"path": "C:/repos/x", "branch": "feature/x",
                 "kind": "feature", "status": "unknown", "activity": ""}}, "prs": {}, "errors": [],
                 "ready_to_launch": [], "new_issues": []}
        out = io.StringIO()
        with (mock.patch.object(fleet, "fleet_dir", lambda base: fdir),
              mock.patch.object(fleet, "gather_remote", offline),
              mock.patch.object(fleet, "local_worktrees", lambda base: json.loads(json.dumps(local))),
              mock.patch.object(fleet, "sessions", lambda: []),
              mock.patch.object(fleet, "common_dir", Path),
              mock.patch.object(fleet, "builds_running", lambda cdir: 0),
              mock.patch.object(fleet, "lock_status", lambda cdir: ({"slots": [], "queue": []}, None)),
              mock.patch("sys.stdout", out), mock.patch("sys.stderr", io.StringIO())):
            fleet.cmd_status(args, "C:/repos/Base", "o/r")
        return json.loads(out.getvalue())

    def test_mod_path_falls_back_and_says_so(self):
        with tempfile.TemporaryDirectory() as tmp:
            payload = self.run_status(Path(tmp), 150)
            self.assertEqual(list(payload["snapshot"]["worktrees"]), ["x"])
            self.assertTrue(payload["snapshot"]["errors"][0].startswith("git/GitHub half failed (gh pr list"), payload)
            self.assertIn("worktrees from git only", payload["snapshot"]["errors"][0])
            self.assertFalse((Path(tmp) / "view.json").exists(), "a degraded view is never cached")

    def test_orchestrator_path_still_fails(self):
        with tempfile.TemporaryDirectory() as tmp, self.assertRaises(RuntimeError):
            self.run_status(Path(tmp), None)


def offline_status_patches(fdir: Path, gather):
    """Every outside call cmd_status makes, replaced: the temp dir is the fleet dir, never the real one."""
    return (mock.patch.object(fleet, "fleet_dir", lambda base: fdir),
            mock.patch.object(fleet, "gather_remote", gather),
            mock.patch.object(fleet, "gather_usage", lambda fdir: []),
            mock.patch.object(fleet, "sessions", lambda: []),
            mock.patch.object(fleet, "current_slug", lambda cwd=None: None),
            mock.patch.object(fleet.ws, "list_worktrees", lambda base: []),  # a claim of no worktree: the old rule
            mock.patch.object(fleet, "common_dir", Path),
            mock.patch.object(fleet, "builds_running", lambda cdir: 0),
            mock.patch.object(fleet, "lock_status", lambda cdir: ({"slots": [], "queue": []}, None)))


def remote_snapshot(taken_at: str | None = None) -> dict:
    return {"taken_at": taken_at or fleet.now_iso(), "worktrees": {}, "prs": {}, "closed_prs": {}, "errors": [],
            "ready_to_launch": [], "new_issues": []}


def run_cmd_status(fdir: Path, gather, **kw) -> tuple[dict, str]:
    args = mock.Mock(**{"max_age": None, "no_save": False, "json": True, **kw})
    out, err = io.StringIO(), io.StringIO()
    with ExitStack() as stack, mock.patch("sys.stdout", out), mock.patch("sys.stderr", err):
        for patch in offline_status_patches(fdir, gather):
            stack.enter_context(patch)
        fleet.cmd_status(args, "C:/repos/Base", "o/r")
    return json.loads(out.getvalue()), err.getvalue()


class StatusNoSaveIsReadOnlyTest(unittest.TestCase):
    """#1890 bug 1: the olo-fleet mod's `status --json --no-save` promoted a queued claim and
    rewrote ledger.json. A read-only call shows the promotion and writes neither ledger nor snapshot."""

    def test_no_save_shows_the_promotion_without_writing_the_ledger(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            # A claim of no worktree is promoted while its --pid runs (#2101 review): this process's.
            queued = {"slug": "pso", "kind": "correctness", "minutes": 30, "queued_at": "2026-11-29T11:00:00+01:00",
                      "pid": os.getpid(), "pid_start": fleet.process_start(os.getpid())}
            (fdir / "ledger.json").write_text(json.dumps({"holds": {}, "launches": {}, "gpu": {"holder": None, "queue": [queued]}}),
                                              encoding="utf-8")
            before = (fdir / "ledger.json").read_bytes()
            payload, _ = run_cmd_status(fdir, lambda *a, **k: remote_snapshot(), no_save=True)
            self.assertEqual(payload["usage"], [])
            self.assertEqual((fdir / "ledger.json").read_bytes(), before, "--no-save rewrote ledger.json")
            self.assertFalse((fdir / "snapshot.json").exists(), "--no-save wrote snapshot.json")
            self.assertTrue(payload["gpu"][0].startswith("holder pso: correctness"), payload["gpu"])

    def test_no_save_does_not_wait_on_a_busy_ledger_lock(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            with fleet.ledger_lock(fdir), mock.patch.object(fleet, "ledger_lock", side_effect=AssertionError("took the lock")):
                payload, _ = run_cmd_status(fdir, lambda *a, **k: remote_snapshot(), no_save=True)
            self.assertEqual(payload["gpu"], ["holder: none (free)"])

    def test_a_saving_status_still_promotes_and_records_it(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            # A claim of no worktree is promoted while its --pid runs (#2101 review): this process's.
            queued = {"slug": "pso", "kind": "correctness", "minutes": 30, "queued_at": "2026-11-29T11:00:00+01:00",
                      "pid": os.getpid(), "pid_start": fleet.process_start(os.getpid())}
            (fdir / "ledger.json").write_text(json.dumps({"holds": {}, "launches": {}, "gpu": {"holder": None, "queue": [queued]}}),
                                              encoding="utf-8")
            run_cmd_status(fdir, lambda *a, **k: remote_snapshot())
            ledger = json.loads((fdir / "ledger.json").read_text(encoding="utf-8"))
            self.assertEqual(ledger["gpu"]["holder"]["slug"], "pso")
            self.assertTrue((fdir / "snapshot.json").exists())


class ViewRefreshStampedeTest(unittest.TestCase):
    """#1890 bug 2: when the shared view expired, every session's mod gathered from GitHub at once.
    One refresh at a time: a caller that loses the refresh lock serves the stale view and says so."""

    def write_stale_view(self, fdir: Path) -> str:
        taken = (datetime.now(timezone.utc) - timedelta(minutes=10)).replace(microsecond=0).isoformat()
        view = remote_snapshot(taken)
        view["worktrees"] = {"x": {"path": "C:/repos/x", "branch": "feature/x", "kind": "feature",
                                   "status": "incomplete-dirty", "activity": "a", "open_pr": None}}
        fleet.save(fdir / "view.json", view)
        return taken

    def test_loser_serves_the_stale_view(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            taken = self.write_stale_view(fdir)
            gather = mock.Mock(side_effect=AssertionError("a second gather ran during a refresh"))
            with fleet.view_refresh_lock(fdir) as won:
                self.assertTrue(won)
                payload, _ = run_cmd_status(fdir, gather, no_save=True, max_age=150)
            gather.assert_not_called()
            self.assertEqual(list(payload["snapshot"]["worktrees"]), ["x"])
            self.assertTrue(any(f"refresh already running elsewhere; showing the view from {taken}" in e
                                for e in payload["snapshot"]["errors"]), payload["snapshot"]["errors"])

    def test_winner_gathers_and_caches(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            self.write_stale_view(fdir)
            gather = mock.Mock(side_effect=lambda *a, **k: remote_snapshot())
            payload, _ = run_cmd_status(fdir, gather, no_save=True, max_age=150)
            gather.assert_called_once()
            self.assertEqual(payload["snapshot"]["worktrees"], {})
            self.assertEqual(fleet.load_view(fdir)["worktrees"], {})

    def test_loser_without_any_view_shows_git_only_and_never_gathers(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            gather = mock.Mock(side_effect=AssertionError("a loser gathered"))
            git_only = {**remote_snapshot(), "worktrees": {"x": {"path": "C:/repos/x", "branch": "feature/x", "kind": "feature",
                                                                 "status": "unknown", "activity": ""}}}
            with fleet.view_refresh_lock(fdir), mock.patch.object(fleet, "local_worktrees", lambda base: json.loads(json.dumps(git_only))):
                payload, _ = run_cmd_status(fdir, gather, no_save=True, max_age=150)
            gather.assert_not_called()
            self.assertIn("refresh already running elsewhere and no view yet", payload["snapshot"]["errors"][0])

    def test_a_winner_rechecks_the_cache_a_finished_refresh_just_wrote(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            calls = {"n": 0}
            real = fleet.cached_view

            def cached(fdir_, max_age):  # stale at the first look, fresh after the lock (another refresh finished)
                calls["n"] += 1
                return None if calls["n"] == 1 else {**remote_snapshot(), "worktrees": {}}

            gather = mock.Mock(side_effect=AssertionError("gathered twice"))
            with mock.patch.object(fleet, "cached_view", cached):
                run_cmd_status(fdir, gather, no_save=True, max_age=150)
            gather.assert_not_called()
            self.assertIs(fleet.cached_view, real)

    def test_orchestrator_call_fails_rather_than_gather_beside_a_refresh(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            taken = self.write_stale_view(fdir)
            gather = mock.Mock(side_effect=lambda *a, **k: remote_snapshot())
            with fleet.view_refresh_lock(fdir), mock.patch.object(fleet, "VIEW_LOCK_WAIT", 0.3),                     self.assertRaisesRegex(RuntimeError, "not gathering beside it"):
                run_cmd_status(fdir, gather)
            gather.assert_not_called()
            self.assertEqual(fleet.load_view(fdir)["taken_at"], taken)

    def test_orchestrator_call_gathers_deep_once_the_lock_is_free(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            self.write_stale_view(fdir)
            gather = mock.Mock(side_effect=lambda *a, **k: remote_snapshot())
            run_cmd_status(fdir, gather)
            gather.assert_called_once()
            self.assertTrue(gather.call_args.kwargs["deep"])

    def test_no_save_never_gathers_deep(self):
        with tempfile.TemporaryDirectory() as tmp:
            gather = mock.Mock(side_effect=lambda *a, **k: remote_snapshot())
            run_cmd_status(Path(tmp), gather, no_save=True)
            self.assertFalse(gather.call_args.kwargs["deep"])


class GpuReleaseExitCodeTest(unittest.TestCase):
    """#1890 bug 3: `gpu release <typo>` exited 0, and the worker believed it had let the box go."""

    def test_unknown_slug_is_an_error(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 30, at(12))
        code, message = fleet.gpu_release(gpu, "psoo", at(12, 5))
        self.assertEqual(code, fleet.GPU_NO_CLAIM)
        self.assertNotEqual(code, 0)
        self.assertIn("psoo had no GPU claim", message)
        self.assertIn("holder is pso", message)
        self.assertEqual(gpu["holder"]["slug"], "pso", "the real claim is untouched")

    def test_cli_exit_code(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            args = mock.Mock(gpu_cmd="release", slug="nobody", hold_for=None, grant=None)
            err = io.StringIO()
            with (mock.patch.object(fleet, "fleet_dir", lambda base: fdir), mock.patch("sys.stdout", io.StringIO()),
                  mock.patch("sys.stderr", err)):
                code = fleet.cmd_gpu(args, "C:/repos/Base", "o/r")
            self.assertEqual(code, fleet.GPU_NO_CLAIM)
            self.assertIn("nobody had no GPU claim", err.getvalue())


class LedgerLockAndFilesTest(unittest.TestCase):
    def test_lock_excludes_a_second_holder_and_frees_on_exit(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            with fleet.ledger_lock(fdir):
                with self.assertRaises(RuntimeError):
                    with fleet.ledger_lock(fdir, timeout=0.3):
                        pass
            # The file stays (it is never deleted, so no waiter can delete another's); the lock does not.
            self.assertTrue((fdir / "ledger.lock").exists())
            with fleet.ledger_lock(fdir, timeout=0.3):
                pass

    def test_a_dead_holders_lock_is_released_by_the_os(self):
        with tempfile.TemporaryDirectory() as tmp:
            code = ("import sys, os; sys.path.insert(0, sys.argv[1]); import fleet; from pathlib import Path\n"
                    "cm = fleet.ledger_lock(Path(sys.argv[2])); cm.__enter__(); os._exit(0)")
            subprocess.run([sys.executable, "-c", code, str(Path(fleet.__file__).parent), tmp], check=True)
            with fleet.ledger_lock(Path(tmp), timeout=1):
                pass

    def test_save_leaves_no_temp_and_a_corrupt_view_is_no_cache(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            fleet.save(fdir / "view.json", {"taken_at": fleet.now_iso(), "worktrees": {}})
            self.assertEqual(sorted(p.name for p in fdir.iterdir()), ["view.json"])
            self.assertIsNotNone(fleet.cached_view(fdir, 60))
            (fdir / "view.json").write_text('{"taken_at": "2026-11-29T1', encoding="utf-8")  # a torn write
            self.assertIsNone(fleet.cached_view(fdir, 60))
            self.assertEqual(fleet.load_view(fdir), {})


if __name__ == "__main__":
    unittest.main()
