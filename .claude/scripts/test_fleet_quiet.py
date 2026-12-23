"""Tests for the quiet box of #2158: a timing claim's clock starts when its run can, builds stand
still only from then on, due runs share one quiet period, and an idle session blocks no round.

    python -m unittest discover -s .claude/scripts -p "test_fleet*.py"

The lock's half (freezing and resuming real processes) is in scripts/test_build_lock.py.
"""

from __future__ import annotations

import io
import json
import os
import sys
import tempfile
import time
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fleet  # noqa: E402
from test_fleet_stages import DispatchPassTest as _Pass  # noqa: E402  (its harness, not its tests)

run_dispatch_pass = _Pass.run_pass
del _Pass  # unittest would collect it here a second time
LOCAL = timezone(timedelta(hours=1))


def at(hour: int, minute: int = 0, day: int = 29) -> datetime:
    return datetime(2026, 11, day, hour, minute, tzinfo=LOCAL)


NIGHT = at(1)
OPEN, CONFIGURE, OLD = ({"held": True, "worktree": f"C:/repos/{n}", "pid": p, "pausable": ok, "pause_reason": why}
                        for n, p, ok, why in (("render", 11, True, ""), ("groom", 12, False, "its command is not a plain build"),
                                              ("legacy", 13, False, "its build-lock.ps1 is older than #2158")))


def frozen(slot: dict, grant: str) -> dict:
    return {**slot, "paused_grant": grant, "paused_for": "x", "paused_at": at(1).isoformat(), "paused_until": at(2).isoformat()}


def slug_at(path: str) -> str:
    return path.rsplit("/", 1)[-1]


def claim(gpu: dict, slug: str, minutes: int, now: datetime, **kw) -> dict:
    fleet.gpu_claim(gpu, slug, kw.pop("kind", "timing"), minutes, now, clocked=True, **kw)
    return next((h for h in fleet.holders(gpu) if h["slug"] == slug), None) or next(e for e in gpu["queue"] if e["slug"] == slug)


def start(gpu: dict, slug: str, now: datetime) -> tuple[int, str]:
    grant = next(h["grant_id"] for h in fleet.holders(gpu) if h["slug"] == slug)
    code, message = fleet.ask_quiet(gpu, slug, grant, now)
    return fleet.start_clock(gpu, slug, grant, now) if code == 0 else (code, message)


class ClockTest(unittest.TestCase):
    """On 2026-12-22 #2156's round got three grants and measured nothing: the minutes ran out while
    earlier builds finished."""

    def test_the_minutes_count_from_the_start_of_the_run(self):
        gpu = fleet.empty_gpu()
        h = claim(gpu, "x", 40, NIGHT)
        self.assertNotIn("quiet", gpu, "a grant alone holds no build off")
        self.assertEqual(start(gpu, "x", at(1, 35))[0], fleet.GPU_GRANTED)
        self.assertEqual(fleet.claim_end(h), at(2, 15), "all 40 minutes, 35 min after the grant")
        self.assertEqual(gpu["quiet"]["until"], at(2, 15).isoformat())
        self.assertEqual(h["since"], at(1, 35).isoformat(), "older scripts read since + minutes")

    def test_a_claim_that_has_not_started_is_never_overdue(self):
        gpu = fleet.empty_gpu()
        claim(gpu, "x", 10, NIGHT)
        self.assertEqual(fleet.reclaim(gpu, at(2), lambda s: True, lambda c: False, lambda c: True), [])
        self.assertFalse([r for r in fleet.gpu_standing(gpu, at(2)) if "overdue" in r])
        self.assertIn("its minutes have not started", fleet.gpu_lines(gpu, at(2))[0])

    def test_a_run_that_no_longer_fits_the_night_keeps_its_minutes_for_the_next(self):
        gpu = fleet.empty_gpu()
        claim(gpu, "x", 60, at(6, 55))
        code, message = start(gpu, "x", at(7, 5))
        self.assertEqual(code, fleet.GPU_REFUSED)
        self.assertIn("queued again", message)
        self.assertIsNone(gpu["holder"])
        self.assertNotIn("quiet", gpu)
        self.assertEqual([(e["slug"], e["minutes"], e.get("requeued_at")) for e in gpu["queue"]], [("x", 60, None)])

    def test_a_claim_renewed_or_let_go_while_the_builds_were_looked_at_starts_no_clock(self):
        # `gpu start` reads the build lock outside the ledger lock: anything can happen in between.
        def renew(gpu, kind, clocked):
            fleet.gpu_claim(gpu, "x", kind, 30, at(1, 1), clocked=clocked)

        def ask_again(gpu):  # the builds ran in between, and it all fits in one second: no time tells the requests apart
            for kind in ("correctness", "timing"):
                fleet.gpu_claim(gpu, "x", kind, 30, NIGHT, clocked=True)
            fleet.ask_quiet(gpu, "x", gpu["holder"]["grant_id"], NIGHT)

        for change, code in ((lambda gpu: renew(gpu, "correctness", True), fleet.GPU_NO_CLAIM),
                             (lambda gpu: renew(gpu, "timing", False), fleet.GPU_NO_CLAIM),
                             (lambda gpu: renew(gpu, "timing", True), fleet.GPU_QUEUED),
                             (lambda gpu: gpu.pop("quiet"), fleet.GPU_QUEUED),
                             (lambda gpu: gpu["quiet"].update(until=at(1, 1).isoformat()), fleet.GPU_QUEUED),
                             (ask_again, fleet.GPU_QUEUED)):
            gpu = fleet.empty_gpu()
            h = claim(gpu, "x", 30, NIGHT)
            fleet.ask_quiet(gpu, "x", h["grant_id"], NIGHT)
            asked = h["start_id"]
            change(gpu)
            before = json.dumps(gpu, sort_keys=True)
            self.assertEqual(fleet.start_clock(gpu, "x", h["grant_id"], at(1, 1), asked)[0], code)
            self.assertEqual(json.dumps(gpu, sort_keys=True), before, "no quiet_at, no quiet on another claim")

    def test_extending_moves_the_end_of_the_quiet_and_an_overrun_needs_a_new_start(self):
        gpu = fleet.empty_gpu()
        h = claim(gpu, "x", 10, NIGHT)
        start(gpu, "x", NIGHT)
        fleet.gpu_extend(gpu, "x", 30, at(1, 5))
        self.assertEqual(gpu["quiet"]["until"], at(1, 35).isoformat())
        fleet.settle_quiet(gpu, at(1, 36))
        self.assertNotIn("quiet", gpu, "past its end the builds go on")
        _, message = fleet.gpu_extend(gpu, "x", 20, at(1, 40))
        self.assertIn("gpu start x", message, "the box is not quiet any more: the run must not go on unnoticed")
        self.assertTrue(fleet.not_started(h))
        start(gpu, "x", at(1, 41))
        self.assertEqual(fleet.claim_end(h), at(2, 1))

    def test_a_reservation_between_chained_runs_keeps_the_builds_still_and_the_next_run_starts_afresh(self):
        gpu = fleet.empty_gpu()
        h = claim(gpu, "x", 30, NIGHT)
        start(gpu, "x", NIGHT)
        fleet.gpu_release(gpu, "x", at(1, 20), hold_for=10)
        self.assertEqual(gpu["quiet"]["until"], at(1, 30).isoformat())
        first = h["grant_id"]
        claim(gpu, "x", 30, at(1, 25))
        self.assertNotEqual(h["grant_id"], first)
        self.assertTrue(fleet.in_handover(gpu, at(1, 25)), "no build runs between the two")
        start(gpu, "x", at(1, 26))
        self.assertEqual(fleet.claim_end(h), at(1, 56))

    def test_a_renewal_as_correctness_lets_the_builds_go_on(self):
        gpu = fleet.empty_gpu()
        claim(gpu, "x", 30, NIGHT)
        start(gpu, "x", NIGHT)
        fleet.gpu_claim(gpu, "x", "correctness", 30, at(1, 5), clocked=True)
        self.assertNotIn("quiet", gpu)
        self.assertFalse(fleet.is_clocked(gpu["holder"]))

    def test_a_measuring_claim_handed_to_another_worktree_gets_only_the_minutes_it_asks_for(self):
        gpu = fleet.empty_gpu()
        h = claim(gpu, "x", 30, NIGHT, for_slug="a")
        start(gpu, "x", NIGHT)
        first = h["grant_id"]
        claim(gpu, "x", 30, at(1, 20), for_slug="a")
        self.assertEqual((h["minutes"], h["grant_id"]), (50, first), "the same run goes on: 30 min from now")
        claim(gpu, "x", 30, at(1, 20), for_slug="b")
        self.assertNotEqual(h["grant_id"], first)
        self.assertTrue(fleet.not_started(h))
        start(gpu, "x", at(1, 25))
        self.assertEqual(fleet.claim_end(h), at(1, 55), "not the 20 minutes of the run before as well")

    def test_a_killed_start_lets_the_builds_go_on(self):
        gpu = fleet.empty_gpu()
        h = claim(gpu, "x", 30, NIGHT)
        fleet.ask_quiet(gpu, "x", h["grant_id"], NIGHT)
        self.assertLessEqual(fleet.parse_time(gpu["quiet"]["until"]), NIGHT + timedelta(minutes=2))
        fleet.settle_quiet(gpu, at(1, 3))
        self.assertNotIn("quiet", gpu)
        self.assertNotIn("start_asked_at", h)

    def test_a_start_under_another_grant_or_of_an_old_claim_asks_for_nothing(self):
        gpu = fleet.empty_gpu()
        claim(gpu, "x", 30, NIGHT)
        self.assertEqual(fleet.ask_quiet(gpu, "x", "other", NIGHT)[0], fleet.GPU_NO_CLAIM)
        self.assertEqual(fleet.ask_quiet(gpu, "y", None, NIGHT)[0], fleet.GPU_NO_CLAIM)
        old = fleet.empty_gpu()
        fleet.gpu_claim(old, "x", "timing", 30, NIGHT)
        self.assertEqual(fleet.ask_quiet(old, "x", None, NIGHT)[0], fleet.GPU_REFUSED)
        self.assertFalse("quiet" in gpu or "quiet" in old)


class BatchTest(unittest.TestCase):
    def two(self) -> dict:
        gpu = fleet.empty_gpu()
        claim(gpu, "a", 20, NIGHT)
        claim(gpu, "b", 20, NIGHT)
        fleet.gpu_claim(gpu, "sweep", "correctness", 60, NIGHT)
        start(gpu, "a", NIGHT)
        return gpu

    def test_two_due_runs_share_one_quiet_period(self):
        gpu = self.two()
        # b's worktree has no session, so the release cannot promote it: the dispatcher will.
        fleet.gpu_release(gpu, "a", at(1, 15), usable=lambda e: e["slug"] != "b")
        self.assertEqual((gpu["quiet"]["handover"], gpu["quiet"]["slug"]), (True, "b"))
        self.assertIsNone(gpu["holder"], "the correctness claim does not slip in between")
        self.assertIn("builds stand still for b", "\n".join(fleet.gpu_lines(gpu, at(1, 16))))
        fleet.promote(gpu, at(1, 17), lambda e: True)
        self.assertEqual(gpu["holder"]["slug"], "b")
        self.assertTrue(fleet.in_handover(gpu, at(1, 17)))
        start(gpu, "b", at(1, 18))
        self.assertEqual(gpu["quiet"]["until"], at(1, 38).isoformat())
        fleet.gpu_release(gpu, "b", at(1, 30))
        self.assertNotIn("quiet", gpu)
        self.assertEqual(gpu["holder"]["slug"], "sweep")

    def test_the_gap_is_bounded(self):
        gpu = self.two()
        fleet.gpu_release(gpu, "a", at(1, 15), usable=lambda e: False)
        for minute in range(16, 25):
            fleet.promote(gpu, at(1, minute), lambda e: False)
            self.assertEqual(gpu["quiet"]["until"], at(1, 25).isoformat(), "looking at it never extends it")
        fleet.promote(gpu, at(1, 25), lambda e: e["slug"] == "sweep")
        self.assertNotIn("quiet", gpu)
        self.assertEqual(gpu["holder"]["slug"], "sweep")

    def test_a_crashed_run_hands_over_too(self):
        gpu = self.two()
        gpu["holder"].update(pid=1, pid_start="1")
        fleet.expire(gpu, at(1, 10), lambda pid, s: False)
        fleet.promote(gpu, at(1, 10), lambda e: False)
        self.assertTrue(fleet.in_handover(gpu, at(1, 10)))

    def test_no_gap_for_a_claim_that_is_not_due_old_or_unanswered(self):
        for change in ({"not_before": at(4).isoformat()}, {"clock": None}, {"requeued_at": at(0).isoformat()}):
            gpu = self.two()
            gpu["queue"][0].update(change)
            fleet.gpu_release(gpu, "a", at(1, 15), usable=lambda e: False)
            self.assertNotIn("quiet", gpu, change)

    def test_a_next_run_that_has_to_wait_for_a_build_gets_no_gap(self):
        # b's own build, frozen for a, is one b waits for: held frozen for b, neither would ever end.
        for clear, quiet, holder in ((lambda e: e["slug"] != "b", None, "sweep"), (lambda e: True, "b", None)):
            gpu = self.two()
            fleet.gpu_release(gpu, "a", at(1, 15), usable=lambda e: e["slug"] == "sweep", clear=clear)
            self.assertEqual((gpu.get("quiet") or {}).get("slug"), quiet)
            self.assertEqual((gpu["holder"] or {}).get("slug"), holder, "a ready correctness claim takes the box")
        fleet.promote(gpu, at(1, 16), lambda e: e["slug"] == "sweep", clear=lambda e: False)  # its build started since
        self.assertEqual((gpu.get("quiet"), gpu["holder"]["slug"]), (None, "sweep"))

    def test_the_gap_ends_when_the_box_goes_to_an_older_worktrees_claim(self):
        # That claim waits for running builds to end: frozen for the clocked claim behind it, they never would.
        gpu = fleet.empty_gpu()
        claim(gpu, "a", 20, NIGHT)
        fleet.gpu_claim(gpu, "old", "timing", 20, NIGHT)
        claim(gpu, "c", 20, NIGHT)
        start(gpu, "a", NIGHT)
        fleet.gpu_release(gpu, "a", at(1, 15), usable=lambda e: True, clear=lambda e: True)
        self.assertEqual((gpu["holder"]["slug"], gpu.get("quiet")), ("old", None))
        fleet.promote(gpu, at(1, 16), lambda e: True, clear=lambda e: True)
        self.assertNotIn("quiet", gpu)

    def test_a_handover_to_a_claim_that_leaves_lets_the_builds_go_on(self):
        gpu = self.two()
        fleet.gpu_release(gpu, "a", at(1, 15), usable=lambda e: False)
        fleet.gpu_release(gpu, "b", at(1, 16), usable=lambda e: e["slug"] == "sweep")
        self.assertNotIn("quiet", gpu, "b withdrew, and no later command may come")
        self.assertEqual(gpu["holder"]["slug"], "sweep")

        day, gpu = at(12), fleet.empty_gpu()  # due only by the owner's override, which he closes
        fleet.open_window(gpu, at(15), "owner", day)
        claim(gpu, "a", 20, day)
        claim(gpu, "b", 20, day)
        start(gpu, "a", day)
        fleet.gpu_release(gpu, "a", at(12, 15), usable=lambda e: False)
        self.assertTrue(fleet.in_handover(gpu, at(12, 16)))
        fleet.gpu_command(gpu, mock.Mock(gpu_cmd="window", close=True), at(12, 16), {}, lambda e: False)
        self.assertNotIn("quiet", gpu)

        gpu = self.two()  # b holds, and its round could not be launched
        fleet.gpu_release(gpu, "a", at(1, 15), usable=lambda e: e["slug"] == "b")
        fleet.requeue_grant(gpu, "b", gpu["holder"]["grant_id"], at(1, 16), "launch refused")
        self.assertNotIn("quiet", gpu)

    def test_the_gap_ends_when_the_next_run_would_no_longer_fit_and_names_its_worktree(self):
        gpu = fleet.empty_gpu()
        claim(gpu, "a", 35, at(7))
        claim(gpu, "b", 25, at(7), for_slug="tree")
        start(gpu, "a", at(7))
        fleet.gpu_release(gpu, "a", at(7, 30), usable=lambda e: False)
        self.assertEqual((gpu["quiet"]["until"], gpu["quiet"]["for"]), (at(7, 35).isoformat(), "tree"))

    def test_the_gap_follows_the_run_that_is_next_now(self):
        # b (10 min) is first in the queue; c (50 min) must start by 07:10 and belongs to another worktree.
        def handed_over(usable) -> dict:
            gpu = fleet.empty_gpu()
            claim(gpu, "a", 20, at(6, 50))
            claim(gpu, "b", 10, at(6, 50))
            claim(gpu, "c", 50, at(6, 50), for_slug="tree")
            start(gpu, "a", at(6, 50))
            fleet.gpu_release(gpu, "a", at(7, 5), usable=usable)
            return gpu
        c_next = {"slug": "c", "for": "tree", "grant": None, "handover": True, "until": at(7, 10).isoformat(),
                  "limit": at(7, 15).isoformat()}

        gpu = handed_over(lambda e: e["slug"] == "c")  # b has no session: c takes the box
        self.assertEqual((gpu["holder"]["slug"], gpu["quiet"]), ("c", c_next))
        fleet.drop_quiet(gpu, "c", gpu["holder"]["grant_id"])  # `gpu start c` met a build that cannot be frozen
        self.assertNotIn("quiet", gpu, "the other builds go on")

        gpu = handed_over(lambda e: False)
        self.assertEqual((gpu["quiet"]["slug"], gpu["quiet"]["until"]), ("b", at(7, 15).isoformat()))
        fleet.gpu_release(gpu, "b", at(7, 6), usable=lambda e: False)
        self.assertEqual(gpu["quiet"], c_next, "b withdrew")

        gpu = handed_over(lambda e: False)
        fleet.promote(gpu, at(7, 6), lambda e: False, clear=lambda e: e["slug"] != "b")  # b's worktree builds since
        self.assertEqual(gpu["quiet"], c_next)

    def test_a_gap_that_moves_to_another_run_is_not_renewed(self):
        gpu = fleet.empty_gpu()
        for slug in "abcd":
            claim(gpu, slug, 20, NIGHT, for_slug="tree" if slug == "b" else None)
        start(gpu, "a", NIGHT)
        fleet.gpu_release(gpu, "a", at(1, 15), usable=lambda e: False)
        for minute, gone, then in ((18, "b", "c"), (24, "c", "d")):
            fleet.gpu_release(gpu, gone, at(1, minute), usable=lambda e: False)
            self.assertEqual((gpu["quiet"]["slug"], gpu["quiet"]["until"]), (then, at(1, 25).isoformat()))
            self.assertNotIn("for", gpu["quiet"])
        fleet.promote(gpu, at(1, 25), lambda e: False)
        self.assertNotIn("quiet", gpu)

    def stale_start(self, gpu: dict, now: datetime) -> dict:
        """a's session runs its start command once more, after its claim is gone. The ledger it leaves."""
        with tempfile.TemporaryDirectory() as tmp:
            fleet.save(Path(tmp) / "ledger.json", {"holds": {}, "launches": {}, "gpu": gpu})
            with mock.patch.object(fleet, "local_now", lambda: now), mock.patch("sys.stderr", io.StringIO()):
                self.assertEqual(fleet.start_run(Path(tmp), "base", "a", "gone", 0), fleet.GPU_NO_CLAIM)
            return fleet.load(Path(tmp) / "ledger.json", {})["gpu"]

    def test_a_command_that_does_not_know_the_builds_freezes_none_for_a_claim_that_has_to_wait(self):
        # c's last start (07:07) is over, and b, still due, waits for its own worktree's build.
        gpu = fleet.empty_gpu()
        claim(gpu, "a", 20, at(6, 50))
        claim(gpu, "b", 10, at(6, 50))
        claim(gpu, "c", 53, at(6, 50))
        start(gpu, "a", at(6, 50))
        measuring = json.loads(json.dumps(gpu))
        fleet.gpu_release(gpu, "a", at(7, 5), usable=lambda e: False, clear=lambda e: e["slug"] != "b")
        self.assertEqual((gpu["quiet"]["slug"], gpu["quiet"]["until"]), ("c", at(7, 7).isoformat()))
        self.assertNotIn("quiet", self.stale_start(gpu, at(7, 8)))

        measuring["holder"] = None  # a's process died, and its start command is the first to see it
        self.assertNotIn("quiet", self.stale_start(measuring, at(7, 5)))

    def test_the_gap_counts_from_the_end_of_a_reservation_nobody_saw_end(self):
        for seen, until in ((at(1, 35), at(1, 40).isoformat()), (at(1, 40), None)):
            gpu = self.two()
            fleet.gpu_release(gpu, "a", at(1, 20), hold_for=10)
            fleet.expire(gpu, seen, lambda pid, s: True)
            fleet.promote(gpu, seen, lambda e: False, clear=lambda e: True)
            self.assertEqual((gpu.get("quiet") or {}).get("until"), until)

    def test_a_reservation_taken_back_while_its_own_worktree_builds_lets_the_others_go_on(self):
        for clear, frozen_on in ((True, True), (False, False)):
            gpu = fleet.empty_gpu()
            claim(gpu, "a", 20, NIGHT)
            start(gpu, "a", NIGHT)
            fleet.gpu_release(gpu, "a", at(1, 15), hold_for=20)
            args = mock.Mock(gpu_cmd="extend", slug="a", minutes=30, grant=None)
            self.assertEqual(fleet.gpu_command(gpu, args, at(1, 20), {}, None, lambda e: clear)[0], 0)
            self.assertEqual("quiet" in gpu, frozen_on)

    def test_a_command_that_does_not_know_the_builds_keeps_the_gaps_run(self):
        # b (53 min, last start 07:07) is first but has to wait for its own worktree's build, so c is next.
        gpu = fleet.empty_gpu()
        claim(gpu, "a", 20, at(6, 50))
        claim(gpu, "b", 53, at(6, 50))
        claim(gpu, "c", 10, at(6, 50))
        start(gpu, "a", at(6, 50))
        fleet.gpu_release(gpu, "a", at(7, 5), usable=lambda e: False, clear=lambda e: e["slug"] != "b")
        c_next = dict(gpu["quiet"])
        self.assertEqual((c_next["slug"], c_next["until"]), ("c", at(7, 15).isoformat()))
        gpu = self.stale_start(gpu, at(7, 6))
        self.assertEqual(gpu["quiet"], c_next)
        gone = json.loads(json.dumps(gpu))
        gone["queue"] = [e for e in gone["queue"] if e["slug"] == "b"]
        self.assertNotIn("quiet", self.stale_start(gone, at(7, 6)), "b may have to wait: nobody looked")

        # b's build ended: b is next, to its own last start. When it leaves, c has the gap's whole time again.
        fleet.promote(gpu, at(7, 6), lambda e: False, clear=lambda e: True)
        self.assertEqual((gpu["quiet"]["slug"], gpu["quiet"]["until"]), ("b", at(7, 7).isoformat()))
        fleet.promote(gpu, at(7, 8), lambda e: False, clear=lambda e: True)
        self.assertEqual(gpu["quiet"], c_next)

    def test_a_run_that_never_started_hands_nothing_over(self):
        gpu = fleet.empty_gpu()
        h = claim(gpu, "a", 20, NIGHT)
        claim(gpu, "b", 20, NIGHT)
        fleet.ask_quiet(gpu, "a", h["grant_id"], NIGHT)
        fleet.gpu_release(gpu, "a", at(1, 1), usable=lambda e: False)
        self.assertNotIn("quiet", gpu, "builds would stand still with nothing measured yet")


class ReclaimClockedTest(unittest.TestCase):
    def test_an_acknowledged_grant_that_starts_nothing_goes_back(self):
        gpu = fleet.empty_gpu()
        claim(gpu, "x", 30, NIGHT)["acked_at"] = NIGHT.isoformat()
        self.assertEqual(fleet.reclaim(gpu, at(1, 14), lambda s: True, lambda c: False), [])
        notes = fleet.reclaim(gpu, at(1, 15), lambda s: True, lambda c: False)
        self.assertIn("started no run in 15 min", notes[0])
        self.assertEqual(gpu["queue"][0]["slug"], "x")

    def test_waiting_for_a_build_does_not_count_and_a_gpu_process_has_an_hour(self):
        gpu = fleet.empty_gpu()
        claim(gpu, "x", 30, NIGHT)
        self.assertEqual(fleet.reclaim(gpu, at(1, 40), lambda s: True, lambda c: False, lambda c: True), [])
        self.assertEqual(fleet.reclaim(gpu, at(1, 50), lambda s: True, lambda c: False, lambda c: False), [], "10 min since")
        self.assertEqual(fleet.reclaim(gpu, at(2, 30), lambda s: True, lambda c: True, lambda c: False), [])
        self.assertTrue(fleet.reclaim(gpu, at(2, 41), lambda s: True, lambda c: True, lambda c: False))

    def test_a_run_that_waited_too_long_for_the_window_leaves_the_box(self):
        # Waiting for a build used to keep the grant without a limit, into the day.
        gpu = fleet.empty_gpu()
        claim(gpu, "x", 30, at(7, 25))
        self.assertEqual(fleet.reclaim(gpu, at(7, 30), lambda s: True, lambda c: False, lambda c: True), [])
        notes = fleet.reclaim(gpu, at(7, 31), lambda s: True, lambda c: False, lambda c: True)
        self.assertIn("would run past 08:00", notes[0])
        self.assertIsNone(gpu["holder"])
        self.assertEqual((gpu["queue"][0]["minutes"], gpu["queue"][0].get("requeued_at")), (30, None))

    def test_a_crashed_run_is_released_long_before_its_end(self):
        gpu = fleet.empty_gpu()
        claim(gpu, "x", 180, NIGHT)
        start(gpu, "x", NIGHT)
        self.assertEqual(fleet.reclaim(gpu, at(1, 10), lambda s: False, lambda c: False), [], "seen once: between two cells")
        self.assertEqual(fleet.reclaim(gpu, at(1, 12), lambda s: False, lambda c: True), [], "a process runs again")
        self.assertEqual(fleet.reclaim(gpu, at(1, 20), lambda s: False, lambda c: False), [])
        notes = fleet.reclaim(gpu, at(1, 25), lambda s: False, lambda c: False)
        self.assertIn("builds go on", notes[0])
        fleet.promote(gpu, at(1, 25))
        self.assertNotIn("quiet", gpu)

    def test_a_live_session_or_an_unknown_one_keeps_it(self):
        for live, proc in ((True, False), (None, False), (False, None)):
            gpu = fleet.empty_gpu()
            claim(gpu, "x", 180, NIGHT)
            start(gpu, "x", NIGHT)
            for minute in (10, 30):
                self.assertEqual(fleet.reclaim(gpu, at(1, minute), lambda s: live, lambda c: proc), [], (live, proc))


class WaitingClaimTest(unittest.TestCase):
    """Part 3: from 2026-12-15 on, 59 builds waited 36 hours for timing claims that could not start."""

    def test_which_builds_a_run_waits_for(self):
        gpu = fleet.empty_gpu()
        h = claim(gpu, "x", 30, NIGHT)
        own = {**OPEN, "worktree": "C:/repos/x", "pid": 14}
        slots = [OPEN, CONFIGURE, OLD, own, {**CONFIGURE, "name": "slot1"}, {"held": False}]
        self.assertEqual([s["pid"] for s in fleet.builds_ahead(h, slots, slug_at)], [12, 13, 14], "an exclusive build counts once")
        fleet.ask_quiet(gpu, "x", h["grant_id"], NIGHT)
        still = frozen(OPEN, h["grant_id"])
        self.assertEqual(fleet.builds_ahead(h, [still], slug_at), [])
        for slot in (OPEN, frozen(OPEN, "another")):
            self.assertEqual(len(fleet.builds_ahead(h, [slot], slug_at)), 1, "asked, but not frozen for this grant")
        self.assertEqual([s["pid"] for s in fleet.cannot_freeze(h, fleet.builds_ahead(h, slots, slug_at))], [12, 13, 14])

    def test_it_stays_queued_behind_a_build_that_cannot_be_frozen_and_takes_the_box_after_15_min(self):
        entry = {"slug": "x", "kind": "timing", "clock": "quiet", "minutes": 30}
        self.assertFalse(fleet.may_start(entry, True, NIGHT))
        self.assertFalse(fleet.may_start(entry, True, at(1, 14)))
        self.assertTrue(fleet.may_start(entry, True, at(1, 15)))
        self.assertTrue(fleet.may_start(entry, False, at(1, 16)))
        self.assertNotIn("blocked_since", entry)

    def liveness(self, gpu: dict, slots, now=NIGHT):
        live = fleet.GpuLiveness("base", {"gpu": gpu}, live=[], me="x")
        live._paths = {}
        live._read.add("paths")
        for name, value in (("local_now", lambda: now), ("live_slots", lambda base: slots)):
            patcher = mock.patch.object(fleet, name, value)
            patcher.start()
            self.addCleanup(patcher.stop)
        return live

    def test_the_box_stays_usable_for_a_correctness_claim_meanwhile(self):
        for slots, holder in ((([OPEN], None, slug_at), "x"), (([CONFIGURE], None, slug_at), "sweep"),
                              ((None, "pwsh failed", None), "sweep")):
            gpu = fleet.empty_gpu()
            gpu["queue"] = [{"slug": "x", "kind": "timing", "clock": "quiet", "minutes": 30, "queued_at": NIGHT.isoformat()},
                            {"slug": "sweep", "kind": "correctness", "minutes": 30, "queued_at": NIGHT.isoformat()}]
            live = self.liveness(gpu, slots)
            live.launchable = {"sweep"}
            fleet.promote(gpu, NIGHT, live.usable)
            self.assertEqual(gpu["holder"]["slug"], holder)

    def test_a_claim_that_is_not_due_reads_no_lock(self):
        # Nor does last night's wait count in the next one.
        entry = {"slug": "x", "kind": "timing", "clock": "quiet", "minutes": 30, "blocked_since": at(7, 20).isoformat()}
        live = self.liveness(fleet.empty_gpu(), ([CONFIGURE], None, slug_at), now=at(12))
        self.assertTrue(live.startable(entry))
        self.assertNotIn("blocked_since", entry)

    def test_the_dispatcher_starts_the_round_while_builds_that_can_be_frozen_run(self):
        gpu = fleet.empty_gpu()
        h = claim(gpu, "x", 30, NIGHT)
        for slots, grant in (([OPEN], h["grant_id"]), ([OPEN, OLD], None)):
            with mock.patch.object(fleet, "live_slots", lambda base, s=slots: (s, None, slug_at)):
                view = fleet.gpu_claim_view("base", gpu, "x", set(), at(5), "timing")  # hours later: not "ran out"
            self.assertEqual((view["gpu_grant"], view["gpu_start"]), (grant, True))
        text = fleet.st.gpu_event("g", True, claim="x", kind="timing", start=True)[0][1]
        self.assertIn("start `fleet.py gpu start x --grant g`", text)
        self.assertNotIn("gpu ack", text)
        self.assertIn("gpu ack x --grant g", fleet.st.gpu_event("g", True, claim="x", kind="timing")[0][1], "an older worktree")

    def test_a_claim_keeps_the_old_rules_when_its_worktree_has_no_gpu_start(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertFalse(fleet.supports_start(tmp))
            scripts = Path(tmp) / ".claude" / "scripts"
            scripts.mkdir(parents=True)
            (scripts / "fleet_gpu.py").write_text("def promote(): ...\n", encoding="utf-8")
            self.assertFalse(fleet.supports_start(tmp))
        self.assertTrue(fleet.supports_start(str(Path(fleet.__file__).resolve().parents[2])))
        self.assertTrue(fleet.supports_start(None))


class StartRunTest(unittest.TestCase):
    """`fleet.py gpu start` against a scripted build lock."""

    def run_start(self, *looks, wait=0.0, kind="timing", clocked=True, now=at(1, 20), during=None, clock=None):
        """`looks`: what the lock shows, look by look (the last one repeats); a callable gets the grant.
        `during(gpu, look number)`: another command's change to the ledger while the lock is read."""
        with tempfile.TemporaryDirectory() as tmp:
            fdir = Path(tmp)
            gpu = fleet.empty_gpu()
            fleet.gpu_claim(gpu, "x", kind, 30, min(now, NIGHT), clocked=clocked)
            grant = gpu["holder"]["grant_id"]
            fleet.save(fdir / "ledger.json", {"holds": {}, "launches": {}, "gpu": gpu})
            self.asked = []
            left = list(looks)

            def live_slots(base):
                self.asked.append(bool(fleet.load(fdir / "ledger.json", {})["gpu"].get("quiet")))
                if during is not None:
                    ledger = fleet.load(fdir / "ledger.json", {})
                    during(ledger["gpu"], len(self.asked))
                    fleet.save(fdir / "ledger.json", ledger)
                look = left.pop(0) if len(left) > 1 else left[0]
                return ([s(grant) if callable(s) else s for s in look], None, slug_at) if look is not None else (None, "no pwsh", None)
            out, err = io.StringIO(), io.StringIO()
            with (mock.patch.object(fleet, "local_now", lambda: now), mock.patch.object(fleet, "live_slots", live_slots),
                  mock.patch.object(fleet.time, "monotonic", clock or time.monotonic),
                  mock.patch("sys.stdout", out), mock.patch("sys.stderr", err)):
                code = fleet.start_run(fdir, "base", "x", grant, wait, poll=0, sleep=lambda s: None)
            return code, out.getvalue() + err.getvalue(), fleet.load(fdir / "ledger.json", {})["gpu"]

    def test_builds_are_asked_and_the_clock_starts_once_they_stand_still(self):
        code, text, gpu = self.run_start([OPEN], [OPEN], [lambda g: frozen(OPEN, g)], wait=1)
        self.assertEqual(code, 0, text)
        self.assertEqual(self.asked, [False, True, True])
        self.assertIn("paused: render's build (pid 11)", text)
        self.assertEqual((gpu["holder"]["since"], gpu["quiet"]["until"]), (at(1, 20).isoformat(), at(1, 50).isoformat()))

    def test_a_free_box_starts_at_once_after_a_second_look(self):
        code, text, _ = self.run_start([])
        self.assertEqual((code, self.asked), (0, [False, True]), text)

    def test_a_build_that_cannot_be_frozen_is_waited_for_without_freezing_the_others(self):
        code, text, gpu = self.run_start([OPEN, CONFIGURE])
        self.assertEqual(code, fleet.GPU_QUEUED)
        self.assertIn("groom: cannot be frozen, its command is not a plain build", text)
        self.assertIn("No minute of the claim is used", text)
        self.assertEqual(self.asked, [False])
        self.assertNotIn("quiet", gpu)
        self.assertEqual(gpu["holder"]["slug"], "x")

    def test_a_build_that_never_freezes_ends_the_request(self):
        code, _, gpu = self.run_start([OPEN])
        self.assertEqual(code, fleet.GPU_QUEUED)
        self.assertNotIn("quiet", gpu, "the builds go on")

    def test_an_unreadable_lock_is_not_a_quiet_box(self):
        code, text, _ = self.run_start(None)
        self.assertEqual(code, fleet.GPU_QUEUED)
        self.assertIn("running builds unknown", text)

    def test_a_claim_renewed_as_correctness_meanwhile_is_not_told_to_start(self):
        def renew(at_look):
            return lambda gpu, look: fleet.gpu_claim(gpu, "x", "correctness", 30, at(1, 20), clocked=True) if look == at_look else None
        for look in (2, 1):  # in the last look before the clock, and earlier; before the first: test_other_claims
            code, text, gpu = self.run_start([], wait=1, during=renew(look))
            self.assertEqual(code, fleet.GPU_NO_CLAIM, text)
            self.assertIn("measures nothing", text)
            self.assertFalse("quiet" in gpu or "quiet_at" in gpu["holder"])

    def test_a_request_that_lapsed_during_the_look_is_made_again(self):
        def lapse(gpu, look):
            if look == 2:
                fleet.drop_quiet(gpu, "x", gpu["holder"]["grant_id"])
        code, text, gpu = self.run_start([], wait=1, during=lapse)
        self.assertEqual((code, self.asked), (0, [False, True, True]), text)
        self.assertEqual(gpu["quiet"]["grant"], gpu["holder"]["grant_id"])

    def test_a_start_that_no_longer_fits_asks_no_build_to_stand_still(self):
        code, text, gpu = self.run_start([OPEN], wait=1, now=at(7, 40), during=lambda gpu, look: self.fail("it looked at the builds"))
        self.assertEqual(code, fleet.GPU_REFUSED, text)
        self.assertEqual((gpu["holder"], gpu["queue"][0]["slug"]), (None, "x"))

    def test_a_handed_over_quiet_is_not_kept_for_a_start_that_has_to_wait(self):
        def handover(gpu, look):
            if look == 1:
                gpu["quiet"] = {"slug": "x", "grant": None, "handover": True, "until": at(1, 30).isoformat(),
                                "limit": at(1, 30).isoformat()}
        ticks = iter(range(0, 10_000, 5))
        code, _, _ = self.run_start([CONFIGURE], wait=1, during=handover, clock=lambda: float(next(ticks)))
        self.assertEqual(code, fleet.GPU_QUEUED)
        self.assertEqual((self.asked[1], self.asked[-1]), (True, False), "the other builds went on before it gave up")

    def test_other_claims(self):
        code, text, _ = self.run_start([OPEN], kind="correctness")
        self.assertEqual(code, fleet.GPU_NO_CLAIM, "a timing round whose claim was renewed before it started must not measure")
        self.assertIn("measures nothing", text)
        self.assertEqual(self.run_start([], clocked=False)[0], 0)
        self.assertEqual(self.run_start([OPEN], clocked=False)[0], fleet.GPU_QUEUED, "an old claim freezes nothing, so it waits")

    def test_an_old_claim_that_ended_during_the_look_is_not_told_to_start(self):
        def let_go(gpu, look):
            fleet.gpu_release(gpu, "x", at(1, 20))
            fleet.gpu_claim(gpu, "y", "correctness", 30, at(1, 20))
        code, text, gpu = self.run_start([], clocked=False, wait=1, during=let_go)
        self.assertEqual((code, gpu["holder"]["slug"]), (fleet.GPU_NO_CLAIM, "y"), text)
        self.assertNotIn("granted", text)
        code, text, _ = self.run_start([], clocked=False, now=at(1, 40))
        self.assertEqual(code, fleet.GPU_QUEUED, "its 30 minutes were over at 01:30: " + text)
        self.assertIn("ended at 01:30", text)

    def test_an_old_claim_renewed_during_the_look_gets_its_quiet_start(self):
        def renew(gpu, look):
            if look == 1:  # by a current fleet.py: the same grant, but its minutes count from `gpu start` now
                fleet.gpu_claim(gpu, "x", "timing", 30, at(1, 20), clocked=True)
        code, text, gpu = self.run_start([], clocked=False, wait=1, during=renew)
        self.assertEqual(code, 0, text)
        self.assertEqual((gpu["holder"].get("quiet_at"), gpu["quiet"]["until"]), (at(1, 20).isoformat(), at(1, 50).isoformat()))


class IdleSessionTest(unittest.TestCase):
    """Part 5: an idle session in the worktree made the dispatcher wait beside a granted round."""

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.tree = Path(temporary.name) / "tree"
        self.tree.mkdir()
        self.projects = Path(temporary.name) / "projects"
        folder = self.projects / fleet.project_dir_name(str(self.tree))
        folder.mkdir(parents=True)
        self.transcript = folder / "abcd1234-0000.jsonl"
        self.transcript.write_text("{}\n", encoding="utf-8")
        patcher = mock.patch.object(fleet, "CLAUDE_PROJECTS", self.projects)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.session = {"id": "abcd1234", "sessionId": "abcd1234-0000", "kind": "background", "status": "idle", "cwd": str(self.tree)}

    def state(self, status="done", holds="gpu pc timing", idle_minutes=30):
        (self.tree / "STATE.md").write_text(f"# STATE: x\n\nstage: D\nstatus: {status}\nnext: D\nhead: {'a' * 40}\n"
                                            f"holds: {holds}\npr: 7\n", encoding="utf-8")
        old = time.time() - idle_minutes * 60
        os.utime(self.transcript, (old, old))

    def owns(self, **session) -> bool:
        return fleet.session_owns_tree({**self.session, **session}, [], str(self.tree))

    def test_a_finished_idle_session_does_not_own_the_worktree(self):
        self.state()
        self.assertFalse(self.owns())

    def test_every_doubt_keeps_it(self):
        self.state()
        self.assertTrue(self.owns(status="busy"))
        self.assertTrue(self.owns(sessionId="unknown-0000"), "no transcript, no proof that it is idle for long")
        self.assertTrue(fleet.session_owns_tree(self.session, []), "asked without a worktree: as before")
        for state in ({"status": "working"}, {"status": "blocked"}, {"holds": "none"}, {"idle_minutes": 2}):
            self.state(**state)
            self.assertTrue(self.owns(), state)

    def test_a_background_session_is_ended_and_an_interactive_one_left_alone(self):
        self.state()
        stops = []
        with (mock.patch.object(fleet, "claude_exe", lambda: "claude"),
              mock.patch.object(fleet, "claude_command", lambda cmd, timeout: stops.append(cmd) or mock.Mock(returncode=0))):
            lines = fleet.stop_idle_sessions("x", [self.session, {**self.session, "id": "ffff0000", "kind": "interactive"},
                                                   {**self.session, "status": "busy"}], [], str(self.tree))
        self.assertEqual(stops, [["claude", "stop", "abcd1234"]])
        self.assertEqual(len(lines), 2)
        self.assertIn("runs beside it", lines[1])


class DispatcherPassTest(unittest.TestCase):
    """The same rules through a whole applied pass, with only the launch, the lock and the clock faked."""

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.trees = {}
        for slug, kind in (("x", "timing"), ("y", "correctness")):
            tree = self.root / slug
            tree.mkdir()
            (tree / "STATE.md").write_text(f"stage: A\nstatus: done\nnext: B\nhead: {'a' * 40}\nholds: gpu pc {kind}\n", encoding="utf-8")
            self.trees[slug] = {"kind": "feature", "path": str(tree)}
        self.launched = []

    def launch(self, base, fdir, slug, worktree, stage, provider, model, effort, events, event, *args, **kw) -> int:
        if stage == "D":  # before the PR the loop goes on with stage B beside a claim that waits
            self.launched.append((slug, event))
        return 0

    def run_pass(self, gpu: dict, slots: list, live=None, now="2026-12-14T23:01:00+01:00") -> tuple[dict, list[str]]:
        fleet.save(self.root / "ledger.json", {"holds": {}, "launches": {}, "gpu": gpu})
        with (mock.patch.object(fleet, "live_slots", lambda base: (slots, None, slug_at)),
              mock.patch.object(fleet, "worktree_head", lambda path: "a" * 40),
              mock.patch.object(fleet, "gpu_processes", list),
              mock.patch.object(fleet, "launch_stage", self.launch)):
            _, log = run_dispatch_pass(self, self.root, True, live=live, trees=self.trees, now=now)
        return fleet.load(self.root / "ledger.json", {})["gpu"], log

    QUEUED = {"minutes": 30, "queued_at": "2026-12-14T22:00:00+01:00"}
    TIMING = {**QUEUED, "slug": "x", "kind": "timing", "clock": "quiet"}

    def test_a_blocked_timing_claim_leaves_the_box_to_the_next_round(self):
        queue = [self.TIMING, {**self.QUEUED, "slug": "y", "kind": "correctness"}]
        gpu, log = self.run_pass({"holder": None, "queue": queue}, [CONFIGURE])
        self.assertEqual(gpu["holder"]["slug"], "y", log)
        self.assertTrue(any(line.startswith("gpu-waits x: a build that cannot be frozen runs") for line in log), log)
        self.assertEqual([slug for slug, _ in self.launched], ["y"])

    def test_its_round_is_told_to_start_and_an_idle_session_is_ended_first(self):
        session = {"id": "abcd1234", "sessionId": "abcd1234-0000", "kind": "background", "status": "idle", "cwd": self.trees["x"]["path"]}
        done = []
        with (mock.patch.object(fleet, "finished_idle", lambda s, tree: tree is not None),
              mock.patch.object(fleet, "claude_exe", lambda: "claude"),
              mock.patch.object(fleet, "claude_command", lambda cmd, timeout: done.append((cmd[1:], list(self.launched))) or mock.Mock(returncode=0))):
            gpu, log = self.run_pass({"holder": None, "queue": [self.TIMING]}, [OPEN], live=[session])
        self.assertEqual(done, [(["stop", "abcd1234"], [])], log)
        self.assertEqual([slug for slug, _ in self.launched], ["x"])
        self.assertIn(f"gpu start x --grant {gpu['holder']['grant_id']}", self.launched[0][1])

    def test_an_older_worktrees_claim_gets_its_minutes_from_when_its_round_can_start(self):
        holder = {"slug": "x", "kind": "timing", "minutes": 30, "since": "2026-12-14T23:01:00+01:00", "grant_id": "g1",
                  "promoted_at": "2026-12-14T23:01:00+01:00"}
        gpu, _ = self.run_pass({"holder": holder, "queue": []}, [OPEN], now="2026-12-14T23:25:00+01:00")
        self.assertEqual((gpu["holder"]["since"][11:16], self.launched), ("23:25", []), "it waits for the build, frozen or not")
        gpu, log = self.run_pass(gpu, [], now="2026-12-14T23:30:00+01:00")
        self.assertEqual(gpu["holder"]["since"][11:16], "23:30", log)
        self.assertEqual(gpu["holder"]["grant_id"], "g1", "29 min after the promotion, but it could not answer before")
        self.assertIn("gpu ack x --grant g1", self.launched[0][1])


    LEGACY = {"slug": "x", "kind": "timing", "minutes": 30, "since": "2026-12-14T07:25:00+01:00", "grant_id": "g1",
              "promoted_at": "2026-12-14T07:25:00+01:00"}

    def test_an_older_worktrees_claim_never_runs_past_the_window(self):
        gpu, _ = self.run_pass({"holder": dict(self.LEGACY), "queue": []}, [OPEN], now="2026-12-14T07:29:00+01:00")
        self.assertEqual(gpu["holder"]["since"][11:16], "07:29")
        # Its build ends: started at 07:33 with all its minutes it would run to 08:03. It keeps its end.
        started, _ = self.run_pass(gpu, [], now="2026-12-14T07:33:00+01:00")
        self.assertEqual((started["holder"]["since"][11:16], len(self.launched)), ("07:29", 1))
        # Its build runs on instead: it goes back to the queue for the next night.
        gpu, log = self.run_pass(gpu, [OPEN], now="2026-12-14T07:50:00+01:00")
        self.assertEqual((gpu["holder"], [(e["slug"], e["minutes"], e.get("requeued_at")) for e in gpu["queue"]]), (None, [("x", 30, None)]))
        self.assertTrue(any("no longer run in this timing window" in line for line in log), log)
        self.assertEqual(len(self.launched), 1)

    def test_an_older_worktrees_round_does_not_start_after_the_owner_closed_his_window(self):
        holder = {**self.LEGACY, "since": "2026-12-14T12:00:00+01:00", "promoted_at": "2026-12-14T12:00:00+01:00"}
        window = {"opened_at": "2026-12-14T11:00:00+01:00", "open_until": "2026-12-14T15:00:00+01:00", "reason": "owner"}
        gpu, _ = self.run_pass({"holder": dict(holder), "queue": [], "window": window}, [], now="2026-12-14T12:02:00+01:00")
        self.assertEqual((gpu["holder"]["since"][11:16], len(self.launched)), ("12:02", 1))
        gpu, _ = self.run_pass({"holder": dict(holder), "queue": []}, [], now="2026-12-14T12:02:00+01:00")
        self.assertEqual((gpu["holder"], gpu["queue"][0]["slug"], len(self.launched)), (None, "x", 1))
        # Acknowledged: by a mere `gpu status`, or by a run that is going on. The grant is not given away.
        holder["acked_at"] = "2026-12-14T12:01:00+01:00"
        gpu, _ = self.run_pass({"holder": dict(holder), "queue": []}, [], now="2026-12-14T12:02:00+01:00")
        self.assertEqual((gpu["holder"], len(self.launched)), (holder, 1))

    def test_the_launch_check_reads_the_clock_after_the_build_lock(self):
        # Asking the lock takes seconds, and the window can close in them.
        clock = [datetime.fromisoformat("2026-12-14T07:59:59+01:00")]

        def look(base):
            clock[0] += timedelta(seconds=2)
            return [], None, slug_at
        holder = {**self.LEGACY, "since": "2026-12-14T07:30:00+01:00"}
        fleet.save(self.root / "ledger.json", {"gpu": {"holder": holder, "queue": []}})
        with mock.patch.object(fleet, "local_now", lambda: clock[0]), mock.patch.object(fleet, "live_slots", look):
            self.assertFalse(fleet.gpu_grant_current("base", self.root, "x", "x", "g1", "timing"))
        self.assertIsNone(fleet.load(self.root / "ledger.json", {})["gpu"]["holder"])


class WatcherWakeTest(unittest.TestCase):
    def test_a_due_claim_behind_a_release_wakes_the_watcher(self):
        with tempfile.TemporaryDirectory() as tmp:
            fdir, clock = Path(tmp), [0.0]
            gpu = fleet.empty_gpu()
            claim(gpu, "a", 20, NIGHT)
            claim(gpu, "b", 20, NIGHT)
            start(gpu, "a", NIGHT)
            fleet.save(fdir / "ledger.json", {"gpu": gpu})

            def sleep(seconds):
                clock[0] += seconds
                if clock[0] == 20:
                    fleet.gpu_release(gpu, "a", at(1, 5), usable=lambda e: False)
                    fleet.save(fdir / "ledger.json", {"gpu": gpu})
            self.assertEqual(fleet.gpu_news("no such repository", at(1)), set(), "it must not end the watcher")
            with mock.patch.object(fleet, "local_now", lambda: at(1, 5)), mock.patch.object(fleet, "fleet_dir", lambda base: fdir):
                seen = fleet.gpu_news("base", at(1, 5))
                fleet.wait_for_pass("base", 300, seen, sleep=sleep, clock=lambda: clock[0])
                self.assertEqual(clock[0], 20)
                fleet.wait_for_pass("base", 300, seen, sleep=sleep, clock=lambda: clock[0])
                self.assertEqual(clock[0], 25, "what came up while the pass ran is not missed")
                fleet.wait_for_pass("base", 300, fleet.gpu_news("base", at(1, 5)), sleep=sleep, clock=lambda: clock[0])
                self.assertEqual(clock[0], 325, "what was there before the pass does not wake it again")


if __name__ == "__main__":
    unittest.main()
