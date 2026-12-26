"""The play-and-film front end without a build, a GPU or an editor."""
import contextlib
import importlib.util
import io
import json
from pathlib import Path
import re
import tempfile
import unittest
from unittest import mock

import film

HAS_PILLOW = importlib.util.find_spec("PIL") is not None


def row(picture, **changes):
    return {"picture": picture, "step": picture * 2, "seconds": picture / 30, "instant": 100 + picture, "tick": picture,
            "digest": f"d{picture}", "camera": {"position": [0.0, 1.0, picture], "yaw": 0.0, "pitch": 10.0},
            "entities": {}, "views": {}, **changes}


def report(rows, mode="film", **changes):
    return {"schema_version": 1, "mode": mode, "id": "t", "pictures": len(rows), "pictures_planned": len(rows), "complete": True,
            "backend": "opengl", "path": "Deferred", "build": {"id": "abc"}, "digest": "in every row", "problems": [], "notes": [], **changes}


class Case(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        for folder in ("OloEditor/P/Assets/Scenes", "build-cached/OloEditor", "build-cached/OloEngine/tests/Release"):
            (self.root / folder).mkdir(parents=True)
        (self.root / "CMakePresets.json").write_text("{}")
        self.exe = self.root / "build-cached/OloEngine/tests/Release/OloEngine-Tests.exe"
        self.exe.write_text("")
        self.editor = self.root / "OloEditor"
        (self.editor / "P/P.oloproj").write_text("")
        (self.editor / "P/Assets/tree.obj").write_text("")
        self.scene = self.editor / "P/Assets/Scenes/S.olo"
        self.scene.write_text("  FoliageComponent:\n    - MeshPath: Assets/tree.obj\n      Name: Spruce\n")
        self.plan = {"schema_version": 1, "id": "t", "project": "P/P.oloproj", "input": {"scene": "Scenes/S.olo"}, "pictures": 3,
                     "steps_per_picture": 2, "camera": {}}
        self.plan_file = self.root / "plan.json"
        self.save_plan()

    def save_plan(self):
        self.plan_file.write_text(json.dumps(self.plan))

    def main(self, *arguments):
        out, err = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = film.main([str(a) for a in arguments])
        return code, out.getvalue() + err.getvalue()


class ShippedPlans(unittest.TestCase):
    """The base moved once (#2169) and three plans went on filming the empty slope it had left."""

    def test_the_kestrel_plans_look_at_the_tow_where_the_game_builds_it(self):
        header = (film.ROOT / "OloEditor/KestrelProject/Source/Kestrel/Simulation/FirstDescent.h").read_text(encoding="utf-8")

        def metres(name):
            found = re.search(rf"\b{name}{{ (-?[\d']+), (-?[\d']+) }}", header)
            self.assertIsNotNone(found, name)
            return [int(value.replace("'", "")) / 100 for value in found.groups()]

        def across(point):
            return [point[0], point[2]]

        plans = {file.stem: json.loads(file.read_text(encoding="utf-8")) for file in (film.ROOT / "scripts/film/plans").glob("*.json")}
        keys = plans["kestrel-tow-stations"]["camera"]["path"]
        self.assertEqual(across(keys[0]["look_at_above_ground"]), metres("kBase"))
        self.assertEqual(across(keys[1]["look_at_above_ground"]), metres("kTowTop"))
        self.assertEqual(across(plans["kestrel-zoom"]["camera"]["zoom"]["target_above_ground"]), metres("kBase"))

    def test_every_shipped_plans_files_are_there(self):
        for file in (film.ROOT / "scripts/film/plans").glob("*.json"):
            with self.subTest(file.stem):
                self.assertEqual(film.missing_files(json.loads(file.read_text(encoding="utf-8")), film.ROOT / "OloEditor"), [])


class PlanFiles(Case):
    def test_every_missing_file_is_named(self):
        self.assertEqual(film.missing_files(self.plan, self.editor), [])
        self.scene.write_text(self.scene.read_text() + "      AlbedoPath: Assets/gone.png\n      HeightmapPath: assets/also-gone.json\n")
        missing = film.missing_files(self.plan, self.editor)
        self.assertEqual(len(missing), 2)
        self.assertIn("gone.png", missing[0])
        self.assertIn(str(self.editor / "assets/also-gone.json"), missing[1])
        self.scene.unlink()
        self.assertIn("scene:", film.missing_files(self.plan, self.editor)[0])

    def test_a_project_with_another_asset_folder_is_read_from_it(self):
        (self.editor / "P/P.oloproj").write_text("Project:\n  Name: P\n  AssetDirectory: \"Content\"\n")
        self.assertIn("scene:", film.missing_files(self.plan, self.editor)[0])
        (self.editor / "P/Content/Scenes").mkdir(parents=True)
        (self.editor / "P/Content/tree.obj").write_text("")
        (self.editor / "P/Content/Scenes/S.olo").write_text("  FoliageComponent:\n    - MeshPath: Content/tree.obj\n")
        self.assertEqual(film.missing_files(self.plan, self.editor), [])

    def test_an_empty_asset_folder_line_means_the_default(self):
        for line in ("  AssetDirectory:\n  StartScene: Scenes/Main.olo\n", "  AssetDirectory: \"\"\n"):
            with self.subTest(line):
                (self.editor / "P/P.oloproj").write_text("Project:\n  Name: P\n" + line)
                self.assertEqual(film.asset_directory(self.editor / "P/P.oloproj"), "Assets")
        self.assertEqual(film.asset_directory(self.editor / "P/None.oloproj"), "Assets")

    def test_a_fixtures_scene_is_checked_too(self):
        (self.editor / "f.json").write_text(json.dumps({"scene": "Scenes/None.olo"}))
        self.plan["input"] = {"fixture": "f.json", "configuration": "c.json"}
        self.assertIn("configuration:", film.missing_files(self.plan, self.editor)[0])
        (self.editor / "c.json").write_text("{}")
        self.assertIn("None.olo", film.missing_files(self.plan, self.editor)[0])

    def test_a_plans_id_deletes_nothing_outside_the_output_folder(self):
        victim = self.root / "victim"
        (victim / "check").mkdir(parents=True)
        (victim / "check/thesis.txt").write_text("years of work")
        for bad in (str(victim), "../victim", "..", "", "Upper", 7, None):
            self.plan["id"] = bad
            self.save_plan()
            with self.subTest(id=bad), mock.patch.object(film.subprocess, "run") as process:
                code, text = self.main("check", self.plan_file, "--exe", self.exe)
                self.assertEqual(code, 2, text)
                self.assertIn("'id'", text)
                process.assert_not_called()
        self.assertEqual(sorted(f.name for f in victim.rglob("*")), ["check", "thesis.txt"])

    def test_an_output_folder_with_somebody_elses_files_is_refused(self):
        out = self.root / "work"
        (out / "check").mkdir(parents=True)
        (out / "check/thesis.txt").write_text("years of work")
        with mock.patch.object(film.subprocess, "run") as process:
            code, text = self.main("check", self.plan_file, "--exe", self.exe, "--out", out)
        self.assertEqual(code, 2)
        self.assertIn("thesis.txt", text)
        self.assertTrue((out / "check/thesis.txt").is_file())
        process.assert_not_called()
        # Its own earlier output is replaced.
        (out / "check/thesis.txt").unlink()
        (out / "check/frames").mkdir()
        (out / "check/film.json").write_text("{}")
        (out / "check/frames/0000.png").write_text("")
        film.fresh_folder(out / "check")
        self.assertEqual(list((out / "check").iterdir()), [])
        # However deep the other file lies.
        (out / "check/frames").mkdir()
        (out / "check/frames/thesis.txt").write_text("years of work")
        with self.assertRaisesRegex(film.FilmError, "thesis.txt"):
            film.fresh_folder(out / "check")
        self.assertTrue((out / "check/frames/thesis.txt").is_file())

    def test_the_plan_as_played_never_replaces_a_plan(self):
        before = self.plan_file.read_text()
        with mock.patch.object(film, "play", return_value=report([], "dry-run")):
            self.main("check", self.plan_file, "--exe", self.exe, "--out", self.root, "--path", "Forward")
            self.assertEqual(self.plan_file.read_text(), before)
            played = self.root / "plan-as-played.json"
            self.assertEqual(film.read_json(played)["picture"], {"path": "Forward"})
            # Playing the played plan again, into the same folder.
            code, text = self.main("check", played, "--exe", self.exe, "--out", self.root)
        self.assertEqual(code, 2)
        self.assertIn("--out", text)

    def test_a_build_tree_is_not_the_checkout(self):
        self.assertEqual(film.worktree_of(self.exe), self.root.resolve())

    def test_a_missing_file_stops_before_any_process_starts(self):
        self.scene.unlink()
        with mock.patch.object(film, "play") as play:
            code, text = self.main("run", self.plan_file, "--exe", self.exe, "--no-sheet")
        self.assertEqual(code, 1)
        self.assertIn("S.olo", text)
        play.assert_not_called()


class Rows(unittest.TestCase):
    def test_only_what_is_compared_counts(self):
        a = [row(0), row(1)]
        b = [row(0, file="x.png", frame={"draw_calls": 1}, timing={"step_ms": 2}), row(1, frame={"draw_calls": 5})]
        self.assertIsNone(film.compare_rows(a, b, film.OBSERVED))
        self.assertIn("frame", film.compare_rows(a, b, film.UNREPEATABLE))
        b[1]["camera"]["position"][2] = 1.0000001
        self.assertIn("picture 1: camera.position", film.compare_rows(a, b, film.OBSERVED))
        b[1] = row(1, digest="other")
        self.assertIn("digest: d1 against other", film.compare_rows(a, b, film.OBSERVED))
        self.assertIn("1 rows against 2", film.compare_rows(a[:1], [row(0), row(1)], film.OBSERVED))

    def test_rows_without_a_digest_never_read_as_an_equal_state(self):
        bare = [row(0, digest=None), row(1, digest=None)]
        self.assertIsNone(film.compare_rows(bare, bare, film.OBSERVED))
        self.assertIn("not compared", film.compared_state(bare, bare))
        self.assertEqual(film.compared_state([row(0)], [row(0)]), "state digests included")
        self.assertIn("nothing was compared", film.compared_state([], []))
        self.assertIn("1 of 3 rows", film.compared_state([row(0), row(1)], [row(0, digest=None)]))

    def test_a_sheet_of_many_keeps_both_ends(self):
        shown = film.spread_over(list(range(241)), film.SHEET_PICTURES)
        self.assertEqual((len(shown), shown[0], shown[-1]), (film.SHEET_PICTURES, 0, 240))


class Runs(Case):
    def fake(self, directory, rows, mode="film", **changes):
        directory.mkdir(parents=True, exist_ok=True)
        (directory / "rows.jsonl").write_text("".join(json.dumps(r) + "\n" for r in rows))
        data = report(rows, mode, **changes)
        (directory / "film.json").write_text(json.dumps(data))
        return data

    def player(self, filmed, checked=None):
        def play(exe, plan, out, backend, timeout):
            self.played.append(backend)
            return self.fake(out, checked or [row(0), row(1), row(2)] if backend is None else filmed, "dry-run" if backend is None else "film")
        self.played = []
        return mock.patch.object(film, "play", side_effect=play)

    def test_a_film_that_changed_the_run_is_a_problem_and_a_clean_one_claims_no_look(self):
        with self.player([row(0), row(1, digest="moved"), row(2)]):
            code, text = self.main("run", self.plan_file, "--exe", self.exe, "--no-sheet", "--backend", "opengl")
        self.assertEqual(code, 1)
        self.assertIn("picture 1: digest", text)
        # The files say so too: complete only means every picture was taken.
        saved = film.read_json(self.root / film.OUTPUT / "t/opengl_Deferred/film.json")
        self.assertFalse(saved["validation"]["passed"])
        self.assertEqual(saved["validation"]["problems"][0]["check"], "capture")
        with self.player([row(0), row(1), row(2)]):
            code, text = self.main("run", self.plan_file, "--exe", self.exe, "--no-sheet")
        self.assertEqual((code, self.played), (0, [None, "opengl", "vulkan"]))
        self.assertIn("Nobody has looked", text)
        self.assertNotIn("pass", text.lower())
        self.assertEqual(text.count("state digests included"), 2)
        self.assertTrue(film.read_json(self.root / film.OUTPUT / "t/vulkan_Deferred/film.json")["validation"]["passed"])

    def test_a_world_with_no_digest_is_never_reported_as_compared(self):
        bare = [row(i, digest=None) for i in range(3)]
        with self.player(bare, bare):
            code, text = self.main("run", self.plan_file, "--exe", self.exe, "--no-sheet", "--backend", "opengl", "--repeat", 2)
        self.assertEqual(code, 0, text)
        self.assertNotIn("digests included", text)
        self.assertEqual(text.count("the game's state was not compared"), 3)
        folder = self.root / film.OUTPUT / "t/opengl_Deferred"
        _, text = self.main("compare", folder, folder)
        self.assertIn("the game's state was not compared", text)
        (folder / "rows.jsonl").write_text("")
        code, text = self.main("compare", folder, folder)
        self.assertEqual(code, 1)
        self.assertIn("nothing was compared", text)

    def test_the_dry_runs_problem_keeps_the_gpu_idle(self):
        def play(exe, plan, out, backend, timeout):
            self.assertIsNone(backend)
            return self.fake(out, [row(0)], "dry-run", problems=[{"check": "camera", "message": "inside a tree"}], complete=False)
        with mock.patch.object(film, "play", side_effect=play):
            code, text = self.main("run", self.plan_file, "--exe", self.exe, "--no-sheet")
        self.assertEqual(code, 1)
        self.assertIn("inside a tree", text)

    def test_a_pair_without_a_sheet_needs_no_pillow(self):
        with self.player([row(i, file=f"frames/{i:04}.png") for i in range(3)]), \
             mock.patch.object(film, "pillow", side_effect=film.FilmError("no Pillow here")):
            code, text = self.main("pair", self.plan_file, "--before", self.exe, "--after", self.exe, "--no-sheet")
            self.assertEqual(code, 0, text)
            self.assertIn("both builds play it the same", text)
            code, text = self.main("pair", self.plan_file, "--before", self.exe, "--after", self.exe)
        self.assertEqual(code, 2)
        self.assertIn("no Pillow here", text)

    @unittest.skipUnless(HAS_PILLOW, "the contact sheet needs Pillow")
    def test_a_pair_with_no_pictures_reports_its_problem_and_does_not_crash(self):
        with self.player([row(0), row(1)]):
            code, text = self.main("pair", self.plan_file, "--before", self.exe, "--after", self.exe)
        self.assertEqual(code, 1, text)
        self.assertIn("2 rows against 3", text.replace("3 rows against 2", "2 rows against 3"))

    @unittest.skipUnless(HAS_PILLOW, "the contact sheet needs Pillow")
    def test_the_sheet_shows_each_picture_once(self):
        from PIL import Image
        rows = []
        directory = self.root / "film"
        (directory / "frames").mkdir(parents=True)
        colours = [(200, 0, 0), (0, 200, 0), (0, 0, 200)]
        for i, colour in enumerate(colours):
            Image.new("RGB", (64, 36), colour).save(directory / f"frames/{i:04}.png")
            rows.append(row(i, file=f"frames/{i:04}.png"))
        self.fake(directory, rows)
        code, text = self.main("sheet", directory)
        self.assertEqual(code, 0, text)
        with Image.open(directory / "sheet.png") as sheet:
            seen = {colour for _, colour in sheet.getcolors(1 << 24)}
        self.assertTrue(set(colours) <= seen)


class Live(Case):
    """A stand-in editor whose clock moves only when it is stepped."""

    class Client:
        def __init__(self, project):
            self.project = project
            self.ticks = 7
            self.frames = 40
            self.posed = []  # the frame each pose was set after
            self.origin = [0.0, 0.0, 0.0]
            self.digest = {"available": True, "digest": "x", "instant": "9007199254740993"}
            self.parents = {}
            self.calls = []
            self.shots = None
            self.drawn_while_posing = 0  # frames the editor publishes between the two moves of a pose
            self.screenshot_frames = 8
            self.settle_timed_out = False
            self.instance = "1"  # the active scene object; a test changes it mid-film

        def named(self, name):
            return [arguments for called, arguments in self.calls if called == name]

        def tool(self, name, **arguments):
            self.calls.append((name, arguments))
            if name == "olo_editor_step":
                self.ticks += arguments["frames"]
                self.origin = [100.0 * self.ticks, 0.0, 0.0]  # the floating origin follows the player
                return {}
            if name == "olo_game_state_digest":
                return {"simulationTick": self.ticks, **self.digest}
            if name == "olo_scene_list_entities":
                return {"entities": [{"id": i, "name": n, **({"parent": self.parents[i]} if i in self.parents else {})}
                                     for i, n in (("1", "Hut"), ("2", "Old Camera"), ("3", "Strategy Camera"))]}
            if name == "olo_entity_list_fields":
                primary = {"2": False, "3": True}.get(arguments["entity"])
                fields = [] if primary is None else [{"component": "CameraComponent", "fields": [{"field": "Primary", "value": primary}]}]
                return {"components": fields}
            if name == "olo_scene_summary":
                # The editor names its project file only when asked (it is an absolute path).
                named = {"projectFile": str(self.project)} if arguments.get("includeProjectFile") else {}
                return {"hasActiveScene": True, "isPlaying": True, **named, "worldOrigin": self.origin, "sceneInstance": self.instance}
            if name == "olo_editor_pause":
                return {"paused": True}
            if name == "olo_scene_open":
                return {"ok": True}
            if name == "olo_entity_set_field" and arguments["field"] == "Translation":
                self.frames += self.drawn_while_posing
            if name == "olo_entity_set_field" and arguments["field"] == "Rotation":
                self.posed.append(self.frames)
            if name in ("olo_scene_play", "olo_entity_set_field"):
                return {}
            if name == "olo_screenshot":
                self.frames += self.screenshot_frames
                shot = self.shots / f"{len(self.named(name))}.png"
                shot.write_text("")
                return {"path": str(shot), "settleTimedOut": self.settle_timed_out}
            if name == "olo_perf_snapshot":
                self.frames += 1
                return {"renderFrameNumber": self.frames - 1, "drawCalls": self.frames - 1, "triangles": 6, "crowdMembersSubmitted": 7, "cpuMs": 1.0, "gpuMs": None}
            raise RuntimeError(f"unexpected {name}")

    def setUp(self):
        super().setUp()
        self.client = self.Client(self.editor / "P/P.oloproj")
        self.client.shots = self.root / "shots"
        self.client.shots.mkdir()

    def film_live(self, *arguments, checked=None):
        """The command itself, with the dry run and the editor stood in for."""
        def play(exe, plan, out, backend, timeout):
            out.mkdir(parents=True, exist_ok=True)
            rows = checked or [row(0), row(1), row(2)]
            (out / "rows.jsonl").write_text("".join(json.dumps(r) + "\n" for r in rows))
            return report(rows, "dry-run")
        discovery = self.root / "editor.json"
        discovery.write_text("{}")
        with mock.patch.object(film, "play", side_effect=play), \
             mock.patch.dict(film.sys.modules, {"editor_mcp": mock.Mock(Client=lambda _: self.client)}):
            code, text = self.main("live", self.plan_file, "--exe", self.exe, "--discovery", discovery, "--no-sheet", *arguments)
        directory = self.root / film.OUTPUT / "t/live"
        rows = film.read_rows(directory) if (directory / "rows.jsonl").is_file() else []
        return code, text, rows, directory

    def test_it_steps_exactly_and_finds_the_primary_camera(self):
        editor = film.LiveEditor(self.client)
        editor.step(150)
        self.assertEqual(self.client.ticks, 157)
        self.assertEqual([a["frames"] for a in self.client.named("olo_editor_step")], [60, 60, 30])
        self.assertEqual(editor.camera(None), "3")

    def test_what_an_editor_cannot_load_is_refused_with_the_way_out(self):
        editor = film.LiveEditor(self.client)
        plan = {"project": "P", "input": {"fixture": "f"}}
        with self.assertRaisesRegex(film.FilmError, "--as-is"):
            editor.start(plan, as_is=False, project=self.client.project)
        editor.start(plan, as_is=True, project=self.client.project)

    def test_another_projects_editor_is_refused_before_it_opens_a_scene(self):
        self.client.project = self.editor / "P/Other.oloproj"  # beside it: the folder alone says nothing
        for arguments in ([], ["--as-is"]):
            with self.subTest(arguments=arguments):
                code, text, _, _ = self.film_live(*arguments)
                self.assertEqual(code, 2, text)
                self.assertIn("the plan was checked with", text)
        self.assertEqual(self.client.named("olo_scene_open"), [])

    def test_an_editor_that_cannot_say_where_its_origin_is_is_refused(self):
        with mock.patch.object(self.client, "tool", side_effect=lambda name, **a: {"hasActiveScene": True, "isPlaying": True}):
            code, text, _, _ = self.film_live("--as-is")
        self.assertEqual(code, 2)
        self.assertIn("older than this tool", text)

    def test_the_camera_stands_at_the_absolute_place_the_row_names(self):
        code, text, rows, _ = self.film_live()
        self.assertEqual(code, 0, text)
        written = [a["value"] for a in self.client.named("olo_entity_set_field") if a["field"] == "Translation"]
        # Two steps a picture, from tick 7: the origin is 0, then 900, then 1100 m along x.
        for value, filmed, origin in zip(written, rows, (0.0, 900.0, 1100.0), strict=True):
            self.assertAlmostEqual(value[0] + origin, filmed["camera"]["position"][0])
            self.assertAlmostEqual(value[2], filmed["camera"]["position"][2])

    def test_an_attached_camera_is_refused_and_the_last_film_stays(self):
        self.film_live()
        self.client.parents["3"] = "99"
        code, text, rows, _ = self.film_live()
        self.assertEqual(len(rows), 3)
        self.assertEqual(code, 2)
        self.assertIn("attached to the entity 99", text)

    def test_every_camera_write_names_the_scene_and_a_changed_scene_stops_the_film(self):
        code, text, _, _ = self.film_live()
        self.assertEqual(code, 0, text)
        writes = self.client.named("olo_entity_set_field")
        self.assertTrue(writes and all(w.get("expectSceneInstance") == "1" for w in writes))
        original = self.client.tool

        def switch_after_first_pose(name, **arguments):
            if name == "olo_entity_set_field" and arguments["field"] == "Rotation":
                self.client.instance = "2"  # Play restarted: another scene object under the same name
            return original(name, **arguments)

        self.client.tool = switch_after_first_pose
        code, text, _, _ = self.film_live()
        self.assertEqual(code, 2)
        self.assertIn("scene changed during the film", text)

    def test_a_picture_whose_fresh_frames_timed_out_is_refused(self):
        # The editor says so in a text block too, which the client drops when a structured result exists.
        self.client.settle_timed_out = True
        code, text, _, _ = self.film_live()
        self.assertEqual(code, 2)
        self.assertIn("did not draw fresh frames", text)

    def test_a_live_row_has_the_clock_the_state_and_the_frame(self):
        code, text, rows, _ = self.film_live()
        self.assertEqual(code, 0, text)
        self.assertEqual([r["tick"] for r in rows], [7, 9, 11])
        self.assertEqual([r["step"] for r in rows], [0, 2, 4])
        self.assertAlmostEqual(rows[2]["seconds"], 4 / 60)
        self.assertEqual(rows[1]["instant"], 9007199254740993)
        self.assertEqual((rows[1]["frame"]["triangles"], rows[1]["frame"]["crowd_members"]), (6, 7))
        # The stand-in's draw count is the number of the frame it describes.
        for filmed, posed in zip(rows, self.client.posed, strict=True):
            self.assertGreater(filmed["frame"]["draw_calls"], posed, "a frame from before the camera was there")
        self.assertEqual(rows[1]["timing"]["cpu_ms"], 1.0)
        self.assertNotIn("no state digest", text)

    def test_frames_drawn_while_the_camera_moves_do_not_count_as_its_frame(self):
        # Two frames publish between the two moves, and the screenshot (one settle frame) publishes none.
        self.client.drawn_while_posing = 2
        self.client.screenshot_frames = 0
        code, text, rows, _ = self.film_live()
        self.assertEqual(code, 0, text)
        for filmed, posed in zip(rows, self.client.posed, strict=True):
            self.assertGreater(filmed["frame"]["draw_calls"], posed, "a frame from before the camera was there")

    def test_an_editor_without_a_digest_is_not_reported_as_having_one(self):
        self.client.digest = {"available": False, "reason": "No game module is active"}
        code, text, rows, directory = self.film_live()
        self.assertEqual(code, 0, text)
        self.assertIsNone(rows[0]["digest"])
        self.assertIsNone(rows[0]["instant"])
        self.assertIn("no state digest: none: No game module is active", text)
        self.assertNotIn("every row", film.read_json(directory / "film.json")["digest"])


if __name__ == "__main__":
    unittest.main()
