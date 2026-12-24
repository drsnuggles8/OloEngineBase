"""CPU contract tests for delayed GPU results and paired KESTREL reports."""
import collections
import copy
import json
import os
import tempfile
import runpy
import subprocess
import sys
import unittest
from unittest.mock import MagicMock, Mock, patch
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
            host.host = root / "cgroup"
            host.job = host.host / "user.slice" / "job"
            host.job.mkdir(parents=True)
            (host.host / "system.slice").mkdir()
            # A mount unit removed between listing and reading has no cpu.stat.
            (host.host / "gone.mount").mkdir()
            (host.host / "cgroup.procs").write_text("")
            host.trace = root / "reservation.tsv"
            host.lock = root / "peer.lock"
            clock = [0.0]
            usage = dict(job=0, user=0, system=0, kernel=0)

            def write(seconds, **more):
                clock[0] += seconds
                for key, value in more.items():
                    usage[key] += value
                # The job is nested in user.slice; the root also holds kernel time.
                (host.job / "cpu.stat").write_text(f"usage_usec {usage['job']}")
                (host.host / "user.slice" / "cpu.stat").write_text(f"usage_usec {usage['job'] + usage['user']}")
                (host.host / "system.slice" / "cpu.stat").write_text(f"usage_usec {usage['system']}")
                (host.host / "cpu.stat").write_text(f"usage_usec {sum(usage.values())}")

            def advance(seconds, **more):
                write(seconds, **more)
                host.check()

            def reset():
                host.samples = collections.deque()
                host.counted, host.last, host.kernel = 0, {}, set()

            def start():
                reset()
                advance(0)

            with host.lock.open("w") as peer, patch("time.monotonic", side_effect=lambda: clock[0]):
                fcntl.flock(peer, fcntl.LOCK_EX)
                start()
                # Benchmark CPU and the driver's kernel threads are not contention.
                for _ in range(40):
                    advance(0.25, job=3_000_000, kernel=250_000)
                # A daemon bursting 31 ms into one quarter second each second
                # averages 31 ms/s, well under 10% of a core.
                for poll in range(80):
                    advance(0.25, job=250_000, system=31_000 if poll % 4 == 0 else 0)
                # 120 ms/s of another account's work trips once a window has
                # passed, and not before it has.
                polls = 0
                with self.assertRaisesRegex(RuntimeError, "CPU contention"):
                    while polls < 40:
                        polls += 1
                        advance(0.25, user=30_000)
                self.assertGreater(polls, 4)
                self.assertLess(polls, 30)
                # The interval starts at the newest poll at least 5 s old, so
                # it can reach one poll before the last 5 s: 100 ms before the
                # 0.25 s poll, 380 ms spread to 5 s and 100 ms more by 5.24 s is
                # 580 ms in 5.24 s, over the 524 ms budget.
                start()
                advance(0.25, user=100_000)
                for _ in range(19):
                    advance(0.25, user=20_000)
                with self.assertRaisesRegex(RuntimeError, r"580000 us in 5\.240 s"):
                    advance(0.24, user=100_000)
                # After a delayed poll the budget covers the whole gap: 75 ms/s
                # over 20 s passes, 125 ms/s over the next 20 s does not.
                start()
                advance(20, user=1_500_000)
                with self.assertRaisesRegex(RuntimeError, r"2500000 us in 20\.000 s"):
                    advance(20, user=2_500_000)
                # After a trip, settle() restarts the window once a whole
                # window has been quiet, waits out a burst that ends, and
                # raises only when the load outlasts SETTLE_SECONDS.
                burst = [0]

                def sleep(seconds):
                    write(seconds, system=200_000 if burst[0] > 0 else 0)
                    burst[0] -= 1

                with patch("time.sleep", side_effect=sleep):
                    start()
                    with self.assertRaisesRegex(RuntimeError, "CPU contention"):
                        advance(0.25, system=1_000_000)
                    settled = clock[0]
                    host.settle()
                    self.assertGreaterEqual(clock[0] - settled, 5.0)
                    advance(0.25, system=400_000)
                    settled, burst[0] = clock[0], 40
                    host.settle()
                    self.assertGreaterEqual(clock[0] - settled, 10.0 + 5.0)
                    # A burst that leaves no room for a quiet window by
                    # SETTLE_SECONDS raises, even if it ends just before.
                    for seconds in (118, 10**6):
                        settled, burst[0] = clock[0], int(seconds / 0.25)
                        with self.assertRaisesRegex(RuntimeError, "CPU contention"):
                            host.settle()
                        self.assertGreaterEqual(clock[0] - settled, 115.0)
                        self.assertLess(clock[0] - settled, 120.0)
                    burst[0] = 0
                    # A quiet window must also finish by SETTLE_SECONDS. With a
                    # 6 s bound and checks that stall for 1.1 s, the window
                    # spans 5 s only at 6.5 s, after the bound.
                    check = host.check

                    def stalled_check():
                        clock[0] += 1.1
                        check()

                    settled = clock[0]
                    with patch.dict(cls.check.__globals__, SETTLE_SECONDS=6.0), \
                            patch.object(host, "check", side_effect=stalled_check):
                        with self.assertRaisesRegex(RuntimeError, "no quiet 5 s window within 6 s"):
                            host.settle()
                    self.assertGreater(clock[0] - settled, 6.0)
                # A build or second benchmark trips on its first poll, even
                # before a window has passed.
                start()
                proc = Mock()
                clock[0] += 0.25
                usage["user"] += 1_500_000
                with self.assertRaisesRegex(RuntimeError, "CPU contention"):
                    (host.host / "user.slice" / "cpu.stat").write_text(
                        f"usage_usec {usage['job'] + usage['user']}")
                    host.check_during(proc)
                proc.kill.assert_called_once_with()
                # With no outside work, a pause before or after the job read
                # can span benchmark CPU on several cores. The window starts
                # from these counters alone, so bounding the outside use by the
                # later read (690 ms - 150 ms) would wrongly reject it.
                reset()
                samples = iter([(True, 100000), (False, 140000), (True, 140000),
                                (True, 150000), (False, 150000), (True, 690000)])

                def groups(group):
                    self.assertEqual(group, host.host)
                    accounted_read, value = next(samples)
                    self.assertTrue(accounted_read)
                    return {("user.slice", 1): value}

                def job(group):
                    self.assertEqual(group, host.job)
                    accounted_read, value = next(samples)
                    self.assertFalse(accounted_read)
                    return value

                with patch.dict(cls.check.__globals__, group_usages=groups, cpu_usage=job):
                    for _ in range(2):
                        clock[0] += 0.25
                        host.check()
                # A cgroup that disappears with its accumulated CPU cannot hide
                # another account's build.
                (host.host / "transient.slice").mkdir()
                (host.host / "transient.slice" / "cpu.stat").write_text("usage_usec 10000000")
                start()
                advance(0.25)
                (host.host / "transient.slice" / "cpu.stat").unlink()
                (host.host / "transient.slice").rmdir()
                clock[0] += 0.25
                usage["user"] += 4_000_000
                with self.assertRaisesRegex(RuntimeError, "CPU contention"):
                    (host.host / "user.slice" / "cpu.stat").write_text(
                        f"usage_usec {usage['job'] + usage['user']}")
                    host.check()
                # A userspace process in the root cgroup escapes every
                # top-level counter, so the check refuses to run.
                start()
                (host.host / "cgroup.procs").write_text(str(os.getpid()))
                with self.assertRaisesRegex(RuntimeError, "userspace processes"):
                    host.check()
                # A process ID cached as a kernel thread that leaves the list
                # is inspected again when a userspace process reuses it.
                (host.host / "cgroup.procs").write_text("")
                start()
                host.kernel.add(str(os.getpid()))
                advance(0.25)
                (host.host / "cgroup.procs").write_text(str(os.getpid()))
                with self.assertRaisesRegex(RuntimeError, "userspace processes"):
                    host.check()
                # A listed process this account cannot see is not skipped.
                (host.host / "cgroup.procs").write_text("")
                start()
                (host.host / "cgroup.procs").write_text("2147483647")
                with self.assertRaisesRegex(RuntimeError, "cannot inspect"):
                    host.check()
                (host.host / "cgroup.procs").write_text("")
                # A group recreated under the same name counts from zero. The
                # new directory exists before the old one goes, so its inode
                # differs.
                (host.host / "build.slice").mkdir()
                (host.host / "build.slice" / "cpu.stat").write_text("usage_usec 10000000")
                start()
                (host.host / "next").mkdir()
                (host.host / "next" / "cpu.stat").write_text("usage_usec 800000")
                (host.host / "build.slice" / "cpu.stat").unlink()
                (host.host / "build.slice").rmdir()
                (host.host / "next").rename(host.host / "build.slice")
                with self.assertRaisesRegex(RuntimeError, "CPU contention"):
                    advance(0.25)
            with self.assertRaisesRegex(RuntimeError, "lost second"):
                host.check()

    @unittest.skipUnless(sys.platform == "linux", "Linux Radeon host only")
    def test_contention_never_repeats_a_shared_gpu_capture(self):
        capture_cell = runpy.run_path(str(Path(__file__).with_name("capture-amd-kestrel.py")))["capture_cell"]
        names = capture_cell.__globals__
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp) / "0001-close-Full-20000-s1"
            directory.mkdir()
            gpu = Path(temp) / "gpu"
            gpu.mkdir()
            (gpu / "gpu_busy_percent").write_text("50")
            proc = MagicMock(pid=4242)
            proc.__enter__.return_value = proc
            proc.poll.return_value = None
            reservation = Mock()
            # Another process opens the render node in the same poll that
            # trips on CPU, before any render-node read.
            reservation.check_during.side_effect = [
                names["HostContention"]("CPU contention outside the benchmark (600000 us in 5.000 s)")]
            fuser = Mock(return_value=Mock(stdout="4242 999", returncode=0))
            with patch.object(names["subprocess"], "Popen", Mock(return_value=proc)), \
                    patch.object(names["subprocess"], "run", fuser), patch.dict(names, GPU=gpu), patch("time.sleep"):
                with self.assertRaisesRegex(RuntimeError, "non-exclusive"):
                    capture_cell(Path("exe"), directory, dict(path="Forward", backend="opengl"), None, True,
                                 reservation)
            reservation.settle.assert_not_called()
            self.assertFalse((Path(temp) / "contention.tsv").exists())

    @unittest.skipUnless(sys.platform == "linux", "Linux Radeon host only")
    def test_contention_never_hides_a_failed_evidence_check(self):
        capture_cell = runpy.run_path(str(Path(__file__).with_name("capture-amd-kestrel.py")))["capture_cell"]
        names = capture_cell.__globals__
        with tempfile.TemporaryDirectory() as temp:
            editor = Path(temp) / "editor"
            (editor / "assets/tests/visual").mkdir(parents=True)
            image = editor / "assets/tests/visual/close.png"
            image.write_bytes(b"old")
            os.utime(image, (1, 1))
            directory = Path(temp) / "0001-close-Full-20000-s1"
            directory.mkdir()
            output = directory / "frames.jsonl"
            proc = MagicMock(pid=4242, returncode=0)
            proc.__enter__.return_value = proc

            def poll():
                # The process passes and writes its frames, but no new image.
                if not output.exists():
                    (directory / "process.log").write_text("[ RUN      ]\n[  PASSED  ] 1 test.\n")
                    output.write_text(json.dumps({"image": "close.png"}) + "\n")
                    return None
                return 0

            proc.poll.side_effect = poll
            reservation = Mock()
            reservation.check.side_effect = names["HostContention"](
                "CPU contention outside the benchmark (600000 us in 5.000 s)")
            fuser = Mock(return_value=Mock(stdout="4242", returncode=0))
            with patch.object(names["subprocess"], "Popen", Mock(return_value=proc)), \
                    patch.object(names["subprocess"], "run", fuser), \
                    patch.dict(names, GPU=Path(temp), EDITOR=editor), patch("time.sleep"):
                with self.assertRaisesRegex(RuntimeError, "stale evidence"):
                    capture_cell(Path("exe"), directory, dict(path="Forward", backend="opengl", output=str(output)),
                                 None, True, reservation)
            reservation.settle.assert_not_called()

    def test_contention_discards_and_repeats_only_the_cell(self):
        capture_cell = runpy.run_path(str(Path(__file__).with_name("capture-amd-kestrel.py")))["capture_cell"]
        names = capture_cell.__globals__
        contention = names["HostContention"]("CPU contention outside the benchmark (600000 us in 5.000 s)")
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp) / "0003-close-NoCrowd-20000-s1"
            directory.mkdir()
            reservation = Mock()
            seen, failures = [], []

            def capture(exe, cell, request, hardware, timing, reserved):
                seen.append(sorted(p.name for p in cell.iterdir()))
                (cell / "frames.jsonl").write_text("partial")
                if failures:
                    raise failures.pop(0)

            with patch.dict(names, capture=capture):
                # Two trips: each attempt starts empty after a quiet window.
                failures[:] = [contention, contention]
                capture_cell(None, directory, {}, None, True, reservation)
                self.assertEqual(seen, [[], [], []])
                self.assertEqual(reservation.settle.call_count, 2)
                logged = (Path(temp) / "contention.tsv").read_text().splitlines()
                self.assertEqual([line.split("\t")[1:3] for line in logged],
                                 [[directory.name, "1"], [directory.name, "2"]])
                # Contention on every attempt stops the campaign.
                failures[:] = [contention] * names["CONTENTION_ATTEMPTS"]
                with self.assertRaisesRegex(RuntimeError, "CPU contention"):
                    capture_cell(None, directory, {}, None, True, reservation)
                # Any other failure is never repeated, and without a
                # reservation (the Windows host) nothing is repeated either.
                seen.clear()
                failures[:] = [RuntimeError("capture failed")]
                with self.assertRaisesRegex(RuntimeError, "capture failed"):
                    capture_cell(None, directory, {}, None, True, reservation)
                failures[:] = [contention]
                with self.assertRaisesRegex(RuntimeError, "CPU contention"):
                    capture_cell(None, directory, {}, None, True, None)
                self.assertEqual(len(seen), 2)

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
        self.rows = [dict(index=i, camera="close", cpuId=i+15, foliage=timer(i+5), arenaOverflows=0, draws=15,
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
