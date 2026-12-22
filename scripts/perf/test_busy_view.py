"""Profile through the same validated request, frame and timer files as a real capture."""
import json
from pathlib import Path
import runpy
import tempfile
import unittest

from busy_view import PROBES, self_times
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
                self.assertEqual([c["probe"] for c in group], ["Full", probe, probe, "Full"])
                self.assertTrue(all(c["speed"] == 1 and c["population"] == 20000 for c in group))
            strategy = list(schedule("probes", backend, 2, 60, "mountain", None))
            self.assertEqual([c["probe"] for c in strategy], ["Full", "RayRecords", "RayRecords", "Full"])

    def write_capture(self, root, probe, fault=None):
        cells = list(schedule("probes", "opengl", 2, 3, "close", probe))
        for i, cell in enumerate(cells):
            fixture = test_kestrel.StressTest()
            fixture.setUp()
            header, rows, end = fixture.header, fixture.rows, fixture.end
            cell.update(id=str(i), identity=fixture.req["identity"])
            header["request"] = cell
            held = cell["probe"] == "HoldClock"
            for row in rows:
                row["zones"] = [["Stress::Step", 0, 0, 1], ["Stress::Render", 0, 1, 8],
                                ["ShadowPass", 1, 2, 6], ["mesh", 2, 3, 2]]
                if held:
                    row.update(second=41400, events=0, simMs=0)
            for sample in end["timers"]:
                sample["nestedMs"] = {"ShadowPass/Csm": 100 if sample["gpuId"] == 5 else 1}
            cascade = dict(meshDraws=10, meshInstances=300 if cell["side"] == "A" else 80,
                           meshIndices=1500, terrainDraws=3, treeCull=[])
            end["shadows"] = dict(enabled=True, resolution=4096, cascades=[cascade] * 4)
            end["image"] = "capture.png"
            if i == 1 and fault:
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
            ("RayRecords", None, "ray records"),
        ]:
            with self.subTest(probe=probe), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                self.write_capture(root, probe, fault)
                with self.assertRaisesRegex(ValueError, reason):
                    report(root)


if __name__ == "__main__":
    unittest.main()
