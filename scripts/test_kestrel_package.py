"""Offline tests of the KESTREL package scripts (issue #2163): scripts/steam/KestrelPackage.psm1,
which the two builders call, and RunBenchmark.cmd, which the benchmark ZIP ships. No cook, no
game and no window: the inputs are made up and KESTREL.exe is a stub built here.

    python -m unittest discover -s scripts -p test_kestrel_package.py -v
"""

from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

STEAM = Path(__file__).resolve().parent / "steam"
PWSH = shutil.which("pwsh")
NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)


def quoted(path: Path) -> str:
    """`path` as a PowerShell string literal. PowerShell reads the typographic quotes as ' too."""
    return "'" + re.sub("(['\u2018\u2019\u201a\u201b])", r"\1\1", str(path)) + "'"


def squeezed(text: str) -> str:
    """`text` without what PowerShell adds to an error to fit the terminal: colours, line breaks
    in place of spaces or inside a long word, and the bar in front of a wrapped line."""
    plain = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", text)
    return re.sub(r"\s+", "", re.sub(r"(?m)^\s*\|", "", plain))


def powershell(script: str, *arguments: str) -> subprocess.CompletedProcess[str]:
    """Runs `script` with the module loaded; its param() block takes `arguments`."""
    with tempfile.TemporaryDirectory() as folder:
        file = Path(folder) / "case.ps1"
        head, separator, body = script.partition("#body\n")
        if not separator:
            head, body = "", script
        file.write_text(
            f"{head}\n$ErrorActionPreference = 'Stop'\nImport-Module {quoted(STEAM / 'KestrelPackage.psm1')}\n{body}\n",
            encoding="utf-8",
        )
        return subprocess.run(
            [PWSH, "-NoProfile", "-NonInteractive", "-File", str(file), *arguments],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=120,
            creationflags=NO_WINDOW,
        )


class Helpers(unittest.TestCase):
    def test_a_coloured_and_wrapped_error_still_reads_as_its_text(self) -> None:
        # What PowerShell printed on the CI runner.
        printed = (
            "\x1b[31;1mException: \x1b[31;1mThe package is missing content:\x1b[0m\n\x1b[31;1m\x1b[31;1m[warning] [GameBuild] Failed to "
            "copy scene file Scenes/KestrelShell.olo: access\x1b[0m\n\x1b[31;1m     | \x1b[31;1mdenied\x1b[0m"
        )
        self.assertIn(squeezed("Failed to copy scene file Scenes/KestrelShell.olo: access denied"), squeezed(printed))
        self.assertNotIn(squeezed("Scripts/Door.lua"), squeezed(printed))

    @unittest.skipUnless(PWSH, "PowerShell 7 is not installed")
    def test_a_path_with_an_apostrophe_is_one_string(self) -> None:
        path = Path("C:/Users/O'Connor \u2019s/$home/OloEngineBase")
        said = powershell(f"[Console]::OutputEncoding = [Text.UTF8Encoding]::new()\nWrite-Output {quoted(path)}")
        self.assertEqual(said.returncode, 0, said.stderr)
        self.assertEqual(said.stdout.strip(), str(path))


@unittest.skipUnless(PWSH, "PowerShell 7 is not installed")
class PackageChecks(unittest.TestCase):
    def setUp(self) -> None:
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def git(self, *arguments: str) -> str:
        environment = {**os.environ, "GIT_CONFIG_GLOBAL": os.devnull, "GIT_CONFIG_SYSTEM": os.devnull}
        for name in ("GIT_DIR", "GIT_INDEX_FILE", "GIT_WORK_TREE"):
            environment.pop(name, None)
            os.environ.pop(name, None)
        return subprocess.run(
            ["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid", "-C", str(self.root), *arguments],
            check=True,
            capture_output=True,
            text=True,
            env=environment,
            creationflags=NO_WINDOW,
        ).stdout.strip()

    def checkout(self) -> Path:
        self.git("init", "-q")
        asset = self.root / "OloEditor" / "KestrelProject" / "asset.txt"
        asset.parent.mkdir(parents=True)
        asset.write_text("one", encoding="utf-8")
        self.git("add", ".")
        self.git("commit", "-q", "-m", "one")
        return asset

    def test_a_clean_checkout_passes_and_a_changed_or_new_file_is_refused(self) -> None:
        asset = self.checkout()
        check = "param($Repo)\n#body\nAssert-KestrelCheckout $Repo"
        clean = powershell(check, str(self.root))
        self.assertEqual(clean.returncode, 0, clean.stderr)
        asset.write_text("two", encoding="utf-8")
        changed = powershell(check, str(self.root))
        self.assertNotEqual(changed.returncode, 0)
        self.assertIn(squeezed("asset.txt"), squeezed(changed.stderr))
        asset.write_text("one", encoding="utf-8")
        (asset.parent / "new.txt").write_text("new", encoding="utf-8")
        added = powershell(check, str(self.root))
        self.assertNotEqual(added.returncode, 0)
        self.assertIn(squeezed("new.txt"), squeezed(added.stderr))

    @unittest.skipUnless(sys.platform == "win32", "a .cmd stands in for CMake")
    def test_a_candidate_names_every_build_option_and_stops_when_cmake_fails(self) -> None:
        self.checkout()
        self.git("update-ref", "refs/remotes/origin/master", "HEAD")
        in_master, options = self.failed_candidate()
        # Left out, a build folder's earlier choice would stay.
        self.assertLessEqual(
            {"-DOLO_GAME_PROJECT=KestrelProject", "-DOLO_WITH_CSHARP=ON", "-DOLO_WITH_STEAM=OFF", "-DKESTREL_PLAYTEST_BUILD=ON"}, set(options)
        )
        self.assertNotIn("WARNING", in_master.stdout)
        # A commit outside master is warned about and gets just as far, with the same exit code.
        self.git("commit", "-q", "--allow-empty", "-m", "two")
        outside, _ = self.failed_candidate()
        self.assertIn(squeezed(f"Commit {self.git('rev-parse', '--short=10', 'HEAD')} is not in origin/master"), squeezed(outside.stdout))
        self.assertEqual(outside.returncode, in_master.returncode)

    def run_candidate(self, tools: Path) -> subprocess.CompletedProcess[str]:
        """New-KestrelCandidate.ps1 on the checkout, with the CMake in `tools`."""
        return subprocess.run(
            [PWSH, "-NoProfile", "-NonInteractive", "-File", str(STEAM / "New-KestrelCandidate.ps1"), "-Checkpoint", "CP2"]
            + ["-Checkout", str(self.root), "-Destination", str(tools / "out"), "-WorkFolder", str(tools / "work")],
            env={**os.environ, "PATH": f"{tools}{os.pathsep}{os.environ['PATH']}"},
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120, creationflags=NO_WINDOW,
        )  # fmt: skip

    def failed_candidate(self) -> tuple[subprocess.CompletedProcess[str], list[str]]:
        """New-KestrelCandidate.ps1 on the checkout with a CMake that fails, and what CMake was asked for."""
        with tempfile.TemporaryDirectory() as folder:
            tools = Path(folder)
            (tools / "cmake.cmd").write_text('@>"%~dp0arguments.txt" echo %*\n@exit /b 3\n', encoding="ascii")
            done = self.run_candidate(tools)
            self.assertNotEqual(done.returncode, 0)
            self.assertIn("Configurefailedwithexitcode3", squeezed(done.stderr))
            self.assertEqual(sorted(p.name for p in tools.iterdir()), ["arguments.txt", "cmake.cmd"])
            return done, (tools / "arguments.txt").read_text(encoding="utf-8").split()

    @unittest.skipUnless(sys.platform == "win32", "a .cmd stands in for CMake")
    def test_a_candidate_stops_when_nothing_was_built_or_the_commit_moved(self) -> None:
        lock = self.root / ".claude/skills/run-oloengine/build-lock.ps1"
        lock.parent.mkdir(parents=True)
        # $PSScriptRoot is the checkout's: the second stand-in commits there while it "builds".
        move = "git -C $PSScriptRoot -c user.name=t -c user.email=t@example.invalid commit -q --allow-empty -m moved"
        for name, build, message in (
            ("stood down", "Write-Host '[build-lock] superseded - a newer build was queued'; exit 0", "OloRuntimewasnotbuilt"),
            ("moved", f"{move}; exit 0", "Thecheckoutmovedfrom"),
            ("built", "Write-Host '[build-lock] released'; exit 0", "BuildOloEditorandOloRuntimeinReleasewith"),
        ):
            with self.subTest(name), tempfile.TemporaryDirectory() as folder:
                lock.write_text(build, encoding="utf-8")
                if not (self.root / ".git").exists():
                    self.checkout()
                else:
                    self.git("commit", "-q", "-a", "-m", name)
                tools = Path(folder)
                (tools / "cmake.cmd").write_text("@exit /b 0\n", encoding="ascii")
                done = self.run_candidate(tools)
                self.assertNotEqual(done.returncode, 0)
                self.assertIn(message, squeezed(done.stderr))
                self.assertFalse((tools / "out").exists())

    def test_only_a_commit_outside_master_is_warned_about_and_the_exit_code_stays(self) -> None:
        self.checkout()
        # LASTEXITCODE is what a caller such as Invoke-Step reads next.
        check = "param($Repo, $Commit)\n#body\nWrite-KestrelBranchWarning $Repo $Commit\nexit $LASTEXITCODE"

        def said() -> str:
            commit = self.git("rev-parse", "--short=10", "HEAD")
            done = powershell(check, str(self.root), commit)
            self.assertEqual(done.returncode, 0, done.stderr)
            return squeezed(done.stdout).replace(commit, "HEAD")

        self.assertIn("CouldnotcheckwhethercommitHEADisinorigin/master", said())
        self.git("update-ref", "refs/remotes/origin/master", "HEAD")
        self.assertEqual(said(), "")
        self.git("commit", "-q", "--allow-empty", "-m", "two")
        self.assertIn("CommitHEADisnotinorigin/master", said())
        # Master moved on: an older commit of it is still fine.
        older = self.git("rev-parse", "HEAD")
        self.git("commit", "-q", "--allow-empty", "-m", "three")
        self.git("update-ref", "refs/remotes/origin/master", "HEAD")
        self.git("checkout", "-q", "--detach", older)
        self.assertEqual(said(), "")

    def test_a_checkout_that_moved_during_the_cook_is_refused(self) -> None:
        asset = self.checkout()
        commit = self.git("rev-parse", "--short=10", "HEAD")
        check = "param($Repo, $Commit)\n#body\nAssert-KestrelCheckout $Repo -Commit $Commit"
        # The editor's own preference file may change; what the cook reads may not.
        (self.root / "OloEditor" / "preferences.yaml").write_text("x", encoding="utf-8")
        same = powershell(check, str(self.root), commit)
        self.assertEqual(same.returncode, 0, same.stderr)
        asset.write_text("two", encoding="utf-8")
        self.assertNotEqual(powershell(check, str(self.root), commit).returncode, 0)
        self.git("commit", "-q", "-a", "-m", "two")
        moved = powershell(check, str(self.root), commit)
        self.assertNotEqual(moved.returncode, 0)
        self.assertIn(squeezed("moved"), squeezed(moved.stderr))

    def test_a_cook_that_left_content_out_is_refused_unless_the_line_is_accepted(self) -> None:
        log = self.root / "package-build.log"
        check = "param($Log, $Accept)\n#body\nAssert-KestrelCookLog $Log -Accept @($Accept | Where-Object { $_ })"
        log.write_text("[GameBuild] Staged 12 scene-referenced file(s)\n", encoding="utf-8")
        good = powershell(check, str(log))
        self.assertEqual(good.returncode, 0, good.stderr)
        for line in (
            "[GameBuild] The packaged game will not find Models/Hut.gltf",
            "AssetPackBuilder: asset 12 (Coat.abc) did not load and is NOT in the pack; the editor draws a placeholder",
            "[GameBuild] 1 registered asset(s) did not load and are NOT in the pack",
            "AssetPackBuilder: Failed to load asset 7 (Old.png)",
            "[GameBuild] Failed to copy scene file Scenes/KestrelShell.olo: access denied",
            "[GameBuild] Failed to copy script file Scripts/Door.lua: access denied",
        ):
            with self.subTest(line):
                log.write_text(f"before\n[warning] {line}\nafter\n", encoding="utf-8")
                refused = powershell(check, str(log))
                self.assertNotEqual(refused.returncode, 0)
                self.assertIn(squeezed(line), squeezed(refused.stderr))
        log.write_text("[GameBuild] The packaged game will not find Models/Hut.gltf\n", encoding="utf-8")
        accepted = powershell(check, str(log), r"Hut\.gltf$")
        self.assertEqual(accepted.returncode, 0, accepted.stderr)
        self.assertIn("Accepted cook warning", accepted.stdout + accepted.stderr)
        self.assertNotEqual(powershell(check, str(self.root / "missing.log")).returncode, 0)

    def test_a_manifest_of_another_commit_or_a_dirty_build_is_refused(self) -> None:
        check = "param($File, $Commit)\n#body\nAssert-KestrelManifest (Get-Content -LiteralPath $File -Raw) $Commit"
        manifest = self.root / "game.manifest"

        def run(build: str, commit: str) -> subprocess.CompletedProcess[str]:
            manifest.write_text(f"Game:\n  BuildId: {build}\n  Commit: {commit}\nGameModule: Kestrel\n", encoding="utf-8")
            return powershell(check, str(manifest), "0123456789")

        good = run("0.0.1+0123456789", "0123456789")
        self.assertEqual(good.returncode, 0, good.stderr)
        self.assertEqual(good.stdout.strip(), "0.0.1+0123456789")
        self.assertNotEqual(run("0.0.1+0123456789", "abcdefabcd").returncode, 0)
        dirty = run("0.0.1+0123456789-dirty", "0123456789")
        self.assertNotEqual(dirty.returncode, 0)
        self.assertIn(squeezed("changed checkout"), squeezed(dirty.stderr))

    def test_a_package_without_one_of_its_scenes_is_refused(self) -> None:
        check = "param($Package)\n#body\nAssert-KestrelScenes $Package"
        scenes = self.root / "Scenes" / "Scenes"
        scenes.mkdir(parents=True)
        for scene in ("KestrelShell", "KestrelStart", "KestrelStress"):
            (scenes / f"{scene}.olo").write_text("Scene: x\n", encoding="utf-8")
        whole = powershell(check, str(self.root))
        self.assertEqual(whole.returncode, 0, whole.stderr)
        (scenes / "KestrelShell.olo").unlink()
        missing = powershell(check, str(self.root))
        self.assertNotEqual(missing.returncode, 0)
        self.assertIn(squeezed("KestrelShell"), squeezed(missing.stderr))

    def test_the_symbols_are_kept_beside_the_package(self) -> None:
        runtime = self.root / "OloRuntime.exe"
        runtime.write_bytes(b"exe")
        kept = self.root / "symbols"
        check = "param($Exe, $To)\n#body\nSave-KestrelSymbols -Runtime $Exe -Destination $To -BuildId '0.0.1+x'"
        missing = powershell(check, str(runtime), str(kept))
        self.assertNotEqual(missing.returncode, 0, "a package without symbols was accepted")
        runtime.with_suffix(".pdb").write_bytes(b"pdb")
        saved = powershell(check, str(runtime), str(kept))
        self.assertEqual(saved.returncode, 0, saved.stderr)
        self.assertEqual((kept / "OloRuntime.pdb").read_bytes(), b"pdb")
        self.assertIn("0.0.1+x", (kept / "symbols.txt").read_text(encoding="ascii"))

    def test_the_readmes_name_the_build_and_say_how_to_start_on_vulkan(self) -> None:
        for function in ("Get-KestrelPlaytestReadme", "Get-KestrelBenchmarkReadme"):
            with self.subTest(function):
                readme = powershell(f"{function} '0.0.1+abc' '0123456789'")
                self.assertEqual(readme.returncode, 0, readme.stderr)
                self.assertIn("Build 0.0.1+abc (0123456789)", readme.stdout)
                readme.stdout.encode("ascii")
        playtest = powershell("Get-KestrelPlaytestReadme '0.0.1+abc' '0123456789'").stdout
        self.assertIn(r".\KESTREL.exe --rhi=vulkan", playtest)

    def test_an_owner_zip_without_the_vulkan_shaders_is_refused_before_anything_is_built(self) -> None:
        output = self.root / "out"
        result = subprocess.run(
            [PWSH, "-NoProfile", "-NonInteractive", "-File", str(STEAM / "Build-KestrelPlaytest.ps1"),
             "-OutputRoot", str(output), "-OwnerZip"],
            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120, creationflags=NO_WINDOW,
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(squeezed("-IncludeVulkan"), squeezed(result.stderr))
        self.assertFalse(output.exists())


# A packaged game that says which build it is, as OloRuntime does under --smoke-test.
RUNTIME_STUB = r"""
using System; using System.IO;
class Stub {
  static int Main(string[] args) {
    if (args.Length != 1 || args[0] != "--smoke-test") return 4;
    File.WriteAllText(Environment.GetEnvironmentVariable("OLO_LOG_FILE"),
        "[12:00:00] [info] OloEngine: [OloEngine Game] Build: 0.0.1+0123456789\n");
    return 0;
  }
}
"""


def build_stub(folder: Path, source: str, name: str = "KESTREL.exe") -> Path:
    code = folder / "stub.cs"
    code.write_text(source, encoding="utf-8")
    executable = folder / name
    subprocess.run(
        ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command",
         f"Add-Type -Path {quoted(code)} -OutputAssembly {quoted(executable)} -OutputType WindowsApplication"],
        check=True, capture_output=True, timeout=120, creationflags=NO_WINDOW,
    )
    return executable


@unittest.skipUnless(sys.platform == "win32" and PWSH, "needs Windows and PowerShell 7")
class PackagedRuntime(unittest.TestCase):
    def test_an_executable_of_another_build_is_refused(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            executable = build_stub(root, RUNTIME_STUB)
            check = (
                "param($Exe, $Root, $Build)\n#body\nAssert-KestrelRuntimeBuild -Executable $Exe "
                "-WorkingDirectory $Root -BuildId $Build -Log (Join-Path $Root 'check.log')"
            )
            same = powershell(check, str(executable), folder, "0.0.1+0123456789")
            self.assertEqual(same.returncode, 0, same.stderr)
            stale = powershell(check, str(executable), folder, "0.0.1+abcdefabcd")
            self.assertNotEqual(stale.returncode, 0)
            self.assertIn(squeezed("0.0.1+0123456789"), squeezed(stale.stderr))


# What RunBenchmark.cmd starts. It behaves as `mode.txt` in its folder says.
STUB = r"""
using System; using System.IO;
class Stub {
  static int Main(string[] args) {
    if (File.ReadAllText("mode.txt").Trim() == "fail") return 3;
    if (string.Join(" ", args) != "--rhi=opengl --playtest-benchmark") return 4;
    string folder = Path.Combine(Environment.GetEnvironmentVariable("LOCALAPPDATA"), @"KESTREL\PlaytestReports");
    Directory.CreateDirectory(folder);
    string file = Path.Combine(folder, "benchmark-0123456789abcdef.json");
    File.Copy("stub.json", file, true);
    File.WriteAllText("OloEngine.log", "[Playtest] Wrote " + file + "\n");
    return 0;
  }
}
"""
REPORT = {
    "schemaVersion": 3,
    "capability": "x",
    "resolution": {"width": 1920, "height": 1080},
    "startView": {"benchmarkScene": "KestrelStart", "frameCount": 300},
    "busiestView": {"benchmarkScene": "KestrelStress", "frameCount": 300},
}


@unittest.skipUnless(sys.platform == "win32", "RunBenchmark.cmd is a Windows script")
class RunBenchmark(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.build.cleanup)
        cls.stub = build_stub(Path(cls.build.name), STUB)

    def setUp(self) -> None:
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        # A space and a percent sign, as an extracted download may have.
        self.game = Path(temp.name) / "KESTREL 100% (1)"
        self.game.mkdir()
        shutil.copy(self.stub, self.game)
        shutil.copy(STEAM / "RunBenchmark.cmd", self.game)
        (self.game / "stub.json").write_text(json.dumps(REPORT), encoding="utf-8")
        self.environment = {**os.environ, "LOCALAPPDATA": str(Path(temp.name) / "Local")}

    def start(self, mode: str, *arguments: str) -> subprocess.Popen[str]:
        (self.game / "mode.txt").write_text(mode, encoding="utf-8")
        return subprocess.Popen(
            ["cmd.exe", "/d", "/c", r".\RunBenchmark.cmd", *arguments],
            cwd=self.game, env=self.environment, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, text=True, creationflags=NO_WINDOW,
        )

    def test_the_report_is_copied_next_to_the_command(self) -> None:
        output, _ = (process := self.start("pass", "/nopause")).communicate(timeout=120)
        self.assertEqual(process.returncode, 0, output)
        self.assertIn("Report saved to", output)
        copied = self.game / "benchmark-0123456789abcdef.json"
        self.assertEqual(json.loads(copied.read_text(encoding="utf-8")), REPORT)

    def test_a_failed_run_and_an_incomplete_report_say_so(self) -> None:
        output, _ = (process := self.start("fail", "/nopause")).communicate(timeout=120)
        self.assertEqual(process.returncode, 1, output)
        self.assertIn("Benchmark did not finish", output)
        (self.game / "stub.json").write_text(json.dumps({**REPORT, "schemaVersion": 2}), encoding="utf-8")
        output, _ = (process := self.start("pass", "/nopause")).communicate(timeout=120)
        self.assertEqual(process.returncode, 1, output)

    def test_a_double_click_waits_for_a_key_after_success_and_after_failure(self) -> None:
        for mode, code in (("pass", 0), ("fail", 1)):
            with self.subTest(mode):
                process = self.start(mode)
                try:
                    with self.assertRaises(subprocess.TimeoutExpired, msg="the window closed at once"):
                        process.wait(timeout=8)
                    output, _ = process.communicate("x\n", timeout=60)
                    self.assertEqual(process.returncode, code, output)
                finally:
                    process.kill()


@unittest.skipUnless(PWSH and sys.platform == "win32", "the packaged game is Windows only")
class PlaytestCheck(unittest.TestCase):
    """Test-KestrelPlaytest.ps1 up to its check of the package's files."""

    BEDS = """# Clip: a comment names no clip
Beds:
  - {Name: Wind, Clip: Audio/Beds/WindRecorded.wav, GainDb: -4}
  - Name: Rain
    Clip: "Audio/Beds/Rain.wav"  # the old one
"""

    def check(self, beds: str, clips: tuple[str, ...]) -> str:
        script = (STEAM / "Test-KestrelPlaytest.ps1").read_text(encoding="utf-8")
        required = re.search(r"(?s)\$required = @\((.*?)\n\)", script)
        assert required
        with tempfile.TemporaryDirectory() as folder:
            package = Path(folder) / "package"
            files = [name for name in re.findall(r"'([^']+)'", required[1])] + [f"Assets/Audio/Beds/{clip}" for clip in clips]
            for name in files:
                (package / name).parent.mkdir(parents=True, exist_ok=True)
                (package / name).write_text("content", encoding="utf-8")
            (package / "Assets/Audio/ResortSound.yaml").write_text(beds, encoding="utf-8")
            done = subprocess.run(
                [PWSH, "-NoProfile", "-NonInteractive", "-File", str(STEAM / "Test-KestrelPlaytest.ps1")]
                + ["-PackagePath", str(package), "-EvidenceDirectory", str(Path(folder) / "evidence")],
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120, creationflags=NO_WINDOW,
            )  # fmt: skip
            self.assertNotEqual(done.returncode, 0)
            return squeezed(done.stderr)

    def test_the_clips_the_bed_file_names_must_be_there(self) -> None:
        # The made-up manifest is refused next, so that message means every file was found.
        self.assertIn("ExpectedaversionedKESTREL", self.check(self.BEDS, ("WindRecorded.wav", "Rain.wav")))
        self.assertIn("Assets/Audio/Beds/WindRecorded.wav", self.check(self.BEDS, ("Wind.wav", "Rain.wav")))
        self.assertIn("Assets/Audio/Beds/Rain.wav", self.check(self.BEDS, ("WindRecorded.wav",)))
        # What the game's YAML reader takes as the name: quoted values, comments, braces over several lines.
        for value, clip in (
            ('{Name: Wind, Clip: "Audio/Beds/Rain#1, new.wav", GainDb: -4}', "Rain#1, new.wav"),
            ("{Name: Wind, Clip: 'Audio/Beds/Valley''s rain.wav'}  # Clip: Audio/Beds/Old.wav", "Valley's rain.wav"),
            ("{Clip: Audio/Beds/Rain#2.wav, Name: Wind}", "Rain#2.wav"),
            ("Name: Wind\n    Clip: Audio/Beds/Rain, new.wav  # Name: old", "Rain, new.wav"),
            ('{"Name":"Wind","Clip" : "Audio/Beds/Rain5.wav"}', "Rain5.wav"),
            ("{\n      Name: Wind,\n      Clip: Audio/Beds/Rain4.wav,\n      GainDb: -4\n    }", "Rain4.wav"),
        ):
            with self.subTest(value):
                beds = f"Beds:\n  - {value}\n"
                self.assertIn("ExpectedaversionedKESTREL", self.check(beds, (clip,)))
                self.assertIn(squeezed(f"Missing or empty package file: Assets/Audio/Beds/{clip}"), self.check(beds, ()))
        # Names that no file can have on Windows, or that are spelled differently: the message shows what was read.
        for value, read in (
            (r'{Name: Wind, Clip: "Audio\\Beds\\Rain3.wav"}', r"Assets/Audio\Beds\Rain3.wav"),
            ('{Name: "Wind, Clip: Fake.wav", Clip: "Audio/Beds/Rain, Name: 2.wav"}', "Assets/Audio/Beds/Rain, Name: 2.wav"),
        ):
            with self.subTest(value):
                self.assertIn(squeezed(f"Missing or empty package file: {read}"), self.check(f"Beds:\n  - {value}\n", ()))
        # YAML the check does not read: it must say so, not pass with a wrong name.
        for value in ("&c Audio/Beds/Wind.wav", "|\n      Audio/Beds/Wind.wav", '"Audio/Beds/Wind.wav" extra', "Audio/Beds/Wind.wav\n      more", "[Audio/Beds/Wind.wav]"):
            with self.subTest(value):
                said = self.check(f"Beds:\n  - Name: Wind\n    Clip: {value}\n", ("Wind.wav",))
                self.assertIn("ResortSound.yaml:thischeck", said)
        self.assertIn("names1clips", self.check("Beds:\n  - {Name: Wind, Clip: Audio/Beds/Wind.wav}\n  - {Name: Rain}\n", ("Wind.wav",)))


@unittest.skipUnless(PWSH, "PowerShell 7 is not installed")
class DocumentedSweep(unittest.TestCase):
    """The block of docs/ops/shipping.md that builds the tests of a candidate and runs them."""

    def run_block(self, build: str) -> tuple[subprocess.CompletedProcess[str], bool]:
        page = (STEAM.parents[1] / "docs/ops/shipping.md").read_text(encoding="utf-8")
        block = next(b for b in re.findall(r"(?s)```powershell\n(.*?)```", page) if "gtest_sweep.py" in b)
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            lock = root / ".claude/skills/run-oloengine/build-lock.ps1"
            lock.parent.mkdir(parents=True)
            lock.write_text(build, encoding="utf-8")
            (root / "block.ps1").write_text("function python { Set-Content swept.txt yes }\n" + block, encoding="utf-8")
            done = subprocess.run(
                [PWSH, "-NoProfile", "-NonInteractive", "-File", str(root / "block.ps1")], cwd=root,
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120, creationflags=NO_WINDOW,
            )  # fmt: skip
            return done, (root / "swept.txt").exists()

    def test_it_sweeps_only_what_it_has_just_built(self) -> None:
        done, swept = self.run_block("Write-Host '[build-lock] released'; exit 0")
        self.assertEqual((done.returncode, swept), (0, True), done.stderr)
        for build in ("exit 3", "Write-Host '[build-lock] superseded - a newer build was queued'; exit 0"):
            with self.subTest(build):
                done, swept = self.run_block(build)
                self.assertFalse(swept)
                self.assertIn("Kestrel-Testswasnotbuilt", squeezed(done.stderr))


@unittest.skipUnless(PWSH, "PowerShell 7")
class Delivery(unittest.TestCase):
    """What New-KestrelCandidate.ps1 leaves where the owner plays."""

    PUBLISH = """param([string]$Root, [string]$Page)
#body
$gaps = Publish-KestrelCandidate -Target "$Root/out" -Playtest "$Root/KESTREL-CP2-abc.zip" -Benchmark "$Root/KESTREL-benchmark-abc.zip" `
    -Symbols "$Root/symbols" -Page $Page
"gaps $gaps"
"""

    def inputs(self, folder: str, game: str = "KESTREL/KESTREL.exe") -> Path:
        root = Path(folder)
        for name in ("KESTREL-CP2-abc.zip", "KESTREL-benchmark-abc.zip"):
            with zipfile.ZipFile(root / name, "w") as archive:
                archive.writestr(game, "game")
        (root / "KESTREL-CP2-abc.zip.sha256").write_text("hash")
        (root / "symbols").mkdir()
        (root / "symbols/OloRuntime.pdb").write_text("pdb")
        return root

    def test_the_folder_holds_the_zips_the_unpacked_game_the_page_and_the_symbols(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = self.inputs(folder)
            done = powershell(self.PUBLISH, str(root), "# finished page")
            self.assertEqual(done.returncode, 0, done.stderr)
            found = sorted(p.relative_to(root / "out").as_posix() for p in (root / "out").rglob("*") if p.is_file())
            self.assertIn("gaps False", done.stdout)
        self.assertEqual(
            found,
            ["KESTREL-CP2-abc.zip", "KESTREL-CP2-abc.zip.sha256", "KESTREL-benchmark-abc.zip"]
            + ["Playtest/KESTREL/KESTREL.exe", "READ-ME-FIRST.md", "symbols/OloRuntime.pdb"],
        )

    def test_a_folder_in_use_and_a_zip_without_the_game_are_refused(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = self.inputs(folder)
            (root / "out").mkdir()
            (root / "out/old.zip").write_text("an earlier candidate")
            done = powershell(self.PUBLISH, str(root), "page")
            self.assertNotEqual(done.returncode, 0)
            self.assertIn("isnotempty", squeezed(done.stderr))
            self.assertEqual([p.name for p in (root / "out").iterdir()], ["old.zip"])
        with tempfile.TemporaryDirectory() as folder:
            done = powershell(self.PUBLISH, str(self.inputs(folder, game="Other/file.txt")), "page")
            self.assertNotEqual(done.returncode, 0)
            self.assertIn("hasnoKESTREL.exe", squeezed(done.stderr))
            self.assertFalse((Path(folder) / "out").exists(), "half a delivery was left behind")
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder) / "out").mkdir()
            self.assertNotEqual(powershell(self.PUBLISH, str(self.inputs(folder, game="Other/file.txt")), "page").returncode, 0)
            self.assertEqual(list((Path(folder) / "out").iterdir()), [], "an empty folder that was there stays, and stays empty")

    @unittest.skipUnless(sys.platform == "win32", "Windows share modes")
    def test_a_folder_another_delivery_has_reserved_is_left_alone(self) -> None:
        # The other delivery starts after this one's first look at the folder, and has finished half.
        other = """param($Root, $Page)
#body
$module = Get-Module KestrelPackage
$held = & $module { param($Target) Lock-KestrelFolder $Target } "$Root/out"
New-Item -ItemType Directory "$Root/out" | Out-Null
& $module { function script:Assert-KestrelNewFolder { } }
Set-Content "$Root/out/theirs.zip" 'theirs'
"""
        with tempfile.TemporaryDirectory() as folder:
            root = self.inputs(folder)
            done = powershell(other + self.PUBLISH.partition("#body\n")[2], str(root), "page")
            self.assertNotEqual(done.returncode, 0)
            self.assertIn("Anotherdeliveryinto", squeezed(done.stderr))
            self.assertEqual([p.name for p in (root / "out").iterdir()], ["theirs.zip"])
            self.assertFalse((root / "out.lock").exists(), "a delivery that ended leaves no reservation")

    def test_a_file_in_the_place_of_the_reservation_is_not_deleted(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = self.inputs(folder)
            (root / "out.lock").write_text("somebody else's")
            done = powershell(self.PUBLISH, str(root), "page")
            self.assertNotEqual(done.returncode, 0)
            self.assertIn("out.lock", squeezed(done.stderr))
            self.assertEqual((root / "out.lock").read_text(), "somebody else's")
            self.assertFalse((root / "out").exists())

    @unittest.skipUnless(sys.platform == "win32", "drive letters")
    def test_a_drive_that_does_not_exist_is_refused(self) -> None:
        drive = next(f"{letter}:/" for letter in "QRSTUVWXYZ" if not os.path.exists(f"{letter}:/"))
        done = powershell(f"Assert-KestrelNewFolder '{drive}Playtest/KESTREL-CP2'")
        self.assertNotEqual(done.returncode, 0)
        self.assertIn("doesnotexist", squeezed(done.stderr))

    def test_symbols_without_the_pdb_are_refused(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            root = self.inputs(folder)
            (root / "symbols/OloRuntime.pdb").unlink()
            done = powershell(self.PUBLISH, str(root), "page")
            self.assertNotEqual(done.returncode, 0)
            self.assertIn("holdsnoOloRuntime.pdb", squeezed(done.stderr))
            self.assertFalse((root / "out").exists())

    def test_the_written_page_names_this_build_and_says_what_is_missing(self) -> None:
        page = powershell(
            "Get-KestrelOwnerPage -Checkpoint CP2 -Commit abc -Playtest p.zip -Benchmark b.zip -Date ([datetime]'2027-01-08')"
        ).stdout
        for text in ("# KESTREL CP2: read me first", "Build abc, 8 January 2027", "`p.zip`", "`b.zip`", "`.\\KESTREL.exe --rhi=vulkan`"):
            self.assertIn(text, page)
        self.assertEqual(page.count("TO WRITE"), 2)


if __name__ == "__main__":
    unittest.main()
