"""CPU contract tests for delayed GPU results and paired KESTREL reports."""
import copy
import json
import tempfile
import runpy
import subprocess
import sys
import unittest
from unittest.mock import Mock, patch
from pathlib import Path

report = runpy.run_path(str(Path(__file__).with_name("report-kestrel.py")))


def timer(idx):
    return dict(gpuId=idx, status="valid", gpuMs=8.0, passes={"Scene": 5.0, "Shadow": 2.0},
                foliageId=idx, foliageDropped=0)


class CampaignTest(unittest.TestCase):
    @unittest.skipUnless(sys.platform == "linux", "Linux Radeon host only")
    def test_reservation_rejects_outside_cpu_and_lost_peer(self):
        import fcntl
        cls = runpy.run_path(str(Path(__file__).with_name("capture-amd-kestrel.py")))["RadeonReservation"]
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            host = cls.__new__(cls)
            host.job = root / "job"
            host.job.mkdir()
            host.host = root
            host.trace = root / "reservation.tsv"
            host.previous = None
            host.lock = root / "peer.lock"
            with host.lock.open("w") as peer, patch("time.monotonic", side_effect=[0, 0.25, 2.25, 2.5]):
                fcntl.flock(peer, fcntl.LOCK_EX)
                for usage in (100, 500000):
                    (host.host / "cpu.stat").write_text(f"usage_usec {usage + 100}")
                    (host.job / "cpu.stat").write_text(f"usage_usec {usage}")
                    host.check()
                # An extra 40 ms over two seconds is idle noise. Another 25 ms
                # plus one microsecond during a quarter second is contention.
                (host.host / "cpu.stat").write_text("usage_usec 540100")
                host.check()
                (host.host / "cpu.stat").write_text("usage_usec 565101")
                with self.assertRaisesRegex(RuntimeError, "CPU contention"):
                    host.check()
                # With no outside work, a pause before or after the job
                # read can span 40 ms of benchmark CPU on several cores.
                host.previous = None
                proc = Mock()
                samples = iter([
                    (host.host, 100000), (host.job, 140000), (host.host, 140000),
                    (host.host, 150000), (host.job, 150000), (host.host, 190000),
                    (host.host, 225001), (host.job, 200000), (host.host, 225001),
                    (host.host, 260002), (host.job, 210000), (host.host, 260002),
                ])

                def usage(group):
                    expected, value = next(samples)
                    self.assertEqual(group, expected)
                    return value

                with patch.dict(cls.check.__globals__, cpu_usage=usage), patch(
                        "time.monotonic", side_effect=[3, 3.25, 3.5, 3.75]):
                    for _ in range(3):
                        host.check_during(proc)
                    proc.kill.assert_not_called()
                    with self.assertRaisesRegex(RuntimeError, "CPU contention"):
                        host.check_during(proc)
                    proc.kill.assert_called_once_with()
            with self.assertRaisesRegex(RuntimeError, "lost second"):
                host.check()

    def test_validate_only_scheduled_tour_lengths_before_printing(self):
        script = Path(__file__).with_name("capture-amd-kestrel.py")
        for pose, frames, valid in (("tour", 4, False), ("tour", 5, True), ("close", 4, True)):
            result = subprocess.run([sys.executable, str(script), "--plan-only", "--campaign", "speeds",
                                     "--pose", pose, "--frames", str(frames)], capture_output=True, text=True)
            if valid:
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(len(json.loads(result.stdout)), 5)
            else:
                self.assertEqual(result.returncode, 2)
                self.assertIn("at least five frames", result.stderr)
                self.assertFalse(result.stdout)

    def test_visual_controls_preserve_every_setting_and_paired_filter_keeps_both_sides(self):
        schedule = runpy.run_path(str(Path(__file__).with_name("capture-amd-kestrel.py")))["schedule_cells"]
        for backend in ("opengl", "vulkan"):
            full = list(schedule("visual", backend, 2, 30, None, None))
            off = list(schedule("visual", backend, 2, 30, None, "Terrain"))
            self.assertEqual(len(off), 117)
            self.assertEqual(off, [dict(cell, arm="Terrain") for cell in full])
            close = list(schedule("visual", backend, 2, 30, "close", "NoUI"))
            self.assertEqual(close, [dict(cell, arm="NoUI") for cell in full if cell["pose"] == "close"])
            pair = list(schedule("arms", backend, 2, 120, "cuts", "Terrain"))
            self.assertEqual([cell["arm"] for cell in pair], ["Full", "Terrain", "Terrain", "Full"])

    def test_probe_reaches_near_pose_and_tour_with_a_matching_full_side(self):
        script = Path(__file__).with_name("capture-amd-kestrel.py")
        schedule = runpy.run_path(str(script))["schedule_cells"]
        for campaign, pose in (("visual", "station"), ("tour", None)):
            plain = list(schedule(campaign, "vulkan", 2, 30, pose, None))
            full = list(schedule(campaign, "vulkan", 2, 30, pose, None, "Full"))
            change = list(schedule(campaign, "vulkan", 2, 30, pose, None, "AllGuestShadowCascades"))
            self.assertTrue(change)
            self.assertEqual(full, [dict(cell, probe="Full") for cell in plain])
            self.assertEqual(change, [dict(cell, probe="AllGuestShadowCascades") for cell in plain])
        removed = list(schedule("tour", "opengl", 2, 30, None, None, "NoCrowd"))
        self.assertEqual([(cell["arm"], cell["probe"]) for cell in removed], [("NoCrowd", "NoCrowd")])
        for argv, valid in ((["--campaign", "tour", "--probe", "AllGuestShadowCascades"], True),
                            (["--campaign", "visual", "--pose", "station", "--probe", "Full"], True),
                            (["--campaign", "visual", "--pose", "station", "--path", "Deferred", "--mode", "msaa4",
                              "--probe", "Full"], True),
                            (["--campaign", "visual", "--path", "Forward", "--mode", "msaa4"], False),
                            (["--campaign", "probes", "--probe", "Full"], False),
                            (["--campaign", "visual", "--arm", "NoUI", "--probe", "Full"], False),
                            (["--campaign", "visual", "--frames", "513", "--probe", "Full"], False)):
            with self.subTest(argv=argv):
                result = subprocess.run([sys.executable, str(script), "--plan-only", *argv],
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, 0 if valid else 2, result.stderr)

    def test_population_ladder_is_paired_in_fresh_process_order(self):
        capture = runpy.run_path(str(Path(__file__).with_name("capture-amd-kestrel.py")))
        ladder = list(capture["cells"]("ladder", "opengl", 2, 120))
        self.assertEqual(len(ladder), 100)
        self.assertEqual({cell["population"] for cell in ladder}, {5000, 20000, 50000, 100000, 200000})
        for i in range(0, len(ladder), 4):
            pair = ladder[i:i+4]
            self.assertEqual([x["arm"] for x in pair], ["Full", "NoCrowd", "NoCrowd", "Full"])
            self.assertEqual(len({x["pair"] for x in pair}), 1)
            self.assertFalse(any(x["speed"] for x in pair))

    def test_visual_and_integrated_axes(self):
        capture = runpy.run_path(str(Path(__file__).with_name("capture-amd-kestrel.py")))
        for backend in ("opengl", "vulkan"):
            visuals = list(capture["cells"]("visual", backend, 2, 30))
            self.assertEqual(len({(v["path"], v["mode"], v["pose"]) for v in visuals}), 117)
            self.assertEqual({v["path"] for v in visuals if v["mode"] == "msaa4"}, {"Deferred"})
            integrated = list(capture["cells"]("speeds", backend, 2, 60))
            self.assertEqual({(v["pose"], v["speed"]) for v in integrated},
                             {(pose, s) for pose in ("mountain", "close", "tour") for s in range(1, 6)})


class StressTest(unittest.TestCase):
    def setUp(self):
        self.req = dict(identity={"sha": "a" * 40, "os": "Windows"}, frames=3, backend="opengl", path="Forward", pose="close",
                        speed=1, arm="Full", preset="default", mode="native", population=20000)
        self.header = dict(buildId="release", dirty=False, commit="a" * 10, request=copy.deepcopy(self.req), schema=1, scene="KestrelStress", seed=42,
                           backend="opengl", path="Forward", fingerprint="abc", samples=1,
                           upscaler="native", renderScale=1, hardware=dict(gpu="rx", driver="mesa"),
                           startSecond=41400, fixedDtSeconds=1/60, startEvents=0, requestedRate=60, beforeCpu=14, beforeGpu=5,
                           beforeFoliage=5)
        self.rows = [dict(index=i, cpuId=i+15, foliage=timer(i+5), arenaOverflows=0, draws=15,
                          completedMs=10+i, workWallMs=9, rendererCpuMs=4, presentMs=0, fenceMs=0,
                          trackedBytes=500, rssBytes=100, sceneUploadBytes=50, instanceUploadBytes=30, crowdInputBytes=100,
                          crowdMappingMs=1, animatedSubmissionMs=1, extractionMs=2, simMs=1,
                          second=41400+60*i, events=i, saturatedWindows=0, skiing=14000, queued=2000,
                          riding=4000, deciding=0, resting=2, arrived=25000, members=20000,
                          active=20000, submitted=20000) for i in range(3)]
        self.end = dict(completed=3, resolution=[1920,1080], droppedTimers=0, unstamped=0,
                        members=20000, visibility=[1, 200, 2000], tail=[timer(8)], timers=[timer(i) for i in range(5,9)], digest="state",
                        memory=dict(owners=["terrain"], deviceLocalHeaps=[], trackedPeakBytes=5_000_000_001,
                                    rssPeakBytes=300))

    def result(self):
        return report["analyse"](self.req, self.header, self.rows, self.end)

    def test_aggregate_losses_cannot_replace_or_invalidate_measured_ids(self):
        self.end.update(droppedTimers=1, unstamped=2)
        self.end["timers"][0].update(status="invalid", gpuMs=None)
        result = self.result()
        self.assertEqual((result["droppedTimers"], result["unstamped"]), (1, 2))
        self.end["timers"][1]["status"] = "invalid"
        with self.assertRaisesRegex(ValueError, "invalid GPU sample"):
            self.result()
        self.end["timers"].pop(1)
        with self.assertRaisesRegex(ValueError, "incomplete GPU interval"):
            self.result()

    def test_reject_dirty_or_unverified_binaries_and_missing_reservation(self):
        for dirty in (True, None, 0):
            self.header["dirty"] = dirty
            with self.assertRaisesRegex(ValueError, "capture build"):
                self.result()
        self.header.update(dirty=False, buildId="release-dirty")
        with self.assertRaisesRegex(ValueError, "capture build"):
            self.result()
        self.header["buildId"] = "release"
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            run = root / "close"
            run.mkdir()
            self.req.update(id="close")
            self.req["identity"]["os"] = "Linux"
            self.header["request"] = self.req
            (root / "plan.json").write_text(json.dumps(dict(campaign="baseline", lease="one", cells=[self.req])))
            with self.assertRaisesRegex(ValueError, "reservation"):
                report["report"](root)
            (root / "reserved.json").write_text(json.dumps(dict(sha="a" * 40, lease="one")))
            (root / "reservation.tsv").write_text("1 2 3")
            (run / "request.json").write_text(json.dumps(self.req))
            self.end["image"] = "frame.png"
            (run / "frame.png").write_bytes(b"png")
            (run / "frames.jsonl").write_text("\n".join(map(json.dumps, [self.header, *self.rows, self.end])))
            for build in (dict(id="release", dirty=True), dict(id="release", commit=None, dirty=None),
                          dict(id="release"), dict(id="other", dirty=False)):
                (root / "server.json").write_text(json.dumps(dict(build=build)))
                with self.assertRaisesRegex(ValueError, "server build"):
                    report["report"](root)

    def test_delayed_timers_and_no_short_p99(self):
        result = self.result()
        self.assertEqual(result["times"]["completedMs"], dict(p50=11, p95=12))
        self.assertEqual(result["times"]["parentPassSumMs"]["p50"], 7)
        self.assertTrue(result["trigger434"])
        self.assertFalse(result["trigger1343"])
        self.assertIsNone(result["deviceLocalSnapshotBytes"])
        self.assertEqual(result["simulation"]["minActive"], 20000)
        self.assertEqual(result["outsideWindow"], 1)

    def test_device_local_snapshot_can_cross_the_budget_independently_of_the_tracker(self):
        self.req.update(backend="vulkan", path="Deferred", mode="msaa4")
        self.header.update(request=self.req, backend="vulkan", path="Deferred", samples=4)
        memory = self.end["memory"]
        memory.update(trackedPeakBytes=4_514_566_800,
                      deviceLocalHeaps=[dict(bytes=5_126_647_808, budget=24_505_221_120)])
        result = self.result()
        self.assertTrue(result["trigger434"])
        self.assertFalse(result["trigger1343"])
        self.assertEqual(result["peakTrackedBytes"], 4_514_566_800)
        self.assertEqual(result["deviceLocalSnapshotBytes"], 5_126_647_808)
        self.assertEqual(result["deviceHeaps"], memory["deviceLocalHeaps"])

        memory["deviceLocalHeaps"] = [dict(bytes=4_000_000_000), dict(bytes=1_000_000_000)]
        self.assertFalse(self.result()["trigger434"])
        memory["deviceLocalHeaps"][1]["bytes"] = 2_000_000_000
        self.assertFalse(self.result()["trigger1343"])
        memory["deviceLocalHeaps"][1]["bytes"] += 1
        self.assertTrue(self.result()["trigger1343"])
        self.req["preset"] = "ultra"
        self.assertFalse(self.result()["trigger434"])
        self.assertTrue(self.result()["trigger1343"])
        for invalid in (-1, float("nan"), True, None):
            with self.subTest(invalid=invalid), self.assertRaisesRegex(ValueError, "heap"):
                memory["deviceLocalHeaps"][0]["bytes"] = invalid
                self.result()

    def test_foliage_counts_only_measured_ids_even_when_retired_in_the_tail(self):
        self.header["beforeFoliage"] = 20
        self.rows[0]["foliage"] = dict(foliageId=20, foliageDropped=2)
        self.rows[1]["foliage"] = dict(foliageId=21, foliageDropped=7)
        self.rows[2]["foliage"] = dict(foliageId=21, foliageDropped=7)
        self.end["tail"] = [timer(22), timer(23), dict(foliageId=24, foliageDropped=3)]
        result = self.result()
        self.assertEqual(result["firstFrameDropped"], 7)
        self.assertEqual(result["foliageReadbacks"], 3)
        self.assertEqual(result["overflowFrames"], 1)
        self.end["tail"].pop(0)
        result = self.result()
        self.assertEqual(result["foliageReadbacks"], 2)
        self.assertEqual(result["observedOverflowFrames"], 1)
        self.assertIsNone(result["overflowFrames"])
        self.rows[2]["foliage"]["foliageDropped"] = 0
        with self.assertRaisesRegex(ValueError, "inconsistent foliage"):
            self.result()

    def test_short_traces_cannot_supply_a_tail_gate(self):
        self.assertNotIn("p99", report["stats"]([5] * 999))
        self.assertEqual(report["stats"](range(1, 1001))["p99"], 990)

    def test_synthetic_arm_keeps_population_separate(self):
        self.req.update(speed=0, arm="NoCrowd")
        self.header["request"] = self.req
        for row in self.rows:
            row.update(active=0, members=0, submitted=0, simMs=None, crowdInputBytes=0)
        self.end.update(members=0, visibility=[0, 0, 0], digest=None)
        self.assertIsNone(self.result()["simulation"])
        self.rows[0]["submitted"] = 1
        with self.assertRaises(ValueError):
            self.result()

    def test_rejects_missing_image_and_truncated_jsonl(self):
        with tempfile.TemporaryDirectory() as root:
            directory = Path(root)
            (directory / "request.json").write_text(json.dumps(self.req))
            self.end["image"] = "KestrelStress_GL_Forward_close.png"
            path = directory / "frames.jsonl"
            lines = [json.dumps(x) for x in [self.header, *self.rows, self.end]]
            path.write_text("\n".join(lines))
            with self.assertRaisesRegex(ValueError, "missing image"):
                report["load"](directory)
            path.write_text("\n".join(lines[:-1]))
            with self.assertRaisesRegex(ValueError, "truncated"):
                report["load"](directory)

    def test_refusals(self):
        for target, key, value in (
            (self.header, "startSecond", 41460), (self.header, "scene", "KestrelShell"), (self.header, "backend", "vulkan"),
            (self.header, "fingerprint", ""), (self.header, "commit", "b" * 10), (self.req, "pose", "station"),
            (self.rows[1], "cpuId", 15), (self.rows[1], "active", 19999),
            (self.rows[1], "draws", 0), (self.rows[1], "submitted", 19999),
            (self.rows[1], "arenaOverflows", 1), (self.rows[1], "completedMs", float("nan")),
            (self.end["timers"][1], "gpuId", 7), (self.end["timers"][1], "gpuMs", None),
            (self.end, "timers", []), (self.end, "completed", 2),
            (self.end["memory"], "trackedPeakBytes", None)
        ):
            with self.subTest(key=key):
                original = target[key]
                target[key] = value
                with self.assertRaises(ValueError):
                    self.result()
                target[key] = original

    def test_paired_difference_uses_independent_runs(self):
        full = self.result()
        off = copy.deepcopy(full)
        off["times"]["completedMs"]["p95"] = 9
        pair = report["compare"]([(full, off)])["completedMs.p95"]
        self.assertEqual(pair["pairedMedian"], 3)
        self.assertIsNone(pair["interval"])


if __name__ == "__main__":
    unittest.main()
