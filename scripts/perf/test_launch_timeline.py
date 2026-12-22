"""Windowless checks for the packaged launch regression gate."""

import contextlib
import io
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import launch_timeline as launch


TRACE = """[info] OLO: [LaunchEntry] unix_us=1020000
[RHI] Backend: OpenGL (source: --rhi flag)
[Launch] window_created us=30000
[Launch] shader_prepare_begin us=45000
[Launch] first_present us=72000
[LaunchPump] us=160000 gap_us=108000
[Launch] first_content us=180000
[Launch] shader_prepare_begin us=200000
[Runtime] Asset pack loaded successfully
[Launch] shell_ready us=400000
[Launch] loading_present us=500000
[LaunchWork] compiles=17 compile_ms=2900.5
[Launch] menu_present us=980000
"""
SMOKE = TRACE + "[Playtest] Launcher rendered and exiting\n"


class LaunchTimelineTest(unittest.TestCase):
    def test_separates_menu_and_world_passes_without_adding_parallel_work(self):
        log = TRACE.replace("[Launch] menu_present", """[Launch] first_update_begin us=800000
[LaunchPass] us=850000 cpu_ms=42.120 name=Menu
[Launch] first_update_end us=900000
[Launch] menu_present""") + """
[Launch] mouse_release us=1100000
[Launch] load_request us=1200000
[Launch] first_update_begin us=1500000
[Launch] graph_begin us=1510000
[LaunchPass] us=1600000 cpu_ms=75.000 name=Shadow pass
[LaunchPass] us=1600001 cpu_ms=90.000 name=Terrain
[Launch] first_update_end us=1610000
[Launch] playing_present us=1700000
"""
        menu, world = launch.parse_trace(log, 1000000, "OpenGL", "load")["first_updates"]
        self.assertEqual(menu["passes_cpu_ms"], [(42.12, "Menu")])
        self.assertIsNone(menu["before_graph_ms"])
        self.assertEqual(world["start_us"], 1520000)
        self.assertEqual(world["elapsed_ms"], 110)
        self.assertEqual(world["before_graph_ms"], 10)
        self.assertEqual(world["passes_cpu_ms"], [(90, "Terrain"), (75, "Shadow pass")])
        for marker in ("first_update_end", "first_update_begin"):
            with self.assertRaisesRegex(ValueError, "first update"):
                launch.parse_trace(log.replace(marker, "missing", 1), 1000000, "OpenGL", "load")

    def test_includes_loader_time_and_preserves_overlapping_work(self):
        result = launch.parse_trace(SMOKE, 1000000, "OpenGL", "menu")
        self.assertEqual(result["summary"]["first_present_ms"], 92)
        self.assertEqual(result["summary"]["first_content_ms"], 200)
        self.assertEqual(result["pump_gaps_us"], [(180000, 108000)])
        self.assertEqual(result["summary"]["menu_present_ms"], 1000)
        self.assertEqual([t for name, t in result["events_us"] if name == "shader_prepare_begin"],
                         [65000, 220000])
        self.assertEqual(result["cumulative_work"], ["compiles=17 compile_ms=2900.5"])

    def test_load_uses_save_selection_not_continue_or_startup_loading(self):
        log = TRACE.replace("OpenGL", "Vulkan") + """
[Launch] mouse_release us=1100000
[Launch] mouse_release us=1800000
[Launch] load_request us=1900000
[Launch] loading_present us=2100000
[Launch] playing_present us=2800000
"""
        result = launch.parse_trace(log, 1000000, "Vulkan", "load")["summary"]
        self.assertEqual(result["click_to_loading_ms"], 300)
        self.assertEqual(result["click_to_playing_ms"], 1000)
        with self.assertRaises(ValueError):
            launch.parse_trace(log, 1000000, "Vulkan", "new")

    def test_same_window_paint_occurs_before_graphics_takeover(self):
        paint = "[Launch] window_painted us=38000\n"
        log = SMOKE.replace("[Launch] shader_prepare_begin us=45000", paint + "[Launch] shader_prepare_begin us=45000")
        summary = launch.parse_trace(log, 1000000, "OpenGL", "menu")["summary"]
        self.assertEqual(summary["window_painted_ms"], 58)
        self.assertEqual(summary["first_present_ms"], 92)
        for invalid in (log.replace(paint, paint * 2),
                        log.replace(paint, "[Launch] transition_painted us=37000\n" + paint),
                        SMOKE + "[Launch] window_painted us=999999\n",
                        SMOKE.replace("[Launch] window_created", "[Launch] window_painted us=9000\n[Launch] window_created")):
            with self.assertRaisesRegex(ValueError, "game window"):
                launch.parse_trace(invalid, 1000000, "OpenGL", "menu")

    def test_present_cadence_excludes_menu_dwell(self):
        log = TRACE + """
[LaunchProgress] us=500000 completed=1 total=2 phase=Starting services
[LaunchProgress] us=530000 completed=2 total=2 phase=Starting services
[Launch] mouse_release us=1800000
[Launch] new_request us=1900000
[Launch] loading_present us=1920000
[LaunchProgress] us=1920000 completed=0 total=4 phase=Opening scene
[LaunchProgress] us=1965000 completed=1 total=4 phase=Preparing scene
[Launch] playing_present us=2000000
"""
        result = launch.parse_trace(log, 1000000, "OpenGL", "new")
        summary = result["summary"]
        self.assertEqual(result["loading_frames"][-1], (1985000, 1, 4, "Preparing scene"))
        self.assertEqual(summary["longest_loading_gap_ms"], 450)
        self.assertEqual(summary["loading_frame_count"], 4)
        later = log + "[LaunchProgress] us=10000000 completed=1 total=2 phase=Returning to menu\n"
        self.assertEqual(launch.parse_trace(later, 1000000, "OpenGL", "new")["summary"]["longest_loading_gap_ms"], 450)

    def test_native_panel_paints_are_distinct_from_hidden_glfw_presents(self):
        log = TRACE.replace("[Launch] window_created", "[Launch] splash_painted us=9000\n[Launch] window_created") + """
[LaunchWindow] paints=31 longest_tick_ms=20
[Launch] mouse_release us=1100000
[Launch] new_request us=1101000
[Launch] transition_painted us=1112000
[Launch] loading_present us=1133000
[LaunchPump] us=2000000 gap_us=860000
[LaunchWindow] paints=7 longest_tick_ms=27
[Launch] playing_present us=2200000
"""
        parsed = launch.parse_trace(log, 1000000, "OpenGL", "new")
        summary = parsed["summary"]
        self.assertEqual(summary["splash_painted_ms"], 29)
        self.assertEqual(summary["click_to_panel_ms"], 12)
        self.assertEqual(summary["click_to_loading_ms"], 33)
        self.assertEqual(summary["loading_windows"][1], {"paints": 7, "longest_tick_ms": 27})
        self.assertEqual(parsed["pump_gaps_us"][-1][1], 860000)
        with self.assertRaisesRegex(ValueError, "panel order"):
            launch.parse_trace(log.replace("transition_painted", "splash_painted"), 1000000, "OpenGL", "new")

    def test_synchronous_switch_does_not_invent_a_loading_frame(self):
        log = TRACE + """
[Launch] mouse_release us=1800000
[Launch] new_request us=1900000
[Launch] playing_present us=2000000
"""
        result = launch.parse_trace(log, 1000000, "OpenGL", "new")["summary"]
        self.assertIsNone(result["click_to_loading_ms"])
        self.assertEqual(result["click_to_playing_ms"], 200)
        for invalid in (log.replace("mouse_release", "key"), log + "[Launch] scene_refused us=2100000"):
            with self.assertRaises(ValueError):
                launch.parse_trace(invalid, 1000000, "OpenGL", "new")

    def test_rejects_missing_or_misleading_evidence(self):
        for log in (TRACE, SMOKE + SMOKE, SMOKE.replace("OpenGL", "Vulkan"),
                    SMOKE.replace("first_present", "swap_attempt"),
                    SMOKE.replace("menu_present", "scene_start_end"),
                    SMOKE.replace("980000", "1000"), SMOKE.replace("pack loaded", "pack missing")):
            with self.subTest(log=log), self.assertRaises(ValueError):
                launch.parse_trace(log, 1000000, "OpenGL", "menu")

    def test_private_cold_warm_pair_and_strict_threshold(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            package = root / "package"
            package.mkdir()
            (package / "KESTREL.exe").write_bytes(b"fixture")
            (package / "game.manifest").write_text("fixture")
            (package / "Saves").mkdir()
            shaders = package / "assets" / "LaunchShaders" / "opengl"
            shaders.mkdir(parents=True)
            (shaders / "stage").write_bytes(b"baked")
            calls = []

            def record(command, *, cwd, env, **kwargs):
                self.assertIn("--playtest-smoke", command)
                self.assertFalse((cwd / "Saves").exists())
                cache = Path(env["OLO_SHADER_CACHE_DIR"]) / "opengl"
                self.assertEqual(cache.exists(), bool(calls))
                cache.mkdir(exist_ok=True)
                (cache / "cached").write_bytes(b"shader")
                path = Path(env["OLO_LOG_FILE"])
                calls.append(path.name)
                path.write_text(SMOKE)

            with patch.object(launch.subprocess, "run", side_effect=record), \
                    patch.object(launch.time, "time_ns", return_value=1000000000), \
                    contextlib.redirect_stdout(io.StringIO()) as table:
                with self.assertRaisesRegex(ValueError, "warm menu"):
                    launch.run_pair(package, root / "out", "OpenGL", "menu", None, 1000)
            self.assertEqual(calls, ["cold.log", "warm.log"])
            self.assertIn("menu_present", table.getvalue())
            self.assertTrue((root / "out" / "warm.json").exists())
            metadata = launch.json.loads((root / "out" / "run.json").read_text())
            self.assertEqual(metadata["launch_shaders"], {"stage": launch.hashlib.sha256(b"baked").hexdigest()})
            self.assertTrue((package / "Saves").exists())
            with self.assertRaises(FileExistsError):
                launch.run_pair(package, root / "out", "OpenGL", "menu", None, 1001)


if __name__ == "__main__":
    unittest.main()
