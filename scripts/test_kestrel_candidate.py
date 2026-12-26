"""Offline tests of what scripts/steam/New-KestrelCandidate.ps1 checks a candidate with:
check_asset_pack.py, hidden_desktop.py (Windows only) and gtest_sweep.py. No game, no engine.

    python -m unittest discover -s scripts -p test_kestrel_candidate.py -v
"""

from __future__ import annotations

import argparse
import contextlib
import io
import json
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE / "steam")]

import check_asset_pack  # noqa: E402
import gtest_sweep  # noqa: E402
import hidden_desktop  # noqa: E402


def pack(assets: dict[int, bytes], references: list[tuple[int, str]]) -> bytes:
    """An asset pack with one more asset, 99: a mesh whose materials name one of `references` each, after an empty one."""
    slots = [struct.pack("<QBI", i, 1, len(p)) + p.encode() for i, p in references]
    unused = struct.pack("<QBI", 0, 0, 0)
    materials = b"".join(b"\1" + struct.pack("<I", 4) + b"Rock" + bytes(61) + slot + unused * 4 + bytes(28) + unused for slot in slots)
    stored = {**assets, 99: b"\0" * 16 + b"OMAT" + struct.pack("<II", 4, len(slots) + 1) + b"\0" + materials}
    offset = check_asset_pack.TABLE_OFFSET + len(stored) * check_asset_pack.ENTRY.size
    table = b""
    for asset, data in stored.items():
        table += check_asset_pack.ENTRY.pack(asset, offset, len(data), 1, 0)
        offset += len(data)
    head = b"OOLP" + struct.pack("<IQQ", 10, 0, check_asset_pack.INDEX_OFFSET) + struct.pack("<IIQQ", len(stored), 0, 0, 0)
    return head + table + b"".join(stored.values())


class AssetPack(unittest.TestCase):
    def test_a_reference_with_its_asset_in_the_pack_is_fine(self) -> None:
        # The engine leaves the path out where the pack ships the texture.
        for path in ("", "Assets/Steel.png"):
            self.assertEqual(check_asset_pack.missing(pack({7: b"pixels"}, [(7, path)])), (1, {}), path)

    def test_a_texture_that_only_this_pc_has_is_named(self) -> None:
        count, lost = check_asset_pack.missing(pack({7: b"pixels", 9: b""}, [(7, "a.png"), (8, "b.png"), (0, "c.png"), (9, "d.png"), (6, "")]))
        self.assertEqual(count, 5)
        self.assertEqual(sorted(lost), ["b.png", "c.png", "d.png", "texture of material 'Rock'"])

    def test_a_file_it_cannot_read_never_counts_as_checked(self) -> None:
        good = pack({7: b"pixels"}, [(7, "a.png")])
        for name, data in {"cut": good[:60], "cut header": good[:20], "other": b"PK" + good[2:], "new pack": good.replace(b"OOLP\x0a", b"OOLP\x0b"), "no references": pack({7: b"pixels"}, []), "new layout": good.replace(b"OMAT\x04", b"OMAT\x05")}.items():
            with tempfile.TemporaryDirectory() as folder, contextlib.redirect_stdout(io.StringIO()):
                file = Path(folder) / "AssetPack.olopack"
                file.write_bytes(data)
                self.assertEqual(check_asset_pack.main([str(file)]), 1, name)


class SweepPlan(unittest.TestCase):
    LISTING = "Running main()\nFast.\n  A\n  B\nAll/Slow.  # TypeParam = int\n  C/0  # GetParam() = 1\n  D/0\nVulkanX.\n  E\n  F\nOff.\n  DISABLED_G\n"

    def test_the_listing_gives_every_enabled_case_once(self) -> None:
        suites = gtest_sweep.parse_listing(self.LISTING)
        self.assertEqual(suites["All/Slow."], ["All/Slow.C/0", "All/Slow.D/0"])
        self.assertNotIn("Off.", suites)

    def test_every_case_runs_once_in_the_asked_order(self) -> None:
        suites = gtest_sweep.parse_listing(self.LISTING)
        chunks = gtest_sweep.plan(suites, {"All/Slow.C/0": 300, "All/Slow.D/0": 300}, single="Vulkan", last="Slow")
        self.assertEqual(sorted(sum(chunks, [])), sorted(sum(suites.values(), [])))
        self.assertEqual(chunks[0], ["Fast.A", "Fast.B"])
        self.assertIn(["VulkanX.E"], chunks)
        self.assertEqual(chunks[-2:], [["All/Slow.C/0"], ["All/Slow.D/0"]])


class SweepResults(unittest.TestCase):
    def sweep(self, folder: str, repeat: int = 1) -> gtest_sweep.Sweep:
        return gtest_sweep.Sweep(argparse.Namespace(program="tests.exe", out=folder, repeat=repeat), [])

    def test_a_crash_costs_one_case_and_that_one_gets_two_more_tries(self) -> None:
        log = "[ RUN      ] S.A\n[       OK ] S.A (3 ms)\n[ RUN      ] S.B\n"
        with tempfile.TemporaryDirectory() as folder, contextlib.redirect_stdout(io.StringIO()):
            sweep = self.sweep(folder)
            sweep.record("p0", ["S.A", "S.B", "S.C"], (-1073741819, False, 1.0, log))
            self.assertEqual(sweep.cases["S.A"]["status"], "OK")
            self.assertEqual([cases for _, cases in sweep.queue], [["S.B"], ["S.C"]])
            for _ in range(2):
                sweep.record("p1", ["S.B"], (-1073741819, False, 1.0, "[ RUN      ] S.B\n"))
            self.assertEqual(sweep.cases["S.B"]["status"], "CRASH")

    def finish(self, sweep: gtest_sweep.Sweep, outcomes: list[tuple[int, bool, float, str]], processes=(["S.A", "S.B"],)) -> int:
        """The sweep's exit code when its processes end with `outcomes`, one after another."""
        sweep.options.workers = 1
        sweep.fill = lambda: ([sweep.add(cases) for cases in processes], setattr(sweep, "total", 2))
        sweep.execute = lambda *_: outcomes.pop(0)
        with contextlib.redirect_stdout(io.StringIO()):
            return sweep.run()

    def test_a_process_that_ends_badly_outside_a_case_fails_the_sweep(self) -> None:
        a, b = ("[ RUN      ] S.%s\n[       OK ] S.%s (3 ms)\n" % (case, case) for case in "AB")
        for name, outcomes, expected in (
            ("all well", [(0, False, 1.0, a + b)], 0),
            ("after the last case", [(3, False, 1.0, a + b)], 1),
            ("between two cases", [(3, False, 1.0, a), (0, False, 1.0, b)], 1),
        ):
            with tempfile.TemporaryDirectory() as folder:
                sweep = self.sweep(folder)
                self.assertEqual(self.finish(sweep, outcomes), expected, name)
                self.assertEqual(sweep.counts(), {"OK": 2}, name)

    def test_a_suite_without_vulkan_is_fine_only_beside_one_with_it(self) -> None:
        a, b = ("[ RUN      ] S.%s\n[       OK ] S.%s (3 ms)\n" % (case, case) for case in "AB")
        skipped = "[ RUN      ] S.A\n[  SKIPPED ] S.A (3 ms)\n"
        complaint = "OloEngine-Tests: --olo-require-vulkan was given but no device-gated Vulkan test executed.\n"
        for name, outcomes, expected in (
            ("beside one with it", [(3, False, 1.0, a + complaint), (0, False, 1.0, b)], 0),
            ("no process used it", [(3, False, 1.0, a + complaint), (3, False, 1.0, b + complaint)], 1),
            ("its case was skipped", [(3, False, 1.0, skipped + complaint), (0, False, 1.0, b)], 0),
            ("an abort has the same code", [(3, False, 1.0, a), (0, False, 1.0, b)], 1),
            ("a crash is no proof of it", [(5, False, 1.0, "[ RUN      ] S.A\n"), (3, False, 1.0, b + complaint), (3, False, 1.0, a + complaint)], 1),
            ("a crash beside one with it", [(5, False, 1.0, "[ RUN      ] S.A\n"), (0, False, 1.0, b), (3, False, 1.0, a + complaint)], 0),
        ):
            with tempfile.TemporaryDirectory() as folder:
                sweep = self.sweep(folder)
                self.assertEqual(self.finish(sweep, outcomes, [["S.A"], ["S.B"]]), expected, name)
                self.assertFalse(outcomes, name)

    def test_a_sweep_with_nothing_to_repeat_does_not_show_that_vulkan_works(self) -> None:
        for extra, expected in ([], 0), (["--olo-rhi=vulkan", "--olo-require-vulkan"], 1):
            with tempfile.TemporaryDirectory() as folder, contextlib.redirect_stdout(io.StringIO()) as said:
                before = Path(folder) / "before.json"
                before.write_text(json.dumps({"cases": {"S.A": {"status": "OK"}}}), encoding="utf-8")
                options = argparse.Namespace(program="t", out=folder, failed=str(before), repeat=1, workers=1)
                self.assertEqual(gtest_sweep.Sweep(options, extra).run(), expected)
                self.assertEqual("asks for it" in said.getvalue(), bool(expected))

    def test_the_failures_of_a_repeated_run_can_be_repeated_again(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            before = Path(folder) / "before.json"
            tries = {"S/T.A/0#p0000": "FAILED", "S/T.A/0#p0001": "OK", "S/T.A/0#p0002": "CRASH", "S.B": "FAILED", "S.C": "OK"}
            before.write_text(json.dumps({"cases": {case: {"status": status} for case, status in tries.items()}}), encoding="utf-8")
            sweep = gtest_sweep.Sweep(argparse.Namespace(program="t", out=folder, failed=str(before), repeat=2), [])
            sweep.fill()
        self.assertEqual([cases for _, cases in sweep.queue], [["S/T.A/0"], ["S/T.A/0"], ["S.B"], ["S.B"]])

    def test_a_filter_that_matches_nothing_is_an_error(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            out = str(Path(folder) / "out")
            sweep = gtest_sweep.Sweep(
                argparse.Namespace(program="t", out=out, failed=None, weights=None, chunk=60, per_suite=False, single=None, first=None, last=None), []
            )
            sweep.list_suites = dict
            with self.assertRaisesRegex(SystemExit, "no enabled test"):
                sweep.fill()

    def test_a_program_that_runs_nothing_fails_every_case_instead_of_looping(self) -> None:
        with tempfile.TemporaryDirectory() as folder, contextlib.redirect_stdout(io.StringIO()):
            sweep = self.sweep(folder)
            sweep.record("p0", ["S.A", "S.B"], (3, False, 0.1, "missing DLL"))
            self.assertFalse(sweep.queue)
            self.assertEqual({r["status"] for r in sweep.cases.values()}, {"CRASH"})


@unittest.skipUnless(sys.platform == "win32", "Win32 desktops")
class HiddenDesktop(unittest.TestCase):
    def start(self, folder: str, program: str, *options: str) -> tuple[int, dict, str]:
        report, log = Path(folder) / "report.json", Path(folder) / "log.txt"
        command = [sys.executable, str(HERE / "steam/hidden_desktop.py"), "--report", str(report), "--log", str(log)]
        done = subprocess.run(
            [*command, *options, "--", sys.executable, "-c", program],
            timeout=120, creationflags=subprocess.CREATE_NO_WINDOW, capture_output=True, text=True,
        )  # fmt: skip
        self.assertTrue(report.exists(), done.stderr)
        return done.returncode, json.loads(report.read_text(encoding="utf-8")), log.read_text()

    def test_it_returns_the_programs_exit_code_and_output(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            code, report, log = self.start(folder, "import sys; print('ran'); sys.exit(7)")
        self.assertEqual((code, report["exit"], log.strip()), (7, 7, "ran"))
        self.assertEqual((report["seen"], report["desktop_closed"]), ([], True))

    def test_a_program_that_never_ends_is_ended_with_its_children(self) -> None:
        child = "import subprocess, sys, time; print(subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)']).pid, flush=True); time.sleep(60)"
        with tempfile.TemporaryDirectory() as folder:
            # Long enough for the program to start and print on a PC full of builds: with 4 s the log was empty once.
            code, _, log = self.start(folder, child, "--timeout", "15")
        self.assertEqual(code, 91)
        # int(): without the child's number tasklist would find nothing and prove nothing.
        listed = subprocess.run(["tasklist", "/FI", f"PID eq {int(log)}", "/NH"], check=True, capture_output=True, text=True, creationflags=subprocess.CREATE_NO_WINDOW)
        self.assertNotIn("python", listed.stdout.lower())

    def test_a_step_that_was_not_done_is_not_a_success(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            code, report, _ = self.start(folder, "pass", "--steps", '[[0, "shot", "a.png"]]')
        self.assertEqual((code, report["exit"], report["steps_left"]), (92, 92, [[0, "shot", "a.png"]]))

    def test_a_window_that_no_longer_answers_does_not_hold_up_the_end(self) -> None:
        # The picture waits for the window's thread, which sleeps.
        window = "import time, tkinter; w = tkinter.Tk(); w.title('KESTREL'); w.update(); time.sleep(100)"
        began = time.monotonic()
        with tempfile.TemporaryDirectory() as folder:
            picture = Path(folder) / "a.png"
            code, report, _ = self.start(folder, window, "--timeout", "8", "--steps", json.dumps([[2, "shot", str(picture)], [2, "close"]]))
            self.assertFalse(picture.exists())
        self.assertEqual((code, report["titles"], report["desktop_closed"]), (91, ["KESTREL"], True), report)
        # The picture was asked for and never came; what was due after it is not done to a window that is gone.
        self.assertEqual([p.get("error") for p in report["pictures"]], ["the run ended before the window gave a picture"])
        self.assertEqual(report["steps_left"], [[2, "close"]])
        self.assertLess(time.monotonic() - began, 30)


class Steps(unittest.TestCase):
    def test_a_picture_in_any_colour_counts_and_an_empty_one_does_not(self) -> None:
        for name, pixel in (("blue", b"\x01\0\0\xff"), ("green", b"\0\x01\0\xff"), ("red", b"\0\0\x01\xff")):
            self.assertTrue(hidden_desktop.has_picture(b"\0\0\0\xff" * 500 + pixel + b"\0\0\0\xff" * 500), name)
        self.assertFalse(hidden_desktop.has_picture(b"\0\0\0\xff" * 1000))

    def test_a_wrong_step_is_refused_before_the_start(self) -> None:
        good = '[[14, "key", 40, 336], [15, "text", "name"], [16, "wheel", -5], [17, "shot", "a.png"], [18, "close"]]'
        self.assertEqual(len(hidden_desktop.read_steps(good)), 5)
        for wrong in ('[[1, "click", 3]]', '[[1, "key", 40]]', "[[1]]", "nonsense"):
            with self.assertRaises(ValueError, msg=wrong):
                hidden_desktop.read_steps(wrong)


if __name__ == "__main__":
    unittest.main()
