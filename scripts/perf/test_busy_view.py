"""Profile through the same validated request, frame and timer files as a real capture."""
import json
from pathlib import Path
import runpy
import tempfile
import unittest

from busy_view import CROWD_PATH, MEMBER_BYTES, PROBES, probe_base, self_times
import test_kestrel


schedule = runpy.run_path(str(Path(__file__).with_name("capture-amd-kestrel.py")))["schedule_cells"]
report = test_kestrel.report["report"]


class ProfileTest(unittest.TestCase):
    def test_self_time_excludes_children_and_adds_repeated_siblings(self):
        spans = [("Stress::Step", 0, 0, 1), ("Stress::Render", 0, 1, 8),
                 ("crowd", 1, 2, 4), ("upload", 2, 3, 2), ("crowd", 1, 6, 2)]
        self.assertEqual(self_times(spans, 9),
                         {"Stress::Step": 1, "Stress::Render": 2, "crowd": 4, "upload": 2})
        for broken in [("late", 1, 9, 1), ("overlap", 1, 7, 2), ("gap", 3, 7, 1),
                       ("nan", 1, 8, float("nan")), ("escape", 2, 7, 2)]:
            with self.subTest(broken=broken), self.assertRaises(ValueError):
                self_times(spans + [broken], 10)

    def test_schedule_uses_integrated_world_on_both_sides(self):
        for backend in ("opengl", "vulkan"):
            full = list(schedule("profile", backend, 2, 120, None, None))
            self.assertEqual([(r["pose"], r["speed"], r["frames"]) for r in full],
                             [("close", 1, 120), ("mountain", 1, 120), ("tour", 1, 300),
                              ("close", 5, 24), ("mountain", 5, 24), ("tour", 5, 24)])
            for probe in PROBES:
                group = list(schedule("probes", backend, 2, 60, "close", probe))
                base = probe_base(probe)
                self.assertEqual([c["probe"] for c in group], [base, probe, probe, base])
                self.assertTrue(all(c["speed"] == 1 and c["population"] == 20000 for c in group))
            strategy = list(schedule("probes", backend, 2, 60, "mountain", None))
            self.assertEqual([c["probe"] for c in strategy],
                             ["Full", "RayRecords", "RayRecords", "Full", "Full", "ClipBatches", "ClipBatches", "Full",
                              "ClipBatches", "ClipBatchesNearBones", "ClipBatchesNearBones", "ClipBatches"])

    def write_capture(self, root, probe, fault=None, faulty=1, backend="opengl", alter=None):
        cells = list(schedule("probes", backend, 2, 3, "close", probe))
        if alter:
            alter(cells)
        for i, cell in enumerate(cells):
            fixture = test_kestrel.StressTest()
            fixture.setUp()
            header, rows, end = fixture.header, fixture.rows, fixture.end
            cell.update(id=str(i), identity=fixture.req["identity"])
            header.update(request=cell, backend=backend)
            held = cell["probe"] == "HoldClock"
            for row in rows:
                row["zones"] = [["Stress::Step", 0, 0, 1], ["Stress::Render", 0, 1, 8],
                                ["ShadowPass", 1, 2, 6], ["mesh", 2, 3, 2]]
                traced = cell["probe"] == "RayRecords"
                structures = traced and backend == "vulkan"
                row.update(camera=cell["pose"], crowdBodyParts=213130, crowdRayRecords=213130 * traced, tlasInstances=213140 * structures,
                           tlasBuilds=int(structures), blasBuilds=0, tlasSkipped=0, tlasComplete=True)
                # The pose store uploads the members once, a batch per clip once per part (#1928).
                path = CROWD_PATH.get(cell["probe"])
                row.update(crowdPath=path or "store",
                           crowdInputBytes=MEMBER_BYTES * (row["crowdBodyParts"] if path else row["members"]))
                if held:
                    row.update(second=41400, events=0, simMs=0)
            for sample in end["timers"]:
                sample["nestedMs"] = {"ShadowPass/Csm": 100 if sample["gpuId"] == 5 else 1}
            cascade = dict(meshDraws=10, meshInstances=300 if cell["side"] == "A" else 80,
                           meshIndices=1500, terrainDraws=3, treeCull=[])
            end["shadows"] = dict(enabled=True, resolution=4096, cascades=[cascade] * 4)
            end["image"] = "capture.png"
            end["memory"]["owners"] = [dict(owner="Terrain", gpuBytes=7), dict(owner="Crowd pose store", gpuBytes=5 * 2**20),
                                       dict(owner="Vulkan buffer heaps", gpuBytes=2**22),
                                       dict(owner="Crowd cull buffers", gpuBytes=2**20, gpuSuballocatedBytes=2**19)]
            if i == faulty and fault:
                fault(rows, end)
            folder = root / cell["id"]
            folder.mkdir()
            (folder / end["image"]).write_bytes(b"fixture")
            (folder / "request.json").write_text(json.dumps(cell))
            (folder / "frames.jsonl").write_text("\n".join(map(json.dumps, [header, *rows, end])))
        (root / "plan.json").write_text(json.dumps(dict(campaign="probes", cells=cells)))

    def test_gpu_and_cpu_nesting_and_matched_census(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            self.write_capture(root, "NoGuestShadows")
            report(root)
            run = json.loads((root / "report.json").read_text())["runs"]["1"]
            self.assertEqual(run["times"]["parentPassSumMs"]["p95"], 7)
            profile = run["profile"]
            self.assertEqual(profile["nestedMs"]["ShadowPass/Csm"]["p95"], 1)
            self.assertEqual(profile["selfMs"]["ShadowPass"]["mean"], 4)
            self.assertEqual(profile["top10"][0], "ShadowPass")
            self.assertEqual(profile["removedByCascade"][3]["meshInstances"], 220)

    def test_held_world_can_only_report_zero_progress(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            self.write_capture(root, "HoldClock")
            report(root)
            run = json.loads((root / "report.json").read_text())["runs"]["1"]
            self.assertIsNone(run["simulation"]["cpuMsPerSimMinute"])
            self.assertEqual(run["simulation"]["achieved"], 0)

    def test_reject_moved_clock_replay_drift_and_missing_cascade_timer(self):
        for probe, fault, reason in [
            ("HoldClock", lambda rows, end: rows[-1].update(second=41460), "held world"),
            ("NoGuestShadows", lambda rows, end: end.update(digest="different"), "replay"),
            ("Full", lambda rows, end: end["timers"][1].update(nestedMs={}), "CSM timings"),
            ("HalfResolution", None, "resolution"),
            ("RayRecords", lambda rows, end: rows[1].update(crowdRayRecords=21313), "not every body part"),
            ("RayRecords", lambda rows, end: rows[1].pop("tlasBuilds"), "no ray work counters"),
            ("RayRecords", lambda rows, end: rows[1].pop("tlasComplete"), "no ray work counters"),
        ]:
            with self.subTest(probe=probe), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                self.write_capture(root, probe, fault)
                with self.assertRaisesRegex(ValueError, reason):
                    report(root)

    def test_ray_records_pair_counts_the_work_on_both_sides(self):
        for backend in ("opengl", "vulkan"):
            with self.subTest(backend=backend), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                self.write_capture(root, "RayRecords", backend=backend)
                report(root)
        # One record in one frame, and a TLAS build that held nothing: a median
        # of the upload bytes sees neither.
        for leak in ("crowdRayRecords", "tlasBuilds"):
            with self.subTest(leak=leak), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                self.write_capture(root, "RayRecords", lambda rows, end: rows[2].update({leak: 1}), faulty=0)
                with self.assertRaisesRegex(ValueError, "without a consumer"):
                    report(root)
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            self.write_capture(root, "RayRecords", lambda rows, end: rows[2].update(tlasBuilds=0), backend="vulkan")
            with self.assertRaisesRegex(ValueError, "incomplete acceleration"):
                report(root)
        # One guest is missing in one frame, because its structure failed or its
        # record was refused. The other instances keep the total above the records.
        for gap in (dict(tlasComplete=False), dict(tlasSkipped=1)):
            with self.subTest(gap=gap), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                self.write_capture(root, "RayRecords", lambda rows, end: rows[2].update(tlasInstances=213139, **gap),
                                   backend="vulkan")
                with self.assertRaisesRegex(ValueError, "incomplete acceleration"):
                    report(root)
        # The TLAS misses guests in one frame only. Another frame has fewer guests
        # and records than it has instances, so the two minima look fine.
        def partial(rows, end):
            rows[0].update(crowdBodyParts=210000, crowdRayRecords=210000, tlasInstances=210100)
            rows[2].update(tlasInstances=211000)
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            self.write_capture(root, "RayRecords", partial, backend="vulkan")
            with self.assertRaisesRegex(ValueError, "incomplete acceleration"):
                report(root)

    def test_crowd_path_pairs_must_have_drawn_with_their_paths(self):
        for probe in CROWD_PATH:
            with self.subTest(probe=probe), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                self.write_capture(root, probe)
                report(root)
                crowd = json.loads((root / "report.json").read_text())["runs"]["1"]["profile"]["crowd"]
                self.assertEqual(crowd["paths"], [CROWD_PATH[probe]])
                self.assertEqual(crowd["inputBytes"], 213130 * MEMBER_BYTES)
                self.assertEqual(crowd["gpuBytes"], 6 * 2**20 + 2**19)
        for fault, reason in [
            (lambda rows, end: rows[2].update(crowdPath="store"), "another path"),
            (lambda rows, end: rows[1].update(crowdInputBytes=MEMBER_BYTES), "unexpected crowd upload"),
            (lambda rows, end: rows[1].pop("crowdPath"), "no crowd path counters"),
        ]:
            with self.subTest(reason=reason), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                self.write_capture(root, "ClipBatches", fault)
                with self.assertRaisesRegex(ValueError, reason):
                    report(root)

    def test_reject_a_pair_seen_from_two_cameras(self):
        # Both are poses RayRecords is measured at, so membership alone accepts them.
        for side in (0, 1):
            with self.subTest(side=side), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                self.write_capture(root, "RayRecords", alter=lambda cells: cells[side].update(pose="mountain"))
                with self.assertRaisesRegex(ValueError, "camera pose"):
                    report(root)
        # And the plan can be right while the frames were taken elsewhere.
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            self.write_capture(root, "RayRecords", lambda rows, end: rows[1].update(camera="mountain"))
            with self.assertRaisesRegex(ValueError, "another camera"):
                report(root)


if __name__ == "__main__":
    unittest.main()
