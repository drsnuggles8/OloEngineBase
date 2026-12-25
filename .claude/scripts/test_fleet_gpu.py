"""Offline tests for the GPU ledger additions of #1890 (comment items 1, 2, 4-7) and the
ledger-compatibility contract: a running fleet keeps the old file, so the new code must read it.

    python -m unittest discover -s .claude/scripts -p "test_fleet*.py"
"""

from __future__ import annotations

import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fleet  # noqa: E402

LOCAL = timezone(timedelta(hours=1))
LEDGER_FIXTURE = Path(__file__).resolve().parent / "testdata" / "ledger_2026-11-30.json"


def at(hour: int, minute: int = 0, day: int = 29) -> datetime:
    return datetime(2026, 11, day, hour, minute, tzinfo=LOCAL)


class WindowOverrideTest(unittest.TestCase):
    """Item 1: the owner left at 22:00, so the night's timing runs were booked as correctness and
    the ledger mislabelled them; the build lock could not tell either."""

    def test_override_opens_timing_before_23_00_for_one_night(self):
        gpu = fleet.empty_gpu()
        self.assertEqual(fleet.gpu_claim(gpu, "foliage", "timing", 45, at(22))[0], fleet.GPU_REFUSED)
        message = fleet.open_window(gpu, at(8, day=30), "owner off the PC until 08:00", at(22))
        self.assertIn("until 2026-11-30 08:00", message)
        code, message = fleet.gpu_claim(gpu, "foliage", "timing", 45, at(22))
        self.assertEqual(code, fleet.GPU_GRANTED, message)
        self.assertEqual(gpu["holder"]["kind"], "timing", "booked as what it is, so the build lock sees a timing run")

    def test_override_bounds_and_expiry(self):
        gpu = fleet.empty_gpu()
        with self.assertRaises(ValueError):
            fleet.open_window(gpu, at(23, day=30), "too long", at(22))
        with self.assertRaises(ValueError):
            fleet.open_window(gpu, at(8, day=30), "  ", at(22))
        fleet.open_window(gpu, at(21, 30), "evening", at(20))
        self.assertTrue(fleet.timing_allowed(at(20, 30), 30, fleet.active_window(gpu, at(20, 30))))
        self.assertFalse(fleet.timing_allowed(at(21, 10), 30, fleet.active_window(gpu, at(21, 10))), "must end inside it")
        notes = fleet.expire(gpu, at(21, 30), lambda pid, start: True)
        self.assertEqual(notes, ["gpu-window-closed: the override until 2026-11-29T21:30:00+01:00 ended"])
        self.assertNotIn("window", gpu)
        self.assertTrue(fleet.is_empty(gpu))

    def test_a_window_alone_keeps_the_gpu_key(self):
        gpu = fleet.empty_gpu()
        fleet.open_window(gpu, at(8, day=30), "x", at(22))
        self.assertFalse(fleet.is_empty(gpu))

    def test_events(self):
        gpu = fleet.empty_gpu()
        fleet.open_window(gpu, at(8, day=30), "owner away", at(22))
        self.assertEqual(fleet.gpu_events(fleet.empty_gpu(), gpu), ["gpu-window-opened until 2026-11-30T08:00:00+01:00: owner away"])
        self.assertEqual(fleet.gpu_events(gpu, fleet.empty_gpu()), ["gpu-window-closed"])


class TimingFirstAtNightTest(unittest.TestCase):
    """Item 2: plain arrival order let a 150-min correctness claim queue ahead of three timing runs."""

    def test_timing_goes_before_queued_correctness_at_night(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 60, at(22))
        fleet.gpu_claim(gpu, "groom", "correctness", 150, at(22, 5))
        fleet.gpu_claim(gpu, "foliage", "timing", 45, at(23))  # refused before 23:00, so it claims at 23:00
        fleet.gpu_claim(gpu, "render", "timing", 30, at(23))
        order = [e["slug"] for e, _ in fleet.gpu_schedule(gpu, at(23))]
        self.assertEqual(order, ["foliage", "render", "groom"])
        fleet.gpu_release(gpu, "pso", at(23, 1))
        self.assertEqual(gpu["holder"]["slug"], "foliage", "the schedule's prediction is what promote does")

    def test_daytime_keeps_arrival_order(self):
        queue = [{"slug": "a", "kind": "correctness", "minutes": 10}, {"slug": "b", "kind": "correctness", "minutes": 10}]
        self.assertEqual(fleet.pick_next(queue, at(12)), 0)

    def test_a_timing_claim_pushed_past_08_00_is_a_standing_row(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "groom", "correctness", 480, at(23))  # holds until 07:00
        fleet.gpu_claim(gpu, "foliage", "timing", 120, at(23, 5))
        rows = fleet.gpu_standing(gpu, at(23, 10))
        self.assertTrue(any(r.startswith("gpu-timing-slips foliage: the queue ahead pushes its 120-min timing run past 08:00")
                            for r in rows), rows)

    def test_no_slip_row_when_it_fits(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "groom", "correctness", 60, at(23))
        fleet.gpu_claim(gpu, "foliage", "timing", 120, at(23, 5))
        self.assertEqual(fleet.gpu_standing(gpu, at(23, 10)), [])


class EstimateAndMaxTest(unittest.TestCase):
    """Item 5: render-scale claimed 90 min for a ~30-min sweep, and every estimate behind it was an hour off."""

    def test_queue_uses_the_estimate_overdue_uses_the_max(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "render", "correctness", 90, at(12), estimate=30)
        code, message = fleet.gpu_claim(gpu, "pso", "correctness", 20, at(12, 1))
        self.assertEqual(code, fleet.GPU_QUEUED)
        self.assertIn("estimated start ~2026-11-29 12:30", message)
        self.assertEqual(fleet.gpu_standing(gpu, at(13, 0)), [], "past the estimate, inside the max: not overdue")
        self.assertTrue(fleet.gpu_standing(gpu, at(13, 31))[0].startswith("gpu-overdue render"))
        self.assertIn("90 min max, ~30 expected", fleet.gpu_lines(gpu, at(12, 5))[0])

    def test_estimate_past_now_schedules_from_now(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "render", "correctness", 90, at(12), estimate=30)
        fleet.gpu_claim(gpu, "pso", "correctness", 20, at(12, 1))
        self.assertEqual(fleet.gpu_schedule(gpu, at(12, 45))[0][1], at(12, 45))

    def test_reclaim_keeps_the_estimate_relative_to_now(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "render", "correctness", 60, at(12), estimate=20)
        fleet.gpu_claim(gpu, "render", "correctness", 60, at(12, 40), estimate=10)
        self.assertEqual((gpu["holder"]["minutes"], gpu["holder"]["estimate"]), (100, 50))

    def test_estimate_above_max_is_refused(self):
        with self.assertRaises(ValueError):
            fleet.gpu_claim(fleet.empty_gpu(), "x", "correctness", 30, at(12), estimate=40)


class PidAutoReleaseTest(unittest.TestCase):
    def test_holder_whose_process_exited_is_released_and_the_next_promoted(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "render", "correctness", 90, at(12), pid=4242, pid_start="111")
        fleet.gpu_claim(gpu, "pso", "correctness", 20, at(12, 1))
        alive = lambda pid, start: False  # noqa: E731
        self.assertTrue(fleet.gpu_standing(gpu, at(12, 30), alive)[0].startswith("gpu-process-gone render"))
        self.assertEqual(fleet.expire(gpu, at(12, 30), alive), ["gpu-auto-released render: its process 4242 exited"])
        fleet.promote(gpu, at(12, 30))
        self.assertEqual(gpu["holder"]["slug"], "pso")

    def test_live_process_keeps_the_claim(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "render", "correctness", 90, at(12), pid=4242, pid_start="111")
        self.assertEqual(fleet.expire(gpu, at(12, 30), lambda pid, start: True), [])
        self.assertEqual(gpu["holder"]["slug"], "render")

    def test_process_identity_on_this_host(self):
        import os
        token = fleet.process_start(os.getpid())
        self.assertIsNotNone(token)
        self.assertTrue(fleet.process_alive(os.getpid(), token))
        self.assertFalse(fleet.process_alive(os.getpid(), "1" if token != "1" else "2") and bool(token),
                         "a different start token is a reused pid")
        self.assertIsNone(fleet.process_start(0))


class NotBeforeTest(unittest.TestCase):
    """Item 7: the night plan needed the orchestrator awake at 23:00, 23:15, 23:30 and 23:35."""

    def test_scheduled_claim_waits_for_its_time(self):
        gpu = fleet.empty_gpu()
        code, message = fleet.gpu_claim(gpu, "foliage", "correctness", 30, at(12), not_before_at=at(23))
        self.assertEqual(code, fleet.GPU_QUEUED)
        self.assertIn("until --not-before 23:00", message)
        self.assertIsNone(fleet.promote(gpu, at(22, 59)))
        self.assertEqual(fleet.gpu_schedule(gpu, at(12))[0][1], at(23))
        self.assertEqual(fleet.promote(gpu, at(23))["slug"], "foliage")

    def test_timing_claim_scheduled_into_the_night_is_accepted_in_the_daytime(self):
        gpu = fleet.empty_gpu()
        code, _ = fleet.gpu_claim(gpu, "foliage", "timing", 45, at(15), not_before_at=at(23, 30))
        self.assertEqual(code, fleet.GPU_QUEUED)
        code, message = fleet.gpu_claim(fleet.empty_gpu(), "f", "timing", 45, at(15), not_before_at=at(7, 30, day=30))
        self.assertEqual(code, fleet.GPU_REFUSED, message)
        self.assertIn("from --not-before 07:30", message)

    def test_next_clock_time(self):
        self.assertEqual(fleet.next_clock_time("23:00", at(12)), at(23))
        self.assertEqual(fleet.next_clock_time("08:00", at(22)), at(8, day=30))
        with self.assertRaises(ValueError):
            fleet.next_clock_time("25:00", at(12))


class PromotionAckTest(unittest.TestCase):
    """Item 4: a promoted worker may not poll, and the orchestrator relayed every promotion by hand."""

    def test_unacknowledged_promotion_becomes_a_row_after_10_min(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 30, at(12))
        self.assertNotIn("promoted_at", gpu["holder"], "granted at claim time: nothing to acknowledge")
        fleet.gpu_claim(gpu, "render", "correctness", 30, at(12, 1))
        fleet.gpu_release(gpu, "pso", at(12, 20))
        self.assertEqual(gpu["holder"]["promoted_at"], at(12, 20).isoformat())
        self.assertEqual(fleet.gpu_standing(gpu, at(12, 29)), [])
        rows = fleet.gpu_standing(gpu, at(12, 31))
        self.assertTrue(rows[0].startswith("gpu-unacked render: promoted 11 min ago"), rows)
        self.assertTrue(fleet.gpu_ack(gpu, "render", at(12, 32)))
        self.assertFalse(fleet.gpu_ack(gpu, "render", at(12, 33)), "once")
        self.assertEqual(fleet.gpu_standing(gpu, at(12, 40)), [])

    def test_any_gpu_command_from_the_holders_worktree_acknowledges(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            gpu = fleet.empty_gpu()
            fleet.gpu_claim(gpu, "pso", "correctness", 30, at(12))
            fleet.gpu_claim(gpu, "render", "correctness", 30, at(12))
            fleet.gpu_release(gpu, "pso", fleet.local_now())
            fleet.save(fdir / "ledger.json", {"holds": {}, "launches": {}, "gpu": gpu})
            args = mock.Mock(gpu_cmd="status", no_ack=False)
            out = io.StringIO()
            with (mock.patch.object(fleet, "fleet_dir", lambda base: fdir), mock.patch.object(fleet, "current_slug", lambda: "render"),
                  mock.patch("sys.stdout", out), mock.patch("sys.stderr", io.StringIO())):
                self.assertEqual(fleet.cmd_gpu(args, "C:/repos/Base", "o/r"), 0)
            self.assertIn("acknowledged: render holds the GPU", out.getvalue())
            self.assertIn("acked_at", json.loads((fdir / "ledger.json").read_text(encoding="utf-8"))["gpu"]["holder"])


class ShareableTest(unittest.TestCase):
    """Item 6, with the orchestrator's condition: never beside a timing claim, only when both opt in."""

    def test_two_shareable_correctness_claims_share(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 60, at(12), shareable=True)
        code, message = fleet.gpu_claim(gpu, "render", "correctness", 30, at(12, 5), shareable=True)
        self.assertEqual(code, fleet.GPU_GRANTED, message)
        self.assertIn("shares the GPU", message)
        self.assertEqual(gpu["co_holder"]["slug"], "render")
        self.assertEqual(fleet.gpu_claim(gpu, "third", "correctness", 30, at(12, 6), shareable=True)[0], fleet.GPU_QUEUED, "at most two")
        self.assertIn("sharing render", "\n".join(fleet.gpu_lines(gpu, at(12, 10))))

    def test_no_sharing_without_both_opting_in_or_beside_timing(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 60, at(12), shareable=True)
        self.assertEqual(fleet.gpu_claim(gpu, "flake-hunt", "correctness", 30, at(12))[0], fleet.GPU_QUEUED)
        night = fleet.empty_gpu()
        fleet.gpu_claim(night, "foliage", "timing", 60, at(23))
        self.assertEqual(fleet.gpu_claim(night, "pso", "correctness", 30, at(23), shareable=True)[0], fleet.GPU_QUEUED)
        with self.assertRaises(ValueError):
            fleet.gpu_claim(fleet.empty_gpu(), "f", "timing", 30, at(23), shareable=True)

    def test_release_of_the_holder_leaves_the_sharer_holding(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 60, at(12), shareable=True)
        fleet.gpu_claim(gpu, "render", "correctness", 30, at(12), shareable=True)
        code, message = fleet.gpu_release(gpu, "pso", at(12, 20))
        self.assertEqual(code, 0)
        self.assertEqual(gpu["holder"]["slug"], "render")
        self.assertNotIn("co_holder", gpu)
        self.assertIn("render still holds it", message)


class GpuCliTest(unittest.TestCase):
    def run_gpu(self, fdir: Path, **kw) -> tuple[int, str, str]:
        args = mock.Mock(**{"ready": None, **kw})
        out, err = io.StringIO(), io.StringIO()
        with (mock.patch.object(fleet, "fleet_dir", lambda base: fdir), mock.patch.object(fleet, "current_slug", lambda: None),
              mock.patch("sys.stdout", out), mock.patch("sys.stderr", err)):
            code = fleet.cmd_gpu(args, "C:/repos/Base", "o/r")
        return code, out.getvalue(), err.getvalue()

    def test_window_then_close(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            until = (fleet.local_now() + timedelta(hours=2)).strftime("%H:%M")
            code, out, _ = self.run_gpu(fdir, gpu_cmd="window", close=False, open_until=until, reason="owner away")
            self.assertEqual(code, 0)
            self.assertIn("timing window open now until", out)
            self.assertIn("window", json.loads((fdir / "ledger.json").read_text(encoding="utf-8"))["gpu"])
            code, out, _ = self.run_gpu(fdir, gpu_cmd="window", close=True, open_until=None, reason=None)
            self.assertIn("override closed", out)
            self.assertNotIn("gpu", json.loads((fdir / "ledger.json").read_text(encoding="utf-8")))

    def test_claim_with_a_dead_pid_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            code, _, err = self.run_gpu(Path(tmp), gpu_cmd="claim", slug="x", kind="correctness", minutes=30, estimate=None,
                                        not_before=None, pid=999_999_9, shareable=False)
            self.assertEqual(code, 1)
            self.assertIn("no such process runs", err)

    def test_status_writes_nothing_when_nothing_changed(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            code, out, _ = self.run_gpu(fdir, gpu_cmd="status")
            self.assertEqual(code, 0)
            self.assertIn("holder: none (free)", out)
            self.assertFalse((fdir / "ledger.json").exists())


class LedgerCompatibilityTest(unittest.TestCase):
    """The real ledger.json of 2026-11-30 (written by master's fleet.py) loads, shows and round-trips."""

    def test_old_ledger_loads_and_round_trips_unchanged(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            original = json.loads(LEDGER_FIXTURE.read_text(encoding="utf-8"))
            fleet.save(fdir / "ledger.json", original)
            ledger = fleet.load_ledger(fdir)
            gpu = ledger["gpu"]
            now = fleet.parse_time(gpu["holder"]["since"]) + timedelta(minutes=30)
            self.assertEqual(fleet.expire(gpu, now, lambda pid, start: True), [])
            self.assertIsNone(fleet.promote(gpu, now))
            self.assertTrue(fleet.gpu_lines(gpu, now)[0].startswith("holder groom-short-coat-ambient-depth-1815: correctness, 120 min"))
            self.assertEqual(fleet.gpu_standing(gpu, now), [])
            fleet.save_ledger(fdir, ledger)
            self.assertEqual(fleet.load_ledger(fdir), original)

    def test_short_session_ids_still_resolve(self):
        launches = json.loads(LEDGER_FIXTURE.read_text(encoding="utf-8"))["launches"]
        self.assertTrue(all(len(v["session_id"]) == 8 and "session_uuid" not in v for v in launches.values()),
                        "the fixture is the pre-#1890 shape: short ids only")


def slot(worktree: str | None, held: bool = True) -> dict:
    return {"name": "olo-build.lock", "held": held, "worktree": worktree, "command": "cmake --build build-cached"}


TREES = [("C:/repos/OloEngine-foliage", "foliage"), ("C:/repos/OloEngine-render", "render")]


class BuildsAheadTest(unittest.TestCase):
    """#1920 item 1: the lock gates a build only when it starts, so builds from before a timing
    promotion compiled on into the run (render-scale's, 17:15 and 18:06 on 2026-11-30)."""

    def ahead(self, claim: dict, slots: list[dict]) -> list[dict]:
        return fleet.builds_ahead(claim, slots, lambda p: fleet.slug_for_path(p, TREES))

    def test_another_worktrees_running_build_is_waited_for(self):
        claim = {"slug": "foliage", "kind": "timing", "minutes": 60, "since": at(23).isoformat()}
        running = slot("C:/repos/OloEngine-render/OloEditor")  # build-lock records its cwd, here a subdirectory
        self.assertEqual(self.ahead(claim, [running]), [{**running, "slug": "render"}], "named by its worktree, not its cwd")
        self.assertEqual(self.ahead(claim, [slot("C:/repos/OloEngine-render", held=False)]), [], "a free slot is no build")

    def test_the_owners_own_build_and_a_correctness_claim_wait_for_nothing(self):
        claim = {"slug": "foliage", "kind": "timing", "minutes": 60, "since": at(23).isoformat()}
        self.assertEqual(self.ahead(claim, [slot("c:\\repos\\OloEngine-foliage\\OloEditor")]), [])
        side = {**claim, "slug": "foliage-check", "for": "foliage"}
        self.assertEqual(self.ahead(side, [slot("C:/repos/OloEngine-foliage")]), [], "a side claim's worktree is the owner")
        self.assertEqual(self.ahead({**claim, "kind": "correctness"}, [slot("C:/repos/OloEngine-render")]), [])

    def test_a_subdirectory_matches_whatever_the_hosts_separator(self):
        # norm() folds a drive path the Windows way on Linux CI too; os.sep there is '/'.
        for sep in ("\\", "/"):
            with mock.patch.object(fleet.os, "sep", sep):
                self.assertEqual(fleet.slug_for_path(r"c:\repos\OloEngine-foliage\OloEditor", TREES), "foliage")
                self.assertEqual(fleet.slug_for_path("C:/repos/OloEngine-foliage/OloEditor", TREES), "foliage")
                self.assertIsNone(fleet.slug_for_path("C:/repos/OloEngine-foliage-old", TREES), "a prefix is not a parent")

    def test_an_unreadable_holder_counts_as_someone_elses(self):
        claim = {"slug": "foliage", "kind": "timing", "minutes": 60, "since": at(23).isoformat()}
        self.assertEqual(len(self.ahead(claim, [slot(None), slot("C:/repos/elsewhere")])), 2)

    def test_status_names_the_wait_on_the_holders_line(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "foliage", "timing", 60, at(23))
        waits = {"foliage": [{**slot("C:/repos/OloEngine-render/OloEditor"), "slug": "render"}]}
        line = fleet.gpu_lines(gpu, at(23, 5), waits)[0]
        self.assertIn("WAITING for 1 build still running (render)", line)
        self.assertNotIn("WAITING", fleet.gpu_lines(gpu, at(23, 5), {"foliage": []})[0])

    def test_status_payload_reads_the_snapshots_build_lock(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "foliage", "timing", 60, at(23))
        cur = {"worktrees": {slug: {"path": path} for path, slug in TREES},
               "build_lock": {"slots": [slot("C:/repos/OloEngine-render")], "queue": []}}
        self.assertEqual(len(fleet.holder_waits(gpu, cur)["foliage"]), 1)
        self.assertIsNone(fleet.holder_waits(gpu, {**cur, "build_lock": None}), "unread is not 'no builds'")


class ChainedRunsTest(unittest.TestCase):
    """#1920 item 2: #1904's worker released after run 2 (~23:10) and re-claimed at 23:15; in the
    gap the ledger said `holder: none (free)` and another worktree built."""

    def test_negative_control_a_plain_release_leaves_the_gap(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "groom", "timing", 40, at(23))
        fleet.gpu_release(gpu, "groom", at(23, 10))
        self.assertEqual(fleet.gpu_claim(gpu, "pso", "correctness", 30, at(23, 12))[0], fleet.GPU_GRANTED)

    def test_hold_for_keeps_the_box_for_the_next_run(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "groom", "timing", 40, at(23), estimate=30, pid=123, pid_start="1")
        code, message = fleet.gpu_release(gpu, "groom", at(23, 10), hold_for=10)
        self.assertEqual(code, 0, message)
        self.assertIn("box stays its own until ~23:20", message)
        self.assertEqual(gpu["holder"]["kind"], "timing", "the build lock keeps holding builds off")
        self.assertNotIn("pid", gpu["holder"], "the run's process is no longer the claim's end")
        self.assertEqual(fleet.gpu_claim(gpu, "pso", "correctness", 30, at(23, 12))[0], fleet.GPU_QUEUED)
        self.assertIn("reserved between runs since 23:10", fleet.gpu_lines(gpu, at(23, 12))[0])
        self.assertEqual(fleet.gpu_standing(gpu, at(23, 12)), [])
        code, message = fleet.gpu_claim(gpu, "groom", "timing", 40, at(23, 15))
        self.assertEqual(code, fleet.GPU_GRANTED, message)
        self.assertNotIn("reserved_at", gpu["holder"])
        self.assertEqual(fleet.claim_end(gpu["holder"]), at(23, 55))
        self.assertEqual([e["slug"] for e in gpu["queue"]], ["pso"])

    def test_an_unused_reservation_ends_by_itself(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "groom", "timing", 40, at(23))
        fleet.gpu_claim(gpu, "pso", "correctness", 30, at(23, 5))
        fleet.gpu_release(gpu, "groom", at(23, 10), hold_for=5)
        self.assertEqual(fleet.expire(gpu, at(23, 14), lambda pid, start: True), [])
        notes = fleet.expire(gpu, at(23, 15), lambda pid, start: True)
        self.assertEqual(notes, ["gpu-reservation-ended groom: its --hold-for ran out at 23:15 with no new claim"])
        fleet.promote(gpu, at(23, 15))
        self.assertEqual(gpu["holder"]["slug"], "pso")

    def test_extend_keeps_the_box_and_stays_inside_the_night(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "groom", "timing", 30, at(23), estimate=20)
        code, message = fleet.gpu_extend(gpu, "groom", 45, at(23, 25))
        self.assertEqual(code, fleet.GPU_GRANTED, message)
        self.assertEqual(fleet.claim_end(gpu["holder"]), at(0, 10, day=30))
        self.assertEqual(fleet.gpu_claim(gpu, "pso", "correctness", 30, at(23, 40))[0], fleet.GPU_QUEUED)
        late = fleet.empty_gpu()
        fleet.gpu_claim(late, "groom", "timing", 30, at(7, day=30))
        code, message = fleet.gpu_extend(late, "groom", 90, at(7, 20, day=30))
        self.assertEqual(code, fleet.GPU_REFUSED)
        self.assertIn("would run past 08:00", message)
        self.assertEqual(fleet.gpu_extend(late, "other", 10, at(7, 20, day=30))[0], fleet.GPU_NO_CLAIM)

    def test_hold_for_bounds_and_refusals(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "groom", "timing", 30, at(7, 30, day=30))
        with self.assertRaises(ValueError):
            fleet.gpu_release(gpu, "groom", at(7, 40, day=30), hold_for=fleet.HOLD_FOR_MAX_MINUTES + 1)
        code, message = fleet.gpu_release(gpu, "groom", at(7, 55, day=30), hold_for=10)
        self.assertEqual(code, fleet.GPU_REFUSED)
        self.assertIn("nothing was released", message)
        self.assertEqual(gpu["holder"]["slug"], "groom")
        fleet.gpu_claim(gpu, "pso", "correctness", 30, at(7, 55, day=30))
        self.assertEqual(fleet.gpu_release(gpu, "pso", at(7, 56, day=30), hold_for=5)[0], fleet.GPU_NO_CLAIM, "only a holder reserves")

    def test_a_reservation_is_not_renewed(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "groom", "timing", 40, at(23))
        fleet.gpu_release(gpu, "groom", at(23, 10), hold_for=30)
        code, message = fleet.gpu_release(gpu, "groom", at(23, 35), hold_for=30)
        self.assertEqual(code, fleet.GPU_REFUSED, "30 min bridges one gap; repeating it would park the box")
        self.assertIn("already reserved until ~23:40", message)
        self.assertEqual(fleet.claim_end(gpu["holder"]), at(23, 40))

    def test_a_reservation_admits_no_sharer(self):
        # CodeRabbit on #1923: a reserved shareable holder must not take a co-holder.
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 30, at(12), shareable=True)
        fleet.gpu_release(gpu, "pso", at(12, 20), hold_for=10)
        self.assertEqual(fleet.gpu_claim(gpu, "render", "correctness", 20, at(12, 21), shareable=True)[0], fleet.GPU_QUEUED)
        self.assertNotIn("co_holder", gpu)
        fleet.gpu_claim(gpu, "pso", "correctness", 30, at(12, 25), shareable=True)  # the next run: sharing as before
        fleet.promote(gpu, at(12, 25))
        self.assertEqual(gpu["co_holder"]["slug"], "render")

    def test_extension_and_reservation_end_at_least_n_minutes_from_now(self):
        # CodeRabbit on #1923: rounding the elapsed time down cut up to 59 s off.
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "groom", "timing", 40, at(23))
        late = at(23) + timedelta(seconds=59)
        fleet.gpu_release(gpu, "groom", late, hold_for=1)
        self.assertGreaterEqual(fleet.claim_end(gpu["holder"]), late + timedelta(minutes=1))
        fleet.gpu_extend(gpu, "groom", 5, late)
        self.assertGreaterEqual(fleet.claim_end(gpu["holder"]), late + timedelta(minutes=5))
        edge = fleet.empty_gpu()
        fleet.gpu_claim(edge, "groom", "timing", 30, at(7, 20, day=30))
        code, _ = fleet.gpu_extend(edge, "groom", 40, at(7, 20, day=30) + timedelta(seconds=30))
        self.assertEqual(code, fleet.GPU_REFUSED, "the stored end (08:01) is what must fit, not now + 40")

    def test_reservation_event(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "groom", "timing", 40, at(23))
        prev = json.loads(json.dumps(gpu))
        fleet.gpu_release(gpu, "groom", at(23, 10), hold_for=10)
        self.assertEqual(fleet.gpu_events(prev, gpu), ["gpu-reserved groom: between runs until 23:20"])


class WorktreeAckTest(unittest.TestCase):
    def test_a_worktree_acknowledges_every_promotion_of_its_claims(self):
        # Codex on #2050's fix: `x-check --for x` and `x`, sharing, both promoted: acknowledging x only
        # marked the first and printed that x was acknowledged.
        gpu = {"holder": {"slug": "x-check", "for": "x", "kind": "correctness", "minutes": 30, "shareable": True,
                          "since": at(12).isoformat(), "promoted_at": at(12).isoformat()},
               "co_holder": {"slug": "x", "kind": "correctness", "minutes": 30, "shareable": True,
                             "since": at(12, 3).isoformat(), "promoted_at": at(12, 3).isoformat()}, "queue": []}
        self.assertTrue(fleet.gpu_ack(gpu, "x", at(12, 4)))
        self.assertTrue(gpu["holder"].get("acked_at") and gpu["co_holder"].get("acked_at"))
        self.assertFalse(fleet.gpu_ack(gpu, "x", at(12, 5)), "once")

    def test_a_side_claims_ack_is_its_own(self):
        # Codex on #2050's fix: `gpu ack render-check` also acknowledged `render-check-test --for
        # render-check`, a claim whose own worker had not seen its promotion.
        gpu = {"holder": {"slug": "render-check", "for": "render", "kind": "correctness", "minutes": 30,
                          "shareable": True, "since": at(12).isoformat(), "promoted_at": at(12).isoformat()},
               "co_holder": {"slug": "render-check-test", "for": "render-check", "kind": "correctness", "minutes": 30,
                             "shareable": True, "since": at(12, 3).isoformat(), "promoted_at": at(12, 3).isoformat()},
               "queue": []}
        self.assertTrue(fleet.gpu_ack(gpu, "render-check", at(12, 4)))
        self.assertTrue(gpu["holder"].get("acked_at"))
        self.assertNotIn("acked_at", gpu["co_holder"])


class GrantScopedCommandsTest(unittest.TestCase):
    """CodeRabbit on #2050: a GPU round's `gpu extend`, `gpu release` and requeue act only on the grant
    the round checked. The same slug released and granted again between two of its commands holds
    under another grant, which has a round of its own."""

    def replaced(self) -> tuple[dict, str, str]:
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "x", "correctness", 30, at(12))
        old = fleet.grant_of(gpu["holder"])
        fleet.gpu_release(gpu, "x", at(12, 5))
        fleet.gpu_claim(gpu, "x", "timing", 60, at(23))  # granted again: another grant
        new = fleet.grant_of(gpu["holder"])
        self.assertNotEqual(old, new)
        return gpu, old, new

    def test_same_second_reacquisition_has_its_own_grant(self):
        gpu, now = fleet.empty_gpu(), at(12)
        fleet.gpu_claim(gpu, "x", "correctness", 30, now)
        first = dict(gpu["holder"])
        old = fleet.grant_of(first)
        fleet.gpu_release(gpu, "x", now)
        fleet.gpu_claim(gpu, "x", "correctness", 30, now)
        new = fleet.grant_of(gpu["holder"])
        self.assertEqual(first["since"], gpu["holder"]["since"])
        self.assertNotEqual(old, new)
        previous = {"holder": first, "queue": []}
        self.assertNotEqual(fleet.holder_slugs(previous), fleet.holder_slugs(gpu))
        self.assertEqual(fleet.gpu_events(previous, gpu),
                         ["gpu-released x (correctness)", "gpu-claimed x: correctness, 30 min"])
        self.assertNotEqual(fleet.build_check_key(first), fleet.build_check_key(gpu["holder"]))
        self.assertIn(f"grant {new}", fleet.gpu_lines(gpu, now)[0])
        self.assertEqual(fleet.gpu_extend(gpu, "x", 45, now, grant=old)[0], fleet.GPU_NO_CLAIM)
        self.assertEqual(fleet.gpu_release(gpu, "x", now, grant=old)[0], fleet.GPU_NO_CLAIM)
        self.assertIn(f"under grant {new}", fleet.gpu_claim(gpu, "x", "correctness", 30, now, after_grant=old)[1])
        fleet.gpu_claim(gpu, "x", "correctness", 40, now)
        self.assertEqual(fleet.gpu_extend(gpu, "x", 50, now, grant=new)[0], fleet.GPU_GRANTED)
        view = fleet.gpu_claim_view("base", gpu, "x", {f"gpu:{old}"}, now)
        self.assertEqual(view["gpu_grant"], new)
        self.assertEqual(fleet.st.gpu_event(view["gpu_grant"], True)[0][0], f"gpu:{new}")

    def test_round_ack_and_status_cannot_acknowledge_a_replacement_or_sibling(self):
        with tempfile.TemporaryDirectory() as tmp:
            gpu, now = fleet.empty_gpu(), at(12)
            fleet.gpu_claim(gpu, "y", "correctness", 30, now)
            fleet.gpu_claim(gpu, "x", "correctness", 30, now, shareable=True)
            fleet.gpu_claim(gpu, "x-side", "correctness", 30, now, shareable=True, for_slug="x")
            fleet.gpu_release(gpu, "y", now)
            fdir = Path(tmp)
            (fdir / "ledger.json").write_text(json.dumps({"gpu": gpu}), encoding="utf-8")
            grant = fleet.grant_of(gpu["holder"])
            side = fleet.grant_of(gpu["co_holder"])
            self.assertNotEqual(grant, side)
            for args, expected in ((mock.Mock(gpu_cmd="ack", slug="x", grant="old"), 1),
                                   (mock.Mock(gpu_cmd="ack", slug="x", grant=side), 1),
                                   (mock.Mock(gpu_cmd="status", no_ack=True), 0)):
                code, _, _, saved = fleet.gpu_transaction(fdir, args, now, {}, "x")
                self.assertEqual(code, expected)
                self.assertFalse(any(h.get("acked_at") for h in fleet.holders(saved)))
            for _ in range(2):  # matching ack is idempotent
                args = mock.Mock(gpu_cmd="ack", slug="x-side", grant=side)
                code, _, _, saved = fleet.gpu_transaction(fdir, args, now, {}, "x")
                self.assertEqual(code, 0)
                self.assertIn("acked_at", saved["co_holder"])
                self.assertNotIn("acked_at", saved["holder"])
            _, _, _, saved = fleet.gpu_transaction(fdir, mock.Mock(gpu_cmd="status", no_ack=False), now, {}, "x")
            self.assertIn("acked_at", saved["holder"])
            # Start again with both promotions unseen. An extension acknowledges only its own grant.
            fleet.save_ledger(fdir, {"gpu": gpu})
            args = mock.Mock(gpu_cmd="extend", slug="x-side", grant=side, minutes=45)
            code, _, _, saved = fleet.gpu_transaction(fdir, args, now, {}, "x")
            self.assertEqual(code, fleet.GPU_GRANTED)
            self.assertIn("acked_at", saved["co_holder"])
            self.assertNotIn("acked_at", saved["holder"])

    def test_scoped_ack_leaves_a_reserved_promotion_unseen(self):
        gpu, now = fleet.empty_gpu(), at(12)
        fleet.gpu_claim(gpu, "y", "correctness", 30, now)
        fleet.gpu_claim(gpu, "x", "correctness", 30, now)
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            fleet.save_ledger(fdir, {"gpu": gpu})
            release = mock.Mock(gpu_cmd="release", slug="y", grant=fleet.grant_of(gpu["holder"]), hold_for=None)
            code, _, notes, saved = fleet.gpu_transaction(fdir, release, now, {}, "y")
            self.assertEqual(code, 0)
            self.assertIn("promoted: x now holds the GPU", notes)
            grant = fleet.grant_of(saved["holder"])
            self.assertEqual(fleet.gpu_release(saved, "x", now, hold_for=5)[0], 0)
            fleet.save_ledger(fdir, {"gpu": saved})
            ack = mock.Mock(gpu_cmd="ack", slug="x", grant=grant)
            code, message, _, saved = fleet.gpu_transaction(fdir, ack, now, {}, "x")
            self.assertEqual(code, fleet.GPU_NO_CLAIM)
            self.assertIn("reserved between runs", message)
            self.assertNotIn("acked_at", saved["holder"])

    def test_reassignment_invalidates_the_previous_workers_grant(self):
        gpu, _, grant = self.replaced()
        now = at(23, 5)
        for owner in ("other", "x"):
            fleet.gpu_claim(gpu, "x", "correctness", 10, now, for_slug=owner)
            new = fleet.grant_of(gpu["holder"])
            self.assertNotEqual(new, grant)
            self.assertNotIn("acked_at", gpu["holder"])
            self.assertEqual(fleet.gpu_ack_grant(gpu, "x", grant, now)[0], fleet.GPU_NO_CLAIM)
            self.assertEqual(fleet.gpu_extend(gpu, "x", 30, now, grant=grant)[0], fleet.GPU_NO_CLAIM)
            self.assertEqual(fleet.gpu_release(gpu, "x", now, grant=grant)[0], fleet.GPU_NO_CLAIM)
            self.assertEqual(fleet.gpu_ack_grant(gpu, "x", new, now)[0], 0)
            fleet.gpu_claim(gpu, "x", "correctness", 15, now, for_slug=owner)
            self.assertEqual(fleet.grant_of(gpu["holder"]), new)
            self.assertIn("acked_at", gpu["holder"])
            grant = new

    def test_extend_and_release_leave_a_replacement_grant_untouched(self):
        gpu, old, new = self.replaced()
        before = json.dumps(gpu, sort_keys=True)
        code, message = fleet.gpu_extend(gpu, "x", 30, at(23, 5), grant=old)
        self.assertEqual(code, fleet.GPU_NO_CLAIM)
        self.assertIn(f"under grant {new}, not {old}", message)
        code, message = fleet.gpu_release(gpu, "x", at(23, 5), grant=old)
        self.assertEqual(code, fleet.GPU_NO_CLAIM)
        self.assertIn("nothing was released", message)
        self.assertEqual(json.dumps(gpu, sort_keys=True), before)
        # A queued claim of the slug is not the round's grant either.
        fleet.gpu_release(gpu, "x", at(23, 6))
        fleet.gpu_claim(gpu, "y", "timing", 60, at(23, 6))
        fleet.gpu_claim(gpu, "x", "timing", 60, at(23, 7))
        self.assertEqual(fleet.gpu_release(gpu, "x", at(23, 8), grant=new)[0], fleet.GPU_NO_CLAIM)
        self.assertEqual([e["slug"] for e in gpu["queue"]], ["x"])

    def test_extend_and_release_of_the_rounds_own_grant_work_as_before(self):
        gpu, _, new = self.replaced()
        self.assertEqual(fleet.gpu_extend(gpu, "x", 30, at(23, 5), grant=new)[0], fleet.GPU_GRANTED)
        self.assertEqual(fleet.gpu_release(gpu, "x", at(23, 10), grant=new)[0], 0)
        self.assertIsNone(gpu["holder"])

    def test_a_requeue_never_renews_a_holder(self):
        gpu, old, new = self.replaced()
        before = json.dumps(gpu, sort_keys=True)
        code, message = fleet.gpu_claim(gpu, "x", "correctness", 30, at(23, 5), after_grant=old)
        self.assertEqual(code, fleet.GPU_NO_CLAIM)
        self.assertIn(f"a requeue never renews a holder: x holds the GPU under grant {new}, not {old}", message)
        # Still held under the round's own grant: released first, not renewed under a handled grant.
        code, message = fleet.gpu_claim(gpu, "x", "correctness", 30, at(23, 5), after_grant=new)
        self.assertEqual(code, fleet.GPU_NO_CLAIM)
        self.assertIn(f"`fleet.py gpu release x --grant {new}` first", message)
        self.assertEqual(json.dumps(gpu, sort_keys=True), before, "kind, time and reservation untouched")
        # Negative control: without --after-grant the same claim renews the holder (what the round must not do).
        self.assertEqual(fleet.gpu_claim(json.loads(before), "x", "correctness", 30, at(23, 5))[0], fleet.GPU_GRANTED)

    def test_a_requeue_of_a_released_claim_queues_as_before(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "x", "correctness", 30, at(12))
        grant = fleet.grant_of(gpu["holder"])
        fleet.gpu_release(gpu, "x", at(12, 5), grant=grant)  # the round releases its own grant at once
        fleet.gpu_claim(gpu, "y", "correctness", 30, at(12, 6))  # the box goes on to y
        code, _ = fleet.gpu_claim(gpu, "x", "correctness", 45, at(12, 30), after_grant=grant)
        self.assertEqual(code, fleet.GPU_QUEUED)
        self.assertEqual([(e["slug"], e["minutes"]) for e in gpu["queue"]], [("x", 45)])
        # With the box free, the requeue is granted at once: a new grant, its own round.
        free = fleet.empty_gpu()
        fleet.gpu_claim(free, "x", "correctness", 30, at(12))
        grant = fleet.grant_of(free["holder"])
        fleet.gpu_release(free, "x", at(12, 5), grant=grant)
        self.assertEqual(fleet.gpu_claim(free, "x", "correctness", 30, at(12, 30), after_grant=grant)[0], fleet.GPU_GRANTED)
        self.assertNotEqual(fleet.grant_of(free["holder"]), grant)

    def test_pid_exit_allows_each_holder_to_requeue_once(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "x", "correctness", 30, at(12), pid=41, shareable=True)
        fleet.gpu_claim(gpu, "y", "correctness", 30, at(12), pid=42, shareable=True)
        grants = {gpu[key]["slug"]: fleet.grant_of(gpu[key]) for key in ("holder", "co_holder")}
        fleet.expire(gpu, at(12, 1), lambda pid, start: False)
        now = at(12, 2)
        for slug, grant in grants.items():
            with self.subTest(slug=slug):
                code, message = fleet.gpu_claim(gpu, slug, "correctness", 30, now, after_grant=grant)
                self.assertEqual(code, fleet.GPU_GRANTED, message)
                self.assertEqual(fleet.gpu_release(gpu, slug, now)[0], 0)
                code, _ = fleet.gpu_claim(gpu, slug, "correctness", 30, now, after_grant=grant)
                self.assertEqual(code, fleet.GPU_NO_CLAIM)

    def test_a_scoped_release_can_only_requeue_until_the_next_claim_of_that_slug(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "x", "timing", 30, at(23))
        old = fleet.grant_of(gpu["holder"])
        fleet.gpu_release(gpu, "x", at(23, 1), grant=old)
        with tempfile.TemporaryDirectory() as tmp:
            fleet.save_ledger(Path(tmp), {"gpu": gpu})
            gpu = fleet.load_ledger(Path(tmp)).get("gpu", fleet.empty_gpu())
        successor = json.loads(json.dumps(gpu))
        fleet.gpu_claim(successor, "x", "correctness", 10, at(23, 2))
        fleet.gpu_release(successor, "x", at(23, 3))
        self.assertEqual(fleet.gpu_claim(successor, "x", "timing", 30, at(23, 4), after_grant=old)[0], fleet.GPU_NO_CLAIM)
        self.assertEqual(fleet.gpu_claim(gpu, "x", "timing", 30, at(23, 2), after_grant=old)[0], fleet.GPU_GRANTED)
        new = fleet.grant_of(gpu["holder"])
        fleet.gpu_release(gpu, "x", at(23, 3), grant=new)
        before = json.dumps(gpu, sort_keys=True)
        self.assertEqual(fleet.gpu_claim(gpu, "x", "timing", 30, at(23, 4), after_grant=old)[0], fleet.GPU_NO_CLAIM)
        self.assertEqual(json.dumps(gpu, sort_keys=True), before)
        fleet.gpu_claim(gpu, "x", "timing", 30, at(23, 5), not_before_at=at(23, 20))
        fleet.gpu_release(gpu, "x", at(23, 6))
        self.assertEqual(fleet.gpu_claim(gpu, "x", "timing", 30, at(23, 7), after_grant=new)[0], fleet.GPU_NO_CLAIM)

    def test_a_requeue_leaves_a_claim_someone_else_queued(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "x", "correctness", 30, at(12))
        grant = fleet.grant_of(gpu["holder"])
        fleet.gpu_release(gpu, "x", at(12, 5), grant=grant)
        fleet.gpu_claim(gpu, "y", "correctness", 30, at(12, 6))
        fleet.gpu_claim(gpu, "x", "timing", 60, at(12, 7), not_before_at=at(23))  # queued by another session
        before = json.dumps(gpu, sort_keys=True)
        code, message = fleet.gpu_claim(gpu, "x", "correctness", 30, at(12, 30), after_grant=grant)
        self.assertEqual(code, fleet.GPU_QUEUED)
        self.assertIn("already queued", message)
        self.assertEqual(json.dumps(gpu, sort_keys=True), before, "its kind and --not-before stay")

    def test_resuming_a_reservation_invalidates_the_previous_round(self):
        for resume in ("claim", "extend"):
            gpu = fleet.empty_gpu()
            fleet.gpu_claim(gpu, "x", "timing", 40, at(23))
            old = fleet.grant_of(gpu["holder"])
            fleet.gpu_release(gpu, "x", at(23, 10), hold_for=10)
            if resume == "claim":
                fleet.gpu_claim(gpu, "x", "timing", 40, at(23, 11))
            else:
                fleet.gpu_extend(gpu, "x", 40, at(23, 11))
            current = fleet.grant_of(gpu["holder"])
            self.assertNotEqual(current, old, resume)
            before = json.dumps(gpu, sort_keys=True)
            self.assertEqual(fleet.gpu_extend(gpu, "x", 5, at(23, 12), grant=old)[0], fleet.GPU_NO_CLAIM)
            self.assertEqual(fleet.gpu_release(gpu, "x", at(23, 12), grant=old)[0], fleet.GPU_NO_CLAIM)
            self.assertEqual(json.dumps(gpu, sort_keys=True), before)
            fleet.gpu_extend(gpu, "x", 20, at(23, 13), grant=current)
            self.assertEqual(fleet.grant_of(gpu["holder"]), current)

    def test_grant_scoped_commands_leave_a_reservation_alone(self):
        # Codex on #2050's fix: `release --hold-for` keeps the grant, but the box is a chain's next run.
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "x", "timing", 40, at(23))
        grant = fleet.grant_of(gpu["holder"])
        fleet.gpu_release(gpu, "x", at(23, 10), hold_for=10)
        before = json.dumps(gpu, sort_keys=True)
        for code, message in (fleet.gpu_extend(gpu, "x", 20, at(23, 11), grant=grant),
                              fleet.gpu_release(gpu, "x", at(23, 11), grant=grant),
                              fleet.gpu_claim(gpu, "x", "timing", 40, at(23, 11), after_grant=grant)):
            self.assertEqual(code, fleet.GPU_NO_CLAIM, message)
            self.assertIn("reserved between runs", message)
        self.assertEqual(json.dumps(gpu, sort_keys=True), before)
        # Negative control: unscoped, the chain's own extend ends the reservation as before.
        self.assertEqual(fleet.gpu_extend(gpu, "x", 20, at(23, 11))[0], fleet.GPU_GRANTED)
        self.assertNotIn("reserved_at", gpu["holder"])

    def test_a_refused_grant_scoped_command_does_not_acknowledge_a_replacement(self):
        # Codex on #2050's fix: a stale `release x --grant OLD` from x's worktree acknowledged the
        # replacement grant its worker had not seen.
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            gpu = fleet.empty_gpu()
            fleet.gpu_claim(gpu, "y", "correctness", 30, at(12))
            fleet.gpu_claim(gpu, "x", "correctness", 30, at(12, 1))
            fleet.gpu_release(gpu, "y", at(12, 2))  # promotes x: a replacement grant, not yet acknowledged
            self.assertTrue(gpu["holder"].get("promoted_at"))
            (fdir / "ledger.json").write_text(json.dumps({"gpu": gpu}), encoding="utf-8")
            old = "2026-11-29T11:00:00+01:00"
            with mock.patch.object(fleet, "process_alive", lambda pid, start: True):
                for args in (mock.Mock(gpu_cmd="release", slug="x", hold_for=None, grant=old),
                             mock.Mock(gpu_cmd="extend", slug="x", minutes=10, grant=old)):
                    code, _, notes, saved = fleet.gpu_transaction(fdir, args, at(12, 3), {}, "x")
                    self.assertEqual(code, fleet.GPU_NO_CLAIM)
                    self.assertNotIn("acked_at", saved["holder"])
                    self.assertEqual(notes, [])
                # An empty --grant is still a scoped command (refused, so no acknowledgement).
                code, _, _, saved = fleet.gpu_transaction(fdir, mock.Mock(gpu_cmd="release", slug="x", hold_for=None,
                                                                          grant=""), at(12, 3), {}, "x")
                self.assertEqual(code, fleet.GPU_NO_CLAIM)
                self.assertNotIn("acked_at", saved["holder"])
                # A scoped command that succeeds is the holder's own worker at work: it acknowledges.
                grant = fleet.grant_of(saved["holder"])
                args = mock.Mock(gpu_cmd="extend", slug="x", minutes=10, grant=grant)
                code, _, notes, saved = fleet.gpu_transaction(fdir, args, at(12, 3), {}, "x")
                self.assertEqual(code, fleet.GPU_GRANTED)
                self.assertIn("acknowledged: x holds the GPU", notes)
                (fdir / "ledger.json").write_text(json.dumps({"gpu": gpu}), encoding="utf-8")
                # A scoped command refused with exit 4 (a timing extension past 08:00) does not acknowledge either.
                late = {"holder": {"slug": "x", "kind": "timing", "minutes": 10, "since": at(7, 42, day=30).isoformat(),
                                   "promoted_at": at(7, 42, day=30).isoformat()}, "queue": []}
                (fdir / "ledger.json").write_text(json.dumps({"gpu": late}), encoding="utf-8")
                args = mock.Mock(gpu_cmd="extend", slug="x", minutes=20, grant=at(7, 42, day=30).isoformat())
                code, _, notes, saved = fleet.gpu_transaction(fdir, args, at(7, 44, day=30), {}, "x")
                self.assertEqual(code, fleet.GPU_REFUSED)
                self.assertNotIn("acked_at", saved["holder"])
                (fdir / "ledger.json").write_text(json.dumps({"gpu": gpu}), encoding="utf-8")
                # Negative control: an unscoped command from the worktree acknowledges, as before.
                _, _, notes, saved = fleet.gpu_transaction(fdir, mock.Mock(gpu_cmd="status", no_ack=False), at(12, 3), {}, "x")
                self.assertIn("acknowledged: x holds the GPU", notes)

    def test_the_cli_passes_the_grant(self):
        gpu, old, _ = self.replaced()
        args = mock.Mock(gpu_cmd="release", slug="x", hold_for=None, grant=old)
        self.assertEqual(fleet.gpu_command(gpu, args, at(23, 5), {})[0], fleet.GPU_NO_CLAIM)
        args = mock.Mock(gpu_cmd="extend", slug="x", minutes=10, grant=old)
        self.assertEqual(fleet.gpu_command(gpu, args, at(23, 5), {})[0], fleet.GPU_NO_CLAIM)
        args = mock.Mock(gpu_cmd="claim", slug="x", kind="correctness", minutes=30, after_grant=old)
        self.assertEqual(fleet.gpu_command(gpu, args, at(23, 5), {})[0], fleet.GPU_NO_CLAIM)


class SideClaimTest(unittest.TestCase):
    """#1920 item 5: #1904's `<slug>-check` claim had no worktree, so it read as sessionless."""

    def test_for_maps_a_side_claim_to_its_worktree(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso", "correctness", 30, at(12))
        fleet.gpu_claim(gpu, "groom-check", "correctness", 20, at(12), for_slug="groom")
        fleet.gpu_release(gpu, "pso", at(12, 10))
        self.assertEqual(fleet.owner(gpu["holder"]), "groom")
        self.assertIn("for groom", fleet.gpu_lines(gpu, at(12, 11))[0])
        self.assertTrue(fleet.gpu_ack(gpu, "groom", at(12, 11)), "a gpu command from groom's worktree acknowledges it")
        rows = fleet.gpu_standing(gpu, at(12, 40))
        self.assertIn("ask worktree groom's session", rows[0])
        evidence = fleet.message_evidence({"sent_at": at(12, 5).isoformat(), "slug": "groom"}, {}, gpu, at(12, 12))
        self.assertIn("GPU ledger action", evidence)

    def test_a_renewal_without_for_keeps_the_owner(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso-check", "timing", 30, at(23), for_slug="pso")
        fleet.gpu_claim(gpu, "pso-check", "timing", 30, at(23, 20))  # renewed from the base repo: no inference there
        self.assertEqual(gpu["holder"]["for"], "pso")
        fleet.gpu_claim(gpu, "pso-check", "timing", 30, at(23, 25), for_slug="pso-check")
        self.assertNotIn("for", gpu["holder"], "naming itself clears it")

    def test_a_sibling_worktrees_claim_is_not_inferred_and_for_must_name_a_worktree(self):
        args = mock.Mock(estimate=None, shareable=False, not_before=None, pid=None, minutes=20, for_slug=None,
                         slug="groom-short-coat-ambient-depth-1815", kind="correctness", ready=None)
        trees = {"groom", "groom-short-coat-ambient-depth-1815"}
        kw = fleet.claim_options(args, at(12), me="groom", worktrees=trees)
        self.assertNotIn("for_slug", kw)
        self.assertNotIn("inferred_for", kw)
        args.slug, args.for_slug = "x-check", "nosuch"
        with self.assertRaises(ValueError):
            fleet.claim_options(args, at(12), me="groom", worktrees=trees)
        args.for_slug = "groom"
        self.assertEqual(fleet.claim_options(args, at(12), me=None, worktrees=trees)["for_slug"], "groom")

    def test_ack_by_the_owner_of_an_acknowledged_side_claim_is_not_an_error(self):
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso-check", "correctness", 30, at(12), for_slug="pso")
        code, message = fleet.gpu_command(gpu, mock.Mock(gpu_cmd="ack", slug="pso", grant=None), at(12, 1), {})
        self.assertEqual(code, 0, message)
        self.assertIn("pso holds the GPU", message)

    def test_for_is_inferred_from_the_worktree_and_dropped_when_redundant(self):
        args = mock.Mock(estimate=None, shareable=False, not_before=None, pid=None, minutes=20, for_slug=None, slug="groom-check",
                         kind="correctness", ready=None)
        self.assertEqual(fleet.claim_options(args, at(12), me="groom")["inferred_for"], "groom")
        self.assertNotIn("inferred_for", fleet.claim_options(args, at(12), me="render"))
        args.slug = "groom"
        self.assertNotIn("inferred_for", fleet.claim_options(args, at(12), me="groom"))
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "groom", "correctness", 20, at(12), for_slug="groom")
        self.assertNotIn("for", gpu["holder"])

    def test_an_inferred_owner_never_replaces_an_explicit_one(self):
        # CodeRabbit on #1923: `pso-check --for render` from pso, renewed from pso without --for.
        gpu = fleet.empty_gpu()
        fleet.gpu_claim(gpu, "pso-check", "correctness", 30, at(12), for_slug="render")
        fleet.gpu_claim(gpu, "pso-check", "correctness", 30, at(12, 10), inferred_for="pso")
        self.assertEqual(gpu["holder"]["for"], "render")
        fresh = fleet.empty_gpu()
        fleet.gpu_claim(fresh, "pso-check", "correctness", 30, at(12), inferred_for="pso")
        self.assertEqual(fresh["holder"]["for"], "pso", "a claim without an owner takes the inferred one")


class ClaimWaitTest(unittest.TestCase):
    """#1920 item 4: #1893 sat 13 min on a 10-min claim; a 45-min claim expired unused."""

    def setup_ledger(self, fdir: Path) -> None:
        gpu = fleet.empty_gpu()
        now = fleet.local_now()
        fleet.gpu_claim(gpu, "pso", "correctness", 30, now)
        fleet.gpu_claim(gpu, "render", "correctness", 30, now)
        fleet.save(fdir / "ledger.json", {"holds": {}, "launches": {}, "gpu": gpu})

    class Seen(io.StringIO):
        """The waiter's stdout: `seen` is set once `marker` has been printed, i.e. once the waiter
        has observed the state the test releases from. A fixed sleep raced the waiter's first poll
        (CodeRabbit on #1923: the reservation test could release before it was ever seen)."""

        def __init__(self, marker: str):
            super().__init__()
            self.marker, self.seen = marker, threading.Event()

        def write(self, text):
            written = super().write(text)
            if self.marker in self.getvalue():
                self.seen.set()
            return written

    def release_once_seen(self, fdir: Path, slug: str, out: "ClaimWaitTest.Seen") -> threading.Thread:
        """Release `slug` only after the waiter printed `out.marker`; gives up after 10 s, and the
        test's own assertions then fail (the waiter's deadline bounds it too)."""
        def run():
            if not out.seen.wait(timeout=10):
                return
            with fleet.ledger_lock(fdir):
                ledger = fleet.load_ledger(fdir)
                fleet.gpu_release(ledger["gpu"], slug, fleet.local_now())
                fleet.save_ledger(fdir, ledger)
        thread = threading.Thread(target=run, daemon=True)
        thread.start()
        return thread

    def join(self, thread: threading.Thread, out: "ClaimWaitTest.Seen") -> None:
        thread.join(timeout=15)
        self.assertFalse(thread.is_alive(), "the release thread did not finish")
        self.assertTrue(out.seen.is_set(), f"the waiter never printed {out.marker!r}")

    def test_wait_returns_on_promotion_and_acknowledges(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            self.setup_ledger(fdir)
            out = self.Seen("waiting: render is queued behind pso")
            thread = self.release_once_seen(fdir, "pso", out)
            with mock.patch("sys.stdout", out), mock.patch("sys.stderr", io.StringIO()):
                code = fleet.wait_for_grant(fdir, "C:/repos/Base", "render", time.monotonic() + 20, 0.05)
            self.join(thread, out)
            self.assertEqual(code, fleet.GPU_GRANTED)
            self.assertEqual(out.getvalue().count("waiting: render is queued behind pso"), 1, "each state is said once")
            self.assertIn("granted: render holds the GPU (correctness)", out.getvalue())
            self.assertIn("acked_at", fleet.load_ledger(fdir)["gpu"]["holder"])

    def test_wait_times_out_and_leaves_the_claim_queued(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            self.setup_ledger(fdir)
            err = io.StringIO()
            with mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", err):
                code = fleet.wait_for_grant(fdir, "C:/repos/Base", "render", time.monotonic() + 0.3, 0.05)
            self.assertEqual(code, fleet.GPU_QUEUED)
            self.assertIn("timed out waiting", err.getvalue())
            self.assertEqual(fleet.load_ledger(fdir)["gpu"]["queue"][0]["slug"], "render")

    def test_wait_stops_when_the_claim_is_gone(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            self.setup_ledger(fdir)
            out = self.Seen("waiting: render is queued")
            thread = self.release_once_seen(fdir, "render", out)
            with mock.patch("sys.stdout", out), mock.patch("sys.stderr", io.StringIO()):
                code = fleet.wait_for_grant(fdir, "C:/repos/Base", "render", time.monotonic() + 20, 0.05)
            self.join(thread, out)
            self.assertEqual(code, fleet.GPU_NO_CLAIM)

    def test_no_grant_for_a_claim_that_has_ended(self):
        # CodeRabbit on #1923: a holder past its claim end got exit 0 once no build was ahead.
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            gpu = fleet.empty_gpu()
            fleet.gpu_claim(gpu, "render", "correctness", 10, fleet.local_now() - timedelta(minutes=20))
            fleet.save(fdir / "ledger.json", {"holds": {}, "launches": {}, "gpu": gpu})
            err = io.StringIO()
            with mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", err):
                code = fleet.wait_for_grant(fdir, "C:/repos/Base", "render", time.monotonic() + 20, 0.05)
            self.assertEqual(code, fleet.GPU_QUEUED)
            self.assertIn("You still HOLD it", err.getvalue())

    def test_a_grant_is_confirmed_under_the_ledger_lock(self):
        # CodeRabbit on #1923: the build check runs outside the lock; a release in that window
        # must not end in a grant.
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            gpu = fleet.empty_gpu()
            fleet.gpu_claim(gpu, "render", "correctness", 30, fleet.local_now())
            fleet.save(fdir / "ledger.json", {"holds": {}, "launches": {}, "gpu": gpu})

            def release_meanwhile(base, g):
                with fleet.ledger_lock(fdir):
                    ledger = fleet.load_ledger(fdir)
                    fleet.gpu_release(ledger["gpu"], "render", fleet.local_now())
                    fleet.save_ledger(fdir, ledger)
                return {}, None

            with (mock.patch.object(fleet, "live_holder_waits", release_meanwhile),
                  mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO())):
                code = fleet.wait_for_grant(fdir, "C:/repos/Base", "render", time.monotonic() + 20, 0.05)
            self.assertEqual(code, fleet.GPU_NO_CLAIM)

    def test_the_grant_is_reported_while_the_ledger_lock_is_held(self):
        # CodeRabbit on #1923: the ownership check and the grant report must be one locked step,
        # so no release can land between them. Probe the lock from another handle at the moment
        # the grant line is written.
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            gpu = fleet.empty_gpu()
            fleet.gpu_claim(gpu, "render", "correctness", 30, fleet.local_now())
            fleet.save(fdir / "ledger.json", {"holds": {}, "launches": {}, "gpu": gpu})
            seen = []

            class Probe(io.StringIO):
                def write(self, text):
                    if text.startswith("granted:"):
                        with open(fdir / "ledger.lock", "a+b") as other:
                            free = fleet._try_lock(other)
                            if free:
                                fleet._unlock(other)
                        seen.append(free)
                    return super().write(text)

            with mock.patch("sys.stdout", Probe()), mock.patch("sys.stderr", io.StringIO()):
                code = fleet.wait_for_grant(fdir, "C:/repos/Base", "render", time.monotonic() + 20, 0.05)
            self.assertEqual(code, fleet.GPU_GRANTED)
            self.assertEqual(seen, [False], "the grant line is written while this process holds the ledger lock")

    def test_a_renewal_to_another_kind_is_not_granted_on_the_old_check(self):
        # CodeRabbit on #1923: correctness renewed as timing keeps `since`; the build check made
        # for the correctness claim must not grant the timing one.
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            gpu = fleet.empty_gpu()
            fleet.gpu_claim(gpu, "render", "correctness", 30, fleet.local_now())
            fleet.save(fdir / "ledger.json", {"holds": {}, "launches": {}, "gpu": gpu})
            checked = dict(gpu["holder"])
            with mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO()):
                self.assertIsNone(fleet.report_grant(fdir, {**checked, "kind": "timing"}))
                self.assertEqual(fleet.report_grant(fdir, checked), fleet.GPU_GRANTED)

    def test_an_owner_change_during_the_wait_is_not_granted_on_the_old_check(self):
        # CodeRabbit on #1923: a renewal with a new --for changes whose builds count as ahead.
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            gpu = fleet.empty_gpu()
            fleet.gpu_claim(gpu, "render-check", "correctness", 30, fleet.local_now(), for_slug="render")
            checked = dict(gpu["holder"])
            fleet.gpu_claim(gpu, "render-check", "correctness", 30, fleet.local_now(), for_slug="pso")
            fleet.save(fdir / "ledger.json", {"holds": {}, "launches": {}, "gpu": gpu})
            with mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO()):
                self.assertIsNone(fleet.report_grant(fdir, checked))
                self.assertEqual(fleet.report_grant(fdir, dict(gpu["holder"])), fleet.GPU_GRANTED)

    def test_a_reservation_is_never_granted(self):
        # CodeRabbit on #1923: builds_ahead() skips a reservation, so the build check proves
        # nothing; the waiter polls on until the claim runs again or the reservation ends.
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            gpu = fleet.empty_gpu()
            fleet.gpu_claim(gpu, "render", "correctness", 30, fleet.local_now())
            fleet.gpu_release(gpu, "render", fleet.local_now(), hold_for=5)
            fleet.save(fdir / "ledger.json", {"holds": {}, "launches": {}, "gpu": gpu})
            with mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", io.StringIO()):
                self.assertIsNone(fleet.report_grant(fdir, dict(gpu["holder"])))
            out = self.Seen("is reserved between runs")
            thread = self.release_once_seen(fdir, "render", out)
            with mock.patch("sys.stdout", out), mock.patch("sys.stderr", io.StringIO()):
                code = fleet.wait_for_grant(fdir, "C:/repos/Base", "render", time.monotonic() + 20, 0.05)
            self.join(thread, out)
            self.assertEqual(code, fleet.GPU_NO_CLAIM, "released while reserved: no grant at any point")
            self.assertIn("is reserved between runs", out.getvalue())
            self.assertNotIn("granted:", out.getvalue())

    def test_cli_claim_wait(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            self.setup_ledger(fdir)
            out = self.Seen("waiting: render is queued")
            thread = self.release_once_seen(fdir, "pso", out)
            args = mock.Mock(gpu_cmd="claim", slug="render", kind="correctness", minutes=30, estimate=None, not_before=None, ready=None,
                             pid=None, shareable=False, for_slug=None, wait=True, poll=0.05, after_grant=None)
            with (mock.patch.object(fleet, "fleet_dir", lambda base: fdir), mock.patch.object(fleet, "current_slug", lambda: None),
                  mock.patch("sys.stdout", out), mock.patch("sys.stderr", io.StringIO())):
                code = fleet.cmd_gpu(args, "C:/repos/Base", "o/r")
            self.join(thread, out)
            self.assertEqual(code, fleet.GPU_GRANTED)
            self.assertIn("granted: render holds the GPU", out.getvalue())


@unittest.skipUnless(shutil.which("pwsh"), "needs PowerShell 7")
class LockStatusFindsItsFolderTest(unittest.TestCase):
    """lock-status.ps1 without -CommonDir asked for it at the keyboard and hung a worker for hours."""

    def call(self, script: Path):
        # An open stdin that says nothing is a worker's terminal: a prompt would wait on it.
        process = subprocess.Popen(["pwsh", "-NoProfile", "-File", str(script)], cwd=script.parent, text=True,
                                   stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            code = process.wait(timeout=60)
            return code, process.stdout.read(), process.stderr.read()
        finally:
            process.kill()
            process.communicate()

    def test_in_a_repository_it_reads_that_repositorys_lock(self):
        with tempfile.TemporaryDirectory(prefix="olo-lock-status-") as tmp:
            subprocess.run(["git", "init", "-q", tmp], check=True)
            (Path(tmp) / ".git" / "olo-build.lock").touch()
            script = Path(shutil.copy(fleet.LOCK_STATUS_SCRIPT, tmp))
            code, out, err = self.call(script)
            self.assertEqual(code, 0, err)
            self.assertEqual([slot["name"] for slot in json.loads(out)["slots"]], ["olo-build.lock"])

    def test_outside_a_repository_it_fails_at_once(self):
        with tempfile.TemporaryDirectory(prefix="olo-lock-status-") as tmp:
            code, _, err = self.call(Path(shutil.copy(fleet.LOCK_STATUS_SCRIPT, tmp)))
            self.assertNotEqual(code, 0)
            self.assertIn("pass -CommonDir", err)


@unittest.skipUnless(os.name == "nt" and shutil.which("pwsh"), "the build lock's slots are Windows handles")
class PromotionWaitsForRunningBuildsTest(unittest.TestCase):
    """#1920 item 1 against the real lock-status.ps1: a temporary repository's lock directory with a
    running fake build, and a timing claim promoted while it runs."""

    def test_timing_holder_waits_until_the_build_ends(self):
        night = datetime.now().astimezone().replace(hour=23, minute=30, second=0, microsecond=0)
        with tempfile.TemporaryDirectory(prefix="olo-fleet-gpu-") as tmp:
            base = Path(tmp) / "base"
            subprocess.run(["git", "init", "-q", str(base)], check=True)
            fdir = base / ".git" / "olo-fleet"
            fdir.mkdir()
            gpu = fleet.empty_gpu()
            fleet.gpu_claim(gpu, "pso", "correctness", 30, night - timedelta(minutes=5))
            # A claim of no worktree: its running --pid (this process) is what lets the release promote it.
            fleet.gpu_claim(gpu, "foliage", "timing", 60, night - timedelta(minutes=1), pid=os.getpid(),
                            pid_start=fleet.process_start(os.getpid()))
            fleet.save(fdir / "ledger.json", {"holds": {}, "launches": {}, "gpu": gpu})
            (base / "build.ps1").write_text(
                "$lock=[IO.File]::Open('.git/olo-build.lock','OpenOrCreate','Write','Read')\n"
                "try {\n"
                " $d=[Text.Encoding]::UTF8.GetBytes((@{command='cmake --build build-cached';pid=$PID;"
                "worktree='C:/repos/OloEngine-render-scale'}|ConvertTo-Json -Compress))\n"
                " $lock.Write($d,0,$d.Length); $lock.Flush(); Set-Content ready yes\n"
                " while (-not (Test-Path done)) { Start-Sleep -Milliseconds 50 }\n"
                "} finally { $lock.Dispose() }\n")
            build = subprocess.Popen(["pwsh", "-NoProfile", "-File", str(base / "build.ps1")], cwd=base)
            try:
                deadline = time.monotonic() + 30
                while not (base / "ready").exists():
                    self.assertLess(time.monotonic(), deadline, "the fake build never took the slot")
                    time.sleep(0.05)
                with (mock.patch.object(fleet, "local_now", lambda: night), mock.patch.object(fleet, "current_slug", lambda: None)):
                    out = io.StringIO()
                    args = mock.Mock(gpu_cmd="release", slug="pso", hold_for=None, grant=None)
                    with mock.patch("sys.stdout", out):
                        self.assertEqual(fleet.cmd_gpu(args, str(base), ""), 0)
                    self.assertIn("foliage now holds it (timing)", out.getvalue())
                    out = io.StringIO()
                    with mock.patch("sys.stdout", out):
                        fleet.cmd_gpu(mock.Mock(gpu_cmd="status", no_ack=False), str(base), "")
                    self.assertIn("holder foliage: timing", out.getvalue())
                    self.assertIn("WAITING for 1 build still running (C:/repos/OloEngine-render-scale)", out.getvalue())
                    out, err = io.StringIO(), io.StringIO()
                    with (mock.patch("sys.stdout", out), mock.patch("sys.stderr", err),
                          mock.patch.object(fleet, "BUILD_WAIT_MINUTES", 0.05)):
                        code = fleet.wait_for_grant(fdir, str(base), "foliage", time.monotonic() + 3600, 0.2)
                    self.assertEqual(code, fleet.GPU_QUEUED, "no grant while another worktree's build runs")
                    self.assertIn("waiting: foliage holds the GPU; waiting for 1 build", out.getvalue())
                    self.assertIn("You still HOLD the box", err.getvalue(), "a holder's timeout is not 'queued'")
                    (base / "done").touch()
                    self.assertEqual(build.wait(timeout=15), 0)
                    out = io.StringIO()
                    with mock.patch("sys.stdout", out), mock.patch("sys.stderr", io.StringIO()):
                        code = fleet.wait_for_grant(fdir, str(base), "foliage", time.monotonic() + 20, 0.2)
                    self.assertEqual(code, fleet.GPU_GRANTED, out.getvalue())
                    self.assertIn("no other worktree's build is running", out.getvalue())
                    out = io.StringIO()
                    with mock.patch("sys.stdout", out):
                        fleet.cmd_gpu(mock.Mock(gpu_cmd="status", no_ack=False), str(base), "")
                    self.assertNotIn("WAITING", out.getvalue())
            finally:
                (base / "done").touch()
                if build.poll() is None:
                    build.kill()
                    build.wait()


SCRIPTS = Path(__file__).resolve().parent


class OutsideACheckoutTest(unittest.TestCase):
    """#1920 item 3: `fleet.py gpu claim` from a directory that is not a git checkout died with a
    git traceback. The script finds its own repository; with none at all it says so in one line.
    Run on copies of the scripts in a temporary repository: the live ledger is never touched."""

    def run_copy(self, root: Path, *argv: str) -> subprocess.CompletedProcess:
        scripts = root / ".claude" / "scripts"
        scripts.mkdir(parents=True)
        for f in list(SCRIPTS.glob("*.py")) + list(SCRIPTS.glob("*.ps1")):
            shutil.copy2(f, scripts / f.name)
        outside = Path(tempfile.mkdtemp(prefix="olo-not-a-repo-"))
        try:
            env = {**os.environ, "GIT_CEILING_DIRECTORIES": str(outside.parent)}
            return subprocess.run([sys.executable, str(scripts / "fleet.py"), *argv], cwd=outside, env=env,
                                  capture_output=True, text=True, timeout=60)
        finally:
            shutil.rmtree(outside, ignore_errors=True)

    def test_claim_from_outside_any_checkout_uses_the_scripts_repository(self):
        with tempfile.TemporaryDirectory(prefix="olo-fleet-repo-") as tmp:
            root = Path(tmp)
            subprocess.run(["git", "init", "-q", str(root)], check=True)
            for cmd in (["-c", "user.name=t", "-c", "user.email=t@example.invalid", "commit", "-q", "--allow-empty", "-m", "x"],
                        ["worktree", "add", "-q", "-b", "feature/pso", str(root / "tree")]):
                subprocess.run(["git", "-C", str(root), *cmd], check=True, capture_output=True)
            result = self.run_copy(root, "gpu", "claim", "pso", "--on", "pc", "--kind", "correctness", "--minutes", "20")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("granted: pso holds the GPU", result.stdout)
            ledger = json.loads((root / ".git" / "olo-fleet" / "ledger.json").read_text(encoding="utf-8"))
            self.assertEqual(ledger["gpu"]["holder"]["slug"], "pso")

    def test_a_server_run_records_no_claim_and_names_the_server_rules(self):
        """2026-12-13: a timing run bound for the olo-ci server was queued on the PC's ledger and held
        to the PC's 23:00 rule for hours while the server sat idle. `--on server` never claims."""
        with tempfile.TemporaryDirectory(prefix="olo-fleet-repo-") as tmp:
            root = Path(tmp)
            subprocess.run(["git", "init", "-q", str(root)], check=True)
            result = self.run_copy(root, "gpu", "claim", "forest", "--on", "server", "--kind", "timing",
                                   "--minutes", "165", "--not-before", "23:00")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("no claim recorded", result.stdout)
            self.assertIn("does not apply", result.stdout)
            self.assertIn("00:47", result.stdout)
            self.assertFalse((root / ".git" / "olo-fleet" / "ledger.json").exists(),
                             "a server run must leave the PC's ledger untouched")

    def test_a_claim_must_say_where_it_runs(self):
        """Without --on the claim is refused by argparse: the worker has to decide PC or server."""
        with tempfile.TemporaryDirectory(prefix="olo-fleet-repo-") as tmp:
            root = Path(tmp)
            subprocess.run(["git", "init", "-q", str(root)], check=True)
            result = self.run_copy(root, "gpu", "claim", "pso", "--kind", "timing", "--minutes", "20")
            self.assertEqual(result.returncode, 2)
            self.assertIn("--on", result.stderr)
            self.assertFalse((root / ".git" / "olo-fleet" / "ledger.json").exists())

    def test_no_repository_at_all_is_one_line(self):
        with tempfile.TemporaryDirectory(prefix="olo-fleet-norepo-") as tmp:
            result = self.run_copy(Path(tmp), "gpu", "status")
            self.assertEqual(result.returncode, 1)
            self.assertNotIn("Traceback", result.stderr)
            self.assertEqual(len(result.stderr.strip().splitlines()), 1, result.stderr)
            self.assertIn("cannot find the repository", result.stderr)


class TimingReadyTest(unittest.TestCase):
    """#2082: #2059's worker got a 120-min timing grant and spent 25+ min of it linking the editor. A
    timing claim names its prebuilt binaries, and each must be current with its worktree."""

    def git(self, root: Path, *args: str) -> None:
        subprocess.run(["git", "-C", str(root), "-c", "user.name=t", "-c", "user.email=t@t", *args], check=True,
                       capture_output=True)

    def worktree(self, tmp: str) -> tuple[Path, Path, float]:
        """A repo with src.cpp, other.cpp, notes/n.md and a shader committed, and build/app.exe built 100 s
        ago, after them."""
        root = Path(tmp, "wt")
        (root / "notes").mkdir(parents=True)
        (root / "assets/shaders").mkdir(parents=True)
        (root / "build").mkdir()
        self.git(root, "init", "-q")
        now = time.time()
        for rel in ("src.cpp", "notes/n.md", "other.cpp", "assets/shaders/Lit.glsl"):
            (root / rel).write_text("x", encoding="utf-8")
            os.utime(root / rel, (now - 200, now - 200))
        self.git(root, "add", ".")
        self.git(root, "commit", "-q", "-m", "c1")
        binary = root / "build" / "app.exe"
        binary.write_bytes(b"MZ")
        os.utime(binary, (now - 100, now - 100))
        return root, binary, now

    def test_build_then_commit_is_ready_and_a_later_edit_is_not(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, binary, now = self.worktree(tmp)
            # c1 was committed after the build (commit time now), but changed nothing since: ready.
            self.assertIsNone(fleet.binary_problem(str(binary)))
            # A doc or a shader edited after the build, committed or not, is no build input: shaders load
            # at run time, and a rebuild would have nothing to do, so counting them would refuse forever.
            for rel in ("notes/n.md", "assets/shaders/Lit.glsl"):
                (root / rel).write_text("y", encoding="utf-8")
                self.assertIsNone(fleet.binary_problem(str(binary)), rel)
            self.git(root, "commit", "-q", "-am", "doc and shader")
            self.assertIsNone(fleet.binary_problem(str(binary)))
            # A CMake file is a build input.
            (root / "CMakeLists.txt").write_text("project(x)", encoding="utf-8")
            self.git(root, "add", "CMakeLists.txt")
            self.assertIn("(CMakeLists.txt)", fleet.binary_problem(str(binary)))
            self.git(root, "rm", "-q", "--cached", "CMakeLists.txt")
            (root / "CMakeLists.txt").unlink()
            # An uncommitted source edit after the build makes it stale.
            (root / "src.cpp").write_text("y", encoding="utf-8")
            problem = fleet.binary_problem(str(binary))
            self.assertIn("older than files changed after it was built (src.cpp)", problem)
            self.assertIn("rebuild it before claiming, never inside a grant", problem)
            # Committed, it is still stale; rebuilt, it is ready again.
            self.git(root, "commit", "-q", "-am", "src")
            self.assertIn("(src.cpp)", fleet.binary_problem(str(binary)))
            os.utime(binary, None)
            self.assertIsNone(fleet.binary_problem(str(binary)))

    def test_a_file_deleted_after_the_build_makes_it_stale(self):
        with tempfile.TemporaryDirectory() as tmp:
            root, binary, _ = self.worktree(tmp)
            self.git(root, "rm", "-q", "other.cpp")
            self.assertIn("other.cpp (deleted)", fleet.binary_problem(str(binary)))
            self.git(root, "commit", "-q", "-m", "rm")
            self.assertIn("other.cpp (deleted)", fleet.binary_problem(str(binary)))

    def test_a_source_renamed_away_after_the_build_makes_it_stale(self):
        # CodeRabbit on #2084: git reports a rename by its destination, and other.txt is no build input, so
        # other.cpp leaving the build went unseen, staged (porcelain) and committed (log) alike.
        with tempfile.TemporaryDirectory() as tmp:
            root, binary, now = self.worktree(tmp)
            self.commit_at(root, int(now) - 150, "--amend", "--no-edit")  # c1 before the build: it names other.cpp
            self.assertIsNone(fleet.binary_problem(str(binary)))
            self.git(root, "mv", "other.cpp", "other.txt")
            self.assertIn("other.cpp (deleted)", fleet.binary_problem(str(binary)))
            self.git(root, "commit", "-q", "-m", "mv")
            self.assertIn("other.cpp (deleted)", fleet.binary_problem(str(binary)))

    def test_a_deletion_the_build_already_saw_is_ready(self):
        # CodeRabbit on #2084: delete, build, commit was refused forever, since a rebuild with nothing to do
        # never makes the binary newer. The folder's mtime dates the delete.
        with tempfile.TemporaryDirectory() as tmp:
            root, binary, now = self.worktree(tmp)
            self.git(root, "rm", "-q", "other.cpp")
            os.utime(root, (now - 150, now - 150))  # deleted before the build at now - 100
            self.assertIsNone(fleet.binary_problem(str(binary)))
            self.git(root, "commit", "-q", "-m", "rm")
            self.assertIsNone(fleet.binary_problem(str(binary)))
            # Anything entering or leaving that folder after the build dates the delete too late to tell.
            (root / "later.md").write_text("x", encoding="utf-8")
            self.assertIn("other.cpp (deleted)", fleet.binary_problem(str(binary)))

    def commit_at(self, root: Path, seconds: int, *args: str) -> None:
        env = {**os.environ, "GIT_COMMITTER_DATE": f"@{seconds} +0000"}
        subprocess.run(["git", "-C", str(root), "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", *args],
                       check=True, capture_output=True, env=env)

    def test_a_commit_in_the_builds_own_second_is_checked(self):
        # Stage B on #2082: %ct is whole seconds, st_mtime is not. Built at T+0.1, src.cpp edited at T+0.5
        # and committed at T+0.8 (%ct = T): `T > T+0.1` skipped that commit and called the binary ready.
        with tempfile.TemporaryDirectory() as tmp:
            root, binary, now = self.worktree(tmp)
            second = int(now) - 50
            self.commit_at(root, second - 10, "--amend", "--no-edit")  # c1 before the build: only the next commit counts
            os.utime(binary, (second + 0.1, second + 0.1))
            self.assertIsNone(fleet.binary_problem(str(binary)))
            (root / "src.cpp").write_text("y", encoding="utf-8")
            os.utime(root / "src.cpp", (second + 0.5, second + 0.5))
            self.commit_at(root, second, "-am", "src in the build's second")
            self.assertIn("(src.cpp)", fleet.binary_problem(str(binary)))
            # A source that commit did not change after the build still passes: build, then commit, same second.
            os.utime(root / "src.cpp", (second, second))
            self.assertIsNone(fleet.binary_problem(str(binary)))

    def test_a_binary_older_than_every_commit_read_is_refused(self):
        # The log is read READY_LOG_COMMITS deep: a binary older than all of them would be checked
        # against only those, so it is refused instead.
        with tempfile.TemporaryDirectory() as tmp:
            root, binary, _ = self.worktree(tmp)
            for n in range(2):
                (root / "notes/n.md").write_text(str(n), encoding="utf-8")
                self.git(root, "commit", "-q", "-am", f"doc {n}")
            with mock.patch.object(fleet, "READY_LOG_COMMITS", 3):  # c1 and both doc commits are after the build
                self.assertIn("older than the newest 3 commits", fleet.binary_problem(str(binary)))
            with mock.patch.object(fleet, "READY_LOG_COMMITS", 4):  # one more than exists: every commit was read
                self.assertIsNone(fleet.binary_problem(str(binary)))

    def test_a_missing_binary_or_one_outside_a_worktree_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertIn("no such file", fleet.binary_problem(str(Path(tmp, "nope.exe"))))
            loose = Path(tmp, "loose.exe")
            loose.write_bytes(b"MZ")
            self.assertIn("is not inside a git worktree", fleet.binary_problem(str(loose)))

    def claim_args(self, kind: str, ready):
        return mock.Mock(estimate=None, shareable=False, not_before=None, pid=None, minutes=60, for_slug=None,
                         slug="perf", kind=kind, ready=ready)

    def test_a_timing_claim_needs_ready_binaries_and_keeps_them(self):
        with self.assertRaisesRegex(ValueError, r"names the prebuilt binaries it will measure \(`--ready <path>...`\)"):
            fleet.claim_options(self.claim_args("timing", None), at(23))
        self.assertNotIn("ready", fleet.claim_options(self.claim_args("correctness", None), at(12)))
        with tempfile.TemporaryDirectory() as tmp:
            root, binary, _ = self.worktree(tmp)
            (root / "src.cpp").write_text("y", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, r"\(src\.cpp\)"):
                fleet.claim_options(self.claim_args("timing", [str(binary)]), at(23))
            os.utime(binary, None)
            kw = fleet.claim_options(self.claim_args("timing", [str(binary)]), at(23))
            self.assertEqual(kw["ready"], [str(binary.resolve())])
        gpu = fleet.empty_gpu()
        code, _ = fleet.gpu_claim(gpu, "perf", "timing", 60, at(23), ready=["C:/b/OloEditor.exe"])
        self.assertEqual(code, fleet.GPU_GRANTED)
        self.assertIn("measures C:/b/OloEditor.exe", "\n".join(fleet.gpu_lines(gpu, at(23, 5))))
        # A renewal without --ready (only the CLI requires it) drops the stale list rather than keep it.
        fleet.gpu_claim(gpu, "perf", "timing", 60, at(23, 10))
        self.assertNotIn("ready", gpu["holder"])

    def test_the_cli_refuses_a_timing_claim_without_ready_and_queues_nothing(self):
        with tempfile.TemporaryDirectory() as tmp:
            args = mock.Mock(gpu_cmd="claim", on="pc", slug="perf", kind="timing", minutes=60, estimate=None,
                             not_before=None, pid=None, shareable=False, for_slug=None, wait=False, after_grant=None,
                             ready=None)
            err = io.StringIO()
            with (mock.patch.object(fleet, "fleet_dir", lambda base: Path(tmp)),
                  mock.patch.object(fleet, "current_slug", lambda: None),
                  mock.patch.object(fleet.ws, "list_worktrees", lambda base: []),
                  mock.patch("sys.stdout", io.StringIO()), mock.patch("sys.stderr", err)):
                self.assertEqual(fleet.cmd_gpu(args, "C:/repos/Base", "o/r"), 1)
            self.assertIn("refused: a timing claim names the prebuilt binaries", err.getvalue())
            self.assertFalse((Path(tmp) / "ledger.json").exists())


# --- #2100: a grant only for a worktree that will use it; reclaim one nobody uses -------------

IDLE_FIXTURE = Path(__file__).resolve().parent / "testdata" / "gpu_idle_grants_2026-12-18.json"


def t(iso: str) -> datetime:
    return datetime.fromisoformat(iso)


def by_slug(table: dict, default=None):
    return lambda claim_or_slug: table.get(claim_or_slug if isinstance(claim_or_slug, str)
                                           else fleet.owner(claim_or_slug), default)


class PromoteOnlyToAUserTest(unittest.TestCase):
    def queue(self, *slugs: str) -> dict:
        return {"holder": None, "queue": [{"slug": s, "kind": "correctness", "minutes": 30,
                                           "queued_at": at(10).isoformat()} for s in slugs]}

    def test_a_claim_nobody_would_use_keeps_its_place_and_the_next_goes(self):
        gpu, skipped = self.queue("dead", "live"), []
        promoted = fleet.promote(gpu, at(11), lambda e: e["slug"] == "live", skipped)
        self.assertEqual(promoted["slug"], "live")
        self.assertEqual([e["slug"] for e in gpu["queue"]], ["dead"])
        self.assertEqual(skipped, ["dead"])

    def test_a_sharer_nobody_would_use_is_named_for_the_free_second_place(self):
        # CodeRabbit on #2101: beside a shareable holder, a sharer `usable` refused was not named, so
        # the watcher logged no gpu-not-promoted line for it.
        gpu = {"holder": {"slug": "h", "kind": "correctness", "minutes": 30, "since": at(10).isoformat(),
                          "grant_id": "g", "shareable": True},
               "queue": [{"slug": s, "kind": "correctness", "minutes": 30, "queued_at": at(10).isoformat(),
                          "shareable": True} for s in ("dead", "dead2", "live")]}
        skipped = ["dead"]  # named already (by an earlier place): not twice
        fleet.promote(gpu, at(11), lambda e: e["slug"] == "live", skipped)
        self.assertEqual(gpu["co_holder"]["slug"], "live")
        self.assertEqual(skipped, ["dead", "dead2"])
        self.assertTrue(all(e.get("passed_over") for e in gpu["queue"]))

    def test_only_a_claim_whose_turn_it_was_counts_as_passed_over(self):
        for holder in (None, {"slug": "h", "kind": "correctness", "minutes": 30, "since": at(10).isoformat(),
                              "grant_id": "g", "shareable": True}):
            gpu = self.queue("again", "first", "live", "behind")
            gpu["holder"] = holder
            for e in gpu["queue"]:
                e["shareable"] = holder is not None
            gpu["queue"][0]["requeued_at"] = at(10).isoformat()  # goes after every other one
            place = "co_holder" if holder else "holder"
            fleet.promote(gpu, at(11), lambda e: e["slug"] == "live")
            self.assertEqual(gpu[place]["slug"], "live")
            self.assertEqual([e["slug"] for e in gpu["queue"] if e.get("passed_over")], ["first"], place)
            if holder:
                gpu.pop("co_holder")
                fleet.promote(gpu, at(11, 5), lambda e: False)
                self.assertTrue(all(e.get("passed_over") for e in gpu["queue"]), "nobody took the place")

    def test_nothing_usable_leaves_the_box_free(self):
        gpu = self.queue("dead")
        self.assertIsNone(fleet.promote(gpu, at(11), lambda e: False))
        self.assertIsNone(gpu["holder"])

    def test_without_a_predicate_the_old_rule_holds(self):
        gpu = self.queue("dead")
        self.assertEqual(fleet.promote(gpu, at(11))["slug"], "dead")

    def test_a_release_promotes_through_the_predicate(self):
        gpu = self.queue("dead", "live")
        fleet.gpu_claim(gpu, "holder", "correctness", 30, at(10, 30))  # queued: the box has no holder yet...
        gpu["queue"] = [e for e in gpu["queue"] if e["slug"] != "holder"]
        gpu["holder"] = {"slug": "holder", "kind": "correctness", "minutes": 30, "since": at(10, 30).isoformat(),
                         "grant_id": "g"}
        code, message = fleet.gpu_release(gpu, "holder", at(10, 45), usable=lambda e: e["slug"] == "live")
        self.assertEqual(code, 0, message)
        self.assertEqual(gpu["holder"]["slug"], "live")
        self.assertIn("live now holds it", message)

    def test_the_claimant_itself_is_granted_at_once(self):
        gpu = fleet.empty_gpu()
        code, _ = fleet.gpu_claim(gpu, "me", "correctness", 30, at(11), usable=lambda e: e["slug"] == "me")
        self.assertEqual(code, fleet.GPU_GRANTED)


class RefusedLaunchRequeueTest(unittest.TestCase):
    """CodeRabbit on #2101: a GPU round's launch refused before any worker started left its grant
    held until the 15-min ack timeout."""

    def ledger(self, fdir: Path) -> None:
        holder = {"slug": "x", "kind": "correctness", "minutes": 30, "since": at(10).isoformat(), "grant_id": "g1",
                  "queued_at": at(9).isoformat(), "promoted_at": at(10).isoformat()}
        fleet.save(fdir / "ledger.json", {"holds": {}, "launches": {}, "stages": {"x": []},
                                          "gpu": {"holder": holder, "queue": [{"slug": "y", "kind": "correctness",
                                                                                "minutes": 30, "queued_at": at(9).isoformat()}]}})

    def test_a_launch_refused_before_any_worker_gives_the_grant_back(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(fleet, "local_now", lambda: at(10, 1)):
            fdir = Path(tmp)
            self.ledger(fdir)
            log: list[str] = []
            self.assertEqual(fleet.requeue_unstarted_grant(fdir, "x", "x", "g1", 0, 1, log), "grant requeued")
            gpu = fleet.load(fdir / "ledger.json", {})["gpu"]
            self.assertIsNone(gpu["holder"])
            self.assertEqual([e["slug"] for e in gpu["queue"]], ["x", "y"])
            self.assertTrue(gpu["queue"][0]["requeued_at"])
            self.assertNotIn("grant_id", gpu["queue"][0])
            self.assertTrue(log[0].startswith("gpu-requeued x: grant g1 went back"), log)
            # Another grant now: nothing to give back.
            self.assertEqual(fleet.requeue_unstarted_grant(fdir, "x", "x", "g1", 0, 1, []), "the grant no longer holds")

    def test_a_launch_that_may_have_started_keeps_the_grant(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(fleet, "local_now", lambda: at(10, 1)):
            fdir = Path(tmp)
            self.ledger(fdir)
            marker = fleet.pending_launch(fdir, "x")
            marker.parent.mkdir(parents=True)
            marker.write_text("{}", encoding="utf-8")
            self.assertIn("launch marker is still there", fleet.requeue_unstarted_grant(fdir, "x", "x", "g1", 0, 1, []))
            marker.unlink()
            self.assertIn("a run was recorded", fleet.requeue_unstarted_grant(fdir, "x", "x", "g1", -1, 1, []))
            self.assertEqual(fleet.load(fdir / "ledger.json", {})["gpu"]["holder"]["grant_id"], "g1")


class ReclaimTest(unittest.TestCase):
    def holder(self, **kw) -> dict:
        return {"holder": {"slug": "w", "kind": "correctness", "minutes": 30, "since": at(10).isoformat(),
                           "grant_id": "g1", **kw}, "queue": []}

    def test_overdue_past_the_grace_with_no_live_session_is_released(self):
        gpu = self.holder()
        notes = fleet.reclaim(gpu, at(10, 30 + fleet.OVERDUE_GRACE_MINUTES), lambda s: False, lambda c: False)
        self.assertIsNone(gpu["holder"])
        self.assertEqual(gpu["released"], {"w": "g1"}, "a late round can still requeue under its grant")
        self.assertTrue(notes[0].startswith("gpu-reclaimed w:"), notes)
        self.assertIn("no live session and runs no GPU process", notes[0])

    def test_overdue_with_its_gpu_process_still_running_keeps_the_grant(self):
        # CodeRabbit on #2101: a sweep that outlived its session was released, and the next holder's
        # run would have overlapped it; releasing stops no process. Unknown keeps it too.
        for running in (True, None):
            gpu = self.holder()
            self.assertEqual(fleet.reclaim(gpu, at(12), lambda s: False, lambda c: running), [], running)
            self.assertEqual(gpu["holder"]["grant_id"], "g1")

    def test_overdue_with_a_live_session_but_no_gpu_process_is_released(self):
        gpu = self.holder()
        notes = fleet.reclaim(gpu, at(10, 45), lambda s: True, lambda c: False)
        self.assertIsNone(gpu["holder"])
        self.assertIn("no GPU process", notes[0])

    def test_inside_the_grace_or_in_use_or_unknown_is_kept(self):
        for now, live, proc in ((at(10, 39), False, False), (at(11), True, True), (at(11), None, None),
                                (at(11), True, None)):
            gpu = self.holder()
            self.assertEqual(fleet.reclaim(gpu, now, lambda s: live, lambda c: proc), [], (now, live, proc))
            self.assertIsNotNone(gpu["holder"])

    def test_a_reservation_is_left_to_expire(self):
        gpu = self.holder(reserved_at=at(10, 20).isoformat())
        self.assertEqual(fleet.reclaim(gpu, at(12), lambda s: False, lambda c: False), [])

    def test_an_unacknowledged_promotion_goes_back_to_the_head_of_the_queue(self):
        gpu = self.holder(promoted_at=at(10).isoformat(), queued_at=at(9).isoformat(), minutes=120)
        gpu["queue"] = [{"slug": "next", "kind": "correctness", "minutes": 30, "queued_at": at(9, 30).isoformat()}]
        notes = fleet.reclaim(gpu, at(10, fleet.ACK_TIMEOUT_MINUTES), lambda s: True, lambda c: False)
        self.assertTrue(notes[0].startswith("gpu-requeued w:"), notes)
        self.assertIsNone(gpu["holder"])
        head = gpu["queue"][0]
        self.assertEqual((head["slug"], head["queued_at"], head["requeued_at"]), ("w", at(9).isoformat(), at(10, 15).isoformat()))
        self.assertNotIn("grant_id", head)
        fleet.promote(gpu, at(10, 15), lambda e: True)
        self.assertEqual(gpu["holder"]["slug"], "next", "a requeued claim goes after every other usable one")
        fleet.gpu_release(gpu, "next", at(10, 20), usable=lambda e: True)
        self.assertEqual(gpu["holder"]["slug"], "w", "and gets the box once it is the only one")
        self.assertNotIn("requeued_at", gpu["holder"])

    def test_the_ack_timeout_spares_a_running_test_and_a_timing_run_still_waiting_for_builds(self):
        cases = ((lambda c: True, None), (lambda c: None, None),
                 (lambda c: False, lambda c: True), (lambda c: False, lambda c: None))
        for proc, waits in cases:
            gpu = self.holder(promoted_at=at(10).isoformat())
            self.assertEqual(fleet.reclaim(gpu, at(10, 35), lambda s: True, proc, waits), [])  # inside the grace
        gpu = self.holder(promoted_at=at(10).isoformat(), acked_at=at(10, 1).isoformat())
        self.assertEqual(fleet.reclaim(gpu, at(10, 29), lambda s: False, lambda c: False), [], "acked, inside its max")

    def test_the_ack_timeout_counts_from_the_end_of_the_wait_for_builds(self):
        # A timing round that waited over 15 min for builds was requeued in the very pass it could start in.
        gpu = self.holder(kind="timing", promoted_at=at(10).isoformat(), minutes=120)
        for minute, waits in ((5, True), (20, True), (25, False), (34, False)):
            self.assertEqual(fleet.reclaim(gpu, at(10, minute), lambda s: True, lambda c: False, lambda c: waits), [], minute)
        self.assertTrue(fleet.reclaim(gpu, at(10, 35), lambda s: True, lambda c: False, lambda c: False), "15 min after the wait")
        self.assertNotIn("waited_at", gpu["queue"][0], "the next grant counts from its own promotion")

    def test_an_overdue_holder_with_no_worktree_and_no_pid_is_released(self):
        # Stage B's finding: a removed worktree's 30-min grant was still held two hours after it began,
        # because neither the session nor the process callback can answer for a tree that is gone.
        gpu = self.holder()
        notes = fleet.reclaim(gpu, at(12), lambda s: None, lambda c: None, None, lambda s: True)
        self.assertIsNone(gpu["holder"])
        self.assertTrue(notes and "no worktree and no --pid" in notes[0], notes)
        for now, gone, kw in ((at(12), None, {}), (at(12), False, {}), (at(12), True, {"pid": 4242}),
                              (at(10, 39), True, {})):  # unknown list, a tree that exists, a --pid claim, in grace
            gpu = self.holder(**kw)
            self.assertEqual(fleet.reclaim(gpu, now, lambda s: None, lambda c: None, None, lambda s: gone), [],
                             (now, gone, kw))
            self.assertIsNotNone(gpu["holder"])

    def test_a_requeued_sharer_goes_after_another_waiting_sharer(self):
        # Stage B's finding: the silent co-holder requeued by the ack timeout took its place back at once.
        share = {"kind": "correctness", "minutes": 120, "shareable": True}
        gpu = {"holder": {"slug": "busy", **share, "since": at(10).isoformat(), "grant_id": "g1",
                          "acked_at": at(10, 1).isoformat()},
               "co_holder": {"slug": "silent", **share, "since": at(10).isoformat(), "grant_id": "g2",
                             "promoted_at": at(10).isoformat(), "queued_at": at(9).isoformat()},
               "queue": [{"slug": "waiting", **share, "queued_at": at(9, 30).isoformat()}]}
        notes = fleet.reclaim(gpu, at(10, fleet.ACK_TIMEOUT_MINUTES), lambda s: True,
                              lambda c: c["slug"] == "busy")
        self.assertTrue(notes and notes[0].startswith("gpu-requeued silent:"), notes)
        fleet.promote(gpu, at(10, fleet.ACK_TIMEOUT_MINUTES), lambda e: True)
        self.assertEqual(gpu["co_holder"]["slug"], "waiting")
        self.assertEqual([e["slug"] for e in gpu["queue"]], ["silent"])
        fleet.gpu_release(gpu, "waiting", at(10, 30), usable=lambda e: True)
        self.assertEqual(gpu["co_holder"]["slug"], "silent", "and it gets the place once it is the only one")

    def test_a_re_claim_clears_the_requeue_mark(self):
        gpu = {"holder": {"slug": "other", "kind": "correctness", "minutes": 60, "since": at(10).isoformat()},
               "queue": [{"slug": "w", "kind": "correctness", "minutes": 30, "queued_at": at(9).isoformat(),
                          "requeued_at": at(10).isoformat()}]}
        fleet.gpu_claim(gpu, "w", "correctness", 30, at(10, 5))
        self.assertNotIn("requeued_at", gpu["queue"][0])


class IdleGrantIncidentsTest(unittest.TestCase):
    """The three 2026-12-18 incidents (testdata/gpu_idle_grants_2026-12-18.json), replayed."""

    @classmethod
    def setUpClass(cls):
        cls.cases = json.loads(IDLE_FIXTURE.read_text(encoding="utf-8"))

    def test_1759_no_grant_to_a_worktree_whose_round_cannot_start(self):
        case = self.cases["case_1759"]
        gpu = json.loads(json.dumps(case["gpu"]))
        slug = "kestrel-main-menu-settings-1759"
        usable = by_slug(case["live"], True)
        holder = gpu["holder"]["slug"]
        code, message = fleet.gpu_release(gpu, holder, t(case["release_at"]), usable=usable)
        self.assertEqual(code, 0, message)
        self.assertIsNone(gpu["holder"], "the 180-min grant went to a worktree nobody ran")
        self.assertEqual(gpu["queue"][0]["slug"], slug, "it keeps its place")
        # The next dispatch pass can start its D round: then, and only then, it is promoted.
        fleet.promote(gpu, t(case["found_at"]), lambda e: fleet.owner(e) == slug)
        self.assertEqual(gpu["holder"]["slug"], slug)

    def test_1759_the_dispatcher_promotes_only_what_it_can_start(self):
        case = self.cases["case_1759"]
        liveness = fleet.GpuLiveness("base", {}, live=[], launchable=set())
        with mock.patch.object(fleet.ws, "list_worktrees", lambda base: [
                mock.Mock(branch="feature/kestrel-main-menu-settings-1759", path="C:/repos/w1759")]):
            entry = case["gpu"]["queue"][0]
            self.assertFalse(liveness.usable(entry), "no session, and its D deferred for capacity")
            self.assertTrue(fleet.GpuLiveness("base", {}, live=[], launchable={entry["slug"]}).usable(entry))

    def test_2086_an_overdue_grant_with_an_idle_session_is_reclaimed_for_the_next(self):
        case = self.cases["case_2086"]
        gpu = json.loads(json.dumps(case["gpu"]))
        now = t(case["now"])
        notes = fleet.reclaim(gpu, now, by_slug(case["live"]), by_slug(case["gpu_process"], True))
        self.assertTrue(notes and notes[0].startswith("gpu-reclaimed crowd-near-cascade-shadows-2086"), notes)
        fleet.promote(gpu, now, by_slug(case["live"], True))
        self.assertEqual(gpu["holder"]["slug"], "cached-shadow-cascades-2091",
                         "promoted at 20:54, not at 21:30 when someone noticed")
        self.assertEqual(gpu["released"]["crowd-near-cascade-shadows-2086"], "491538006f2b4b97be424d31f29d5c91")

    def test_2070_2075_every_stage_that_claims_ends_with_the_claim_queued(self):
        import fleet_stages as st
        case = self.cases["case_2070_2075"]
        goals = st.stage_goals((Path(__file__).resolve().parents[2] / st.GOALS_FILE).read_text(encoding="utf-8"))
        for stage in case["stages"]:
            self.assertIn(case["goal_rule"], goals[stage], stage)
        self.assertIn("never by image name", goals["D"], "the round that runs GPU cells stops only its own PIDs")


class GpuLivenessTest(unittest.TestCase):
    TREES = [mock.Mock(branch="feature/a", path="C:/repos/a"), mock.Mock(branch="feature/b", path="C:/repos/b")]

    def liveness(self, live, ledger=None, **kw):
        stack = mock.patch.object(fleet.ws, "list_worktrees", lambda base: self.TREES)
        stack.start()
        self.addCleanup(stack.stop)
        return fleet.GpuLiveness("base", ledger or {}, live=live, **kw)

    def test_a_working_session_in_the_tree_counts_and_an_idle_finished_stage_does_not(self):
        ledger = {"stages": {"a": [{"stage": "A", "provider": "claude", "background": True, "session_id": "s1"}]}}
        busy = self.liveness([{"id": "s1", "status": "busy", "cwd": "C:/repos/a"}], ledger)
        self.assertTrue(busy.usable({"slug": "a"}))
        self.assertFalse(busy.usable({"slug": "b"}))
        handed = {"stages": {"a": [dict(ledger["stages"]["a"][0], ended="2026-12-18T10:00:00+00:00")]}}
        idle = self.liveness([{"id": "s1", "status": "idle", "cwd": "C:/repos/a"}], handed)
        self.assertFalse(idle.usable({"slug": "a"}), "a staged session idle after its handoff uses nothing")

    def test_a_side_claim_counts_for_its_worktree_and_me_always_counts(self):
        live = self.liveness([{"id": "x", "status": "busy", "cwd": "C:/repos/a"}], me="b")
        self.assertTrue(live.usable({"slug": "a-check", "for": "a"}))
        self.assertTrue(live.usable({"slug": "b"}))

    def test_a_claim_of_no_worktree_is_usable_only_while_its_pid_runs(self):
        # CodeRabbit on #2101: a hand claim whose caller had exited was granted on an empty session
        # list, and the box sat idle under it. Its own `gpu claim --wait` poll promotes it as `me`.
        live = self.liveness([])
        self.assertFalse(live.usable({"slug": "hand-check"}))
        self.assertTrue(live.usable({"slug": "hand-check", "pid": os.getpid(),
                                     "pid_start": fleet.process_start(os.getpid())}))
        self.assertFalse(live.usable({"slug": "hand-check", "pid": os.getpid(), "pid_start": "another-process"}))
        self.assertTrue(self.liveness([], me="hand-check").usable({"slug": "hand-check"}))

    def test_gone_is_known_only_from_a_read_worktree_list(self):
        live = self.liveness([])
        self.assertTrue(live.gone("hand-check"))
        self.assertFalse(live.gone("a"))
        with mock.patch.object(fleet.ws, "list_worktrees", side_effect=RuntimeError("git failed")):
            self.assertIsNone(fleet.GpuLiveness("base", {}, live=[]).gone("hand-check"))

    def test_an_unreadable_session_list_promotes_only_me_and_says_so(self):
        with mock.patch.object(fleet, "sessions", side_effect=RuntimeError("claude agents failed")):
            live = self.liveness(None, me="b")
            self.assertFalse(live.usable({"slug": "a"}))
            self.assertFalse(live.usable({"slug": "hand-check"}))
            self.assertTrue(live.usable({"slug": "b"}))
            self.assertIsNone(live.live_owner("a"), "unknown, so reclaim does nothing")
        self.assertEqual(live.notes(), ["gpu: live unknown: claude agents failed: no promotion beyond this "
                                        "worktree's own claim, no reclaim"])

    def test_the_claim_a_command_makes_is_its_callers_own(self):
        # PR #2101's pre-commit job: on a runner with no `claude` on PATH the session list is unknown,
        # and a claim made from outside any checkout (`me` None) was queued on an idle box (exit 3).
        with mock.patch.object(fleet, "sessions", side_effect=RuntimeError("`claude` is not on PATH")):
            live = self.liveness(None, claimant="pso")
            self.assertTrue(live.usable({"slug": "pso"}))
            self.assertFalse(live.usable({"slug": "pso", "for": "a"}), "a side claim for a worktree is that worktree's")
            self.assertFalse(live.usable({"slug": "hand-check"}))

    def test_a_claim_from_outside_a_checkout_is_granted_with_no_session_list(self):
        with tempfile.TemporaryDirectory() as tmp:
            args = fleet.build_parser().parse_args(["gpu", "claim", "pso", "--on", "pc", "--kind", "correctness",
                                                    "--minutes", "20"])
            with (mock.patch.object(fleet, "fleet_dir", return_value=Path(tmp)),
                  mock.patch.object(fleet, "current_slug", return_value=None),
                  mock.patch.object(fleet.ws, "list_worktrees", return_value=[mock.Mock(branch="feature/pso", path="C:/repos/pso")]),
                  mock.patch.object(fleet, "sessions", side_effect=RuntimeError("`claude` is not on PATH")),
                  mock.patch("sys.stdout", new_callable=io.StringIO) as out):
                self.assertEqual(fleet.cmd_gpu(args, "base", "o/r"), fleet.GPU_GRANTED, out.getvalue())
            self.assertIn("granted: pso holds the GPU", out.getvalue())

    def command(self, fdir: Path, *argv: str, me: str | None = None, live: list[dict] | None = None) -> tuple[int, str]:
        """`fleet.py gpu ...` in a fleet whose folder `OloEngine-zip` is on the branch feature/snow."""
        trees = [mock.Mock(branch=b, path=p) for b, p in (("feature/snow", "C:/repos/OloEngine-zip"),
                                                           ("feature/groom", "C:/repos/OloEngine-groom"))]
        out = io.StringIO()
        with (mock.patch.object(fleet, "fleet_dir", return_value=fdir), mock.patch.object(fleet, "current_slug", return_value=me),
              mock.patch.object(fleet.ws, "list_worktrees", return_value=trees), mock.patch.object(fleet, "sessions", return_value=live or []),
              mock.patch("sys.stdout", out), mock.patch("sys.stderr", out)):
            return fleet.cmd_gpu(fleet.build_parser().parse_args(["gpu", *argv]), "C:/repos/Base", "o/r"), out.getvalue()

    def test_a_claim_for_no_worktree_is_refused_with_the_right_slug(self):
        # 2026-12-23: `cp1-playtest-zip`, a folder on another branch, was passed over for hours, twice.
        def claim(fdir, slug, *more, **kw):
            return self.command(fdir, "claim", slug, "--on", "pc", "--kind", "correctness", "--minutes", "20", *more, **kw)
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            for slug, me, right in (("zip", "snow", "snow"), ("zip", None, "snow"), ("OloEngine-zip", None, "snow"), ("zip", "groom", "snow"), ("typo", "groom", "groom")):
                code, text = claim(fdir, slug, me=me)
                self.assertEqual(code, 1, text)
                self.assertIn(f"no worktree has the slug `{slug}`", text)
                self.assertIn(f"use `{right}`", text)
            code, text = claim(fdir, "typo", me="Base")
            self.assertEqual(code, 1)
            self.assertNotIn("use `", text, "the base checkout is no worktree of the fleet either")
            self.assertFalse((fdir / "ledger.json").exists(), "nothing was recorded")

            self.assertEqual(claim(fdir, "zip", "--pid", str(os.getpid()))[0], 0, "its process shows who uses it")
            self.assertEqual(self.command(fdir, "release", "zip")[0], 0)
            self.assertEqual(claim(fdir, "groom-check", me="groom")[0], 0, "a side claim of the caller's worktree")
            self.assertEqual(claim(fdir, "groom-check")[0], 0, "its renewal from elsewhere keeps the owner")
            ledger = fleet.load(fdir / "ledger.json", {})  # and when its reservation has run out unseen
            ledger["gpu"]["holder"].update(reserved_at=at(10).isoformat(), since=at(10).isoformat(), minutes=1)
            fleet.save(fdir / "ledger.json", ledger)
            live = [{"id": "s", "status": "busy", "cwd": "C:/repos/OloEngine-groom"}]
            self.assertEqual(claim(fdir, "groom-check", live=live)[0], 0)
            self.assertEqual(fleet.load(fdir / "ledger.json", {})["gpu"]["holder"]["for"], "groom")
            self.assertEqual(self.command(fdir, "release", "groom-check")[0], 0)
            self.assertEqual(claim(fdir, "check", "--for", "snow")[0], fleet.GPU_QUEUED, "accepted; snow has no session")

    def test_the_folder_with_exactly_that_name_is_the_better_guess(self):
        paths = {"snow": "C:/repos/OloEngine-cp1-zip", "package": "C:/repos/zip"}
        for order in (paths, dict(reversed(paths.items()))):
            self.assertIn("use `package`", fleet.no_worktree("zip", None, order))

    def test_asking_why_changes_no_claim(self):
        entry = {"slug": "a", "kind": "timing", "clock": "quiet", "minutes": 20, "blocked_since": at(1).isoformat(),
                 "passed_over": {"since": at(1).isoformat()}}
        before = json.dumps(entry)
        with mock.patch.object(fleet, "local_now", lambda: at(12)):  # not due any more: startable() drops blocked_since
            self.assertIn("no live session", self.liveness([]).why_unused(entry))
        self.assertEqual(json.dumps(entry), before)

        # A build that cannot be frozen: named here, unless a saved look has put it on the line already.
        for saved, why in (({"blocked_since": at(1).isoformat()}, None), ({}, "a build that cannot be frozen runs")):
            entry = {**{k: v for k, v in entry.items() if k != "blocked_since"}, **saved}
            with (mock.patch.object(fleet, "local_now", lambda: at(1, 5)), mock.patch.object(fleet.GpuLiveness, "clear", lambda *a: False)):
                self.assertEqual(self.liveness([]).why_unused(entry), why)

    def test_status_says_why_a_waiting_claim_was_passed_over(self):
        def queued(slug, **kw):
            return {"slug": slug, "kind": "correctness", "minutes": 20, "queued_at": at(10).isoformat(), **kw}
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            # `zip` and `snow` could have had the box that groom's release frees; `later` is not due.
            later = queued("later", not_before=(fleet.local_now() + timedelta(hours=2)).isoformat())
            gpu = {"holder": dict(queued("groom"), since=fleet.local_now().isoformat(), grant_id="g"),
                   "queue": [queued("zip"), queued("snow"), queued("groom-2", **{"for": "groom"}), later,
                             queued("snow-2", **{"for": "snow"})]}  # behind groom-2, so it lost nothing
            fleet.save(fdir / "ledger.json", {"holds": {}, "launches": {}, "gpu": gpu})
            _, text = self.command(fdir, "status")
            self.assertNotIn("PASSED OVER", text, "the box was never free for them")
            live = [{"id": "s", "status": "busy", "cwd": "C:/repos/OloEngine-groom"}]
            self.assertIn("groom-2 now holds it", self.command(fdir, "release", "groom", live=live)[1])
            _, text = self.command(fdir, "status", live=live)
            lines = {line.split()[2].rstrip(":"): line for line in text.splitlines() if line.startswith("queue ")}
            self.assertRegex(lines["zip"], r"PASSED OVER since 20\d\d-\d\d-\d\d \d\d:\d\d: no worktree has the slug `zip`.*: use `snow`")
            self.assertIn("no live session in its worktree, and its GPU round has not been started", lines["snow"])
            self.assertNotIn("PASSED OVER", lines["later"] + lines["snow-2"])

            both = live + [{"id": "t", "status": "busy", "cwd": "C:/repos/OloEngine-zip"}]
            _, text = self.command(fdir, "status", live=both)
            self.assertEqual(text.count("PASSED OVER"), 1, "snow's session is back: it is next, no longer passed over")
            again = fleet.load(fdir / "ledger.json", {})["gpu"]
            fleet.gpu_claim(again, "snow", "correctness", 20, fleet.local_now())
            self.assertNotIn("passed_over", next(e for e in again["queue"] if e["slug"] == "snow"), "claimed again: counted afresh")
            self.command(fdir, "release", "groom-2", live=both)
            holder = fleet.load(fdir / "ledger.json", {})["gpu"]["holder"]
            self.assertEqual((holder["slug"], holder.get("passed_over")), ("snow", None))

    def test_a_gpu_process_counts_by_its_worktree_or_a_ready_binary(self):
        procs = [(11, "C:\\repos\\a\\build-cached\\OloEngine\\tests\\Debug\\OloEngine-Tests.exe"),
                 (12, "D:/copies/OloEditor.exe")]
        with mock.patch.object(fleet, "gpu_processes", lambda: procs):
            live = self.liveness([])
            self.assertTrue(live.gpu_process({"slug": "a"}))
            self.assertFalse(live.gpu_process({"slug": "b"}))
            self.assertTrue(live.gpu_process({"slug": "b", "ready": ["D:\\copies\\OloEditor.exe"]}))
            self.assertIsNone(live.gpu_process({"slug": "nobody"}))
        with mock.patch.object(fleet, "gpu_processes", side_effect=RuntimeError("no pwsh")):
            self.assertIsNone(self.liveness([]).gpu_process({"slug": "a"}))

    def test_a_tree_named_like_another_is_not_inside_it(self):
        self.assertFalse(fleet.path_under("C:/repos/ab/x.exe", "C:/repos/a"))
        self.assertTrue(fleet.path_under("C:\\repos\\a\\x.exe", "C:/repos/a/"))


if __name__ == "__main__":
    unittest.main()
