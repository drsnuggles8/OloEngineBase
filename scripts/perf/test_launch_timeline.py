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
            self.assertTrue((package / "Saves").exists())
            with self.assertRaises(FileExistsError):
                launch.run_pair(package, root / "out", "OpenGL", "menu", None, 1001)


if __name__ == "__main__":
    unittest.main()
