#!/usr/bin/env python3
"""The end-of-turn check: `pre-commit run --all-files`, minus what cannot have changed.

Called by claude-stop-hook.ps1 / .sh (Claude Code's Stop hook) and by the Stop hook of
.claude/mods/codex/codex.ts. Every session runs it at the end of every turn, so on a box with a
dozen sessions its cost is taken from the builds.

1. NOTHING CHANGED since the last run that passed in this worktree: skip it. "Nothing" is HEAD, the
   merge base with origin/master (the golden-twin check diffs from it), every staged, changed and
   untracked file's content, and the tools that run the hooks.
2. SOMETHING CHANGED: run everything except a suite in SLOW_SUITES whose own files (its `files:`
   pattern in .pre-commit-config.yaml) are the ones it last passed with.

Not noticed: a tracked file whose line endings alone changed (git calls it unchanged), and ignored
files. Neither shortcut applies to a push: claude-push-format-guard.py and CI run every hook, every time. When
anything here is in doubt (git fails, no record, an unreadable one), everything runs.

The record is `olo-stop-check.json` in the worktree's own git directory. Exit status: pre-commit's,
0 for a skip, 127 when pre-commit is not on PATH.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

SLOW_SUITES = ("kestrel-package-tests", "fleet-tests", "stop-check-tests", "codex-adapter-tests")
CONFIG = ".pre-commit-config.yaml"
RECORD = "olo-stop-check.json"
TAG = "[claude-stop-hook]"


class Doubt(Exception):
    """The state cannot be told: run everything and record nothing."""


def git(root: Path, *args: str) -> bytes:
    done = subprocess.run(["git", *args], cwd=root, capture_output=True)
    if done.returncode != 0:
        raise Doubt(f"git {args[0]}: {done.stderr.decode(errors='replace').strip()}")
    return done.stdout


def file_digest(path: Path) -> str:
    try:
        if path.is_symlink():
            return "link:" + os.readlink(path)
        if not path.exists():
            return "absent"
        if path.is_dir():
            raise Doubt(f"{path} is a repository of its own, whose changes git does not list here")
        with path.open("rb") as handle:
            return hashlib.file_digest(handle, "sha256").hexdigest()
    except OSError as error:
        raise Doubt(f"{path}: {error}") from error


def tools_digest() -> str:
    """The programs the hooks run with: an update may change a verdict."""
    parts = [sys.version]
    for name in ("pre-commit", "python", "node", "pwsh"):
        found = shutil.which(name)
        if found:
            info = os.stat(found)
            parts.append(f"{found}|{info.st_size}|{info.st_mtime_ns}")
    return hashlib.sha256("\n".join(parts).encode()).hexdigest()


def changed_paths(status: bytes) -> list[str]:
    """Paths of `git status --porcelain=v2 -z`, a rename's old path left out (its entry names it)."""
    paths, entries = [], iter(status.split(b"\0"))
    for entry in entries:
        kind = entry[:1]
        if kind == b"1":
            path = entry.split(b" ", 8)[8]
        elif kind == b"2":
            path = entry.split(b" ", 9)[9]
            next(entries, None)
        elif kind == b"u":
            path = entry.split(b" ", 10)[10]
        elif kind == b"?":
            path = entry[2:]
        else:
            continue
        paths.append(os.fsdecode(path))
    return paths


def tree_digest(root: Path) -> str:
    status = git(root, "status", "--porcelain=v2", "-z", "--untracked-files=all", "--no-renames", "--ignore-submodules=none")
    digest = hashlib.sha256(git(root, "rev-parse", "HEAD"))
    base = subprocess.run(["git", "merge-base", "HEAD", "origin/master"], cwd=root, capture_output=True)
    digest.update(base.stdout + b"\0" + status)
    for path in changed_paths(status):
        digest.update(f"{path}\0{file_digest(root / path)}\0".encode(errors="surrogateescape"))
    return digest.hexdigest()


def suite_pattern(config: str, suite: str) -> re.Pattern[str]:
    """The suite's `files:` pattern, read without a YAML parser: the hook's python may have none."""
    block = re.search(rf"^    - id: {re.escape(suite)}\n(.*?)(?=^    - id: |^- repo: |\Z)", config, re.M | re.S)
    files = block and re.search(r"^      files: '(.*)'$", block.group(1), re.M)
    if not files:
        raise Doubt(f"{CONFIG} has no single-quoted files: pattern for {suite}")
    return re.compile(files.group(1).replace("''", "'"))


def suite_digests(root: Path) -> dict[str, str]:
    config = (root / CONFIG).read_text(encoding="utf-8")
    listed = git(root, "ls-files", "-z", "--cached", "--others", "--exclude-standard").split(b"\0")
    names = sorted({os.fsdecode(name) for name in listed if name})
    shared = hashlib.sha256(config.encode()).hexdigest()
    digests = {}
    for suite in SLOW_SUITES:
        pattern, digest = suite_pattern(config, suite), hashlib.sha256(shared.encode())
        for name in filter(pattern.search, names):
            digest.update(f"{name}\0{file_digest(root / name)}\0".encode(errors="surrogateescape"))
        digests[suite] = digest.hexdigest()
    return digests


def state(root: Path) -> dict | None:
    try:
        return {"tools": tools_digest(), "tree": tree_digest(root), "suites": suite_digests(root)}
    except (Doubt, OSError, ValueError) as reason:
        print(f"{TAG} cannot tell what changed, so everything runs: {reason}")
        return None


def load(path: Path) -> dict:
    try:
        record = json.loads(path.read_text(encoding="utf-8"))
        return record if isinstance(record, dict) and isinstance(record.get("suites"), dict) else {}
    except (OSError, ValueError):
        return {}


def save(path: Path, record: dict) -> None:
    part = path.with_name(f"{path.name}.{os.getpid()}")
    try:
        part.write_text(json.dumps(record), encoding="utf-8")
        os.replace(part, path)
    except OSError as error:
        # Two turns ending at once on Windows. An older record only ever costs a run: it holds
        # digests of states that did pass.
        part.unlink(missing_ok=True)
        print(f"{TAG} the result was not recorded: {error}")


def main() -> int:
    try:
        root = Path(os.fsdecode(git(Path.cwd(), "rev-parse", "--show-toplevel")).strip())
        record_path = Path(os.fsdecode(git(root, "rev-parse", "--absolute-git-dir")).strip()) / RECORD
    except Doubt:
        print(f"{TAG} not in a git repo, skipping")
        return 0
    pre_commit = shutil.which("pre-commit")
    if pre_commit is None:
        print(f"{TAG} pre-commit not found on PATH, skipping (install it with: pip install pre-commit)")
        return 127

    before, record = state(root), load(record_path)
    same_tools = before is not None and record.get("tools") == before["tools"]
    if same_tools and record.get("tree") == before["tree"]:
        print(f"{TAG} nothing changed since the last run that passed, skipping")
        return 0

    skipped = [s for s in SLOW_SUITES if same_tools and record["suites"].get(s) == before["suites"][s]]
    env = dict(os.environ)
    if skipped:
        env["SKIP"] = ",".join(filter(None, [env.get("SKIP", ""), *skipped]))
    note = f", without {', '.join(skipped)} (their files did not change)" if skipped else ""
    print(f"{TAG} running pre-commit on all files{note}...", flush=True)
    code = subprocess.run([pre_commit, "run", "--all-files"], cwd=root, env=env).returncode

    # Only a clean run counts, and only if nobody edited a file while it ran. A caller's own SKIP
    # left hooks out, so that run proves nothing either.
    if code == 0 and before is not None and not os.environ.get("SKIP") and state(root) == before:
        save(record_path, before)
    print(f"{TAG} done")
    return code


if __name__ == "__main__":
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(errors="replace")
    sys.exit(main())
