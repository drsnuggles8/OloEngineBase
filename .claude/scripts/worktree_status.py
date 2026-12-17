#!/usr/bin/env python3
"""Classify every non-base worktree of this repository: is it finished, or still work?

One gate, shared by /cleanup-worktree (removes the finished ones) and /resume-worktrees
(re-opens the unfinished ones), so a worktree one of them refuses is always one the other
handles. Read-only: it runs git and gh queries and changes nothing.

A worktree is COMPLETED only when all of these hold:

  landed   its HEAD is an ancestor of origin/master, or a MERGED PR's head commit equals
           its HEAD (the squash-merge form, which defeats the ancestor test);
  no PR    no OPEN pull request has the branch as its head;
  clean    `git status --porcelain` lists nothing but disposable output (see DISPOSABLE).

Anything else is INCOMPLETE, and the status says why.

  STANDBY (incomplete-standby) is the trap the three tests above miss on their own: a
  feature/* worktree /start-work scaffolded but no session has started yet. Its HEAD is the
  master commit it was cut from (so it "landed"), its only change is the git-ignored
  HANDOVER.md (disposable), and it has no PR. That is indistinguishable from a finished
  task except for one fact: a finished task had a PR. So a feature/* worktree whose
  branch never had a PR in any state is standby, never completed, with or without a
  HANDOVER.md (a hand-made feature branch an agent has not pushed yet is the same case).
  An abandoned one is removed only on the user's word, by slug.

Kinds:

  feature  a feature/* branch made by /start-work;
  other    any other branch (a bot branch such as renovate/*, a hand-made branch);
           classified the same way, but /cleanup-worktree never deletes the branch itself;
  detached a detached HEAD, typically a before-baseline checkout. It holds no task, so
           /resume-worktrees never re-opens it; it is completed when clean and on master.

The script fetches nothing: run `git fetch --prune origin` first, or every answer is
against a stale origin/master.

Usage:
  python .claude/scripts/worktree_status.py            # table
  python .claude/scripts/worktree_status.py --json     # machine-readable
  python .claude/scripts/worktree_status.py --slug foo # only feature/foo
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
from dataclasses import asdict, dataclass, field
from pathlib import Path

# Paths a finished task-loop worktree is normally dirty with. They are test or handover
# output (HANDOVER.md, and the staged loop's STATE.md and FINDINGS.md handoff files), so they do
# not make a worktree "work in progress". Anything else does. The exact names end in \Z, not $:
# `--porcelain -z` hands names over unquoted, and `$` also matches before a final newline, so an
# untracked `STATE.md\n` would count as the handoff file.
DISPOSABLE = (
    re.compile(r"^HANDOVER\.md\Z"),
    re.compile(r"^STATE\.md\Z"),
    re.compile(r"^FINDINGS\.md\Z"),
    re.compile(r"^OloEditor/assets/tests/visual/"),
    re.compile(r"^OloEditor/SupportedTargetTestGame/"),
)


def parse_porcelain_z(out: str) -> list[tuple[str, list[str]]]:
    """`git status --porcelain -z` output as (display line, paths) per entry, the entry's own path
    first. In -z mode git writes paths unquoted and NUL-separated, and a rename or copy as
    `XY <to>\0<from>\0`, so a file name holding " -> " stays one name (the plain format would have
    to be split on it)."""
    fields = out.split("\0")
    entries: list[tuple[str, list[str]]] = []
    i = 0
    while i < len(fields):
        record = fields[i]
        i += 1
        if len(record) < 4:
            continue  # the empty field after the last NUL
        xy, paths = record[:2], [record[3:]]
        if ("R" in xy or "C" in xy) and i < len(fields):
            paths.append(fields[i])
            i += 1
        entries.append((f"{xy} {paths[1]} -> {paths[0]}" if len(paths) > 1 else f"{xy} {paths[0]}", paths))
    return entries


def porcelain(path: str) -> list[tuple[str, list[str]]]:
    """Every changed or untracked entry of one worktree (`parse_porcelain_z`)."""
    return parse_porcelain_z(run(["git", "-C", path, "status", "--porcelain", "-z", "--untracked-files=all"]).stdout)


def disposable(paths: list[str]) -> bool:
    """An entry (`porcelain`) that lists only disposable output. A rename lists both sides and is
    disposable only if both are: `notes.md -> STATE.md` is uncommitted work."""
    return all(any(p.search(n) for p in DISPOSABLE) for n in paths)


@dataclass
class Worktree:
    path: str
    head: str
    branch: str | None
    kind: str = "feature"
    status: str = ""
    landed: str = ""  # "ancestor", "merged-pr #N", or ""
    open_pr: int | None = None
    wip_files: list[str] = field(default_factory=list)
    wip_paths: list[str] = field(default_factory=list)  # each WIP entry's own path, for its mtime
    disposable_files: int = 0
    has_handover: bool = False
    ever_had_pr: bool = False
    reasons: list[str] = field(default_factory=list)


def run(args: list[str], cwd: str | None = None, check: bool = True) -> subprocess.CompletedProcess:
    result = subprocess.run(args, cwd=cwd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if check and result.returncode != 0:
        raise RuntimeError(f"{' '.join(args)} failed ({result.returncode}): {result.stderr.strip()}")
    return result


def base_repo() -> str:
    common = run(["git", "rev-parse", "--path-format=absolute", "--git-common-dir"]).stdout.strip()
    return str(Path(common).parent)


def owner_repo(base: str) -> str:
    url = run(["git", "-C", base, "remote", "get-url", "origin"]).stdout.strip()
    match = re.search(r"github\.com[:/]([^/]+/[^/]+?)(?:\.git)?$", url)
    if not match:
        raise RuntimeError(f"cannot parse owner/repo from origin URL {url!r}")
    return match.group(1)


def list_worktrees(base: str) -> list[Worktree]:
    out = run(["git", "-C", base, "worktree", "list", "--porcelain"]).stdout
    trees: list[Worktree] = []
    for block in out.strip().split("\n\n"):
        fields = dict(line.split(" ", 1) if " " in line else (line, "") for line in block.splitlines())
        path = fields.get("worktree", "")
        if Path(path).resolve() == Path(base).resolve():
            continue
        branch = fields.get("branch", "").removeprefix("refs/heads/") or None
        trees.append(Worktree(path=path, head=fields.get("HEAD", ""), branch=branch))
    return trees


def gh_prs(repo: str, branch: str) -> list[dict]:
    """Every PR with this head branch, in any state (OPEN, MERGED, CLOSED)."""
    result = run(
        ["gh", "pr", "list", "--repo", repo, "--state", "all", "--head", branch,
         "--json", "number,headRefOid,mergedAt,state", "--limit", "50"],
        check=False,
    )
    if result.returncode != 0:
        # An unanswered PR query must not read as "no PR": that would mark live work completed.
        raise RuntimeError(f"gh pr list --head {branch} --state all failed: {result.stderr.strip()}")
    return json.loads(result.stdout or "[]")


def decide_status(tree: Worktree) -> str:
    """The gate itself, from facts classify() gathered. Pure, so it is unit-tested."""
    if tree.wip_files:
        return "incomplete-dirty"
    if tree.open_pr is not None:
        return "incomplete-open-pr"
    if tree.kind == "feature" and not tree.ever_had_pr:
        return "incomplete-standby"
    if not tree.landed:
        return "incomplete-unmerged"
    return "completed"


def add_porcelain(tree: Worktree) -> None:
    """Count the worktree's disposable entries and list the rest as work in progress."""
    for line, paths in porcelain(tree.path):
        if disposable(paths):
            tree.disposable_files += 1
        else:
            tree.wip_files.append(line)
            tree.wip_paths.append(paths[0])


def classify(tree: Worktree, base: str, repo: str) -> None:
    if tree.branch is None:
        tree.kind = "detached"
    elif not tree.branch.startswith("feature/"):
        tree.kind = "other"

    if not Path(tree.path).exists():
        tree.status = "missing"
        tree.reasons.append("registered but the directory is gone: `git worktree prune` clears it")
        return

    add_porcelain(tree)

    tree.has_handover = (Path(tree.path) / "HANDOVER.md").is_file()

    ancestor = run(["git", "-C", base, "merge-base", "--is-ancestor", tree.head, "origin/master"], check=False)
    if ancestor.returncode == 0:
        tree.landed = "ancestor"

    if tree.branch is not None:
        prs = gh_prs(repo, tree.branch)
        tree.ever_had_pr = bool(prs)
        open_prs = [pr for pr in prs if pr.get("state") == "OPEN"]
        if open_prs:
            tree.open_pr = open_prs[0]["number"]
        if not tree.landed:
            for pr in prs:
                if pr.get("state") == "MERGED" and pr.get("headRefOid") == tree.head:
                    tree.landed = f"merged-pr #{pr['number']}"
                    break

    if tree.wip_files:
        tree.reasons.append(f"{len(tree.wip_files)} changed or untracked non-disposable file(s)")
    if tree.open_pr is not None:
        tree.reasons.append(f"open PR #{tree.open_pr}")
    if not tree.landed:
        tree.reasons.append("HEAD is not on origin/master and no merged PR has this head")

    tree.status = decide_status(tree)
    if tree.status == "incomplete-standby":
        handover = "HANDOVER.md written" if tree.has_handover else "no HANDOVER.md"
        tree.reasons.append(f"standby: branch never had a PR ({handover}); not finished work")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--json", action="store_true", help="print JSON instead of a table")
    parser.add_argument("--slug", help="only the worktree on feature/<slug>")
    args = parser.parse_args()

    base = base_repo()
    repo = owner_repo(base)
    trees = list_worktrees(base)
    if args.slug:
        trees = [t for t in trees if t.branch == f"feature/{args.slug}"]
        if not trees:
            print(f"no worktree on feature/{args.slug}", file=sys.stderr)
            return 1

    for tree in trees:
        classify(tree, base, repo)

    if args.json:
        print(json.dumps({"base": base, "repo": repo, "worktrees": [asdict(t) for t in trees]}, indent=2))
        return 0

    print(f"base: {base}   repo: {repo}")
    for t in trees:
        label = t.branch or f"(detached {t.head[:9]})"
        why = "; ".join(t.reasons) if t.reasons else f"landed ({t.landed})"
        print(f"{t.status:20} {t.kind:8} {t.path}  [{label}]  {why}")
        for line in t.wip_files[:10]:
            print(f"{'':30}{line}")
        if len(t.wip_files) > 10:
            print(f"{'':30}... {len(t.wip_files) - 10} more")
    return 0


if __name__ == "__main__":
    sys.exit(main())
