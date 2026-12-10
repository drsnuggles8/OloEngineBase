#!/usr/bin/env python3
"""Fail if anything under OloRuntime/ names a game.

OloRuntime is the engine's shipping app; a game's front end (a launcher, a
playtest shell) reaches it only through the game module's app shell,
GameModuleRegistry::SetAppShell (issue #1983, owner decision D-5). Before that
seam the KESTREL playtest shell was compiled into OloRuntime behind
OLO_KESTREL_PLAYTEST, and the app matched on the module's name and on scene
filenames: every game-specific front end would have added more of that.

The game names are not hard-coded: each `olo_add_game_module(<Name> [NAMESPACE
<Ns>])` under OloEditor/<Project>/Source/ contributes <Name>, <Ns> and
<Project>, matched case-insensitively anywhere in a file (so OLO_KESTREL_PLAYTEST
and "KestrelProject" are caught along with Kestrel::). The check counts:

- every occurrence, so the report says how many are left, not just that one is;
- the files it read and the names it looked for, and it fails when either is
  empty or when OloRuntime/src/OloRuntimeApp.cpp is not among the files: a guard
  that read nothing would pass anything.

It runs its own negative control first, on a temporary tree with two made-up
modules (one spelled OLO_ADD_GAME_MODULE (...), CMake being case-insensitive),
named three times, and fails unless it finds exactly those three.
"""

from __future__ import annotations

import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

MODULE_RE = re.compile(
    r"\bolo_add_game_module[ \t]*\(\s*([A-Za-z][A-Za-z0-9_-]*)(?:[^)]*?\bNAMESPACE\s+([A-Za-z_][A-Za-z0-9_]*))?",
    re.S | re.I,
)
REQUIRED_FILE = Path("OloRuntime/src/OloRuntimeApp.cpp")


def game_names(root: Path) -> set[str]:
    names: set[str] = set()
    for cmake in sorted((root / "OloEditor").glob("*/Source/CMakeLists.txt")):
        text = cmake.read_text(encoding="utf-8", errors="replace")
        for match in MODULE_RE.finditer(text):
            names.add(match.group(1))
            if match.group(2):
                names.add(match.group(2))
            names.add(cmake.parent.parent.name)
    return names


def runtime_files(root: Path) -> list[Path]:
    """Tracked files plus untracked ones git does not ignore, so a local .vs/ or
    log is not read but a new source file is. Outside a git work tree (the
    negative-control fixture) every file on disk."""
    listed = subprocess.run(
        ["git", "-C", str(root), "ls-files", "-z", "--cached", "--others", "--exclude-standard", "--", "OloRuntime"],
        capture_output=True,
    )
    if listed.returncode == 0 and (root / ".git").exists():
        names = {name for name in listed.stdout.decode("utf-8", errors="replace").split("\0") if name}
        return sorted(Path(name) for name in names if (root / name).is_file())
    files = []
    for directory, _, filenames in os.walk(root / "OloRuntime"):
        for filename in filenames:
            files.append((Path(directory) / filename).relative_to(root))
    return sorted(files)


def scan(root: Path) -> tuple[list[str], int, set[str]]:
    names = game_names(root)
    files = runtime_files(root)
    if not names:
        return [], len(files), names
    pattern = re.compile("|".join(re.escape(name) for name in sorted(names, key=len, reverse=True)), re.I)
    findings = []
    for relative in files:
        try:
            lines = (root / relative).read_text(encoding="utf-8", errors="replace").splitlines()
        except OSError:
            continue
        for number, line in enumerate(lines, start=1):
            for match in pattern.finditer(line):
                findings.append(f"{relative.as_posix()}:{number}: names the game '{match.group(0)}'")
    return findings, len(files), names


def negative_control() -> str | None:
    with tempfile.TemporaryDirectory() as temp:
        root = Path(temp)
        (root / "OloEditor/FalconProject/Source").mkdir(parents=True)
        # CMake command names are case-insensitive and may have blanks before
        # the parenthesis; both spellings must still yield the game's names.
        (root / "OloEditor/FalconProject/Source/CMakeLists.txt").write_text(
            "OLO_ADD_GAME_MODULE (Falcon\n    NAMESPACE Falcon\n    SOURCES a.cpp)\n", encoding="utf-8"
        )
        (root / "OloEditor/HeronProject/Source").mkdir(parents=True)
        (root / "OloEditor/HeronProject/Source/CMakeLists.txt").write_text(
            "olo_add_game_module\t(Heron SOURCES b.cpp)\n", encoding="utf-8"
        )
        (root / "OloRuntime/src").mkdir(parents=True)
        (root / REQUIRED_FILE).write_text(
            "#ifdef OLO_FALCON_SHELL\n#include \"Falcon/Shell.h\"\n#endif\nint heron = 0;\nint main() {}\n", encoding="utf-8"
        )
        (root / "OloRuntime/CMakeLists.txt").write_text("project(OloRuntime)\n", encoding="utf-8")
        findings, scanned, names = scan(root)
        expected = {"Falcon", "FalconProject", "Heron", "HeronProject"}
        if names != expected or scanned != 2 or len(findings) != 3:
            return (
                f"negative control: expected 3 findings in 2 files for names "
                f"{sorted(expected)}, got {len(findings)} in {scanned} for {sorted(names)}"
            )
    return None


def main() -> int:
    if problem := negative_control():
        print(f"check_runtime_names_no_game.py: {problem}")
        return 1

    root = Path(__file__).resolve().parent.parent
    findings, scanned, names = scan(root)
    if not names:
        print("No olo_add_game_module(...) found under OloEditor/*/Source/: the guard has no names to look for.")
        return 1
    if scanned == 0 or not (root / REQUIRED_FILE).is_file():
        print(f"Read {scanned} files under OloRuntime/ and {REQUIRED_FILE.as_posix()} is missing: nothing was checked.")
        return 1
    for finding in findings:
        print(finding)
    if findings:
        print(
            f"\n{len(findings)} game name(s) in {scanned} OloRuntime/ files (looked for {', '.join(sorted(names))}). "
            "A game's front end belongs in its module and reaches OloRuntime through "
            "GameModuleRegistry::SetAppShell; see docs/guides/native-game-module.md."
        )
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
