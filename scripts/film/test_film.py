"""The play-and-film front end without a build, a GPU or an editor."""
import contextlib
import importlib.util
import io
import json
from pathlib import Path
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

    def test_a_fixtures_scene_is_checked_too(self):
        (self.editor / "f.json").write_text(json.dumps({"scene": "Scenes/None.olo"}))
        self.plan["input"] = {"fixture": "f.json", "configuration": "c.json"}
        self.assertIn("configuration:", film.missing_files(self.plan, self.editor)[0])
        (self.editor / "c.json").write_text("{}")
        self.assertIn("None.olo", film.missing_files(self.plan, self.editor)[0])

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

    def player(self, filmed):
        def play(exe, plan, out, backend, timeout):
            self.played.append(backend)
            return self.fake(out, [row(0), row(1), row(2)] if backend is None else filmed, "dry-run" if backend is None else "film")
        self.played = []
        return mock.patch.object(film, "play", side_effect=play)

    def test_a_film_that_changed_the_run_is_a_problem_and_a_clean_one_claims_no_look(self):
        with self.player([row(0), row(1, digest="moved"), row(2)]):
            code, text = self.main("run", self.plan_file, "--exe", self.exe, "--no-sheet", "--backend", "opengl")
        self.assertEqual(code, 1)
        self.assertIn("picture 1: digest", text)
        with self.player([row(0), row(1), row(2)]):
            code, text = self.main("run", self.plan_file, "--exe", self.exe, "--no-sheet")
        self.assertEqual((code, self.played), (0, [None, "opengl", "vulkan"]))
        self.assertIn("Nobody has looked", text)
        self.assertNotIn("pass", text.lower())

    def test_the_dry_runs_problem_keeps_the_gpu_idle(self):
        def play(exe, plan, out, backend, timeout):
            self.assertIsNone(backend)
            return self.fake(out, [row(0)], "dry-run", problems=[{"check": "camera", "message": "inside a tree"}], complete=False)
        with mock.patch.object(film, "play", side_effect=play):
            code, text = self.main("run", self.plan_file, "--exe", self.exe, "--no-sheet")
        self.assertEqual(code, 1)
        self.assertIn("inside a tree", text)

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


class Live(unittest.TestCase):
    """A stand-in editor whose clock moves only when it is stepped."""

    class Client:
        def __init__(self):
            self.ticks = 7
            self.calls = []

        def tool(self, name, **arguments):
            self.calls.append((name, arguments))
            if name == "olo_editor_step":
                self.ticks += arguments["frames"]
                return {}
            if name == "olo_game_state_digest":
                return {"simulationTick": self.ticks, "digest": "x"}
            if name == "olo_scene_list_entities":
                return {"entities": [{"id": "1", "name": "Hut"}, {"id": "2", "name": "Old Camera"}, {"id": "3", "name": "Strategy Camera"}]}
            if name == "olo_entity_list_fields":
                primary = {"2": False, "3": True}.get(arguments["entity"])
                fields = [] if primary is None else [{"component": "CameraComponent", "fields": [{"field": "Primary", "value": primary}]}]
                return {"components": fields}
            if name == "olo_scene_summary":
                return {"isPlaying": True}
            if name == "olo_editor_pause":
                return {"paused": True}
            raise RuntimeError(f"unexpected {name}")

    def test_it_steps_exactly_and_finds_the_primary_camera(self):
        client = self.Client()
        editor = film.LiveEditor(client)
        editor.step(150)
        self.assertEqual(client.ticks, 157)
        self.assertEqual([a["frames"] for n, a in client.calls if n == "olo_editor_step"], [60, 60, 30])
        self.assertEqual(editor.camera(None), "3")

    def test_what_an_editor_cannot_load_is_refused_with_the_way_out(self):
        editor = film.LiveEditor(self.Client())
        with self.assertRaisesRegex(film.FilmError, "--as-is"):
            editor.start({"project": "P", "input": {"fixture": "f"}}, as_is=False)
        editor.start({"project": "P", "input": {"fixture": "f"}}, as_is=True)


if __name__ == "__main__":
    unittest.main()
