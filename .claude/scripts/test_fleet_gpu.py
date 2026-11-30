"""Offline tests for the GPU ledger additions of #1890 (comment items 1, 2, 4-7) and the
ledger-compatibility contract: a running fleet keeps the old file, so the new code must read it.

    python -m unittest discover -s .claude/scripts -p "test_fleet*.py"
"""

from __future__ import annotations

import io
import json
import sys
import tempfile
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
            args = mock.Mock(gpu_cmd="status")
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
        args = mock.Mock(**kw)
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


if __name__ == "__main__":
    unittest.main()
