"""Offline tests for fleet.py's session commands (#1890 items 8-9, #1891 items 10-12): the full
session id, resume, pause, capacity by model, and the evidence that a worker acted on a message.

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
import worktree_status as ws  # noqa: E402

LOCAL = timezone(timedelta(hours=1))
DATA = Path(__file__).resolve().parent / "testdata"
AGENTS = json.loads((DATA / "claude_agents_2026-11-29.json").read_text(encoding="utf-8"))
LEDGER = json.loads((DATA / "ledger_2026-11-30.json").read_text(encoding="utf-8"))
GROOM = "groom-short-coat-ambient-depth-1815"
GROOM_PATH = "C:/repos/OloEngine-groom-short-coat-ambient-depth-1815"


def at(hour: int, minute: int = 0) -> datetime:
    return datetime(2026, 11, 30, hour, minute, tzinfo=LOCAL)


class CapacityTest(unittest.TestCase):
    """Item 11: the cap of 6 counted idle windows waiting on CI, and a Fable session as one."""

    def cur(self, states: dict[str, tuple[str, str | None]]) -> dict:
        trees = {slug: {"kind": "feature", "session": {"status": status}, "model": model}
                 for slug, (status, model) in states.items()}
        trees["base"] = {"kind": "other", "session": {"status": "busy"}, "model": None}
        return {"worktrees": trees}

    def test_idle_counts_zero_and_fable_weighs_three(self):
        c = fleet.capacity(self.cur({"a": ("busy", "claude-opus-5-5"), "b": ("idle", "claude-opus-5-5"),
                                     "c": ("busy", "claude-fable-5-2"), "d": ("blocked", "claude-opus-5-5")}))
        self.assertEqual((c["working"], c["idle"], c["blocked"]), (2, 1, 1))
        self.assertEqual(c["load"], 5.0)
        self.assertEqual(c["models"], {"opus": 3, "fable": 1})
        self.assertIn("load 5 of 6", fleet.capacity_line(c))

    def test_unknown_model_counts_one_and_is_named(self):
        c = fleet.capacity(self.cur({"x": ("busy", None)}))
        self.assertEqual((c["load"], c["unknown_model"]), (1.0, ["x"]))
        self.assertIn("model unknown for x", fleet.capacity_line(c))

    def test_status_attaches_model_from_the_ledger(self):
        snap = {"taken_at": "2026-11-30T09:00:00+00:00", "prs": {}, "errors": [], "worktrees": {
            GROOM: {"path": GROOM_PATH, "branch": f"feature/{GROOM}", "kind": "feature", "status": "incomplete-dirty",
                    "activity": "a", "open_pr": None}}}
        ledger = json.loads(json.dumps(LEDGER))
        ledger["launches"][GROOM]["session_uuid"] = "5c1d7e20-" + "0" * 27  # the launch that started the live session
        live = [{**r, "sessionId": "5c1d7e20-" + "0" * 27} if r.get("name") == GROOM else r for r in AGENTS]
        with (mock.patch.object(fleet, "common_dir", Path), mock.patch.object(fleet, "builds_running", lambda cdir: 0),
              mock.patch.object(fleet, "lock_status", lambda cdir: ({"slots": [], "queue": []}, None))):
            cur = fleet.attach_local(json.loads(json.dumps(snap)), "C:/repos/Base", ledger, None, live)
            other = fleet.attach_local(json.loads(json.dumps(snap)), "C:/repos/Base", LEDGER, None, AGENTS)
        self.assertEqual((cur["worktrees"][GROOM]["model"], cur["worktrees"][GROOM]["effort"]), ("claude-fable-5-2", "high"))
        self.assertTrue(any("claude-fable-5-2 high" in line for line in fleet.session_lines(cur)))
        # The ledger's launch (abad362d) did not start the live session (5c1d7e20): no borrowed model.
        self.assertEqual(other["worktrees"][GROOM]["model"], None)
        self.assertEqual(fleet.capacity(other)["unknown_model"], [GROOM])


class SessionIdBackfillTest(unittest.TestCase):
    def test_a_saving_status_records_the_running_sessions_full_id(self):
        cur = {"worktrees": {GROOM: {"session": {"kind": "background", "uuid": "46c67165-fd78-4a91-8f55-e644f59294ad"}},
                             "other": {"session": {"kind": "interactive", "uuid": "u"}}}}
        updates = fleet.session_id_updates(cur, LEDGER)
        self.assertEqual({k: v[1] for k, v in updates.items()}, {GROOM: "46c67165-fd78-4a91-8f55-e644f59294ad"})
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            fleet.save(fdir / "ledger.json", LEDGER)
            fleet.record_session_ids(fdir, updates)
            launch = fleet.load_ledger(fdir)["launches"][GROOM]
            self.assertEqual(launch["session_id"], "46c67165")
            self.assertNotIn("model", launch, "the old launch's model described another session")
            self.assertIn("adopted_at", launch)
            self.assertEqual(fleet.session_id_updates(cur, fleet.load_ledger(fdir)), {}, "once")
            # The next status matches the adopted id, and still borrows no model (#1900 thread on provenance).
            self.assertTrue(fleet.launch_matches(launch, {"uuid": "46c67165-fd78-4a91-8f55-e644f59294ad"}))
            self.assertIsNone(launch.get("model"))

    def test_a_newer_resume_is_not_overwritten_by_a_stale_observation(self):
        cur = {"worktrees": {GROOM: {"session": {"kind": "background", "uuid": "46c67165-fd78-4a91-8f55-e644f59294ad"}}}}
        updates = fleet.session_id_updates(cur, LEDGER)  # status saw B while the ledger said A
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            newer = json.loads(json.dumps(LEDGER))
            newer["launches"][GROOM].update(session_id="c0ffee00", session_uuid="c0ffee00-0000-0000-0000-000000000000")
            fleet.save(fdir / "ledger.json", newer)  # a resume recorded C before status took the lock
            fleet.record_session_ids(fdir, updates)
            self.assertEqual(fleet.load_ledger(fdir)["launches"][GROOM]["session_id"], "c0ffee00")


class MessageEvidenceTest(unittest.TestCase):
    """Item 12: SendMessage reported success for messages that never reached a worker."""

    def msg(self, **kw):
        return {"slug": "render", "text": "you hold the GPU", "sent_at": at(9).isoformat(), "activity": "abc:0:0", **kw}

    def test_worktree_change_is_evidence(self):
        text = fleet.message_evidence(self.msg(), {"activity": "def:1:5"}, None, at(9, 12))
        self.assertEqual(text, 'last message 12 min ago: "you hold the GPU" -> acted: worktree changed')

    def test_no_change_is_no_sign(self):
        text = fleet.message_evidence(self.msg(), {"activity": "abc:0:0", "session": {"status": "busy"}}, None, at(9, 12))
        self.assertTrue(text.endswith("-> no sign yet (session working)"), text)

    def test_a_gpu_ack_after_the_message_is_evidence(self):
        gpu = {"holder": {"slug": "render", "kind": "correctness", "minutes": 30, "since": at(8, 50).isoformat(),
                          "promoted_at": at(8, 50).isoformat(), "acked_at": at(9, 5).isoformat()}, "queue": []}
        text = fleet.message_evidence(self.msg(), {"activity": "abc:0:0"}, gpu, at(9, 12))
        self.assertIn("acted: GPU ledger action", text)

    def test_unknown_without_a_marker(self):
        self.assertIn("unknown", fleet.message_evidence(self.msg(activity=""), {"activity": "x"}, None, at(9, 1)))
        self.assertIsNone(fleet.message_evidence(None, {}, None, at(9)))


class SessionIdTest(unittest.TestCase):
    def projects(self, tmp: Path, *names: str) -> Path:
        d = tmp / "c--repos-OloEngine-groom-short-coat-ambient-depth-1815"
        d.mkdir(parents=True)
        for n in names:
            (d / f"{n}.jsonl").write_text("{}", encoding="utf-8")
        return tmp

    def test_short_id_resolves_from_the_worktrees_transcripts(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = self.projects(Path(tmp), "abad362d-042f-4b3c-a278-424f98a96584", "46c67165-fd78-4a91-8f55-e644f59294ad")
            self.assertEqual(fleet.find_session_uuid("abad362d", GROOM_PATH, root), "abad362d-042f-4b3c-a278-424f98a96584")
            self.assertIsNone(fleet.find_session_uuid("ffff", GROOM_PATH, root))
            self.assertIsNone(fleet.find_session_uuid("abad362d", "C:/repos/OloEngine-other", root), "another worktree's transcripts")

    def test_ambiguous_prefix_is_none(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = self.projects(Path(tmp), "abad0001-0000-0000-0000-000000000000", "abad0002-0000-0000-0000-000000000000")
            self.assertIsNone(fleet.find_session_uuid("abad", GROOM_PATH, root))

    def test_project_dir_name(self):
        self.assertEqual(fleet.project_dir_name("C:\\repos\\OloEngineBaseBase"), "C--repos-OloEngineBaseBase")


class ResumePlanTest(unittest.TestCase):
    """Item 9: stop if running, resume by FULL id, keep model and effort."""

    def test_plan_from_the_old_ledger_resolves_the_short_id(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp) / "c--repos-OloEngine-groom-short-coat-ambient-depth-1815"
            d.mkdir()
            (d / "abad362d-042f-4b3c-a278-424f98a96584.jsonl").write_text("{}", encoding="utf-8")
            plan = fleet.resume_plan(GROOM, LEDGER, [], GROOM_PATH, None, Path(tmp))
        self.assertEqual(plan, {"uuid": "abad362d-042f-4b3c-a278-424f98a96584", "stop": None,
                                "model": "claude-fable-5-2", "effort": "high"})

    def test_a_running_background_session_is_stopped_first(self):
        ledger = {"launches": {GROOM: {"session_id": "5c1d7e20", "session_uuid": "5c1d7e20-aaaa", "model": "m", "effort": "high"}}}
        running = [r for r in AGENTS if r.get("name") == GROOM]
        plan = fleet.resume_plan(GROOM, ledger, running, GROOM_PATH, None, Path("/nonexistent"))
        self.assertEqual(plan["stop"], "5c1d7e20")

    def test_the_running_session_wins_over_a_stale_ledger_id(self):
        # The live state of 2026-11-30: the ledger held abad362d, its resume 46c67165 ran there.
        row = {"id": "46c67165", "sessionId": "46c67165-fd78-4a91-8f55-e644f59294ad", "kind": "background",
               "cwd": r"C:\repos\OloEngine-groom-short-coat-ambient-depth-1815", "status": "busy"}
        plan = fleet.resume_plan(GROOM, LEDGER, [row], GROOM_PATH, None, Path("/nonexistent"))
        self.assertEqual((plan["uuid"], plan["stop"]), ("46c67165-fd78-4a91-8f55-e644f59294ad", "46c67165"))
        self.assertIn("the ledger had abad362d", plan["note"])

    def test_an_interactive_window_is_refused(self):
        row = {"cwd": "c:\\repos\\OloEngine-groom-short-coat-ambient-depth-1815", "kind": "interactive", "name": "w"}
        with self.assertRaisesRegex(ValueError, "interactive session"):
            fleet.resume_plan(GROOM, LEDGER, [row], GROOM_PATH, None, Path("/nonexistent"))

    def test_no_full_id_is_refused_not_guessed(self):
        with self.assertRaisesRegex(ValueError, "no full session id"):
            fleet.resume_plan(GROOM, LEDGER, [], GROOM_PATH, None, Path("/nonexistent"))

    def test_model_from_the_handover_when_the_ledger_lacks_it(self):
        ledger = {"launches": {"x": {"session_uuid": "u"}}}
        plan = fleet.resume_plan("x", ledger, [], "C:/repos/x", "**Opus 5.5, effort high**", Path("/nonexistent"))
        self.assertEqual((plan["model"], plan["effort"]), ("claude-opus-5-5", "high"))


class ResumeRunTest(unittest.TestCase):
    """The orchestrator's case of 2026-11-30: resuming abad362d came back as 46c67165 with full
    history. The ledger must then record the new full id, not keep the old short one."""

    def test_resume_checks_pending_and_pid_owners_even_with_a_resumable_conversation(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            uuid = "abad362d-042f-4b3c-a278-424f98a96584"
            args = mock.Mock(prompt=None, prompt_file=None, dry_run=True, session=uuid)
            row = {"id": uuid[:8], "sessionId": uuid, "kind": "background", "cwd": tmp, "status": "busy"}
            stage = {"provider": "codex", "stage": "A", "pid": 42, "pid_start": "start"}
            fleet.save_ledger(fdir, {**LEDGER, "stages": {GROOM: [stage]}})
            pending = fleet.pending_launch(fdir, GROOM)
            pending.parent.mkdir()
            with (mock.patch.object(fleet, "fleet_dir", return_value=fdir),
                  mock.patch.object(fleet, "worktree_for", return_value=mock.Mock(path=tmp)),
                  mock.patch.object(fleet, "sessions", return_value=[]) as listing,
                  mock.patch.object(fleet, "process_alive", return_value=True) as alive,
                  mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO())):
                self.assertEqual(fleet.resume_one("base", GROOM, args), 1)
                alive.assert_called_with(42, "start")
                listing.return_value = [row]
                self.assertEqual(fleet.resume_one("base", GROOM, args), 1)
                alive.return_value = False
                pending.touch()
                self.assertEqual(fleet.resume_one("base", GROOM, args), 1)
                pending.unlink()
                self.assertEqual(fleet.resume_one("base", GROOM, args), 0)
                listing.return_value = [row, {**row, "sessionId": "other", "id": "other"}]
                self.assertEqual(fleet.resume_one("base", GROOM, args), 1)
                listing.return_value = [{**row, "sessionId": None}]
                self.assertEqual(fleet.resume_one("base", GROOM, args), 1)
                listing.return_value = [{**row, "id": "other"}]
                self.assertEqual(fleet.resume_one("base", GROOM, args), 1)
                listing.return_value = [row]
                for bad in ({"session_id": "a"}, {"session_id": uuid[:8], "session_uuid": uuid[:8] + "-other"}):
                    run = {"provider": "claude", "stage": "A", "background": True, **bad}
                    fleet.save_ledger(fdir, {**LEDGER, "stages": {GROOM: [run]}})
                    self.assertEqual(fleet.resume_one("base", GROOM, args), 1)

    def test_exact_stage_resume_confirms_stop_and_preserves_a_timed_out_launch(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            uuid = "abad362d-042f-4b3c-a278-424f98a96584"
            args = mock.Mock(prompt=None, prompt_file=None, dry_run=False, session=uuid)
            row = {"id": uuid[:8], "sessionId": uuid, "kind": "background", "cwd": tmp, "status": "busy"}
            stage = {"provider": "claude", "stage": "D", "background": True, "session_id": uuid[:8], "session_uuid": uuid}
            fleet.save_ledger(fdir, {**LEDGER, "stages": {GROOM: [stage]}, "holds": {GROOM: {"note": "paused"}}})
            with (mock.patch.object(fleet, "fleet_dir", return_value=fdir),
                  mock.patch.object(fleet, "worktree_for", return_value=mock.Mock(path=tmp)),
                  mock.patch.object(fleet, "sessions", side_effect=[[row], RuntimeError("listing failed"), []]) as listing,
                  mock.patch.object(fleet.time, "sleep"),
                  mock.patch.object(fleet, "claude_exe", return_value="claude"),
                  mock.patch.object(fleet, "claude_command", side_effect=[subprocess.CompletedProcess([], 0, "", ""),
                                                                         RuntimeError("timeout")]) as cli,
                  mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO())):
                self.assertEqual(fleet.resume_one("base", GROOM, args), 1)
            self.assertEqual(listing.call_count, 3)
            self.assertEqual([c.args[0][1] for c in cli.call_args_list], ["stop", "--bg"])
            self.assertTrue(all(c.kwargs["timeout"] > 0 for c in cli.call_args_list))
            self.assertTrue(fleet.pending_launch(fdir, GROOM).exists())
            self.assertIn(GROOM, fleet.load_ledger(fdir)["holds"])

    def test_new_id_is_recorded_and_reported(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            ledger = json.loads(json.dumps(LEDGER))
            ledger["launches"][GROOM]["session_uuid"] = "abad362d-042f-4b3c-a278-424f98a96584"
            ledger["holds"][GROOM] = {"after_prs": [], "note": "paused: usage", "paused": {"kind": "usage"}}
            fleet.save(fdir / "ledger.json", ledger)
            calls = []

            def fake_run(cmd, **kw):
                calls.append(cmd)
                return subprocess.CompletedProcess(cmd, 0, stdout=f"backgrounded · 46c67165 · {GROOM}\n", stderr="")

            new_row = {"id": "46c67165", "sessionId": "46c67165-fd78-4a91-8f55-e644f59294ad", "cwd": GROOM_PATH,
                       "kind": "background", "status": "busy"}
            listings = [[], RuntimeError("listing failed"), [new_row]]
            args = mock.Mock(prompt=None, prompt_file=None, dry_run=False, session=None)
            out = io.StringIO()
            with (mock.patch.object(fleet, "fleet_dir", lambda base: fdir),
                  mock.patch.object(fleet, "worktree_for", lambda base, slug: ws.Worktree(path=GROOM_PATH, head="h", branch=f"feature/{GROOM}")),
                  mock.patch.object(fleet, "sessions", side_effect=listings),
                  mock.patch.object(fleet, "claude_exe", lambda: "claude"),
                  mock.patch.object(fleet, "claude_command", fake_run), mock.patch.object(fleet.time, "sleep", lambda s: None),
                  mock.patch("sys.stdout", out)):
                code = fleet.resume_one("C:/repos/Base", GROOM, args)
            self.assertEqual(code, fleet.RESUMED_AS_NEW_ID)
            self.assertFalse(fleet.pending_launch(fdir, GROOM).exists())
            self.assertEqual(calls[0][:4], ["claude", "--bg", "--resume", "abad362d-042f-4b3c-a278-424f98a96584"])
            self.assertIn("--model", calls[0])
            saved = json.loads((fdir / "ledger.json").read_text(encoding="utf-8"))
            self.assertEqual(saved["launches"][GROOM]["session_uuid"], "46c67165-fd78-4a91-8f55-e644f59294ad")
            self.assertEqual(saved["launches"][GROOM]["session_id"], "46c67165")
            self.assertNotIn(GROOM, saved["holds"], "resume clears the hold")
            self.assertIn("came back as a NEW id", out.getvalue())


class PauseTest(unittest.TestCase):
    """Item 10: at 94 % usage every worker was stopped by hand, with a hold note each."""

    def trees(self):
        return [ws.Worktree(path=f"C:/repos/OloEngine-{s}", head="h", branch=f"feature/{s}") for s in
                ("render-scale-probe-followups-1822-1823-1834", "foliage-cost-hybrid-tlas-gl-1870-1840",
                 "pso-pass-declarations-skip-draw-1669-1651")] + [ws.Worktree(path="C:/repos/OloEngineBaseBase", head="h", branch="master")]

    def test_targets_stop_background_and_skip_interactive(self):
        with mock.patch.object(fleet.ws, "list_worktrees", lambda base: self.trees()):
            stop, skipped = fleet.pause_targets("C:/repos/Base", AGENTS, None)
        self.assertEqual(sorted(s for s, _, _ in stop), ["foliage-cost-hybrid-tlas-gl-1870-1840",
                                                        "render-scale-probe-followups-1822-1823-1834"])
        self.assertTrue(any("pso-pass-declarations-skip-draw-1669-1651: interactive" in s for s in skipped), skipped)

    def test_pause_holds_with_the_full_id_then_stops(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            stopped = []

            def fake_run(cmd, **kw):
                if cmd[1] == "stop":
                    stopped.append(cmd[2])
                return subprocess.CompletedProcess(cmd, 0, stdout="abc123 last subject\n", stderr="")

            args = mock.Mock(all=False, slug="foliage-cost-hybrid-tlas-gl-1870-1840", reason="5-hour limit at 94 %",
                             kind="usage", handoff_file=None)
            with (mock.patch.object(fleet, "fleet_dir", lambda base: fdir), mock.patch.object(fleet, "sessions", lambda: AGENTS),
                  mock.patch.object(fleet.ws, "list_worktrees", lambda base: self.trees()),
                  mock.patch.object(fleet, "claude_exe", lambda: "claude"), mock.patch.object(fleet, "claude_command", fake_run),
                  mock.patch.object(fleet, "git_last_commit", lambda path: "abc123 last subject"),
                  mock.patch("sys.stdout", io.StringIO())):
                self.assertEqual(fleet.cmd_pause(args, "C:/repos/Base", "o/r"), 0)
            self.assertEqual(stopped, ["caec1407"])
            hold = json.loads((fdir / "ledger.json").read_text(encoding="utf-8"))["holds"]["foliage-cost-hybrid-tlas-gl-1870-1840"]
            self.assertEqual(hold["paused"]["session_uuid"], "caec1407-71c7-47ff-8309-44a3ad7edc51")
            self.assertEqual((hold["paused"]["kind"], hold["paused"]["last_commit"]), ("usage", "abc123 last subject"))

    def test_a_paused_worktree_is_a_standing_row(self):
        cur = {"taken_at": "2026-11-30T09:00:00+00:00", "prs": {}, "worktrees": {
            "x": {"kind": "feature", "status": "incomplete-dirty", "session": None}}}
        ledger = {"holds": {"x": {"after_prs": [], "note": "paused: usage", "paused": {"reason": "usage", "at": "09:00"}}}}
        rows = fleet.standing_items(cur, ledger, at(10))
        self.assertTrue(any(r.startswith("paused x: usage") and "fleet.py resume x" in r for r in rows), rows)


if __name__ == "__main__":
    unittest.main()
