#!/usr/bin/env python3
"""Fleet state for the /orchestrate loop: every task worktree, its session and its PR, and
what changed since the last look. The orchestrator model reads the output; the script does
the gathering so a quiet tick costs one command, not a dozen queries or peer messages.

Subcommands:
  status [--json] [--no-save]        snapshot now, print the EVENTS since the last snapshot
         [--max-age SECONDS]         and the STANDING items that still need someone, then each
                                     worktree's SESSIONS and the GPU window. --max-age reuses
                                     the GitHub/git half of a view at most that old (the olo-fleet
                                     mod's refresh); sessions, ledger and build lock stay live.
                                     One refresh runs at a time (view.lock): a caller that loses
                                     it shows the stale view and says so in `errors`.
                                     With --max-age a failing GitHub/git half falls back to the
                                     last view, said in `errors`; without it, status fails.
                                     --no-save writes neither ledger.json nor snapshot.json and
                                     takes no ledger lock: a promotion due now is shown, not made.
                                     It may refresh the shared view.json cache (that is the cache's
                                     job, one refresh at a time) but never the CI caches: only the
                                     orchestrator's saving call reads new job logs or the history
  gpu claim <slug> --on pc|server --kind timing|correctness --minutes MAX [--estimate N] [--pid P]
            [--not-before HH:MM] [--shareable] [--for WORKTREE_SLUG] [--wait [--poll S]]
            [--ready BINARY...]
                                     --on pc: take the owner's PC (the GPU box), or join its
                                     queue. Exit 0 granted, 3 queued, 4 refused (a timing claim
                                     outside 23:00-08:00), 1 refused (a timing claim without
                                     --ready binaries current with their worktree, see `gpu
                                     ready`). --on server: a run on the olo-ci
                                     runners; records nothing, prints the server's rules, exit 0.
                                     --for: a side claim's worktree (inferred for <my-slug>-x).
                                     --wait: block until it holds the box and, for timing, run
                                     `gpu start`; 3 on a timeout (queued after MAX minutes, or
                                     holding after 45 min of builds that cannot be frozen)
  gpu release <slug> [--hold-for MIN]
                                     give the box up (or leave the queue); the next eligible
                                     queued claim becomes the holder. Exit 1 when <slug> has no
                                     claim: nothing was released. --hold-for keeps the box
                                     reserved, idle, for the next run of a chain (max 30)
  gpu extend <slug> --minutes N      the holder keeps the box N more minutes from now
  gpu ready BINARY...                exit 0 when each binary is a file in a git worktree whose
                                     compiled sources (C/C++, CMake, vcpkg, C#) no commit or
                                     uncommitted edit changed after it was built; else exit 1
                                     naming the files
  gpu ack <slug> [--grant G]         acknowledge a promotion, optionally for this grant alone
  gpu start <slug> [--grant G]       a timing run is ready to measure: freeze other worktrees'
            [--wait-minutes N]       builds, wait until the box is quiet, start the claim's clock.
                                     Exit 0: measure now. 3: not quiet in time (default 8 min);
                                     4: too late for the window, queued again; 1: no such grant,
                                     or no timing claim
  gpu window --open-until HH:MM --reason TEXT | --close
                                     the owner's one-night override of the timing window
  gpu status [--no-ack] | gpu queue  who holds the box, and who waits
  launch <slug> [--dry-run]          start a background worker session in a standby worktree
         [--ignore-hold]
  resume <slug> | --held-for KIND    resume a worker by its FULL session id (stopping a running
         [--prompt TEXT] [--dry-run] copy first); exit 5 when it came back under a new id
  pause <slug> | --all --reason R    hold and stop background workers (the usage limit)
        [--kind usage] [--handoff-file F]
  note <slug> --text T               record a message just sent, so status shows follow-through
  hold <slug> --after-pr N [N ...]   record a start condition: launch only once these PRs merged
       [--note TEXT]                 (--note alone records a hold only a person can clear)
  release <slug>                     drop a hold
  overview [--json]                  one table: issues, model, session, PR, CI, threads, phase
  backlog [--include-milestone]      issue_scores.py rank minus every issue in flight and, by
                                     default, every milestone issue (#1891 item 15)
  ci [show|history|rerun-infra [--apply]|nightly [--file]]
                                     CI per PR, failures across PRs, red master and nightlies
  coderabbit [slots|findings|posted <PR>]
                                     the review reset and one review slot per limited or paused PR, closest to merge first;
             [--json]                findings [--days N]: the weekly learning loop over resolved
                                     findings; exit 3 (INCOMPLETE on stderr) = a partial count
  goal                               print the kickoff /goal (single source: start-work SKILL.md)

The staged loop (#2048, docs/process/task-loop.md; goals in docs/process/stage-goals.md):
  launch <slug> --stage A|B|C|D      one stage session; B runs on another provider than A, read-only,
         [--provider claude|codex|agy] and writes FINDINGS.md; D needs --event, and A/B/C append it
         [--model M] [--effort E]    to the goal as an orchestrator message (refused without --stage).
         [--event TEXT]              Each run is recorded in ledger.json `stages` (the per-PR ledger)
  dispatch [--apply]                 per worktree with a STATE.md: launch B, C or a D per new event
                                     (CodeRabbit review, red CI once every check is terminal, a
                                     conflict, a GPU grant); never into a live session, a hold, a
                                     full Claude capacity or a provider over its quota line
  watch [--interval S] [--once]      dispatch --apply in a loop: the script that waits for events
  usage [--json] [--refresh]         Claude, Codex and Antigravity meters in one table (usage.json)
  ledger [<slug>] [--rate WHO=N ...] per stage: model, effort, wall hours, tokens, quota moved;
         [--fix-review TEXT]         per PR: CodeRabbit rounds, threads per 1k changed lines;
                                     --fix-review records a fix session's pre-push review (5c)
  fix-reviewer --author P [--model M] --prompt FILE [--dry-run]
                                     review a fix diff (5c): another model family under its quota
                                     line runs it read-only; exit 1 when none can or it failed
  state <slug> [--set KEY=VALUE ...] print and check STATE.md's header, or update it

State lives in <git-common-dir>/olo-fleet/, beside the build-lock files: never committed,
shared by every worktree of the repository.
  ledger.json    holds, launches, the GPU claim, messages, CI re-runs and fix reviews (written by hold /
                 release / launch / resume / pause / note / gpu / a saving status, under
                 ledger.lock so two worktrees writing at once do not lose a write). Every key a
                 newer fleet.py added is optional: an older ledger loads unchanged
  snapshot.json  the previous status, so the next one reports only what changed
  view.json      the last gathered status, for `status --max-age`; never diffed against
  view.lock      held by the one caller refreshing view.json
  ci_history.json, ci_logs.json   job-duration medians (daily) and parsed failed-job logs (once each)
  usage.json     the three quota meters, reused for 10 min (`agy usage` is slow)
  runs/          each stage launch's goal, log and error log: <slug>-<stage>-<n>.*
  coderabbit_history.json         CodeRabbit's reviews and refusals of the last 48 h, the evidence the
                                  review slots are planned from (written by a gather that saw something new)

Outward actions are explicit subcommands: `launch`, `resume` and `pause` start or stop sessions
(launch may write the worktree's git-ignored .claude/settings.local.json, see
ensure_mcp_approval), `ci rerun-infra --apply` re-runs a run and `ci nightly --file` files an
issue. Everything else only reads. It never merges, closes, pushes or deletes. Run
`git fetch --prune origin` first, as for worktree_status.py.
"""

from __future__ import annotations

import argparse
import json
import ntpath
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from contextlib import contextmanager, nullcontext
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from pathlib import Path
from uuid import uuid4

sys.path.insert(0, str(Path(__file__).resolve().parent))
import worktree_status as ws  # noqa: E402  (the shared gate; same directory)
import fleet_ci as ci  # noqa: E402  (GitHub Actions and CodeRabbit, #1892)
import fleet_stages as st  # noqa: E402  (the staged task loop, #2048)
import fleet_roster as fr  # noqa: E402  (the model roster, #2099)

START_WORK_SKILL = Path(".claude/skills/start-work/SKILL.md")
LAUNCH_SETTLE_SECONDS = 60
CLAUDE_COMMAND_SECONDS = 60
STATUS_JSON_VERSION = 1  # bump when a `status --json` key changes meaning; the olo-fleet mod checks it
QUIET_TICKS = 3  # idle with an unchanged worktree for this many ticks in a row = "quiet" (stuck?)
SUCCESS_CONCLUSIONS = {"SUCCESS"}
PENDING_STATES = {"QUEUED", "IN_PROGRESS", "PENDING", "EXPECTED", "WAITING", "REQUESTED"}
FAILED_CONCLUSIONS = {"FAILURE", "TIMED_OUT", "CANCELLED", "ERROR", "STARTUP_FAILURE", "ACTION_REQUIRED"}


# --- pure helpers (unit-tested in test_fleet.py) ------------------------------------------

def now_iso() -> str:
    return datetime.now(timezone.utc).replace(microsecond=0).isoformat()


def slug_of(tree: dict) -> str:
    branch = tree.get("branch") or ""
    if branch.startswith("feature/"):
        return branch.removeprefix("feature/")
    return Path(tree["path"]).name


def parse_model_effort(handover: str) -> tuple[str, str] | None:
    """`**Opus 5.5, effort high**` under *Recommended model + effort* -> (claude-opus-5-5, high)."""
    match = re.search(
        r"\*\*\s*(Opus|Sonnet|Haiku|Fable)\s+(\d+(?:\.\d+)?)\s*,\s*effort\s+(low|medium|high|xhigh|max)\s*\*\*",
        handover,
        re.IGNORECASE,
    )
    if not match:
        return None
    family, version, effort = match.groups()
    return f"claude-{family.lower()}-{version.replace('.', '-')}", effort.lower()


def extract_goal(skill_text: str) -> str | None:
    """The one `/goal ...` line of start-work §5c: the kickoff has a single source."""
    lines = [line.strip() for line in skill_text.splitlines() if line.strip().startswith("/goal ")]
    return lines[0] if len(lines) == 1 else None


def summarize_checks(rollup: list[dict]) -> dict[str, list[str]]:
    """statusCheckRollup -> {success, pending, failed, other}: name lists."""
    out: dict[str, list[str]] = {"success": [], "pending": [], "failed": [], "other": []}
    for item in rollup or []:
        name = item.get("name") or item.get("context") or "?"
        status = (item.get("status") or "").upper()
        conclusion = (item.get("conclusion") or item.get("state") or "").upper()
        if status in PENDING_STATES or (item.get("__typename") == "CheckRun" and status != "COMPLETED"):
            out["pending"].append(name)
        elif conclusion in PENDING_STATES:
            out["pending"].append(name)
        elif conclusion in SUCCESS_CONCLUSIONS:
            out["success"].append(name)
        elif conclusion in FAILED_CONCLUSIONS:
            out["failed"].append(name)
        else:
            out["other"].append(f"{name}={conclusion or status or '?'}")  # NEUTRAL, SKIPPED, STALE
    for names in out.values():
        names.sort()
    return out


def gate_status(pr: dict) -> tuple[bool, list[str]]:
    """The machine-checkable half of the Phase 6 gate. The PR-body half (matrix, Found and
    fixed, Filed not fixed) is the worker's to show; this never claims it."""
    missing = []
    if pr.get("mergeable") != "MERGEABLE":
        missing.append(f"mergeable={pr.get('mergeable')}")
    checks = pr.get("checks", {})
    if checks.get("pending"):
        missing.append(f"{len(checks['pending'])} pending")
    if checks.get("failed"):
        missing.append("failed: " + ", ".join(checks["failed"]))
    if checks.get("other"):
        missing.append("not SUCCESS: " + ", ".join(checks["other"]))
    if pr.get("threads") is None:
        missing.append("thread count unknown")
    elif pr["threads"]:
        missing.append(f"{pr['threads']} unresolved thread(s)")
    return not missing, missing


def next_quiet_ticks(prev_record: dict | None, record: dict) -> int:
    """Count consecutive ticks a session sat idle while its worktree did not change at all.
    Idle alone is normal (a worker waits on a background build or CI); idle AND untouched for
    QUIET_TICKS ticks is what shwarm calls a quiet branch: ask the worker, don't act for it."""
    session = record.get("session") or {}
    if session.get("status") != "idle":
        return 0
    if not prev_record or prev_record.get("activity") != record.get("activity"):
        return 0
    return int(prev_record.get("quiet_ticks", 0)) + 1


def hold_cleared(hold: dict, merged: set[int]) -> bool:
    after = hold.get("after_prs") or []
    return bool(after) and all(n in merged for n in after)


def session_status(raw: dict) -> str:
    """One word for a `claude agents --json` row: busy, idle or blocked.

    The two fields disagree, so a blocked or waiting word in either one wins. Shapes recorded on
    2026-11-28/29 (testdata/): a background session waiting for its user shows `status` absent
    or `"waiting"` (with `waitingFor: "input needed"`) and `state: "blocked"`; one stopped by the
    5-hour usage limit shows `status: "idle", state: "blocked"`; an interactive session waiting
    on a prompt shows `status: "waiting"` and no `state`. Reading `status` first reported the
    usage-limit row as idle, and the orchestrator learned of it hours later."""
    status, state = raw.get("status"), raw.get("state")
    if {"blocked", "waiting"} & {status, state}:
        return "blocked"
    if status == "busy" or state == "working":
        return "busy"
    if status == "idle" or state == "idle":
        return "idle"
    return status or state or "?"


TERMINAL_SESSIONS = {"stopped", "failed", "finished", "completed", "exited"}


def session_record(raw: dict | None) -> dict | None:
    if not raw:
        return None
    return {"name": raw.get("name"), "id": raw.get("id") or (raw.get("sessionId") or "")[:8],
            "uuid": raw.get("sessionId"), "kind": raw.get("kind"), "status": session_status(raw),
            "raw_status": raw.get("status"), "raw_state": raw.get("state"), "waiting_for": raw.get("waitingFor")}


def session_label(tree: dict, holds: dict, slug: str) -> str:
    """working / idle / blocked / held / none: the per-worktree row the mod and the text show."""
    session = tree.get("session")
    if session:
        return {"busy": "working"}.get(session["status"], session["status"])
    return "held" if slug in holds else "none"


def hold_text(hold: dict) -> str:
    """`held, waits for #1824, #1828: <note>`."""
    prs = ", ".join(f"#{n}" for n in hold.get("after_prs", []))
    return "held" + (f", waits for {prs}" if prs else "") + (f": {hold['note']}" if hold.get("note") else "")


# The 5-hour usage limit is what the capacity cap protects, so the cap counts what uses tokens:
# a working or blocked session (a blocked one resumes work when answered), never an idle one
# waiting on CI. A session counts by its model: a Fable session wrote ~350k output tokens/h on
# 2026-11-29, several times an Opus one (#1891 item 11). The weights and the cap are the owner's
# to change; orchestrate §3 holds the rule.
CAPACITY_CAP = 6.0
MODEL_WEIGHTS = {"fable": 3.0, "opus": 1.0, "sonnet": 1.0, "haiku": 0.5}


def model_family(model: str | None) -> str | None:
    """`claude-opus-5-5` -> `opus`."""
    match = re.search(r"(fable|opus|sonnet|haiku)", model or "", re.IGNORECASE)
    return match.group(1).lower() if match else None


def capacity(cur: dict) -> dict:
    """Task sessions by state, and the load the cap compares: the weights of working and blocked
    sessions. A session whose model is unknown weighs 1 and is named in `unknown_model`."""
    out = {"working": 0, "idle": 0, "blocked": 0, "load": 0.0, "cap": CAPACITY_CAP, "models": {}, "unknown_model": []}
    for slug, tree in sorted(cur["worktrees"].items()):
        session = tree.get("session")
        if not session or tree.get("kind") != "feature":
            continue
        state = {"busy": "working"}.get(session["status"], session["status"])
        if state not in ("working", "idle", "blocked"):
            continue
        out[state] += 1
        family = model_family(tree.get("model"))
        if family:
            out["models"][family] = out["models"].get(family, 0) + 1
        if state != "idle":
            if not family:
                out["unknown_model"].append(slug)
            out["load"] += MODEL_WEIGHTS.get(family or "", 1.0)
    return out


def record_session(launch: dict, uuid: str) -> None:
    """Point a launch record at the session `uuid`. The same session (the launch's own full id, or
    its short id as the prefix: launch only saw the short one) keeps its model and effort; a
    different session drops them, because they described the session launch started."""
    same = launch_matches(launch, {"uuid": uuid}) and bool(launch.get("session_uuid") or launch.get("session_id"))
    if not same:
        launch.pop("model", None)
        launch.pop("effort", None)
        launch["adopted_at"] = now_iso()
    launch.update(session_uuid=uuid, session_id=uuid[:8])


def launch_matches(launch: dict, session: dict | None) -> bool:
    """The ledger's launch describes this live session: its full id, or its short id as a prefix.
    Another session in the same worktree (a worker started by hand) gets no borrowed model: its
    model is unknown, and CAPACITY counts it as 1 and names it."""
    if not session:
        return True  # nothing live: the launch is the best description of the worktree
    live = session.get("uuid") or session.get("id") or ""
    if launch.get("session_uuid"):
        return live == launch["session_uuid"]
    return bool(launch.get("session_id")) and live.startswith(launch["session_id"])


def capacity_line(c: dict) -> str:
    models = ", ".join(f"{k} x{v}" for k, v in sorted(c["models"].items())) or "models unknown"
    unknown = f"; model unknown for {', '.join(c['unknown_model'])} (counted as 1)" if c["unknown_model"] else ""
    return (f"{c['working']} working, {c['idle']} idle, {c['blocked']} blocked; load {c['load']:g} of {c['cap']:g} "
            f"(weights: {', '.join(f'{k} {v:g}' for k, v in MODEL_WEIGHTS.items())}; idle counts 0); {models}{unknown}")


def message_evidence(msg: dict | None, record: dict, gpu: dict | None, now: datetime,
                     view_taken_at: str | None = None) -> str | None:
    """What the fleet can see of a worker acting on the orchestrator's last message (`fleet.py
    note`). A successful SendMessage is not receipt (#1891 item 12), so the answer is computed from
    the world: the worktree changed, the ledger shows the worker's own GPU action, or nothing yet.
    The worktree comparison needs a view gathered after the note: a cached view from before it
    would show the worker's earlier commits as follow-through."""
    if not msg:
        return None
    try:
        sent = parse_time(msg["sent_at"])
    except (KeyError, TypeError, ValueError):
        return "unknown (no send time)"
    age = max(0, int((now - sent).total_seconds() // 60))
    seen = []
    try:
        fresh = view_taken_at is None or parse_time(view_taken_at) > sent
    except (TypeError, ValueError):
        fresh = False
    comparable = bool(msg.get("activity") and record.get("activity") and fresh)
    if comparable and record["activity"] != msg["activity"]:
        seen.append("worktree changed")
    slug = msg.get("slug")
    for entry in holders(gpu or {}) + list((gpu or {}).get("queue", [])):
        if slug not in (entry.get("slug"), entry.get("for")):  # a side claim acts for its worktree (#1920)
            continue
        # Stamps the worker writes itself. A promoted holder's `since` is set by someone else's
        # release, so it counts only for a claim granted at claim time.
        stamps = [entry.get("acked_at"), entry.get("queued_at"), None if entry.get("promoted_at") else entry.get("since")]
        if any(t and parse_time(t) > sent for t in stamps):
            seen.append("GPU ledger action")
    if seen:  # GPU evidence carries its own time stamps: shown even when the worktree can't be compared
        verdict = "acted: " + ", ".join(seen) + ("" if comparable else "; worktree comparison unknown")
    elif not comparable:
        why = "the view predates the message" if msg.get("activity") and record.get("activity") else "no activity marker"
        verdict = f"unknown ({why})"
    else:
        session = record.get("session") or {}
        verdict = "no sign yet" + (" (session working)" if session.get("status") == "busy" else "")
    text = msg.get("text", "")
    short = text if len(text) <= 60 else text[:57] + "..."
    return f'last message {age} min ago: "{short}" -> {verdict}'


def project_dir_name(path: str) -> str:
    """Claude Code's per-cwd transcript folder name: every non-alphanumeric becomes `-`."""
    return re.sub(r"[^A-Za-z0-9]", "-", path.rstrip("\\/"))


def find_session_uuid(short: str, worktree: str, projects_root: Path) -> str | None:
    """A short id -> its full UUID, from the worktree's transcripts (`<uuid>.jsonl`). None unless
    exactly one transcript starts with it: resuming a short id made a copy without the saved
    model, effort and permission mode (#1890 item 8)."""
    if not short:
        return None
    want = project_dir_name(worktree).lower()
    dirs = [d for d in projects_root.glob("*") if d.is_dir() and d.name.lower() == want] if projects_root.is_dir() else []
    found = {f.stem for d in dirs for f in d.glob(f"{short}*.jsonl")}
    return found.pop() if len(found) == 1 else None


def session_lines(cur: dict) -> list[str]:
    """One row per worktree: its session, and its hold whenever the ledger has one."""
    holds = cur.get("holds", {})
    lines = []
    for slug, tree in sorted(cur["worktrees"].items()):
        label = session_label(tree, holds, slug)
        session = tree.get("session")
        hold = holds.get(slug)
        if session:
            line = f"{slug}: {label} ({session.get('kind')} '{session.get('name')}')"
            if tree.get("model"):
                line += f" {tree['model']}{' ' + tree['effort'] if tree.get('effort') else ''}"
            if label == "blocked":
                line += f"; `claude attach {session.get('id') or session.get('name')}`"
            if hold:
                line += f"; also {hold_text(hold)}"
        elif hold:
            line = f"{slug}: {hold_text(hold)}"
        elif tree.get("baseline_for"):
            line = f"{slug}: baseline for {tree['baseline_for']}"
        else:
            line = f"{slug}: none"
        if tree.get("message"):
            line += f"; {tree['message']}"
        lines.append(line)
    return lines


# --- overview, baselines, backlog (#1891 items 13-15) --------------------------------------

def issue_numbers(name: str | None) -> list[int]:
    """The trailing issue numbers of a slug or branch: `foo-bar-1890-1891-1892` -> [1890, 1891, 1892]."""
    match = re.search(r"((?:-\d{3,6})+)(?:-before)?$", name or "")
    return [int(n) for n in re.findall(r"\d+", match.group(1))] if match else []


def baseline_parent(name: str, feature_slugs: list[str]) -> str | None:
    """A detached `OloEngine-<n...>-before` worktree's parent: the feature slug ending in the same
    issue numbers. None when it is not a baseline or no live worktree carries those numbers."""
    if not name.endswith("-before"):
        return None
    want = issue_numbers(name)
    if not want:
        return None
    matches = [slug for slug in feature_slugs if issue_numbers(slug)[-len(want):] == want]
    return matches[0] if len(matches) == 1 else None


def label_baselines(snap: dict) -> None:
    """Set `baseline_for` on each detached `*-before` worktree whose parent worktree is live. Local
    and cheap, so a cached view from an older fleet.py gets it too."""
    features = [slug for slug, r in snap["worktrees"].items() if r.get("kind") == "feature"]
    for slug, record in snap["worktrees"].items():
        if record.get("kind") == "detached" and slug.endswith("-before"):
            record["baseline_for"] = baseline_parent(slug, features) or record.get("baseline_for")


def baseline_rows(cur: dict, parent_prs: dict[str, dict]) -> list[str]:
    """Cleanup rows for baselines whose parent PR merged (or whose parent worktree reads completed),
    and a question for one whose parent PR closed unmerged. `parent_prs`: baseline slug ->
    {"number", "state"} of the parent's PR, for a parent whose worktree is gone."""
    rows = []
    for slug, tree in sorted(cur["worktrees"].items()):
        if tree.get("kind") != "detached" or not slug.endswith("-before"):
            continue
        parent = tree.get("baseline_for")
        parent_tree = cur["worktrees"].get(parent) if parent else None
        pr = parent_prs.get(slug)
        if parent_tree and parent_tree.get("status") == "completed":
            rows.append(f"baseline-cleanup {slug}: baseline for {parent}, which is merged ({parent_tree.get('landed')}); "
                        f"`git worktree unlock` it, then /cleanup-worktree {slug}")
        elif not parent_tree and pr and pr.get("state") == "MERGED":
            rows.append(f"baseline-cleanup {slug}: its parent PR #{pr['number']} merged; `git worktree unlock` it, "
                        f"then /cleanup-worktree {slug}")
        elif not parent_tree and pr and pr.get("state") == "AMBIGUOUS":
            rows.append(f"baseline-orphan {slug}: its issue numbers match several branches ({'; '.join(pr['candidates'])}); "
                        "ask the user which one it belongs to before removing it")
        elif not parent_tree and pr and pr.get("state") == "CLOSED":
            rows.append(f"baseline-orphan {slug}: its parent PR #{pr['number']} closed UNMERGED; ask the user before removing it")
    return rows


def pr_phase(pr: dict | None, tree: dict) -> str:
    """no PR / CI running / CI red / conflict / review / gate met. `gate met` is the machine half
    of Phase 6 only: the PR body's matrix and bug sections are the worker's to show."""
    if not pr:
        if tree.get("kind") == "detached":
            return "baseline" if tree.get("baseline_for") else "detached"
        if tree.get("session"):
            return "no PR"
        return {"incomplete-standby": "standby", "completed": "merged"}.get(tree.get("status"), "no PR")
    if pr.get("gate"):
        return "gate met (machine half)"
    if pr.get("mergeable") == "CONFLICTING":
        return "conflict"
    checks = pr.get("checks") or {}
    if checks.get("failed"):
        return "CI red"
    if checks.get("pending"):
        return "CI running"
    return "review"


def overview_rows(cur: dict) -> list[dict]:
    rows = []
    for slug, tree in sorted(cur["worktrees"].items()):
        pr_num = tree.get("open_pr")
        pr = cur.get("prs", {}).get(str(pr_num)) if pr_num else None
        checks = (pr or {}).get("checks") or {}
        rows.append({
            "worktree": slug,
            "issues": issue_numbers(slug) if tree.get("kind") == "feature" or tree.get("baseline_for") else [],
            "model": tree.get("model"), "effort": tree.get("effort"),
            "session": tree.get("session_state") or "none",
            "pr": pr_num, "passed": len(checks.get("success", [])), "running": len(checks.get("pending", [])),
            "failed": len(checks.get("failed", [])), "other": len(checks.get("other", [])),
            "threads": (pr or {}).get("threads"), "phase": pr_phase(pr, tree),
            "baseline_for": tree.get("baseline_for"),
        })
    return rows


def overview_table(rows: list[dict]) -> str:
    head = ["worktree", "issues", "model / effort", "session", "PR", "CI ok/run/red", "threads", "phase"]
    body = []
    for r in rows:
        model = (r["model"] or "?").replace("claude-", "") + (f" {r['effort']}" if r["effort"] else "")
        body.append([
            r["worktree"] + (f" (baseline for {r['baseline_for']})" if r["baseline_for"] else ""),
            " ".join(f"#{n}" for n in r["issues"]) or "-",
            model if r["model"] or r["effort"] else "-",
            r["session"],
            f"#{r['pr']}" if r["pr"] else "-",
            f"{r['passed']}/{r['running']}/{r['failed']}" + (f" +{r['other']}" if r["other"] else "") if r["pr"] else "-",
            "?" if r["pr"] and r["threads"] is None else str(r["threads"] or 0) if r["pr"] else "-",
            r["phase"],
        ])
    widths = [max(len(str(x)) for x in col) for col in zip(head, *body)]
    lines = ["  ".join(str(x).ljust(w) for x, w in zip(row, widths)).rstrip() for row in [head, *body]]
    lines.insert(1, "  ".join("-" * w for w in widths))
    lines.append("CI ok/run/red counts checks; +N are NEUTRAL/SKIPPED/other (not SUCCESS). `gate met` is the machine half "
                 "of Phase 6; the PR body's matrix and bug sections are the worker's to confirm.")
    return "\n".join(lines)


PR_CLAIM = re.compile(r"\b(?:close[sd]?|fix(?:e[sd])?|resolve[sd]?|refs?)\b:?\s+#(\d{3,6})", re.IGNORECASE)


def in_flight_numbers(worktree_names: list[str], branches: list[str], prs: list[dict], assigned: list[int]) -> dict[int, str]:
    """Issue number -> what claims it, by the /start-work registry rules: a worktree, a branch
    (local or origin/*), an open PR (its branch, and `#N` in its title or body) or an assignee."""
    claims: dict[int, str] = {}
    for name in worktree_names:
        for n in issue_numbers(name):
            claims.setdefault(n, f"worktree {name}")
    for b in branches:
        for n in issue_numbers(b.split("/", 1)[-1] if b.startswith(("origin/", "remotes/")) else b):
            claims.setdefault(n, f"branch {b}")
    for pr in prs:
        title = [int(x) for x in re.findall(r"#(\d{3,6})", pr.get("title") or "")]
        body = [int(x) for x in PR_CLAIM.findall(pr.get("body") or "")]  # a bare `#N` in a body is often context
        for n in issue_numbers(pr.get("headRefName")) + title + body:
            claims.setdefault(n, f"PR #{pr.get('number')}")
    for n in assigned:
        claims.setdefault(n, "assigned")
    return claims


# --- the GPU window: fleet_gpu.py (pure, unit-tested); fleet.py loads and saves the ledger -----

from fleet_gpu import *  # noqa: E402,F401,F403  (re-exported: callers and tests use fleet.<name>)
from fleet_gpu import (  # noqa: E402  (named for readers and linters)
    GPU_GRANTED, GPU_KINDS, GPU_NO_CLAIM, GPU_PLACES, GPU_QUEUED, GPU_REFUSED, HOLD_FOR_MAX_MINUTES, TIMING_END_HOUR,
    TIMING_START_HOUR, active_window, builds_ahead, can_share, claim_allowed, claim_end, describe_builds, empty_gpu, ends_in_window, expire, gpu_ack, gpu_ack_grant, gpu_claim, grant_of,
    gpu_events, gpu_extend, gpu_lines, gpu_release, gpu_schedule, gpu_standing, holders, is_empty, is_reserved,
    DRAIN_AFTER_MINUTES, ask_quiet, cannot_freeze, settle_quiet, drop_quiet, in_handover, is_clocked, is_measuring, may_start,
    next_timing_start, not_started, not_this_run, open_window, owner, parse_time, paused_lines, promote, put_back_late, reclaim,
    requeue_grant, restart_wait, server_run_message, start_clock, timing_allowed,
    timing_window_end,
)


def local_now() -> datetime:
    return datetime.now().astimezone().replace(microsecond=0)


def diff_events(prev: dict | None, cur: dict) -> list[str]:
    """Changes between two snapshots, one line each, for the orchestrator to act on."""
    if not prev:
        return ["baseline: first snapshot, nothing to compare (every STANDING item is current)"]
    events: list[str] = []
    pw, cw = prev.get("worktrees", {}), cur.get("worktrees", {})
    for slug in sorted(cw.keys() - pw.keys()):
        events.append(f"worktree-added {slug}: {cw[slug]['status']}")
    for slug in sorted(pw.keys() - cw.keys()):
        events.append(f"worktree-removed {slug}")
    for slug in sorted(cw.keys() & pw.keys()):
        a, b = pw[slug], cw[slug]
        if a["status"] != b["status"]:
            events.append(f"status {slug}: {a['status']} -> {b['status']}")
        sa, sb = (a.get("session") or {}).get("status"), (b.get("session") or {}).get("status")
        if sa != sb:
            events.append(f"session {slug}: {sa or 'none'} -> {sb or 'none'}")
    pp, cp = prev.get("prs", {}), cur.get("prs", {})
    for num in sorted(pp.keys() - cp.keys(), key=int):
        events.append(f"pr-left-open #{num} ({pp[num].get('branch')}): now {cur.get('closed_prs', {}).get(num, 'not open')}")
    for num in sorted(cp.keys() - pp.keys(), key=int):
        events.append(f"pr-opened #{num} ({cp[num].get('branch')})")
    for num in sorted(cp.keys() & pp.keys(), key=int):
        a, b = pp[num], cp[num]
        if a.get("head") != b.get("head"):
            events.append(f"pr-push #{num}: head {str(a.get('head'))[:9]} -> {str(b.get('head'))[:9]} (gate re-runs)")
        new_failed = sorted(set(b["checks"]["failed"]) - set(a["checks"]["failed"]))
        if new_failed:
            events.append(f"pr-check-failed #{num}: {', '.join(new_failed)}")
        if a.get("mergeable") != b.get("mergeable"):
            events.append(f"pr-mergeable #{num}: {a.get('mergeable')} -> {b.get('mergeable')}")
        if a.get("threads") != b.get("threads"):
            events.append(f"pr-threads #{num}: {a.get('threads')} -> {b.get('threads')}")
        if a.get("gate") != b.get("gate"):
            events.append(f"pr-gate #{num}: {'MET' if b.get('gate') else 'lost'}")
    for slug in sorted(set(cur.get("ready_to_launch", [])) - set(prev.get("ready_to_launch", []))):
        events.append(f"ready-to-launch {slug}: its hold cleared")
    if prev.get("builds_running") != cur.get("builds_running"):
        events.append(f"builds-running: {prev.get('builds_running')} -> {cur.get('builds_running')}")
    for issue in cur.get("new_issues", []):
        events.append(f"new-issue #{issue['number']}: {issue['title']}")
    events.extend(gpu_events(prev.get("gpu"), cur.get("gpu")))
    return events


def standing_items(cur: dict, ledger: dict, now: datetime | None = None, alive=None) -> list[str]:
    """What still needs someone right now, whether or not it changed."""
    items: list[str] = []
    for slug, tree in sorted(cur["worktrees"].items()):
        session = tree.get("session")
        if tree["status"] == "completed" and tree["kind"] != "detached":
            items.append(f"cleanup {slug}: completed ({tree.get('landed')}); /cleanup-worktree {slug}")
        if session and session.get("status") == "blocked":
            why = f" ({session['waiting_for']})" if session.get("waiting_for") else ""
            items.append(f"blocked {slug}: session '{session['name']}' waits on a prompt{why}; `claude attach {session.get('id') or session['name']}`")
        paused_hold = (ledger.get("holds", {}).get(slug) or {}).get("paused")
        if not session and paused_hold:  # before standby: a worker paused before its first change still resumes
            items.append(f"paused {slug}: {paused_hold.get('reason', '')} (since {paused_hold.get('at', '?')}); "
                         f"`fleet.py resume {slug}` when it may run again")
        elif tree["status"] == "incomplete-standby" and not session:
            hold = ledger.get("holds", {}).get(slug)
            if slug in cur.get("ready_to_launch", []):
                items.append(f"launch {slug}: hold cleared; fleet.py launch {slug}")
            elif hold:
                why = ", ".join(f"#{n}" for n in hold.get("after_prs", [])) or hold.get("note", "held")
                items.append(f"held {slug}: waits for {why}")
            else:
                items.append(f"launch {slug}: standby, no hold; fleet.py launch {slug}")
        elif session and slug in ledger.get("holds", {}):
            # launch drops the hold; one beside a live session is stale or was set by hand.
            items.append(f"stale-hold {slug}: a session runs but the ledger still says "
                         f"{hold_text(ledger['holds'][slug])}; `fleet.py release {slug}` if it no longer applies")
        pr_num = tree.get("open_pr")
        pr = cur["prs"].get(str(pr_num)) if pr_num else None
        if pr and pr.get("gate"):
            items.append(f"gate {slug}: PR #{pr_num} machine gate met; the user merges (body half: ask the worker)")
        elif session and session.get("status") == "idle" and tree["status"] != "completed":
            quiet = tree.get("quiet_ticks", 0) >= QUIET_TICKS
            if pr and pr.get("mergeable") == "CONFLICTING":
                items.append(f"conflict {slug}: PR #{pr_num} conflicts with master and the session is idle")
            elif pr and not pr["checks"]["pending"] and quiet:
                items.append(f"quiet {slug}: idle {tree['quiet_ticks']} ticks, PR #{pr_num} not at the gate ({'; '.join(pr['gate_missing'])})")
            elif not pr and quiet:
                items.append(f"quiet {slug}: idle {tree['quiet_ticks']} ticks with an untouched worktree, no PR yet")
    for num, pr in sorted(cur["prs"].items(), key=lambda kv: int(kv[0])):
        if not pr.get("worktree"):
            items.append(f"pr-without-worktree #{num} ({pr['branch']})")
    items.extend(baseline_rows(cur, cur.get("baseline_prs", {})))
    items.extend(gpu_standing(ledger.get("gpu"), now or parse_time(cur["taken_at"]), alive))
    return items


# --- gathering ------------------------------------------------------------------------------

def run_json(args: list[str], cwd: str | None = None) -> object:
    result = ws.run(args, cwd=cwd)
    return json.loads(result.stdout or "null")


def norm(path: str) -> str:
    """A path key that matches `git worktree list` against `claude agents --json` cwds. A drive
    path (`c:\\repos\\X` from claude, `C:/repos/X` from git) is folded the Windows way on every
    host, so the recorded fixtures match on Linux CI too; os.path.normcase there is a no-op."""
    if re.match(r"^[A-Za-z]:[\\/]", path):
        return ntpath.normcase(ntpath.normpath(path))
    return os.path.normcase(os.path.normpath(path))


def activity_marker(tree: ws.Worktree) -> str:
    """Changes whenever the worker commits or touches a changed file."""
    newest = 0
    for name in tree.wip_paths:
        try:
            newest = max(newest, int((Path(tree.path) / name).stat().st_mtime))
        except OSError:
            pass
    return f"{tree.head[:12]}:{len(tree.wip_files)}:{newest}"


def common_dir(base: str) -> Path:
    out = ws.run(["git", "-C", base, "rev-parse", "--path-format=absolute", "--git-common-dir"]).stdout.strip()
    return Path(out)


def fleet_dir(base: str) -> Path:
    path = common_dir(base) / "olo-fleet"
    path.mkdir(exist_ok=True)
    return path


def load(path: Path, default: dict) -> dict:
    if not path.exists():
        return default
    return json.loads(path.read_text(encoding="utf-8"))


@contextmanager
def temporary_sibling(path: Path):
    """Keep each writer's temporary file on the destination volume for atomic replacement.
    Two writers sharing one temp file once moved each other's half-written view.json into place."""
    tmp = path.with_name(f"{path.name}.{os.getpid()}.{time.monotonic_ns()}.tmp")
    try:
        yield tmp
    finally:
        tmp.unlink(missing_ok=True)


def save(path: Path, data: dict) -> None:
    with temporary_sibling(path) as tmp:
        tmp.write_text(json.dumps(data, indent=2, sort_keys=True), encoding="utf-8")
        os.replace(tmp, path)


def _try_lock(handle) -> bool:
    try:
        if os.name == "nt":
            import msvcrt
            handle.seek(0)
            msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl
            fcntl.flock(handle.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        return True
    except OSError:  # held by another handle (PermissionError on Windows, BlockingIOError on POSIX)
        return False


def _unlock(handle) -> None:
    if os.name == "nt":
        import msvcrt
        handle.seek(0)
        msvcrt.locking(handle.fileno(), msvcrt.LK_UNLCK, 1)
    else:
        import fcntl
        fcntl.flock(handle.fileno(), fcntl.LOCK_UN)


@contextmanager
def ledger_lock(fdir: Path, timeout: float = 30.0):
    """Serialise every read-modify-write of ledger.json across worktrees. A byte-range lock
    (msvcrt / flock) on a file that is never deleted: the OS drops it when its holder exits, so a
    crashed writer leaves nothing to take over, and two waiters cannot both win."""
    deadline = time.monotonic() + timeout
    with open(fdir / "ledger.lock", "a+b") as handle:
        while not _try_lock(handle):
            if time.monotonic() > deadline:
                raise RuntimeError(f"{fdir / 'ledger.lock'} held for over {timeout:.0f} s; another fleet.py is writing the ledger")
            time.sleep(0.1)
        try:
            yield
        finally:
            _unlock(handle)


def save_ledger(fdir: Path, ledger: dict) -> None:
    """Write the ledger, dropping GPU state only when no claim, window or scoped release remains."""
    if "gpu" in ledger and is_empty(ledger["gpu"]):
        ledger.pop("gpu")
    save(fdir / "ledger.json", ledger)


def process_start(pid: int) -> str | None:
    """A token for the process's start time, "" when it runs but the time is unreadable, None when
    no such process runs. The token pins `--pid` claims against pid reuse."""
    if pid <= 0:
        return None
    if os.name == "nt":
        import ctypes
        from ctypes import wintypes
        kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel32.OpenProcess.restype = wintypes.HANDLE
        kernel32.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
        handle = kernel32.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
        if not handle:
            return "" if ctypes.get_last_error() == 5 else None  # access denied: it exists
        try:
            code = wintypes.DWORD()
            if kernel32.GetExitCodeProcess(handle, ctypes.byref(code)) and code.value != 259:  # STILL_ACTIVE
                return None
            times = [wintypes.FILETIME() for _ in range(4)]
            if not kernel32.GetProcessTimes(handle, *(ctypes.byref(t) for t in times)):
                return ""
            return str((times[0].dwHighDateTime << 32) | times[0].dwLowDateTime)
        finally:
            kernel32.CloseHandle(handle)
    try:
        return Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()[19]
    except (OSError, IndexError):
        pass
    try:
        os.kill(pid, 0)
        return ""
    except ProcessLookupError:
        return None
    except PermissionError:
        return ""


def process_alive(pid: int, start: str | None) -> bool:
    """Alive and the same process: a recorded start token that no longer matches is a reused pid."""
    now = process_start(pid)
    if now is None:
        return False
    return not (start and now and now != start)


def current_slug(cwd: str | None = None) -> str | None:
    """The fleet slug of the worktree this command runs in, or None outside one."""
    top = ws.run(["git", "rev-parse", "--show-toplevel"], cwd=cwd, check=False)
    branch = ws.run(["git", "rev-parse", "--abbrev-ref", "HEAD"], cwd=cwd, check=False)
    if top.returncode != 0 or not top.stdout.strip():
        return None
    head = branch.stdout.strip() if branch.returncode == 0 else ""
    return slug_of({"branch": None if head in ("", "HEAD") else head, "path": top.stdout.strip()})


def claude_exe() -> str:
    exe = shutil.which("claude")
    if not exe:
        raise RuntimeError("`claude` is not on PATH: cannot list or launch sessions")
    return exe


def claude_command(cmd: list[str], *, timeout: float, cwd: str | None = None,
                   pending: Path | None = None) -> subprocess.CompletedProcess:
    """Bound the CLI calls made under dispatch.lock. A background worker may inherit the
    launcher's handles, so don't wait for EOF on pipes, even during timeout cleanup."""
    action = cmd[1] if len(cmd) > 1 else "launch"
    child = None
    try:
        with tempfile.TemporaryFile() as out, tempfile.TemporaryFile() as err:
            child = subprocess.Popen(cmd, cwd=cwd, stdout=out, stderr=err)
            try:
                code = child.wait(timeout=timeout)
            except (subprocess.TimeoutExpired, OSError) as exc:
                # Popen.__exit__ would wait without a deadline. Kill only the CLI, not a
                # worker it may already have started. Keep its marker for reconciliation.
                try:
                    child.kill()
                    child.wait(timeout=5)
                except (OSError, subprocess.TimeoutExpired) as cleanup:
                    raise RuntimeError(f"claude {action} failed and cleanup failed for PID {child.pid}") from cleanup
                raise RuntimeError(f"claude {action} failed ({type(exc).__name__}, limit {timeout}s)") from exc
            out.seek(0)
            err.seek(0)
            # Read a snapshot even if a descendant still writes to an inherited handle.
            stdout = out.read(os.fstat(out.fileno()).st_size).decode("utf-8", "replace")
            stderr = err.read(os.fstat(err.fileno()).st_size).decode("utf-8", "replace")
            return subprocess.CompletedProcess(cmd, code, stdout, stderr)
    except OSError as exc:
        if child is None and pending is not None:
            pending.unlink(missing_ok=True)
        raise RuntimeError(f"cannot run claude {action}: {exc}") from exc


def sessions() -> list[dict]:
    """Every live session on this machine, interactive and background (`claude agents --json`)."""
    result = claude_command([claude_exe(), "agents", "--json"], timeout=15)
    if result.returncode:
        raise RuntimeError(f"cannot list Claude sessions (exit {result.returncode}): {result.stderr.strip()[:200]}")
    try:
        data = json.loads(result.stdout)
    except ValueError as exc:
        raise RuntimeError("cannot list Claude sessions: invalid JSON") from exc
    # A row missing its cwd might own any of the candidate worktrees.
    if not isinstance(data, list) or not all(isinstance(s, dict) and isinstance(s.get("cwd"), str) and s["cwd"]
                                             and isinstance(s.get("id") or s.get("sessionId"), str)
                                             and (s.get("id") or s.get("sessionId")) for s in data):
        raise RuntimeError("cannot list Claude sessions: incomplete session listing")
    return data


def builds_running(cdir: Path) -> int:
    """Build-lock slots held right now. A held slot is an exclusive handle, so opening it fails.
    Builds only: a GPU test sweep holds no slot, so 0 is necessary for a quiet box, not sufficient."""
    held = 0
    for path in sorted(cdir.glob("olo-build*.lock")):
        if path.name == "olo-build.admission.lock":
            continue
        try:
            with open(path, "a", encoding="utf-8"):
                pass
        except PermissionError:
            held += 1
    return held


OPEN_PR_LIMIT = 50  # the open PRs the view reads; dispatch reports a worktree whose PR is not among them
PR_FIELDS = "number,title,url,isDraft,headRefName,headRefOid,mergeable,statusCheckRollup,changedFiles"
ROLLUP_KEEP = ("__typename", "name", "context", "workflowName", "status", "conclusion", "state", "startedAt",
               "detailsUrl")  # a StatusContext carries context/state where a CheckRun carries name/conclusion


def gh_call(args: list[str]) -> object:
    """`gh <args>` -> parsed JSON, or the text when it is not JSON (a job log). Raises on failure."""
    result = ws.run(["gh", *args], check=False)
    if result.returncode != 0:
        raise RuntimeError(f"gh {' '.join(args[:2])} failed: {result.stderr.strip()[:200]}")
    try:
        return json.loads(result.stdout)
    except ValueError:
        return result.stdout


def coderabbit_comments(repo: str, number: int) -> list[dict]:
    """The PR's first 100 issue comments: CodeRabbit's summary is among its first. An answer that
    is not a list raises, as a failed call does: read as no comments, a refusal would vanish."""
    data = gh_call(["api", f"repos/{repo}/issues/{number}/comments?per_page=100"])
    if not isinstance(data, list):
        raise RuntimeError(f"gh api issues/{number}/comments answered {type(data).__name__}, not a list")
    return data


def coderabbit_reviews(repo: str, number: int) -> list[str]:
    """When CodeRabbit's reviews of this PR ended (the PR reviews API, every page). An answer that
    is not a list of pages raises: read as no reviews, a merged PR would be marked read empty."""
    pages = gh_call(["api", "--paginate", "--slurp", f"repos/{repo}/pulls/{number}/reviews?per_page=100"])
    if not isinstance(pages, list) or not all(isinstance(page, list) for page in pages):
        raise RuntimeError(f"gh api pulls/{number}/reviews answered {type(pages).__name__}, not a list of pages")
    return ci.review_times([r for page in pages for r in page])


MERGED_LISTING_LIMIT = 100  # PRs merged since yesterday's date; a full page is reported, never trusted


def gather_coderabbit_history(fdir: Path, repo: str, prs: dict, errors: list[str], now: datetime | None = None) -> dict:
    """coderabbit_history.json merged with what this gather sees, on every gather (the mod's and a
    report's included: a PR can open, be reviewed and merge between two orchestrator ticks):

    - the reviews of every open PR (one call each), and the refusals their main comments name
      (already read for the state);
    - the PRs merged in the last 24 h (one listing): a review there used the quota too. A merged
      PR is read on every gather until its merge is CODERABBIT_MAX_GAP old (a review started
      before the merge can post after it), then recorded in `merged_read` and never read again.
      View refreshes are single-flight (view.lock, --max-age), so this is one listing per refresh
      for the whole fleet, not one per session.

    Saved when it changed: a refusal is visible only until the next review replaces the limit
    text. gather_remote runs under view.lock, so two gathers never write the file at once. `now` is
    the clock (tests pin it to the recording)."""
    now = now or datetime.now(timezone.utc)
    path = fdir / "coderabbit_history.json"
    old = load(path, {})
    stored = old.get("merged_read")
    merged_read = {str(n): t for n, t in (stored if isinstance(stored, dict) else {}).items()
                   if (when := ci.safe_ts(t)) and when >= now - ci.CODERABBIT_HISTORY_AGE}
    reviews: dict[str, list[str]] = {}
    refusals = [r for num, pr in prs.items() if (r := ci.refusal(num, pr.get("coderabbit") or {}))]
    since = now - timedelta(hours=24)
    merged: dict[str, str] = {}
    try:
        listed = gh_call(["pr", "list", "--repo", repo, "--state", "merged", "--limit", str(MERGED_LISTING_LIMIT),
                          "--search", f"merged:>={since:%Y-%m-%d}", "--json", "number,mergedAt"])
        if not isinstance(listed, list):
            errors.append(f"CodeRabbit history: the merged-PR listing was not a list ({type(listed).__name__}); "
                          "their reviews are missing")
            listed = []
        elif len(listed) >= MERGED_LISTING_LIMIT:  # the search is not sorted by merge time: any PR may be the one missing
            errors.append(f"CodeRabbit history: the merged-PR listing hit its {MERGED_LISTING_LIMIT}-PR limit; "
                          "some merged PRs' reviews may be missing")
        for pr in listed:
            when = ci.safe_ts(pr.get("mergedAt")) if isinstance(pr, dict) else None
            if not when or not isinstance(pr.get("number"), int):
                errors.append(f"CodeRabbit history: a merged PR without a readable number or mergedAt ({str(pr)[:80]}); "
                              "its reviews are missing")
            elif when > since and str(pr["number"]) not in merged_read:
                merged[str(pr["number"])] = when.isoformat()
    except RuntimeError as err:
        errors.append(f"CodeRabbit history: merged PRs unknown: {err}")
    for num, when in merged.items():
        try:
            if r := ci.refusal(num, ci.coderabbit_state(coderabbit_comments(repo, int(num)))):
                refusals.append(r)
            reviews[num] = coderabbit_reviews(repo, int(num))
            if now - datetime.fromisoformat(when) > timedelta(minutes=ci.CODERABBIT_MAX_GAP):
                merged_read[num] = when  # settled: a review started before the merge has long posted
        except RuntimeError as err:
            errors.append(f"CodeRabbit history: merged #{num}: {err}")  # not marked read: the next gather retries
    for num in prs:
        try:
            reviews[num] = coderabbit_reviews(repo, int(num))
        except RuntimeError as err:
            errors.append(f"CodeRabbit history: reviews of #{num}: {err}")
    history = {**ci.merge_history(old, reviews, refusals, now), "merged_read": dict(sorted(merged_read.items()))}
    if history != {"reviews": old.get("reviews", []), "refusals": old.get("refusals", []),
                   "merged_read": old.get("merged_read", {})}:
        save(path, history)
    return history


def nightly_issues(repo: str) -> list[dict]:
    data = gh_call(["issue", "list", "--repo", repo, "--state", "open", "--label", ci.NIGHTLY_LABEL, "--limit", "100",
                    "--json", "number,title,body"])
    return data if isinstance(data, list) else []


def gather_ci_failures(fdir: Path, repo: str, prs: dict, runs: list[dict], deep: bool,
                       runs_known: bool = True) -> tuple[list[dict], list[str]]:
    """Every current failed job (open PRs, and master's red runs of the last 24 h) with what its log
    says. Logs are parsed once and cached in ci_logs.json; only a deep gather (the orchestrator's
    status) fetches new ones, at most ci.NEW_LOGS_PER_GATHER per call."""
    cache = load(fdir / "ci_logs.json", {})
    before_load = len(cache)
    errors, current = [], []
    for num, pr in prs.items():
        for item in pr.get("rollup", []):
            ref = ci.job_ref(item.get("detailsUrl"))
            if ref and (item.get("conclusion") or "").upper() in FAILED_CONCLUSIONS - {"CANCELLED"}:
                current.append({"source": f"#{num}", "run": ref[0], "job": ref[1],
                                "check": ci.check_key(item.get("workflowName"), item.get("name"))})
    since = datetime.now(timezone.utc) - ci.CROSS_PR_WINDOW
    for run in runs:
        if ci.is_red(run) and run["event"] in ("push", "schedule") and ci.parse_ts(run["created_at"]) >= since:
            jobs = cache.get(f"run:{run['id']}")
            if jobs is None and deep:
                try:
                    listed = (gh_call(["api", f"repos/{repo}/actions/runs/{run['id']}/jobs?per_page=100"]) or {}).get("jobs", [])
                    jobs = cache[f"run:{run['id']}"] = [{"id": j["id"], "name": j["name"]} for j in listed if j.get("conclusion") in ci.RED_CONCLUSIONS]
                except RuntimeError as err:
                    errors.append(str(err))
            for j in jobs or []:
                current.append({"source": "master", "run": run["id"], "job": j["id"], "check": ci.check_key(run["name"], j["name"])})
    fetched = attempts = 0
    for job in current:
        key = str(job["job"])
        if key not in cache and deep and attempts < ci.NEW_LOGS_PER_GATHER:
            attempts += 1  # a failed download counts too: the limit bounds requests, not successes
            try:
                text = gh_call(["api", f"repos/{repo}/actions/jobs/{job['job']}/logs"])
                cache[key] = ci.parse_job_log(text if isinstance(text, str) else json.dumps(text))
                fetched += 1
            except RuntimeError as err:
                errors.append(str(err))  # left uncached: a later gather retries it
        job.update(cache.get(key) or {"pending_log": True})
    if deep:  # only the orchestrator's gather writes the shared cache, and only when it changed
        before = len(cache)
        listed_runs = {f"run:{r['id']}" for r in runs}
        live_jobs = {str(j["job"]) for j in current}
        cached_master_jobs = {str(j["id"]) for k, v in cache.items() if k.startswith("run:") for j in v}

        def keep(key: str) -> bool:
            """Judged only against a master listing that succeeded (a failed one is no evidence a
            run or its jobs are gone): a run's job list while the listing still has the run, a
            parsed log while its job is a current failure, the only time anything reads it."""
            if key.startswith("run:"):
                return key in listed_runs or not runs_known
            return key in live_jobs or (not runs_known and key in cached_master_jobs)

        added = len(cache) - before_load
        cache = {k: v for k, v in cache.items() if keep(k)}
        if added or len(cache) != before:
            save(fdir / "ci_logs.json", cache)
    return current, errors


def ci_history(fdir: Path, refresh: bool, repo: str | None = None) -> dict:
    """Job-duration samples (ci_history.json), refreshed when a day old and `refresh` allows it."""
    history = load(fdir / "ci_history.json", {})
    stamp = ci.parse_ts(history.get("taken_at"))
    if refresh and repo and (not stamp or datetime.now(timezone.utc) - stamp > ci.HISTORY_MAX_AGE):
        history = ci.gather_history(gh_call, repo)
        save(fdir / "ci_history.json", history)
    return history
THREADS_QUERY = (
    "query($o:String!,$r:String!,$n:Int!,$endCursor:String){repository(owner:$o,name:$r){pullRequest(number:$n)"
    "{reviewThreads(first:100,after:$endCursor){pageInfo{hasNextPage endCursor} nodes{isResolved}}}}}"
)


def unresolved_threads(repo: str, number: int) -> int | None:
    owner, name = repo.split("/", 1)
    result = ws.run(
        ["gh", "api", "graphql", "--paginate", "-f", f"query={THREADS_QUERY}", "-F", f"o={owner}", "-F",
         f"r={name}", "-F", f"n={number}", "--jq",
         "[.data.repository.pullRequest.reviewThreads.nodes[]|select(.isResolved==false)]|length"],
        check=False,
    )
    if result.returncode != 0 or not result.stdout.strip():
        return None  # reported as "thread count unknown", never as 0
    return sum(int(x) for x in result.stdout.split())


def pr_state(repo: str, number: int) -> str:
    data = run_json(["gh", "pr", "view", str(number), "--repo", repo, "--json", "state"])
    return data.get("state", "?") if isinstance(data, dict) else "?"


LOCK_STATUS_SCRIPT = Path(__file__).resolve().parent / "lock-status.ps1"


def lock_status(cdir: Path) -> tuple[dict | None, str | None]:
    """The build-lock slots and queue tickets with their holders (lock-status.ps1), or an error."""
    pwsh = shutil.which("pwsh")
    if not pwsh:
        return None, "pwsh is not on PATH: build-lock holders unknown"
    result = ws.run([pwsh, "-NoProfile", "-NonInteractive", "-File", str(LOCK_STATUS_SCRIPT), "-CommonDir", str(cdir)],
                    check=False)
    if result.returncode != 0:
        return None, f"lock-status.ps1 failed (exit {result.returncode}): {result.stderr.strip()[:200]}"
    try:
        data = json.loads(result.stdout)
    except json.JSONDecodeError:
        return None, "lock-status.ps1 did not print JSON"

    def as_list(value):
        return [] if value is None else value if isinstance(value, list) else [value]

    return {"slots": as_list(data.get("slots")), "queue": as_list(data.get("queue"))}, None


def slug_for_path(path: str, trees: list[tuple[str, str]]) -> str | None:
    """The fleet slug of the worktree holding `path` (a build-lock record's cwd, which may be a
    subdirectory such as OloEditor/), from (path, slug) pairs; the deepest match wins."""
    key = norm(path)
    best = None
    for tree_path, slug in trees:
        root = norm(tree_path)
        # norm() folds a drive path the Windows way on every host, so the separator is not os.sep.
        inside = key == root or any(key.startswith(root.rstrip("\\/") + sep) for sep in ("\\", "/"))
        if inside and (best is None or len(root) > len(best[0])):
            best = (root, slug)
    return best[1] if best else None


def holder_waits(gpu: dict, cur: dict) -> dict[str, list[dict]] | None:
    """Each timing holder's builds_ahead() from a gathered snapshot (its build_lock and worktrees),
    or None when the build lock could not be read."""
    lock = cur.get("build_lock")
    if lock is None:
        return None
    trees = [(r["path"], slug) for slug, r in cur.get("worktrees", {}).items() if r.get("path")]
    return {h["slug"]: builds_ahead(h, lock.get("slots", []), lambda p: slug_for_path(p, trees)) for h in holders(gpu)}


def live_slots(base: str) -> tuple[list[dict] | None, str | None, object]:
    """The build-lock slots now, an error instead, and the function that maps a slot's path to its
    worktree's slug. Costs a lock-status.ps1 call."""
    lock, error = lock_status(common_dir(base))
    if lock is None:
        return None, error, None
    trees = [(t.path, slug_of({"branch": t.branch, "path": t.path})) for t in ws.list_worktrees(base)]
    return lock["slots"], None, lambda p: slug_for_path(p, trees)


def live_holder_waits(base: str, gpu: dict) -> tuple[dict[str, list[dict]] | None, str | None]:
    """holder_waits() read now, for `gpu` commands: (waits, error). Reads the lock only when a
    timing claim holds the box."""
    if not any(h.get("kind") == "timing" and not is_reserved(h) for h in holders(gpu)):
        return {}, None
    slots, error, slug_at = live_slots(base)
    if slots is None:
        return None, error
    return {h["slug"]: builds_ahead(h, slots, slug_at) for h in holders(gpu)}, None


def paused_now(cur: dict) -> list[str]:
    """paused_lines() from a gathered snapshot."""
    trees = [(r["path"], slug) for slug, r in cur.get("worktrees", {}).items() if r.get("path")]
    return paused_lines((cur.get("build_lock") or {}).get("slots", []), lambda p: slug_for_path(p, trees))


def gather_remote(base: str, repo: str, ledger: dict, prev: dict | None, deep: bool = False) -> dict:
    """The expensive half: git per worktree and GitHub. `status --max-age` reuses it. `deep` (the
    orchestrator's status) may also fetch new failed-job logs and the daily CI history."""
    sampled_from = datetime.now().astimezone().isoformat()  # before any worktree is read: the conservative view time
    trees = ws.list_worktrees(base)
    for tree in trees:
        ws.classify(tree, base, repo)

    snap: dict = {"taken_at": now_iso(), "sampled_from": sampled_from, "base": base, "worktrees": {}, "prs": {},
                  "closed_prs": {}, "errors": []}
    branch_to_slug = {}
    for tree in trees:
        record = {k: getattr(tree, k) for k in ("path", "branch", "kind", "status", "landed", "open_pr", "has_handover")}
        record["head"] = tree.head[:9]
        record["dirty"] = len(tree.wip_files)
        slug = slug_of(record)
        record["activity"] = activity_marker(tree)
        snap["worktrees"][slug] = record
        if tree.branch:
            branch_to_slug[tree.branch] = slug

    for pr in run_json(["gh", "pr", "list", "--repo", repo, "--state", "open", "--limit", str(OPEN_PR_LIMIT),
                        "--json", PR_FIELDS]) or []:
        entry = {
            "branch": pr["headRefName"],
            "head": pr["headRefOid"],
            "title": pr.get("title"),
            "url": pr.get("url"),
            "is_draft": pr.get("isDraft"),
            "mergeable": pr.get("mergeable"),
            "checks": summarize_checks(pr.get("statusCheckRollup") or []),
            "threads": unresolved_threads(repo, pr["number"]),
            "worktree": branch_to_slug.get(pr["headRefName"]),
            "files": pr.get("changedFiles"),
            "rollup": [{k: item.get(k) for k in ROLLUP_KEEP} for item in pr.get("statusCheckRollup") or []],
        }
        try:
            entry["coderabbit"] = ci.coderabbit_state(coderabbit_comments(repo, pr["number"]))
        except RuntimeError as err:
            entry["coderabbit"] = {"state": "unknown", "reset": None, "updated_at": None}
            snap["errors"].append(f"CodeRabbit comments of #{pr['number']}: {err}")
        entry["gate"], entry["gate_missing"] = gate_status(entry)
        snap["prs"][str(pr["number"])] = entry

    if prev:
        for num in prev.get("prs", {}).keys() - snap["prs"].keys():
            snap["closed_prs"][num] = pr_state(repo, int(num))

    label_baselines(snap)
    snap["baseline_prs"] = {}
    orphans = [slug for slug, r in snap["worktrees"].items()
               if r["kind"] == "detached" and slug.endswith("-before") and not r.get("baseline_for")]
    if orphans:  # the parent's worktree is gone: find its PR by the issue numbers in its branch
        recent = run_json(["gh", "pr", "list", "--repo", repo, "--state", "all", "--limit", "200",
                           "--json", "number,headRefName,state"]) or []
        for slug in orphans:
            want = issue_numbers(slug)
            if not want:  # `[-0:] == []` would match the first numberless branch: an unrelated PR
                continue
            hits = [pr for pr in recent if issue_numbers(pr["headRefName"])[-len(want):] == want]
            branches = sorted({pr["headRefName"] for pr in hits})
            if len(branches) > 1:  # two parents claim these numbers: never guess which one merged
                snap["baseline_prs"][slug] = {"state": "AMBIGUOUS", "number": None,
                                              "candidates": sorted(f"#{pr['number']} {pr['headRefName']} ({pr['state']})" for pr in hits)}
            elif hits:  # one branch; of its PRs a merged one decides, else the newest
                hit = next((pr for pr in hits if pr["state"] == "MERGED"), max(hits, key=lambda pr: pr["number"]))
                snap["baseline_prs"][slug] = {"number": hit["number"], "state": hit["state"]}
                snap["worktrees"][slug]["baseline_for"] = hit["headRefName"].removeprefix("feature/")

    merged: set[int] = set()
    for slug, hold in ledger.get("holds", {}).items():
        for n in hold.get("after_prs", []):
            if n not in merged and pr_state(repo, n) == "MERGED":
                merged.add(n)
    snap["ready_to_launch"] = sorted(
        slug for slug, hold in ledger.get("holds", {}).items()
        if hold_cleared(hold, merged) and snap["worktrees"].get(slug, {}).get("status") == "incomplete-standby"
    )

    runs_known = True
    try:
        snap["master_runs"] = ci.master_runs(gh_call, repo)
    except RuntimeError as err:
        snap["master_runs"], runs_known = [], False
        snap["errors"].append(f"master runs unknown: {err}")
    try:
        snap["nightly_issues"] = nightly_issues(repo)
    except RuntimeError as err:
        snap["nightly_issues"] = None
        snap["errors"].append(f"open {ci.NIGHTLY_LABEL} issues unknown: {err}")
    fdir = fleet_dir(base)
    snap["ci_failures"], ci_errors = gather_ci_failures(fdir, repo, snap["prs"], snap["master_runs"], deep, runs_known)
    snap["errors"] += ci_errors
    snap["coderabbit_history"] = gather_coderabbit_history(fdir, repo, snap["prs"], snap["errors"])
    if deep:
        try:
            ci_history(fdir, refresh=True, repo=repo)
        except RuntimeError as err:
            snap["errors"].append(f"CI history refresh failed: {err}")

    since = (prev or {}).get("taken_at")
    snap["new_issues"] = []
    if since:
        issues = run_json(["gh", "issue", "list", "--repo", repo, "--state", "open", "--limit", "50",
                           "--search", f"created:>={since[:10]}", "--json", "number,title,createdAt"]) or []
        snap["new_issues"] = sorted(
            ({"number": i["number"], "title": i["title"]} for i in issues if i["createdAt"] > since),
            key=lambda i: i["number"],
        )
    return snap


def attach_local(snap: dict, base: str, ledger: dict, prev: dict | None, live: list[dict]) -> dict:
    """The cheap half, always read fresh: sessions, holds, the GPU claim and the build lock."""
    # Several sessions can share a cwd (the base repo has many): keep the most urgent, so a blocked
    # one is never hidden behind an idle sibling listed after it.
    rank = {"blocked": 0, "busy": 1, "idle": 2}
    by_cwd: dict[str, dict] = {}
    for s in live:
        key = norm(s.get("cwd", ""))
        kept = by_cwd.get(key)
        if kept is None or rank.get(session_status(s), 3) < rank.get(session_status(kept), 3):
            by_cwd[key] = s
    label_baselines(snap)
    paths = set()
    for slug, record in snap["worktrees"].items():
        paths.add(norm(record["path"]))
        record["session"] = session_record(by_cwd.get(norm(record["path"])))
        record["quiet_ticks"] = next_quiet_ticks((prev or {}).get("worktrees", {}).get(slug), record)
        record["session_state"] = session_label(record, ledger.get("holds", {}), slug)
        launch = ledger.get("launches", {}).get(slug) or {}
        matches = launch_matches(launch, record.get("session"))
        record["model"], record["effort"] = (launch.get("model"), launch.get("effort")) if matches else (None, None)
        msg = ledger.get("messages", {}).get(slug)
        record["message"] = message_evidence({**msg, "slug": slug} if msg else None, record, ledger.get("gpu"), local_now(),
                                             snap.get("sampled_from") or "1970-01-01T00:00:00+00:00")
    snap["holds"] = ledger.get("holds", {})
    snap["gpu"] = ledger.get("gpu") or empty_gpu()
    cdir = common_dir(base)
    snap["builds_running"] = builds_running(cdir)
    snap["build_lock"], lock_error = lock_status(cdir)
    snap["errors"] = [e for e in snap.get("errors", []) if not e.startswith(("pwsh ", "lock-status.ps1 "))]
    if lock_error:
        snap["errors"].append(lock_error)
    snap["live_sessions_elsewhere"] = sorted(s.get("name", "?") for s in live if norm(s.get("cwd", "")) not in paths)
    return snap


def gather(base: str, repo: str, ledger: dict, prev: dict | None) -> dict:
    return attach_local(gather_remote(base, repo, ledger, prev), base, ledger, prev, sessions())


# --- subcommands ----------------------------------------------------------------------------

def ci_report(cur: dict, ledger: dict, med: dict[str, float], now: datetime) -> dict:
    """#1892 A and D from a snapshot: per-PR in-flight CI, then the rows that span PRs."""
    tz = now.tzinfo
    prs = {num: ci.pr_ci(pr.get("rollup") or [], med, now) for num, pr in cur.get("prs", {}).items()}
    lines = [line for num, c in sorted(prs.items(), key=lambda kv: int(kv[0])) if (line := ci.ci_line(num, c, tz))]
    failures = cur.get("ci_failures", [])
    by_source: dict[str, list[str]] = {}
    for f in failures:
        by_source.setdefault(f["source"], []).extend(ci.signatures(f))
    runs = cur.get("master_runs", [])
    nightly = ci.nightly_rows(runs)
    rows = ci.cross_pr_rows(by_source) + ci.master_red_rows(runs, {n["workflow"] for n in nightly})
    issues = cur.get("nightly_issues")
    for n in nightly:
        first = n["first_red"] or n["latest"]
        tracked = ci.tracking_issue(n, issues or [])
        tail = (f"#{tracked['number']} tracks it" if tracked else
                "`fleet.py ci nightly --file` files a scored issue" if issues is not None else
                "the open nightly issues are unknown this tick: `ci nightly --file` checks again before filing")
        rows.append(f"nightly-red {n['workflow']}: red on {' and '.join(n['days'])}, first red run {first['id']} "
                    f"on {first['head_sha'][:9]}; {tail}")
    rows += ci.nightly_green_rows(runs, issues or [])
    logged = ledger.get("ci_reruns", {})
    for f in failures:
        if f.get("infra") and f["source"] != "master" and str(f["run"]) not in logged:
            rows.append(f"ci-infra {f['source']} {f['check']}: infrastructure ({f['infra']}); `fleet.py ci rerun-infra --apply` re-runs it once")
    pending = sum(1 for f in failures if f.get("pending_log"))
    if not med:
        lines.append("no CI history yet: finish estimates unknown until a saving `fleet.py status` (or `ci history`) records it")
    if pending:
        lines.append(f"{pending} failed job log(s) not read yet; the orchestrator's next status reads them")
    return {"prs": prs, "lines": lines, "rows": rows}


def coderabbit_report(cur: dict, now: datetime, posts: dict[str, str] | None = None) -> dict:
    """`posts`: the ledger's coderabbit_posts (PR -> when `fleet.py coderabbit posted` recorded a
    trigger), so slots stay a gap apart across ticks and a triggered PR is not due again. The gap
    is the quota model fitted from the view's CodeRabbit history (#1907)."""
    states = {num: pr.get("coderabbit") or {} for num, pr in cur.get("prs", {}).items()}
    open_posts = {n: t for n, t in (posts or {}).items() if n in cur.get("prs", {})}
    model = ci.quota_model(cur.get("coderabbit_history") or {})
    plan = ci.slot_plan(cur.get("prs", {}), states, ci.repo_reset(states), now, open_posts, model)
    plan["lines"] = ci.coderabbit_lines(plan, now, now.tzinfo)
    plan["rows"] = ci.coderabbit_due_rows(plan, now)
    return plan


def status_payload(prev: dict | None, cur: dict, ledger: dict, now: datetime, alive=None, med: dict | None = None) -> dict:
    """What `status --json` prints. Pure: test_fleet.py pins its keys."""
    ci_part = ci_report(cur, ledger, med or {}, now)
    rabbit = coderabbit_report(cur, now, ledger.get("coderabbit_posts"))
    return {
        "version": STATUS_JSON_VERSION,
        "now": now.isoformat(),
        "previous": (prev or {}).get("taken_at"),
        "events": diff_events(prev, cur),
        "standing": standing_items(cur, ledger, now, alive) + ci_part["rows"] + rabbit["rows"],
        "sessions": session_lines(cur),
        "capacity": capacity(cur),
        "ci": ci_part,
        "coderabbit": rabbit,
        "gpu": gpu_lines(cur.get("gpu") or empty_gpu(), now, holder_waits(cur.get("gpu") or empty_gpu(), cur), paused_now(cur)),
        "gpu_next": [{**entry, "start": start.isoformat()} for entry, start in gpu_schedule(cur.get("gpu") or empty_gpu(), now)],
        "snapshot": cur,
    }


def format_status(payload: dict) -> str:
    """The text the orchestrator reads. The header, EVENTS and STANDING are unchanged from before
    SESSIONS, GPU and later sections were added after them: a reader of the old output still
    finds its rows. New sections go at the end."""
    cur = payload["snapshot"]
    out = [f"fleet @ {cur['taken_at']}  (previous: {payload['previous'] or 'none'})  builds running: {cur['builds_running']}"]
    for title, rows, empty in (("EVENTS", payload["events"], "EVENTS: none (NO CHANGE)"),
                               ("STANDING", payload["standing"], "STANDING: none"),
                               ("SESSIONS", payload["sessions"], "SESSIONS: none"),
                               ("GPU", payload["gpu"], "GPU: none"),
                               ("CAPACITY", [capacity_line(payload["capacity"])] if "capacity" in payload else [], "CAPACITY: none"),
                               ("CI", (payload.get("ci") or {}).get("lines", []), "CI: nothing running"),
                               ("CODERABBIT", (payload.get("coderabbit") or {}).get("lines", []), "CODERABBIT: none"),
                               ("STAGES", payload.get("stages") or [], "STAGES: none on the staged loop"),
                               ("USAGE", st.usage_table([st.Meter(**m) for m in payload["usage"]]).splitlines()
                                if payload.get("usage") else [], "USAGE: not gathered (--max-age)")):
        out.append(f"{title}:" if rows else empty)
        out.extend(f"  {line}" for line in rows)
    return "\n".join(out)


def cached_view(fdir: Path, max_age: int | None) -> dict | None:
    if not max_age:
        return None
    view = load_view(fdir)
    try:
        age = (datetime.now(timezone.utc) - parse_time(view["taken_at"])).total_seconds()
    except (KeyError, TypeError, ValueError):
        return None
    return view if 0 <= age <= max_age else None


def load_view(fdir: Path) -> dict:
    try:
        view = load(fdir / "view.json", {})
    except (OSError, ValueError):  # JSONDecodeError is a ValueError
        return {}
    return view if isinstance(view, dict) else {}


def local_worktrees(base: str) -> dict:
    """The git-only half of a view, for when GitHub cannot be asked: paths and branches, no PRs."""
    snap: dict = {"taken_at": now_iso(), "base": base, "worktrees": {}, "prs": {}, "closed_prs": {},
                  "ready_to_launch": [], "new_issues": [], "errors": []}
    for tree in ws.list_worktrees(base):
        kind = "detached" if tree.branch is None else "feature" if tree.branch.startswith("feature/") else "other"
        record = {"path": tree.path, "branch": tree.branch, "kind": kind, "status": "unknown", "landed": "",
                  "open_pr": None, "has_handover": False, "head": tree.head[:9], "dirty": None, "activity": ""}
        snap["worktrees"][slug_of(record)] = record
    return snap


def load_ledger(fdir: Path) -> dict:
    return load(fdir / "ledger.json", {"holds": {}, "launches": {}})


def ledger_for_status(fdir: Path, now: datetime, no_save: bool,
                      liveness: GpuLiveness | None = None) -> tuple[dict, list[str]]:
    """The ledger a status call shows. A queued claim waiting for a free box or for 23:00 is
    promoted here, not only by a release, but only by a saving call, and only to a worktree with a
    live session (`liveness`, #2100). `--no-save` (the olo-fleet mod's refresh, every session every
    3 min) promotes a copy for display and never takes the ledger lock or writes the file (#1890):
    the mod never acts, and a busy lock cannot fail it."""
    if no_save:
        ledger = load_ledger(fdir)  # save() replaces the file atomically, so an unlocked read is whole
        gpu = ledger.setdefault("gpu", empty_gpu())
        notes = expire(gpu, now, process_alive)
        if liveness is not None:
            liveness.ledger = ledger
        promote(gpu, now, liveness.usable if liveness else None, clear=liveness.clear if liveness else None)
        return ledger, notes + (liveness.notes() if liveness else [])
    with ledger_lock(fdir):
        ledger = load_ledger(fdir)
        gpu = ledger.setdefault("gpu", empty_gpu())
        before = json.dumps(ledger, sort_keys=True)
        notes = expire(gpu, now, process_alive)
        if liveness is not None:
            liveness.ledger = ledger
        promote(gpu, now, liveness.usable if liveness else None, clear=liveness.clear if liveness else None)
        if json.dumps(ledger, sort_keys=True) != before:
            save_ledger(fdir, ledger)
    return ledger, notes + (liveness.notes() if liveness else [])


VIEW_LOCK_WAIT = 180.0  # seconds the orchestrator's call waits for a running refresh before gathering anyway


@contextmanager
def view_refresh_lock(fdir: Path, wait: float = 0.0):
    """Yields True when this caller may gather the view, False when another refresh holds it.
    Non-blocking by default: when the shared view expires, every session's mod refresh arrives
    within the same minute, and before this lock each of them ran the full git + GitHub gather
    (#1890). `wait` > 0 polls for it that long first (the orchestrator's serialized path)."""
    deadline = time.monotonic() + wait
    with open(fdir / "view.lock", "a+b") as handle:
        won = _try_lock(handle)
        while not won and time.monotonic() < deadline:
            time.sleep(0.25)
            won = _try_lock(handle)
        try:
            yield won
        finally:
            if won:
                _unlock(handle)


def gather_view(fdir: Path, base: str, repo: str, ledger: dict, prev: dict | None, max_age: int | None,
                deep: bool = False) -> dict:
    """The git/GitHub half of a status: a fresh-enough cached view, or one gather at a time.

    - `--max-age` (the mod and the report commands): a cached view at most that old is reused.
      Past it, the caller that wins view.lock checks the cache again (a refresh may just have
      finished), then gathers and caches. A loser never gathers: it serves the stale view, or with
      none yet a git-only view, and says so.
    - no `--max-age` (the orchestrator): waits for a running refresh (VIEW_LOCK_WAIT), then
      gathers; a failure raises: a failing fleet.py is never a quiet tick. `deep` also fetches new
      failed-job logs and the daily CI history; `status --no-save` never asks for it.
    """
    cached = cached_view(fdir, max_age)
    if cached:
        return cached
    if not max_age:
        with view_refresh_lock(fdir, VIEW_LOCK_WAIT) as won:
            if not won:  # a failing fleet.py is never a quiet tick: the orchestrator says so and retries
                raise RuntimeError(f"view.lock held for over {VIEW_LOCK_WAIT:.0f} s by another refresh; not gathering beside it")
            remote = gather_remote(base, repo, ledger, prev, deep=deep)
            save(fdir / "view.json", remote)
            return remote
    with view_refresh_lock(fdir) as won:
        if not won:
            stale = load_view(fdir)
            if stale.get("worktrees"):
                stale.setdefault("errors", []).append(
                    f"refresh already running elsewhere; showing the view from {stale.get('taken_at')}")
                return stale
            local = local_worktrees(base)
            local["errors"] = ["refresh already running elsewhere and no view yet; showing worktrees from git only, no PRs"]
            return local
        again = cached_view(fdir, max_age)
        if again:
            return again
        try:
            remote = gather_remote(base, repo, ledger, prev, deep=False)
        except Exception as err:  # noqa: BLE001  (gh offline or unauthenticated, a git failure)
            stale = load_view(fdir)
            remote = stale if stale.get("worktrees") else local_worktrees(base)
            note = f"the view from {stale['taken_at']}" if stale.get("worktrees") else "worktrees from git only, no PRs"
            remote["errors"] = [f"git/GitHub half failed ({str(err).strip()[:200]}); showing {note}"]
            return remote
        save(fdir / "view.json", remote)
        return remote


def session_id_updates(cur: dict, ledger: dict) -> dict[str, tuple[dict, str]]:
    """slug -> (the launch record as status read it, the full id of the background session running
    in its worktree), where the ledger records another (or only a short) id. A saving status writes
    these, so `resume` and `pause` start from the session that actually runs."""
    updates = {}
    for slug, tree in cur["worktrees"].items():
        session = tree.get("session") or {}
        uuid = session.get("uuid")
        if session.get("kind") != "background" or not uuid or slug not in ledger.get("launches", {}):
            continue
        if ledger["launches"][slug].get("session_uuid") != uuid:
            updates[slug] = (dict(ledger["launches"][slug]), uuid)
    return updates


def record_session_ids(fdir: Path, updates: dict[str, tuple[dict, str]]) -> None:
    """Compare and swap: a launch that changed since status read it (a `resume` recorded a newer
    session meanwhile) is left alone, so a stale observation never overwrites a newer id."""
    if not updates:
        return
    with ledger_lock(fdir):
        ledger = load_ledger(fdir)
        changed = False
        for slug, (expected, uuid) in updates.items():
            launch = ledger.get("launches", {}).get(slug)
            if launch is None or launch != expected:
                continue
            record_session(launch, uuid)  # keeps model/effort only for the session launch started
            changed = True
        if changed:
            save_ledger(fdir, ledger)


def cmd_status(args, base: str, repo: str) -> int:
    fdir = fleet_dir(base)
    now = local_now()
    live = sessions()
    ledger, expired = ledger_for_status(fdir, now, args.no_save, GpuLiveness(base, live=live, me=current_slug()))
    prev = load(fdir / "snapshot.json", {}) or None
    remote = gather_view(fdir, base, repo, ledger, prev, args.max_age, deep=not args.max_age and not args.no_save)
    cur = attach_local(remote, base, ledger, prev, live)
    payload = status_payload(prev, cur, ledger, now, process_alive, ci.medians(ci_history(fdir, False).get("samples", {})))
    payload["events"] += expired  # why a claim ended: a crashed --pid run is not a normal release
    if not args.max_age:  # the orchestrator's one call: the usage meters and the staged loop too
        payload["usage"] = [vars(m) for m in gather_usage(fdir)]
        payload["stages"] = stage_lines(cur, ledger)
    if not args.no_save:
        save(fdir / "snapshot.json", cur)
        record_session_ids(fdir, session_id_updates(cur, ledger))
    print(json.dumps(payload, indent=2) if args.json else format_status(payload))
    for err in cur.get("errors", []):
        print(f"warning: {err}", file=sys.stderr)
    return 0


def ensure_mcp_approval(base: str, worktree: Path) -> str:
    """A background session cannot answer the "New MCP server found in this project" dialog, so a
    fresh worktree blocks at startup. Mirror the approval the user already gave in the base repo:
    copy ONLY its enabledMcpjsonServers / disabledMcpjsonServers keys into the worktree's
    git-ignored settings.local.json, and only when that file does not exist yet."""
    target = worktree / ".claude" / "settings.local.json"
    if target.exists():
        return f"kept existing {target}"
    source = Path(base) / ".claude" / "settings.local.json"
    if not source.exists():
        return "base repo has no settings.local.json: the MCP dialog may block the session (check `claude agents`)"
    base_settings = json.loads(source.read_text(encoding="utf-8"))
    keys = {k: base_settings[k] for k in ("enabledMcpjsonServers", "disabledMcpjsonServers") if k in base_settings}
    if not keys:
        return "base settings.local.json approves no MCP servers: the MCP dialog may block the session"
    target.parent.mkdir(exist_ok=True)
    target.write_text(json.dumps(keys, indent=2) + "\n", encoding="utf-8")
    return f"wrote {target} with {sorted(keys)} from the base repo"


def parse_launch_id(output: str) -> str | None:
    # The separator is "·", but a piped `claude` may not write it as UTF-8: match any one character.
    match = re.search(r"backgrounded\s*\S\s*([0-9a-f]{6,})\s*\S", output)
    return match.group(1) if match else None


def launch_whole_locked(args, base: str, repo: str, tree: ws.Worktree, fdir: Path) -> int:
    if args.event is not None:
        print("refused: --event needs --stage A|B|C|D (a whole-loop launch uses start-work's fixed /goal)",
              file=sys.stderr)
        return 1
    slug = args.slug
    ws.classify(tree, base, repo)
    if tree.status != "incomplete-standby":
        print(f"refused: {slug} is {tree.status}, not incomplete-standby ({'; '.join(tree.reasons)}). "
              "A started task is resumed, not relaunched: `claude --bg --resume <session-id>` from its worktree.",
              file=sys.stderr)
        return 1
    handover_path = Path(tree.path) / "HANDOVER.md"
    if not handover_path.is_file():
        print(f"refused: {handover_path} is missing: a worker needs its handover", file=sys.stderr)
        return 1
    model_effort = parse_model_effort(handover_path.read_text(encoding="utf-8"))
    if not model_effort:
        print("refused: no `**<Model> <ver>, effort <level>**` line in HANDOVER.md's "
              "*Recommended model + effort*; add it rather than guessing", file=sys.stderr)
        return 1
    model, effort = model_effort
    try:
        st.roster().check("claude", model)
        model, effort, capped = st.cap_effort("claude", model, effort)
    except ValueError as err:
        print(f"refused: {err}", file=sys.stderr)
        return 1
    for note in capped:
        print(f"note: {note}")
    goal = extract_goal((Path(base) / START_WORK_SKILL).read_text(encoding="utf-8"))
    if not goal:
        print(f"refused: could not find exactly one `/goal` line in {START_WORK_SKILL}", file=sys.stderr)
        return 1
    if st.goal_length(goal.removeprefix("/goal ")) > st.GOAL_LIMIT:
        print(f"refused: the `/goal` in {START_WORK_SKILL} is {st.goal_length(goal) - 6} characters; Claude Code "
              f"takes at most {st.GOAL_LIMIT}", file=sys.stderr)
        return 1

    cmd = [claude_exe(), "--bg", "-n", slug, "--model", model, "--effort", effort, "--permission-mode", "auto", goal]
    print(f"launch {slug}: model {model}, effort {effort}, cwd {tree.path}")
    if args.dry_run:
        print("dry run: would also ensure MCP approval and run:", " ".join(cmd[1:-1]), "'<goal>'")
        return 0
    print(ensure_mcp_approval(base, Path(tree.path)))
    pending = pending_launch(fdir, slug)
    pending.parent.mkdir(exist_ok=True)
    save(pending, {"stage": "whole", "provider": "claude", "started": now_iso()})
    code, session_id, uuid, state = start_claude_bg(cmd, tree.path, pending, goal=True)
    if code:
        return code
    with ledger_lock(fdir):
        ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
        ledger.setdefault("launches", {})[slug] = {
            "session_id": session_id, "launched_at": now_iso(), "model": model, "effort": effort,
        }
        if uuid:
            ledger["launches"][slug]["session_uuid"] = uuid
        ledger.get("holds", {}).pop(slug, None)
        save(fdir / "ledger.json", ledger)
    pending.unlink()
    return report_bg_state(session_id, uuid, state, tree.path)


def start_claude_bg(cmd: list[str], cwd: str, pending: Path, *,
                    goal: bool = False) -> tuple[int, str | None, str | None, str]:
    """Clear the marker only on process creation failure. After Popen succeeds a worker may exist.
    `goal`: the command starts the session with a `/goal`, so it settles on the transcript's answer
    to it, not on busy (a resume sends none)."""
    try:
        result = claude_command(cmd, cwd=cwd, pending=pending, timeout=CLAUDE_COMMAND_SECONDS)
    except RuntimeError as err:
        print(f"launch failed: {err}", file=sys.stderr)
        if pending.exists():
            print(f"check for a running worker before clearing {pending}", file=sys.stderr)
        return 1, None, None, "?"
    print(result.stdout.strip())
    session_id = parse_launch_id(result.stdout)
    if result.returncode != 0 or not session_id:
        print(f"launch failed (exit {result.returncode}): {result.stderr.strip()}", file=sys.stderr)
        print(f"check for a running worker before clearing {pending}", file=sys.stderr)
        return 1, None, None, "?"
    state, uuid = "?", None
    deadline = time.monotonic() + LAUNCH_SETTLE_SECONDS
    while time.monotonic() < deadline:
        time.sleep(5)
        try:
            live = sessions()
        except RuntimeError as err:
            print(f"warning: launched {session_id}, still checking its state: {err}", file=sys.stderr)
            continue
        mine = [s for s in live if ((s.get("id") or s.get("sessionId") or "").startswith(session_id)
                                     and norm(s.get("cwd", "")) == norm(cwd))]
        state = session_status(mine[0]) if mine else "not listed"
        uuid = uuid or (mine[0].get("sessionId") if mine else None)
        # Busy alone is no answer to the /goal: wait for the transcript's, so a refusal is reported
        # by this launch. A dialog (blocked) holds the /goal back: the watcher checks it later.
        if uuid and (state == "blocked" or (goal_answer(cwd, uuid)[0] is not None if goal else state == "busy")):
            break
    return 0, session_id, uuid or find_session_uuid(session_id, cwd, CLAUDE_PROJECTS), state


def transcript_path(worktree: str, uuid: str | None) -> Path | None:
    if not uuid:
        return None
    want = project_dir_name(worktree).lower()
    for d in (CLAUDE_PROJECTS.glob("*") if CLAUDE_PROJECTS.is_dir() else []):
        if d.name.lower() == want and (d / f"{uuid}.jsonl").is_file():
            return d / f"{uuid}.jsonl"
    return None


def goal_answer(worktree: str, uuid: str | None) -> tuple[bool | None, str]:
    """Whether the session's last `/goal` was set, from its transcript (st.goal_outcome). Only the
    lines that can hold an answer are parsed, so a long transcript costs one read."""
    path = transcript_path(worktree, uuid)
    if not path:
        return None, ""
    marks = (b'"goal"', st.GOAL_REFUSED.encode())
    try:
        with path.open("rb") as f:
            lines = [raw.decode("utf-8", errors="replace") for raw in f if any(m in raw for m in marks)]
    except OSError:
        return None, ""
    return st.goal_outcome(lines)


def goal_refusal(worktree: str, uuid: str | None, sid: str | None, here: list[dict], listed: bool) -> str | None:
    """Claude Code's refusal of the session's last /goal while the session sits idle; None when it
    set the goal, has not answered, or the session is listed busy or blocked (it works, or waits for
    a person). `listed`: report only a session the list shows (a whole-loop launch has no run that
    ends; a stage run not ended counts while it is unlisted)."""
    rows = [x for x in here if sid and (x.get("id") or x.get("sessionId") or "").startswith(sid)
            and session_status(x) not in TERMINAL_SESSIONS]
    if any(session_status(x) != "idle" for x in rows) or (listed and not rows):
        return None
    accepted, answer = goal_answer(worktree, uuid)
    return answer if accepted is False else None


def refused_goal(runs: list[dict], worktree: str, here: list[dict] | None = None) -> str | None:
    """A running Claude stage session whose transcript shows its /goal refused: it idles until
    stopped. The launch reports one refused before it settles; this catches one refused later
    (after a startup dialog was answered)."""
    for run in runs:
        if run.get("ended") or run.get("provider") != "claude" or not run.get("background"):
            continue
        sid = run.get("session_id") or run.get("session_uuid")
        if answer := goal_refusal(worktree, run.get("session_uuid"), sid, here or [], listed=False):
            return (f"the stage {run.get('stage')} session {sid} refused its /goal ({answer}) and runs idle: "
                    f"`claude stop {sid}`, release any GPU grant it holds, then hand the event over again")
    return None


def refused_whole_goal(launch: dict | None, here: list[dict], worktree: str) -> str | None:
    """A whole-loop session (`launch <slug>` without --stage) idle under a refused /goal:
    refused_goal for the launch the ledger's `launches` keeps, which records no stage run. Only a
    session still listed counts, so a stopped one is not reported again."""
    if not launch or launch.get("stage") or not launch.get("session_id"):
        return None
    sid = launch["session_id"]
    if answer := goal_refusal(worktree, launch.get("session_uuid"), sid, here, listed=True):
        return (f"the whole-loop session {sid} refused its /goal ({answer}) and runs idle: `claude stop {sid}`, then "
                "shorten the start-work goal and launch again")
    return None


def report_bg_state(session_id: str, uuid: str | None, state: str, worktree: str | None = None) -> int:
    print(f"session {session_id} state after launch: {state}; full id {uuid or 'NOT FOUND: `fleet.py resume` will look it up again'}")
    if worktree:
        accepted, answer = goal_answer(worktree, uuid)
        if accepted is False:
            print(f"NEEDS A LOOK: session {session_id} refused its /goal ({answer}): it runs idle. "
                  f"`claude stop {session_id}`, then shorten the goal and launch again")
            return GOAL_REFUSED
        if accepted is None:
            print("note: the session's transcript shows no answer to its /goal yet")
    if state == "blocked":
        print(f"BLOCKED at startup: a dialog waits for a person. `claude attach {session_id}` to answer it.")
        return 2
    return 0


CLAUDE_PROJECTS = Path.home() / ".claude" / "projects"
RESUMED_AS_NEW_ID = 5
FULL_UUID = re.compile(r"[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}")  # `resume` exit code: it runs, but under another id (the ledger now has it)


def worktree_for(base: str, slug: str) -> ws.Worktree | None:
    return next((t for t in ws.list_worktrees(base) if slug_of({"branch": t.branch, "path": t.path}) == slug), None)


def quick_activity(path: str) -> str:
    """activity_marker for one worktree without the GitHub half of classify()."""
    tree = ws.Worktree(path=path, head=ws.run(["git", "-C", path, "rev-parse", "HEAD"]).stdout.strip(), branch=None)
    ws.add_porcelain(tree)  # the same entries and predicate as classify(), so the two markers agree
    return activity_marker(tree)


def cmd_note(args, base: str, repo: str) -> int:
    """Record the message the orchestrator just sent a worker, with the worktree's activity now,
    so `status` can say whether anything happened since. It sends nothing."""
    tree = worktree_for(base, args.slug)
    if not tree:
        print(f"refused: no worktree for {args.slug}", file=sys.stderr)
        return 1
    fdir = fleet_dir(base)
    with ledger_lock(fdir):
        ledger = load_ledger(fdir)
        activity = quick_activity(tree.path)
        # Stamped AFTER its own sample, at full precision: a view must have started reading the
        # worktree strictly after this to count as evidence (see message_evidence).
        ledger.setdefault("messages", {})[args.slug] = {"text": args.text, "activity": activity,
                                                        "sent_at": datetime.now().astimezone().isoformat()}
        save_ledger(fdir, ledger)
    print(f"noted the message to {args.slug}; `status` reports what changes after it")
    return 0


def git_last_commit(path: str) -> str:
    out = ws.run(["git", "-C", path, "log", "-1", "--format=%h %s"], check=False)
    return out.stdout.strip() if out.returncode == 0 else "?"


def pause_targets(base: str, live: list[dict], slugs: list[str] | None) -> tuple[list[tuple[str, ws.Worktree, dict]], list[str]]:
    """(slug, worktree, background session) to stop, and the sessions that cannot be: an
    interactive window is the user's to close."""
    by_cwd: dict[str, list[dict]] = {}
    for s in live:  # several sessions can share a cwd: keep them all
        by_cwd.setdefault(norm(s.get("cwd", "")), []).append(s)
    stop, skipped = [], []
    for tree in ws.list_worktrees(base):
        slug = slug_of({"branch": tree.branch, "path": tree.path})
        if not (tree.branch or "").startswith("feature/") or (slugs is not None and slug not in slugs):
            continue
        here = by_cwd.get(norm(tree.path), [])
        if not here and slugs is not None:
            skipped.append(f"{slug}: no live session")
        for session in here:
            if session.get("kind") == "background":
                stop.append((slug, tree, session))
            else:
                skipped.append(f"{slug}: interactive session '{session.get('name')}': ask the user to stop it")
    return stop, skipped


def serialized_command(base: str, action, *args, dry_run: bool = False) -> int:
    """Order operator changes with applied dispatch. A lock timeout refuses the command."""
    try:
        with nullcontext() if dry_run else dispatch_lock(fleet_dir(base), wait=600.0):
            return action(*args)
    except RuntimeError as err:
        print(f"refused: {err}", file=sys.stderr)
        return 1


def cmd_pause(args, base: str, repo: str) -> int:
    return serialized_command(base, pause_locked, args, base)


def pause_locked(args, base: str) -> int:
    """Stop background workers (the 5-hour usage limit) and hold each with what resume needs."""
    if not args.all and not args.slug:
        print("refused: name a slug or pass --all", file=sys.stderr)
        return 1
    handoff = Path(args.handoff_file).read_text(encoding="utf-8").strip() if args.handoff_file else ""
    stop, skipped = pause_targets(base, sessions(), None if args.all else [args.slug])
    fdir = fleet_dir(base)
    now = local_now().isoformat()
    failed = 0
    for slug, tree, session in stop:
        uuid = session.get("sessionId")
        with ledger_lock(fdir):
            ledger = load_ledger(fdir)
            ledger.setdefault("holds", {})[slug] = {
                "after_prs": [], "note": f"paused: {args.reason}", "since": now,
                "paused": {"reason": args.reason, "kind": args.kind, "at": now, "session_uuid": uuid,
                           "session_id": session.get("id") or (uuid or "")[:8],
                           "last_commit": git_last_commit(tree.path), "handoff": handoff},
            }
            if uuid:
                record_session(ledger.setdefault("launches", {}).setdefault(slug, {}), uuid)
            save_ledger(fdir, ledger)
        try:
            result = claude_command([claude_exe(), "stop", session.get("id") or uuid], timeout=CLAUDE_COMMAND_SECONDS)
        except (OSError, RuntimeError, subprocess.TimeoutExpired) as err:
            failed += 1
            print(f"{slug}: held, but cannot stop session: {err}", file=sys.stderr)
            continue
        if result.returncode != 0:
            failed += 1
            print(f"{slug}: held, but `claude stop` failed (exit {result.returncode}): {result.stderr.strip()[:200]}",
                  file=sys.stderr)
        else:
            print(f"paused {slug}: stopped {session.get('id')} (full id {uuid}), last commit {git_last_commit(tree.path)}")
    for line in skipped:
        print(f"not paused {line}")
    return 1 if failed else 0


def resume_plan(slug: str, ledger: dict, live: list[dict], worktree: str, handover: str | None,
                projects_root: Path, session: str | None = None) -> dict:
    """What `resume` will do, decided without side effects: the full UUID to resume (never a
    short id), the running background session to stop first (resuming a running session made a
    copy), and the model and effort to pass. Raises ValueError when it cannot be done safely."""
    launch = ledger.get("launches", {}).get(slug) or {}
    paused = (ledger.get("holds", {}).get(slug) or {}).get("paused") or {}
    here = [s for s in live if norm(s.get("cwd", "")) == norm(worktree) and session_status(s) not in TERMINAL_SESSIONS]
    interactive = [s for s in here if s.get("kind") != "background"]
    if interactive:
        raise ValueError(f"an interactive session runs in {worktree} ('{interactive[0].get('name')}'): the user's window")
    if len(here) > 1 or (here and not FULL_UUID.fullmatch(here[0].get("sessionId") or "")):
        raise ValueError(f"cannot identify a single background conversation in {worktree}")
    running = here[0] if here else None
    short = launch.get("session_id") or paused.get("session_id")
    uuid = launch.get("session_uuid") or paused.get("session_uuid")
    note = None
    if running:
        # The session running in the worktree IS the conversation, whatever the ledger says: on
        # 2026-11-30 the ledger still held abad362d while its resume, 46c67165, ran there, and
        # resuming the ledger's id would have stopped the live one and revived the old one.
        if uuid and uuid != running["sessionId"] or short and not running["sessionId"].startswith(short):
            note = f"the ledger had {uuid or short}; resuming the session that runs there"
        uuid = running["sessionId"]
    if session and not FULL_UUID.fullmatch(session):
        raise ValueError(f"--session {session} is not a full session UUID; a short id resumes as a copy without "
                         "the saved model, effort and permission mode")
    if session:  # the user named the full id: it wins over the ledger, never over a running session
        if running and running["sessionId"] != session:
            raise ValueError(f"--session {session} is not the session running in {worktree} ({running['sessionId']})")
        uuid = session
    if not uuid and short:
        uuid = find_session_uuid(short, worktree, projects_root)
    if not uuid:
        raise ValueError(f"no full session id for {slug} (ledger short id {short or 'none'}); "
                         "find `<uuid>.jsonl` under ~/.claude/projects/<worktree>/ and pass --session")
    for run in ledger.get("stages", {}).get(slug, []):
        if run.get("ended") or not run_alive(run, live, worktree):
            continue
        # Only the conversation we are about to stop can be replaced by resume.
        if (running and run.get("background") and len(run.get("session_id") or "") >= 6 and uuid.startswith(run["session_id"])
                and (not run.get("session_uuid") or run["session_uuid"] == uuid)):
            continue
        raise ValueError(f"a stage worker already runs in {worktree}")
    model, effort = launch.get("model"), launch.get("effort")
    if not (model and effort) and handover:
        model, effort = parse_model_effort(handover) or (model, effort)
    if not (model and effort):
        raise ValueError(f"no model/effort for {slug} in the ledger or HANDOVER.md")
    stop = running.get("id") or uuid if running else None
    if stop and not uuid.startswith(stop):
        raise ValueError(f"session id {stop} does not match the running conversation {uuid}")
    plan = {"uuid": uuid, "stop": stop, "model": model, "effort": effort}
    if note:
        plan["note"] = note
    return plan


def resume_one(base: str, slug: str, args) -> int:
    return serialized_command(base, resume_locked, base, slug, args, dry_run=args.dry_run)


def resume_locked(base: str, slug: str, args) -> int:
    tree = worktree_for(base, slug)
    if not tree:
        print(f"refused: no worktree for {slug}", file=sys.stderr)
        return 1
    fdir = fleet_dir(base)
    if problem := launch_problem(fdir, slug):
        raise RuntimeError(problem)
    handover = Path(tree.path) / "HANDOVER.md"
    try:
        plan = resume_plan(slug, load_ledger(fdir), sessions(), tree.path,
                           handover.read_text(encoding="utf-8") if handover.is_file() else None, CLAUDE_PROJECTS,
                           getattr(args, "session", None))
    except ValueError as err:
        print(f"refused {slug}: {err}", file=sys.stderr)
        return 1
    prompt = args.prompt or (Path(args.prompt_file).read_text(encoding="utf-8") if args.prompt_file else None)
    options = ["--bg", "--resume", plan["uuid"], "-n", slug, "--model", plan["model"], "--effort", plan["effort"],
               "--permission-mode", "auto"]
    stopping = f"; stopping running session {plan['stop']} first" if plan["stop"] else ""
    print(f"resume {slug}: {plan['uuid']} ({plan['model']}, {plan['effort']}), cwd {tree.path}{stopping}")
    if plan.get("note"):
        print(f"NOTE: {plan['note']}")
    if args.dry_run:
        print("dry run: would run claude", " ".join(options), "<prompt>" if prompt else "")
        return 0
    exe = claude_exe()
    cmd = [exe, *options] + ([prompt] if prompt else [])
    if plan["stop"]:
        stopped = claude_command([exe, "stop", plan["stop"]], timeout=CLAUDE_COMMAND_SECONDS)
        deadline = time.monotonic() + 60
        still = True
        while not stopped.returncode and time.monotonic() < deadline:
            try:
                live = sessions()
            except RuntimeError as err:
                print(f"warning: cannot confirm stop of {plan['stop']}: {err}", file=sys.stderr)
                time.sleep(2)
                continue
            still = any(norm(s.get("cwd", "")) == norm(tree.path) and session_status(s) not in TERMINAL_SESSIONS
                        for s in live)
            if not still:
                break
            time.sleep(2)
        if still or stopped.returncode != 0:  # resuming a session that may still run makes a copy: keep the hold
            print(f"refused {slug}: session {plan['stop']} did not stop (claude stop exit {stopped.returncode}: "
                  f"{stopped.stderr.strip()[:160]}); nothing was resumed and the hold stays", file=sys.stderr)
            return 1
    pending = pending_launch(fdir, slug)
    pending.parent.mkdir(exist_ok=True)
    save(pending, {"stage": "resume", "provider": "claude", "resume": plan["uuid"], "started": now_iso()})
    code, short, new_uuid, _ = start_claude_bg(cmd, tree.path, pending)
    if code:
        return code
    with ledger_lock(fdir):
        ledger = load_ledger(fdir)
        launch = ledger.setdefault("launches", {}).setdefault(slug, {})
        launch.update(session_id=short, model=plan["model"], effort=plan["effort"], resumed_at=now_iso())
        if new_uuid:
            launch["session_uuid"] = new_uuid
        elif not plan["uuid"].startswith(short):
            launch.pop("session_uuid", None)  # it came back as another session whose full id is unknown yet
        dropped = ledger.get("holds", {}).pop(slug, None)
        save_ledger(fdir, ledger)
    pending.unlink()
    if dropped:
        print(f"released the hold: {hold_text(dropped)}")
    if new_uuid == plan["uuid"] or (not new_uuid and plan["uuid"].startswith(short)):
        print(f"resumed {slug} as {plan['uuid']} (same session)")
        return 0
    known = "The ledger now records the new id." if new_uuid else \
        "Its full id is not known yet: the next saving `fleet.py status` records it from the running session."
    print(f"NOTE: {slug} came back as a NEW id {new_uuid or short} (resumed {plan['uuid']}). On 2026-11-30 such a "
          f"session kept its full history; check `claude logs {short}`. {known}")
    return RESUMED_AS_NEW_ID


def cmd_resume(args, base: str, repo: str) -> int:
    if args.held_for:
        ledger = load_ledger(fleet_dir(base))
        slugs = sorted(s for s, h in ledger.get("holds", {}).items() if (h.get("paused") or {}).get("kind") == args.held_for)
        if not slugs:
            print(f"no worktree is paused for {args.held_for!r}")
            return 0
        if args.session:
            print("refused: --session names ONE conversation; it cannot go with --held-for", file=sys.stderr)
            return 1
        codes = {slug: resume_one(base, slug, args) for slug in slugs}
        words = {0: "resumed", RESUMED_AS_NEW_ID: "resumed under a NEW id", 1: "FAILED (still paused)"}
        for slug, code in codes.items():
            print(f"  {slug}: {words.get(code, f'exit {code}')}")
        return 1 if 1 in codes.values() else RESUMED_AS_NEW_ID if RESUMED_AS_NEW_ID in codes.values() else 0
    if not args.slug:
        print("refused: name a slug or pass --held-for KIND", file=sys.stderr)
        return 1
    return resume_one(base, args.slug, args)


def cmd_overview(args, base: str, repo: str) -> int:
    """One table of every worktree (#1891 item 13). Read-only: the ledger is read, never written
    or promoted; the shared view.json cache may be refreshed, as by the mod."""
    fdir = fleet_dir(base)
    ledger = load_ledger(fdir)
    prev = load(fdir / "snapshot.json", {}) or None
    cur = attach_local(gather_view(fdir, base, repo, ledger, prev, args.max_age), base, ledger, prev, sessions())
    for slug, tree in cur["worktrees"].items():  # a worktree no `launch` started: its HANDOVER says
        handover = Path(tree["path"]) / "HANDOVER.md"
        if not tree.get("model") and handover.is_file():
            tree["model"], tree["effort"] = parse_model_effort(handover.read_text(encoding="utf-8")) or (None, None)
    rows = overview_rows(cur)
    print(json.dumps(rows, indent=2) if args.json else overview_table(rows))
    for err in cur.get("errors", []):
        print(f"warning: {err}", file=sys.stderr)
    return 0


def git_branches(base: str) -> list[str]:
    out = ws.run(["git", "-C", base, "branch", "-a", "--format=%(refname:short)"]).stdout
    return [b.strip() for b in out.splitlines() if b.strip()]


def cmd_backlog(args, base: str, repo: str) -> int:
    """The ranked backlog minus everything in flight (#1891 item 15): issue_scores.py rank with
    --exclude built from the /start-work registry. A registry source that fails is printed as
    INCOMPLETE, never silently treated as claiming nothing."""
    gaps = []

    def source(label, fn, default):
        try:
            return fn()
        except Exception as err:  # noqa: BLE001
            gaps.append(f"{label}: {str(err).strip()[:160]}")
            return default

    names = [slug_of({"branch": t.branch, "path": t.path}) for t in ws.list_worktrees(base)]
    branches = source("git branch -a", lambda: git_branches(base), [])
    def capped(label: str, rows: list, limit: int) -> list:
        if len(rows) >= limit:
            gaps.append(f"{label}: {limit} rows, the listing's limit: more may exist and are not excluded")
        return rows

    prs = capped("gh pr list", source("gh pr list", lambda: run_json(
        ["gh", "pr", "list", "--repo", repo, "--state", "open", "--limit", "500", "--json", "number,title,body,headRefName"]) or [], []), 500)
    assigned = [i["number"] for i in capped("gh issue list --assignee *", source("gh issue list --assignee *", lambda: run_json(
        ["gh", "issue", "list", "--repo", repo, "--state", "open", "--assignee", "*", "--limit", "1000", "--json", "number"]) or [], []), 1000)]
    claims = in_flight_numbers(names, branches, prs, assigned)
    print(f"in flight, excluded ({len(claims)}): " + ", ".join(f"#{n} ({why})" for n, why in sorted(claims.items())))
    # #1891 item 15 asks for the NON-milestone backlog: milestone issues are the north-star plan,
    # picked by its own rules. --include-milestone shows them too.
    milestoned: dict[int, str] = {}
    if not getattr(args, "include_milestone", False):
        listed = capped("gh issue list (milestones)", source("gh issue list (milestones)", lambda: run_json(
            ["gh", "issue", "list", "--repo", repo, "--state", "open", "--limit", "2000", "--json", "number,milestone"]) or [], []), 2000)
        milestoned = {i["number"]: (i.get("milestone") or {}).get("title", "?") for i in listed if i.get("milestone")}
        names_ = sorted({m for m in milestoned.values()})
        print(f"milestone issues, excluded ({len(milestoned)}; --include-milestone keeps them): {', '.join(names_) or 'none'}")
    for gap in gaps:
        print(f"INCOMPLETE registry, this source failed: {gap}")
    cmd = [sys.executable, str(Path(base) / "scripts" / "issue_scores.py"), "rank"]
    excluded = sorted(set(claims) | set(milestoned))
    if excluded:
        cmd += ["--exclude", *map(str, excluded)]
    sys.stdout.flush()
    return subprocess.run(cmd, cwd=base).returncode or (3 if gaps else 0)


def current_view(base: str, repo: str, max_age: int | None) -> tuple[Path, dict, dict]:
    """A read-only status picture for the report commands: (fleet dir, ledger, snapshot)."""
    fdir = fleet_dir(base)
    ledger = load_ledger(fdir)
    prev = load(fdir / "snapshot.json", {}) or None
    return fdir, ledger, attach_local(gather_view(fdir, base, repo, ledger, prev, max_age), base, ledger, prev, sessions())


def cmd_ci(args, base: str, repo: str) -> int:
    """#1892 A and D: the CI section, and the two outward actions the orchestrate skill §0 allows."""
    if args.ci_cmd == "history":
        history = ci_history(fleet_dir(base), refresh=True, repo=repo)
        med = ci.medians(history.get("samples", {}))
        print(f"CI history from {history.get('taken_at')}: {len(med)} job medians")
        for key, value in sorted(med.items()):
            print(f"  {value:7.1f} min  {key}")
        return 0
    fdir, ledger, cur = current_view(base, repo, args.max_age)
    now = local_now()
    report = ci_report(cur, ledger, ci.medians(ci_history(fdir, False).get("samples", {})), now)
    if args.ci_cmd == "rerun-infra":
        return ci_rerun_infra(fdir, repo, cur, ledger, args.apply)
    if args.ci_cmd == "nightly":
        return ci_nightly(repo, cur, args.file)
    if args.json:
        print(json.dumps(report, indent=2))
    else:
        for line in report["lines"] or ["nothing running"]:
            print(line)
        for row in report["rows"]:
            print(f"STANDING {row}")
    return 0


def ci_rerun_infra(fdir: Path, repo: str, cur: dict, ledger: dict, apply: bool) -> int:
    """Re-run, once, each PR run whose failed job's log reads as infrastructure (#1892 D)."""
    jobs = [f for f in cur.get("ci_failures", []) if f.get("infra") and f["source"] != "master"]
    runs = {}
    for run_id in {f["run"] for f in jobs}:
        try:
            runs[run_id] = gh_call(["api", f"repos/{repo}/actions/runs/{run_id}"])
        except RuntimeError as err:
            print(f"warning: run {run_id}: {err}", file=sys.stderr)
    logged = ledger.get("ci_reruns", {})
    todo = ci.rerun_candidates(jobs, runs, logged)
    # A completed run already past attempt 1 (its worker re-ran it) is not ours to re-run: log it as
    # skipped, so its ci-infra row clears instead of returning every tick.
    skipped = {str(r): f"attempt {run.get('run_attempt')}" for r, run in runs.items()
               if str(r) not in logged and run.get("status") == "completed" and int(run.get("run_attempt", 1)) > 1}
    if skipped and apply:
        with ledger_lock(fdir):
            fresh = load_ledger(fdir)
            for run_id, why in skipped.items():
                fresh.setdefault("ci_reruns", {})[run_id] = {"at": local_now().isoformat(), "skipped": why}
            save_ledger(fdir, fresh)
    for run_id, why in skipped.items():
        print(f"{'skipped' if apply else 'would skip'} run {run_id}: already re-run ({why}); the worker triages it")
    if not todo:
        print("no infrastructure failure to re-run")
        return 0
    failed = 0
    for job in {j["run"]: j for j in todo}.values():
        line = f"{job['source']} run {job['run']} ({job['check']}): {job['infra']}"
        if not apply:
            print(f"would re-run {line}")
            continue
        result = ws.run(["gh", "run", "rerun", str(job["run"]), "--failed", "--repo", repo], check=False)
        if result.returncode != 0:
            print(f"re-run FAILED for {line}: {result.stderr.strip()[:200]}", file=sys.stderr)
            failed += 1
            continue
        with ledger_lock(fdir):
            fresh = load_ledger(fdir)
            fresh.setdefault("ci_reruns", {})[str(job["run"])] = {"at": local_now().isoformat(), "pr": job["source"],
                                                                 "check": job["check"], "infra": job["infra"]}
            save_ledger(fdir, fresh)
        print(f"re-ran {line}")
    return 1 if failed else 0


def ci_nightly(repo: str, cur: dict, file: bool) -> int:
    """Two red nights in a row -> one scored issue per workflow, unless one is already open."""
    records = ci.nightly_rows(cur.get("master_runs", []))
    if not records:
        print("no nightly is red two nights in a row")
        return 0
    failed = 0
    for record in records:
        title = ci.nightly_title(record["workflow"])
        failures = sorted({sig for f in cur.get("ci_failures", []) if f["source"] == "master" and f["run"] == record["latest"]["id"]
                           for sig in ci.signatures(f)})
        print(f"{record['workflow']}: red on {' and '.join(record['days'])}" + (f"; {', '.join(failures)}" if failures else ""))
        if not file:
            continue
        tracked = ci.tracking_issue(record, nightly_issues(repo))
        if tracked:
            print(f"  already tracked: #{tracked['number']} {tracked['title']}")
            continue
        body = fleet_dir(cur["base"]) / f"nightly-{re.sub(r'[^A-Za-z0-9]+', '-', record['workflow'])}.md"
        body.write_text(ci.nightly_issue_body(record, failures), encoding="utf-8")
        result = ws.run(["gh", "issue", "create", "--repo", repo, "--title", title, "--label", ci.NIGHTLY_LABEL,
                         "--body-file", str(body)], check=False)
        print(f"  {result.stdout.strip() or result.stderr.strip()}")
        failed += result.returncode != 0
    return 1 if failed else 0


FINDINGS_QUERY = (
    "query($o:String!,$r:String!,$n:Int!,$after:String){repository(owner:$o,name:$r){pullRequest(number:$n)"
    "{reviewThreads(first:100,after:$after){pageInfo{hasNextPage endCursor}"
    "nodes{isResolved path comments(first:1){nodes{author{login} body}}}}}}}"
)
FINDINGS_PR_LIMIT = 300


def pr_threads(repo: str, number: int) -> list[dict]:
    """Every review thread of one PR, page by page (a big PR has more than 100)."""
    owner, name = repo.split("/", 1)
    nodes, after, seen = [], None, set()
    while True:
        args = ["api", "graphql", "-f", f"query={FINDINGS_QUERY}", "-F", f"o={owner}", "-F", f"r={name}", "-F", f"n={number}"]
        if after:
            args += ["-f", f"after={after}"]
        data = gh_call(args)
        if not isinstance(data, dict):
            raise RuntimeError(f"review threads of #{number}: gh printed no JSON object")
        if data.get("errors"):
            raise RuntimeError(f"review threads of #{number}: {str(data['errors'])[:160]}")
        page = (((data.get("data") or {}).get("repository") or {}).get("pullRequest") or {}).get("reviewThreads")
        if not isinstance(page, dict):
            raise RuntimeError(f"review threads of #{number}: no pullRequest.reviewThreads in the reply")
        nodes += page.get("nodes") or []
        info = page.get("pageInfo") or {}
        if not info.get("hasNextPage"):
            return nodes
        after = info.get("endCursor")
        if not after or after in seen:  # a next page without a new cursor would fetch the same page forever
            raise RuntimeError(f"review threads of #{number}: hasNextPage without a new cursor")
        seen.add(after)


def coderabbit_findings(repo: str, days: int) -> tuple[list[tuple[int, str, dict]], int, list[str]]:
    """(PR, path, finding) for every RESOLVED CodeRabbit thread on PRs merged in the last `days`,
    the number of PRs read, and what could not be read (said, never dropped)."""
    since = (datetime.now(timezone.utc) - timedelta(days=days)).strftime("%Y-%m-%d")
    merged = gh_call(["pr", "list", "--repo", repo, "--state", "merged", "--search", f"merged:>={since}",
                      "--limit", str(FINDINGS_PR_LIMIT + 1), "--json", "number,mergedAt"])
    if not isinstance(merged, list):
        raise RuntimeError("merged PR listing: gh printed no JSON array")
    errors = []
    if len(merged) > FINDINGS_PR_LIMIT:  # keep the most recently merged, not search order
        merged = sorted(merged, key=lambda pr: pr.get("mergedAt") or "", reverse=True)[:FINDINGS_PR_LIMIT]
        errors.append(f"more than {FINDINGS_PR_LIMIT} merged PRs in the window: only {FINDINGS_PR_LIMIT} are counted; use fewer --days")
    rows, read = [], 0
    for pr in merged:
        try:
            threads = pr_threads(repo, pr["number"])
        except RuntimeError as err:
            errors.append(f"#{pr['number']}: {err}")
            continue
        read += 1
        for t in threads:
            first = ((t.get("comments") or {}).get("nodes") or [{}])[0]
            if t.get("isResolved") and (first.get("author") or {}).get("login") in ("coderabbitai", "coderabbitai[bot]"):
                f = ci.finding(first.get("body") or "")
                if f:
                    rows.append((pr["number"], t.get("path") or "", f))
    return rows, read, errors


def area_function(base: str) -> tuple[object, str | None]:
    """(issue_scores.area_of, None), or a top-directory fallback and why the area map failed."""
    scripts = str(Path(base) / "scripts")
    if scripts not in sys.path:
        sys.path.append(scripts)
    try:
        import issue_scores  # noqa: PLC0415
        return issue_scores.area_of, None
    except Exception as err:  # noqa: BLE001
        return (lambda path: path.replace("\\", "/").split("/", 1)[0] or None,
                f"scripts/issue_scores.py did not import ({type(err).__name__}: {err}); areas are top directories instead")


def cmd_coderabbit(args, base: str, repo: str) -> int:
    """#1892 E and #1891 item 16: the repository-wide reset and one slot per limited or paused PR;
    `findings`: the weekly count of resolved findings and what recurs on 3+ PRs."""
    if args.action == "findings":
        days = 7 if args.days is None else args.days
        if days < 1:
            print(f"refused: --days {days}: the window is at least one day", file=sys.stderr)
            return 1
        try:
            rows, prs, errors = coderabbit_findings(repo, days)
        except RuntimeError as err:
            print(f"coderabbit findings failed: {err}", file=sys.stderr)
            return 1
        area_of, area_error = area_function(base)
        errors += [area_error] if area_error else []
        recurring = ci.recurring_findings(rows, area_of)
        if args.json:
            print(json.dumps({"findings": len(rows), "prs": prs, "recurring": recurring, "errors": errors}, indent=2))
        else:
            for line in ci.findings_report(rows, recurring, days, prs):
                print(line)
        for err in errors:
            print(f"INCOMPLETE: {err}", file=sys.stderr)
        return 3 if errors else 0
    if args.days is not None:
        print("refused: --days applies to `coderabbit findings` only", file=sys.stderr)
        return 1
    if args.action == "posted":
        if not args.pr:
            print("refused: `coderabbit posted <PR>`", file=sys.stderr)
            return 1
        fdir = fleet_dir(base)
        with ledger_lock(fdir):
            ledger = load_ledger(fdir)
            ledger.setdefault("coderabbit_posts", {})[str(args.pr)] = local_now().isoformat()
            save_ledger(fdir, ledger)
        history = load_view(fdir).get("coderabbit_history") or load(fdir / "coderabbit_history.json", {})
        print(f"recorded an `@coderabbitai review` on #{args.pr}: the next slot is ~{ci.post_gap(ci.quota_model(history))} "
              "min on (the quota model of the last view)")
        return 0
    _, ledger, cur = current_view(base, repo, args.max_age)
    plan = coderabbit_report(cur, local_now(), ledger.get("coderabbit_posts"))
    if args.json:
        print(json.dumps(plan, indent=2))
    else:
        for line in plan["lines"]:
            print(line)
        for row in plan["rows"]:
            print(f"STANDING {row}")
    return 0


def on_hold(ledger: dict, slug: str, repo: str) -> bool:
    hold = ledger.get("holds", {}).get(slug)
    return hold is not None and not hold_cleared(
        hold, {n for n in hold.get("after_prs", []) if pr_state(repo, n) == "MERGED"})


def cmd_hold(args, base: str, repo: str) -> int:
    return serialized_command(base, hold_locked, args, base)


def hold_locked(args, base: str) -> int:
    if not args.after_pr and not args.note:
        print("refused: a hold needs --after-pr and/or --note", file=sys.stderr)
        return 1
    fdir = fleet_dir(base)
    with ledger_lock(fdir):
        ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
        ledger.setdefault("holds", {})[args.slug] = {
            "after_prs": sorted(set(args.after_pr or [])), "note": args.note or "", "since": now_iso(),
        }
        save(fdir / "ledger.json", ledger)
    print(f"held {args.slug}: {ledger['holds'][args.slug]} (future launches only, any admitted worker continues)")
    return 0


def cmd_release(args, base: str, repo: str) -> int:
    return serialized_command(base, release_locked, args, base)


def release_locked(args, base: str) -> int:
    fdir = fleet_dir(base)
    with ledger_lock(fdir):
        ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
        dropped = ledger.get("holds", {}).pop(args.slug, None)
        save(fdir / "ledger.json", ledger)
    print(f"released {args.slug}: {dropped}" if dropped else f"{args.slug} had no hold")
    return 0


def next_clock_time(hhmm: str, now: datetime) -> datetime:
    """`23:00` -> the next 23:00 at or after now (local)."""
    match = re.fullmatch(r"([01]?\d|2[0-3]):([0-5]\d)", hhmm.strip())
    if not match:
        raise ValueError(f"expected HH:MM, got {hhmm!r}")
    t = now.replace(hour=int(match[1]), minute=int(match[2]), second=0, microsecond=0)
    return t if t >= now else t + timedelta(days=1)


def holder_slugs(gpu: dict) -> list[tuple[str, str]]:
    return [(h["slug"], grant_of(h)) for h in holders(gpu)]


# A process of one of these images runs a GPU workload (tests, the editor, the runtime): the
# overdue reclaim asks whether one runs from the claim's worktree (#2100).
GPU_IMAGES = ("OloEngine-Tests", "OloEditor", "OloRuntime", "Kestrel-Tests")


def gpu_processes() -> list[tuple[int, str]]:
    """(pid, executable path) of every running GPU_IMAGES process. Raises RuntimeError when the
    process list cannot be read: the caller then reclaims nothing on that ground."""
    if os.name != "nt":
        found = []
        for proc in Path("/proc").glob("[0-9]*"):
            try:
                exe = os.readlink(proc / "exe")
            except OSError:
                continue
            if Path(exe).stem in GPU_IMAGES:
                found.append((int(proc.name), exe))
        return found
    pwsh = shutil.which("pwsh") or shutil.which("powershell")
    if not pwsh:
        raise RuntimeError("neither pwsh nor powershell is on PATH")
    names = " OR ".join(f"Name='{image}.exe'" for image in GPU_IMAGES)
    script = (f"Get-CimInstance Win32_Process -Filter \"{names}\" | "
              "ForEach-Object { \"$($_.ProcessId)`t$($_.ExecutablePath)\" }")
    try:
        result = subprocess.run([pwsh, "-NoProfile", "-NonInteractive", "-Command", script], capture_output=True,
                                text=True, timeout=30, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
    except (OSError, subprocess.TimeoutExpired) as err:
        raise RuntimeError(f"cannot list processes: {err}") from err
    if result.returncode:
        raise RuntimeError(f"cannot list processes (exit {result.returncode}): {result.stderr.strip()[:200]}")
    found = []
    for line in result.stdout.splitlines():
        pid, _, exe = line.partition("\t")
        if pid.strip().isdigit():
            found.append((int(pid), exe.strip()))
    return found


def path_under(path: str, root: str) -> bool:
    child, parent = norm(path).replace("\\", "/"), norm(root).replace("\\", "/").rstrip("/")
    return bool(parent) and (child == parent or child.startswith(parent + "/"))


class GpuLiveness:
    """Who would use a GPU grant now (#2100). Promotion goes only to a claim whose worktree has a
    live session (a stage run still running, or any other session that owns the tree), to the claim
    of the worktree this command runs in (`me`), to the claim a `gpu claim` command makes for its own
    caller (`claimant`; not a `--for` side claim), or to a claim the dispatcher starts a GPU round for
    in this pass (`launchable`: claim slugs, gpu_round_starts' simulation). The session list, the worktree list and the process list are read
    lazily, once, and only when a promotion or a reclaim needs them. What cannot be read is said in
    `errors` and decides nothing: an unknown session list promotes nobody but `me`, the claimant and
    the launchable, and reclaims nothing."""

    def __init__(self, base: str, ledger: dict | None = None, *, live: list[dict] | None = None,
                 me: str | None = None, launchable: set[str] | None = None, claimant: str | None = None):
        self.base, self.ledger, self.me, self.claimant = base, ledger, me, claimant
        self.launchable = set(launchable or ())
        self.errors: list[str] = []
        self._live, self._paths, self._procs, self._slots = live, None, None, None
        self._read: set[str] = set()

    def _once(self, what: str, read):
        if what in self._read:
            return getattr(self, f"_{what}")
        self._read.add(what)
        try:
            setattr(self, f"_{what}", read())
        except RuntimeError as err:
            self.errors.append(f"{what} unknown: {err}")
            setattr(self, f"_{what}", None)
        return getattr(self, f"_{what}")

    def sessions(self) -> list[dict] | None:
        return self._live if self._live is not None else self._once("live", sessions)

    def paths(self) -> dict[str, str] | None:
        return self._once("paths", lambda: {slug_of({"branch": t.branch, "path": t.path}): t.path
                                            for t in ws.list_worktrees(self.base)})

    def live_owner(self, slug: str) -> bool | None:
        """True/False: the worktree `slug` has a live session or not; None: unknown, or no worktree."""
        path = (self.paths() or {}).get(slug)
        live = self.sessions() if path else None
        if path is None or live is None:
            return None
        runs = (self.ledger or {}).get("stages", {}).get(slug, [])
        if any(not r.get("ended") and run_alive(r, live, path) for r in runs):
            return True
        return any(norm(s.get("cwd", "")) == norm(path) and session_owns_tree(s, runs, path) for s in live)

    def startable(self, entry: dict) -> bool:
        """A due clocked timing claim whose run could start now: every build running can be frozen
        for it, or it has waited its share for one that cannot (may_start, #2158). An unreadable
        build lock counts as such a build. Any other claim: True."""
        now, gpu = local_now(), (self.ledger or {}).get("gpu") or {}
        if not is_clocked(entry):
            return True
        if not claim_allowed(entry, now, active_window(gpu, now)):
            entry.pop("blocked_since", None)  # not due: the 15 min count afresh in the next window
            return True
        return may_start(entry, not self.clear(entry), now)

    def clear(self, entry: dict) -> bool:
        """No build runs that this clocked claim would have to wait out: every one can be frozen for it
        and none is its own worktree's. False when the build lock cannot be read."""
        def read():
            slots, error, slug_at = live_slots(self.base)
            if slots is None:
                raise RuntimeError(error)
            return slots, slug_at
        found = self._once("slots", read)
        return found is not None and not builds_ahead(entry, *found)

    def usable(self, entry: dict) -> bool:
        if not self.startable(entry):
            return False
        slug = owner(entry)
        if slug in (self.me, self.claimant) or entry["slug"] in self.launchable:
            return True
        live = self.live_owner(slug)
        if live is None:
            # A claim with no worktree (made by hand under another name) has no session to check:
            # only its own `--pid` process, still running, shows someone will use the grant. Its
            # `gpu claim --wait` poll promotes it as its claimant (`me`) without this.
            paths = self.paths()
            pid = entry.get("pid")
            return bool(paths is not None and slug not in paths and pid
                        and process_alive(int(pid), entry.get("pid_start")))
        return live

    def why_unused(self, entry: dict) -> str | None:
        """Why promote() passes a queued claim over for want of someone to use it, or None: it does
        not, or its line says so already (`blocked_since`)."""
        said = entry.get("blocked_since")
        entry = dict(entry)  # startable() writes to it, and `gpu status` asks after the ledger was saved
        if self.usable(entry):
            return None
        if not self.startable(entry):
            return None if said else "a build that cannot be frozen runs"
        slug = owner(entry)
        paths = self.paths()
        if paths is not None and slug not in paths:
            return no_worktree(slug, self.me, paths)
        if self.live_owner(slug) is None:
            return "whether its worktree has a live session is unknown"
        why = (entry.get("passed_over") or {}).get("why")
        return "no live session in its worktree, and its GPU round " + (
            f"could not start at the watcher's last look: {why}" if why else "has not been started by the watcher")

    def gpu_process(self, entry: dict) -> bool | None:
        """A GPU process runs from the claim's worktree, or one of its `--ready` binaries runs."""
        procs = self._once("procs", gpu_processes)
        path = (self.paths() or {}).get(owner(entry))
        if procs is None or path is None:
            return None
        ready = {norm(b) for b in entry.get("ready") or []}
        return any(path_under(exe, path) or norm(exe) in ready for _, exe in procs)

    def gone(self, slug: str) -> bool | None:
        """True: the worktree list was read and has no worktree `slug` (removed, or a claim made by
        hand under another name); None: the list is unknown."""
        paths = self.paths()
        return None if paths is None else slug not in paths

    def notes(self) -> list[str]:
        return [f"gpu: {e}: " + ("a timing claim waits as for a build that cannot be frozen" if e.startswith("slots ") else
                                 "no promotion beyond this worktree's own claim, no reclaim") for e in self.errors]


def supports_start(worktree: str | None) -> bool:
    """The worktree's own fleet.py has `gpu start` (#2158). A claim for one that does not (its branch
    is older) keeps the old rules, which its session and its task-loop.md follow. No worktree: the
    caller's fleet.py is this one."""
    if worktree is None:
        return True
    try:
        return "def start_clock(" in (Path(worktree) / ".claude/scripts/fleet_gpu.py").read_text(encoding="utf-8")
    except OSError:
        return False


# What a build compiles (#2082): only a change to one of these after the build makes a binary stale.
# Shaders, assets, scripts and docs are read at run time or not at all, and a rebuild after one of
# them changed has nothing to do, so it would never make the binary newer: counting them would
# refuse a shader-tuning timing run forever.
BUILD_INPUT = re.compile(r"\.(c|cc|cpp|cxx|h|hh|hpp|hxx|inl|ipp|ixx|cs|csproj|props|targets|rc|def|cmake)$"
                         r"|(^|/)(CMakeLists\.txt|CMakePresets\.json|vcpkg\.json)$|(^|/)cmake/", re.IGNORECASE)
READY_RULE = ("a timing claim names the prebuilt binaries it will measure (`--ready <path>...`), built and "
              "verified before the claim: the grant is for measuring, started within 2 minutes, never for "
              "building (task-loop 2c)")


# How many commits back `binary_problem` reads; a binary older than all of them is refused, not half-checked.
READY_LOG_COMMITS = 200


def binary_problem(binary: str) -> str | None:
    """Why `binary` is not ready for a timing run, or None (#2082). It must be a file inside a git
    worktree, and no build input (BUILD_INPUT) that worktree tracks may have changed after it was
    built: no such file that a commit newer than the binary (by commit time) changed, and no
    uncommitted edit, may be newer than the binary or deleted. So a binary newer than HEAD's commit
    time is ready unless an uncommitted edit came after it, and the usual build -> commit order
    passes too: committing changes no file, and a rebuild that has nothing to do would never make
    the binary newer than the commit. A commit in the build's own second counts as newer (commit
    times are whole seconds), and a binary older than the newest READY_LOG_COMMITS commits is
    refused rather than checked against only those. Renames are read as a deletion and an add, so a
    source renamed away counts as deleted. Git keeps no deletion time, so a deleted build input counts
    as built without when the folder it left (or its nearest remaining parent) is no newer than the
    binary: removing an entry updates the folder's mtime (NTFS and POSIX). That also refuses a
    deletion when anything else entered or left the folder after the build."""
    path = Path(binary).resolve()
    if not path.is_file():
        return f"{path}: no such file"
    built = path.stat().st_mtime
    top = ws.run(["git", "-C", str(path.parent), "rev-parse", "--show-toplevel"], check=False).stdout.strip()
    if not top:
        return f"{path} is not inside a git worktree, so it cannot be checked against HEAD"
    changed: set[str] = set()
    log = ws.run(["git", "-C", top, "-c", "core.quotePath=false", "log", "--first-parent", "-m", "--no-renames",
                  "--name-only", "--format=%x01%ct", "-n", str(READY_LOG_COMMITS), "HEAD"], check=False).stdout
    after = False
    commits = 0
    for line in log.splitlines():
        if line.startswith("\x01"):
            commits += 1
            # %ct is whole seconds and st_mtime is not: a commit in the build's own second may come after it.
            after = int(line[1:] or 0) >= int(built)
        elif line and after:
            changed.add(line)
    if after and commits >= READY_LOG_COMMITS:  # the oldest commit read is still not older than the build
        return (f"{path} is older than the newest {READY_LOG_COMMITS} commits, so the commits since its build "
                "cannot all be checked: rebuild it before claiming, never inside a grant")
    # No index refresh: the worktree's own session may be running git. No rename pairs: both paths count.
    status = ws.run(["git", "-C", top, "--no-optional-locks", "status", "--porcelain=v1", "-z", "--no-renames",
                     "--untracked-files=no"], check=False).stdout
    changed.update(entry[3:] for entry in status.split("\0") if len(entry) > 3)
    newer = []
    for rel in sorted(changed):
        if not BUILD_INPUT.search(rel):
            continue
        file = Path(top, rel)
        if not file.exists():
            folder = file.parent
            while not folder.exists() and folder != Path(top):
                folder = folder.parent
            if folder.stat().st_mtime > built:  # the delete may have come after the build
                newer.append(f"{rel} (deleted)")
        elif file.stat().st_mtime > built:
            newer.append(rel)
    if newer:
        shown = ", ".join(newer[:5]) + (f" and {len(newer) - 5} more" if len(newer) > 5 else "")
        return (f"{path} is older than files changed after it was built ({shown}): rebuild it before claiming, "
                "never inside a grant")
    return None


def no_worktree(slug: str, me: str | None, paths: dict[str, str]) -> str:
    """What is wrong with a claim for `slug`, which is no worktree's, and the slug it should have: that
    of the worktree whose folder carries the name, else the caller's own (`paths` leaves the base
    checkout out). Its session could never be found, so every promotion would pass it over (#2158:
    `cp1-playtest-zip`, a folder on another branch, waited for hours, twice)."""
    names = {s: f"-{Path(path).name}".lower() for s, path in paths.items()}
    folder = min((s for s, name in names.items() if name.endswith(f"-{slug}".lower())), key=lambda s: len(names[s]), default=None)
    right = folder or (me if me in paths else None)
    use = f": use `{right}`, or `--for {right}` for a side claim" if right else ""
    return f"no worktree has the slug `{slug}` (it is the branch without feature/, else the folder's name){use}"


def claim_options(args, now: datetime, me: str | None = None, worktrees: set[str] | None = None) -> dict:
    """`gpu claim`'s optional flags -> gpu_claim keywords. Raises ValueError on a bad one, and on a
    timing claim without `--ready` binaries that pass `binary_problem` (#2082). A claim
    named `<this worktree's slug>-<suffix>` (a side check) is for this worktree unless --for names
    another (#1920 item 5): its builds, status line and session are this worktree's. `worktrees`
    (the fleet's slugs; None = unknown) stops the inference for a claim that is itself a worktree's
    and refuses a --for that names none."""
    kw: dict = {"estimate": args.estimate, "shareable": args.shareable}
    if args.estimate is not None and args.estimate > args.minutes:
        raise ValueError("--estimate must not exceed --minutes/--max")
    if args.kind == "timing" and not args.ready:
        raise ValueError(READY_RULE)
    if args.ready:
        problems = [p for p in (binary_problem(b) for b in args.ready) if p]
        if problems:
            raise ValueError("; ".join(problems))
        kw["ready"] = [str(Path(b).resolve()) for b in args.ready]
    if args.not_before:
        kw["not_before_at"] = next_clock_time(args.not_before, now)
    if args.pid is not None:
        start = process_start(args.pid)
        if start is None:
            raise ValueError(f"--pid {args.pid}: no such process runs")
        kw.update(pid=args.pid, pid_start=start)
    for_slug = args.for_slug
    if for_slug and worktrees is not None and for_slug not in worktrees:
        raise ValueError(f"--for {for_slug}: no worktree has that slug (`git worktree list`; the slug is the branch "
                         "without feature/, else the directory name)")
    sibling = worktrees is not None and args.slug in worktrees  # `groom` claiming for `groom-short-coat-...`
    if for_slug:
        kw["for_slug"] = for_slug
    elif me and not sibling and args.slug != me and args.slug.startswith(me + "-"):
        kw["inferred_for"] = me  # gpu_claim keeps an owner the claim already has
    return kw


def gpu_command(gpu: dict, args, now: datetime, kw: dict, usable=None, clear=None) -> tuple[int, str | None]:
    """The one subcommand's change to the GPU state (status and queue change nothing). `usable`,
    `clear`: promote()'s predicates for every promotion the command causes (#2100, #2158)."""
    if args.gpu_cmd == "claim":
        return gpu_claim(gpu, args.slug, args.kind, args.minutes, now, after_grant=args.after_grant, usable=usable, clear=clear, **kw)
    if args.gpu_cmd == "release":
        return gpu_release(gpu, args.slug, now, args.hold_for, grant=args.grant, usable=usable, clear=clear)
    if args.gpu_cmd == "extend":
        return gpu_extend(gpu, args.slug, args.minutes, now, grant=args.grant, clear=clear)
    if args.gpu_cmd == "ack":
        if args.grant is not None:
            return gpu_ack_grant(gpu, args.slug, args.grant, now)
        if gpu_ack(gpu, args.slug, now):
            return 0, f"acknowledged: {args.slug} holds the GPU"
        if args.slug in {h["slug"] for h in holders(gpu)} | {h.get("for") for h in holders(gpu)}:
            return 0, f"{args.slug} holds the GPU; nothing to acknowledge"
        return GPU_NO_CLAIM, f"{args.slug} does not hold the GPU; nothing to acknowledge"
    if args.gpu_cmd == "window":
        if args.close:
            closed = gpu.pop("window", None)
            promote(gpu, now, usable, clear=clear)  # a claim that was next is not due any more: builds go on
            return 0, "timing window override closed" if closed else "no override was open"
        message = open_window(gpu, next_clock_time(args.open_until, now), args.reason or "", now)
        promote(gpu, now, usable, clear=clear)
        return 0, message
    return 0, None


def gpu_transaction(fdir: Path, args, now: datetime, kw: dict, me: str | None,
                    liveness: GpuLiveness | None = None) -> tuple[int, str | None, list[str], dict]:
    """One locked read-modify-write of the ledger for a `gpu` command: expire, promote, the
    command, the acknowledgement. Returns (code, message, notes, the GPU state as saved). Every
    promotion goes through `liveness` (#2100): only to a worktree with a live session, or `me`'s."""
    out: list[str] = []
    with ledger_lock(fdir):
        ledger = load_ledger(fdir)
        gpu = ledger.setdefault("gpu", empty_gpu())
        before = json.dumps(ledger, sort_keys=True)
        out += expire(gpu, now, process_alive)
        usable = clear = None
        if liveness is not None:
            liveness.ledger = ledger
            usable, clear = liveness.usable, liveness.clear
        held_before = holder_slugs(gpu)
        promote(gpu, now, usable, clear=clear)
        try:
            code, message = gpu_command(gpu, args, now, kw, usable, clear)
        except ValueError as err:
            code, message = 1, f"refused: {err}"
        # A scoped command must never acknowledge a sibling or a new promotion after release.
        scoped = (args.gpu_cmd in ("release", "extend", "ack") and args.grant is not None) or \
            (args.gpu_cmd == "claim" and args.after_grant is not None)
        if scoped and args.gpu_cmd == "extend" and code == GPU_GRANTED and me:
            if gpu_ack(gpu, me, now, (args.slug, args.grant)):
                out.append(f"acknowledged: {me} holds the GPU")
        elif me and not scoped and not (args.gpu_cmd == "status" and args.no_ack) and gpu_ack(gpu, me, now):
            out.append(f"acknowledged: {me} holds the GPU")
        for slug, grant in holder_slugs(gpu):
            if (slug, grant) not in held_before and not (args.gpu_cmd == "claim" and slug == args.slug):
                out.append(f"promoted: {slug} now holds the GPU")
        if json.dumps(ledger, sort_keys=True) != before:
            save_ledger(fdir, ledger)
    out += liveness.notes() if liveness is not None else []
    return code, message, out, gpu


START_WAIT_MINUTES = 8  # `gpu start`'s default: longer than a frozen build needs, inside a 10-min tool call
BLOCKER_GRACE_SECONDS = 20  # a timed step (test discovery) passes; a longer blocker lets the frozen builds go on


def start_run(fdir: Path, base: str, slug: str, grant: str | None, wait_minutes: float, poll: float = 2.0,
              sleep=time.sleep) -> int:
    """`gpu start` (#2158): the holder is ready to measure. Asks every other worktree's build to stand
    still, waits until each one does (or has ended), and starts the claim's clock. Exit 0: measure now.
    3: not quiet within `wait_minutes`; the builds go on and no minute is used. 4: the run no longer
    fits the window, its claim is queued again. 1: `slug` does not hold that grant, or not as a timing
    claim (any more).

    While a build that cannot be frozen runs, the others are not kept frozen for it. The request is a
    short lease this loop renews, so a killed `gpu start` lets the builds go on by itself."""
    deadline = time.monotonic() + wait_minutes * 60
    blocked_from = said = None
    ask = timed = False
    while True:
        with ledger_lock(fdir):
            ledger = load_ledger(fdir)
            gpu = ledger.setdefault("gpu", empty_gpu())
            before = json.dumps(ledger, sort_keys=True)
            now = local_now()
            notes = expire(gpu, now, process_alive)
            settle_quiet(gpu, now)
            h = next((x for x in holders(gpu) if x["slug"] == slug), None)
            if h is not None and grant is None:
                grant = grant_of(h)
            code, message = GPU_GRANTED, None
            held = h is not None and grant_of(h) == grant and not is_reserved(h)
            late = put_back_late(gpu, h, now) if held and not_started(h) else None
            if late:
                code, message = GPU_REFUSED, late
            elif held and not is_clocked(h) and (timed or h["kind"] != "timing"):
                code, message = GPU_NO_CLAIM, not_this_run(slug, h)
            elif not held or (is_clocked(h) and (ask or is_measuring(gpu, h, now))):
                code, message = ask_quiet(gpu, slug, grant, now)  # says why when it is not held
            elif not is_clocked(h):  # a claim of an older fleet.py: nothing is frozen for it
                gpu_ack(gpu, slug, now, (slug, grant))
            claim = dict(h) if h is not None else None
            timed = timed or is_clocked(h)
            measuring = bool(h) and is_measuring(gpu, h, now)
            kept_quiet = (gpu.get("quiet") or {}).get("slug") == slug  # asked for, or handed over by the run before
            if json.dumps(ledger, sort_keys=True) != before:
                save_ledger(fdir, ledger)
        for line in notes:
            print(line, flush=True)
        if code != GPU_GRANTED:
            print(message, file=sys.stderr)
            return code
        if measuring:
            print(f"{message}, until ~{claim_end(claim):%H:%M}")
            return GPU_GRANTED
        slots, error, slug_at = live_slots(base)
        ahead = builds_ahead(claim, slots, slug_at) if slots is not None else []
        if not is_clocked(claim):
            if error or ahead:
                print(f"not quiet: {error or describe_builds(ahead)}; this claim was made by an older fleet.py, so no "
                      "build is frozen for it. Release it and claim again", file=sys.stderr)
                return GPU_QUEUED
            # The builds were looked at outside the ledger lock: the claim may have ended meanwhile.
            code = report_grant(fdir, claim)
            if code is None:
                continue  # it no longer holds the box like that: the next look says what became of it
            return code
        blockers = cannot_freeze(claim, ahead)
        if error:
            state = f"{error}: running builds unknown"
        elif blockers:
            state = f"waiting for {describe_builds(blockers)}"
        elif not ask:
            ask, blocked_from = True, None
            continue  # nothing in the way: ask, then look again, so a build that starts meanwhile is seen
        elif ahead:
            state, blocked_from = f"waiting for {describe_builds(ahead)} to stand still", None
        else:
            with ledger_lock(fdir):
                ledger = load_ledger(fdir)
                gpu = ledger.setdefault("gpu", empty_gpu())
                code, message = start_clock(gpu, slug, grant, local_now(), claim.get("start_id"))
                save_ledger(fdir, ledger)
            if code != GPU_QUEUED:
                for line in paused_lines(slots, slug_at):
                    print(line)
                print(message, file=sys.stderr if code else sys.stdout, flush=True)
                return code
            state, blocked_from = f"{message}: asking again", None
        if error or blockers:
            blocked_from = blocked_from or time.monotonic()
            if kept_quiet and time.monotonic() - blocked_from >= BLOCKER_GRACE_SECONDS:
                ask = False
                _drop_quiet(fdir, slug, grant)
        if state != said:
            print(f"{slug}: {state}", flush=True)
            said = state
        if time.monotonic() >= deadline:
            _drop_quiet(fdir, slug, grant)
            print(f"not quiet after {wait_minutes:g} min: {state}. No minute of the claim is used and the builds go on. "
                  f"You still HOLD the box: `fleet.py gpu release {slug}` and claim again, or `fleet.py gpu start {slug}` "
                  "once more", file=sys.stderr)
            return GPU_QUEUED
        sleep(poll)


def _drop_quiet(fdir: Path, slug: str, grant: str) -> None:
    with ledger_lock(fdir):
        ledger = load_ledger(fdir)
        drop_quiet(ledger.setdefault("gpu", empty_gpu()), slug, grant)
        save_ledger(fdir, ledger)


BUILD_WAIT_MINUTES = 45  # a holder's --wait for builds that started before it: a cold OloEditor build is ~40 min


def wait_deadline(args, now: datetime) -> float:
    """`--wait` gives up after the claim's max, counted from its --not-before when that is later."""
    start = next_clock_time(args.not_before, now) if args.not_before else now
    # A timing claim may first stand behind a build that cannot be frozen (may_start).
    drain = DRAIN_AFTER_MINUTES if args.kind == "timing" else 0
    return time.monotonic() + (start - now).total_seconds() + (args.minutes + drain) * 60


def build_check_key(claim: dict) -> tuple:
    """Every field builds_ahead() reads, plus the claim's identity: a grant is valid only
    for the claim the build check was made for. A renewal by the same owner keeps its ID
    but can change the kind or reservation, or make it a claim that `gpu start` has to start."""
    return claim["slug"], grant_of(claim), claim["kind"], owner(claim), is_reserved(claim), is_clocked(claim)


def report_grant(fdir: Path, checked: dict) -> int | None:
    """The final step of `--wait`, and of `gpu start` on a claim of an older fleet.py, all under
    the ledger lock: re-read the ledger, and report the grant only while the claim holds the box
    exactly as `checked` (build_check_key) and has not ended. Every release, expiry, promotion and
    renewal takes this lock, so none can land between the check and the report. Returns the exit
    code, or None when the claim no longer holds the box as checked (the caller polls on, and checks
    builds again)."""
    slug, key = checked["slug"], build_check_key(checked)
    with ledger_lock(fdir):
        gpu = load_ledger(fdir).get("gpu") or empty_gpu()
        still = next((h for h in holders(gpu) if build_check_key(h) == key), None)
        if still is None or is_reserved(still):  # a reservation is a gap between runs, never a grant
            return None
        if claim_end(still) <= local_now():
            print(f"timed out waiting: {slug}'s claim ended at {claim_end(still):%H:%M} before the box was quiet. "
                  f"You still HOLD it: `fleet.py gpu extend {slug} --minutes N` and wait again, or "
                  f"`fleet.py gpu release {slug}`", file=sys.stderr, flush=True)
            return GPU_QUEUED
        quiet = "; no other worktree's build is running" if still["kind"] == "timing" else ""
        print(f"granted: {slug} holds the GPU ({still['kind']}) until ~{claim_end(still):%H:%M}{quiet}; "
              f"`fleet.py gpu release {slug}` when done", flush=True)
        return GPU_GRANTED


def wait_for_grant(fdir: Path, base: str, slug: str, deadline: float, poll: float, sleep=time.sleep) -> int:
    """`gpu claim --wait` (#1920 item 4): poll until `slug` holds the box and, for a timing claim,
    until no other worktree's build still runs (item 1: the lock gates a build only at its start).
    Prints each change of state once, then the grant. The promotion is acknowledged at once: the
    worker is watching. Exit 0 granted and quiet; 3 timed out (the claim stays as it is, queued or
    holding: the message says which); 1 the claim is gone (released, or its process exited).

    `deadline` bounds the queue wait. Once the claim holds the box, the wait for builds gets its own
    bound from that moment: BUILD_WAIT_MINUTES, or less if the claim ends sooner. A queue wait must
    not use up the holder's time, and a holder must not sit out its whole claim behind a build."""
    said = None
    holder_deadline = None
    while True:
        now = local_now()
        with ledger_lock(fdir):
            ledger = load_ledger(fdir)
            gpu = ledger.setdefault("gpu", empty_gpu())
            before = json.dumps(ledger, sort_keys=True)
            notes = expire(gpu, now, process_alive)
            liveness = GpuLiveness(base, ledger, me=slug)  # read afresh each poll: sessions come and go
            promote(gpu, now, liveness.usable, clear=liveness.clear)
            notes += liveness.notes()
            mine = next((h for h in holders(gpu) if h["slug"] == slug), None)
            queued = next((e for e in gpu.get("queue", []) if e["slug"] == slug), None)
            if mine:
                gpu_ack(gpu, slug, now)
            if json.dumps(ledger, sort_keys=True) != before:
                save_ledger(fdir, ledger)
        for line in notes:
            print(line, flush=True)
        if mine is None and queued is None:
            print(f"{slug} no longer has a GPU claim (released, or its process exited); stopped waiting", file=sys.stderr)
            return GPU_NO_CLAIM
        if mine is not None and is_reserved(mine):
            # `release --hold-for` ran meanwhile: the run is over and builds_ahead() skips a
            # reservation, so a grant now would claim a quiet box it never checked. Poll on: a new
            # claim makes it active again and its builds are checked then.
            state = f"{slug} is reserved between runs; `fleet.py gpu claim {slug} ...` to run again"
        elif is_clocked(mine):
            return start_run(fdir, base, slug, grant_of(mine), BUILD_WAIT_MINUTES, sleep=sleep)
        elif mine is not None:
            waits, error = live_holder_waits(base, gpu)
            if error:
                print(f"WARNING: {error}: running builds unknown, so the grant does not wait for them", flush=True)
            ahead = (waits or {}).get(slug) or []
            if not ahead:
                # The build check ran outside the ledger lock: confirm under it that the claim
                # still holds the box (a release or expiry may have promoted someone else).
                code = report_grant(fdir, mine)
                if code is None:
                    continue  # it no longer holds the box: the next poll reports what became of it
                return code
            state = f"{slug} holds the GPU; waiting for {describe_builds(ahead)} (new builds are held off)"
            if holder_deadline is None:
                left = max(0.0, (claim_end(mine) - local_now()).total_seconds())
                holder_deadline = time.monotonic() + min(BUILD_WAIT_MINUTES * 60, left)
        else:
            start = next((s for e, s in gpu_schedule(gpu, now) if e["slug"] == slug), None)
            holder = gpu.get("holder")
            state = (f"{slug} is queued behind {holder['slug'] if holder else 'the timing window'}"
                     f"{f', estimated start ~{start:%H:%M}' if start else ''}")
        if state != said:
            print(f"waiting: {state}", flush=True)
            said = state
        if mine is not None and holder_deadline is not None and time.monotonic() >= holder_deadline:
            print(f"timed out waiting: {state}. You still HOLD the box and its timing gate holds every other build "
                  f"off: `fleet.py gpu release {slug}` to give it up, or `fleet.py gpu extend {slug} --minutes N` "
                  "and wait again", file=sys.stderr)
            return GPU_QUEUED
        if mine is None and time.monotonic() >= deadline:
            print(f"timed out waiting: {state}. The claim stays queued: `fleet.py gpu status`, or "
                  f"`fleet.py gpu release {slug}` to leave the queue", file=sys.stderr)
            return GPU_QUEUED
        sleep(poll)


def cmd_gpu(args, base: str, repo: str) -> int:
    fdir = fleet_dir(base)
    now = local_now()
    me = current_slug()
    worktrees, tree_paths = None, {}
    if args.gpu_cmd == "claim" and args.on == "server":
        print(server_run_message(args.kind))
        return 0
    if args.gpu_cmd == "ready":  # reads no ledger: the check a timing claim runs on --ready (#2082)
        problems = [p for p in (binary_problem(b) for b in args.binaries) if p]
        for line in problems or [f"ready: {Path(b).resolve()}" for b in args.binaries]:
            print(line, file=sys.stderr if problems else sys.stdout)
        return 1 if problems else 0
    if args.gpu_cmd == "claim":
        try:
            tree_paths = {slug_of({"branch": t.branch, "path": t.path}): t.path for t in ws.list_worktrees(base)}
            worktrees = set(tree_paths)
        except RuntimeError as err:  # then --for is taken as given, and inference trusts the prefix
            print(f"WARNING: cannot list worktrees ({err}); the slug and --for are not checked")
    try:
        kw = claim_options(args, now, me, worktrees) if args.gpu_cmd == "claim" else {}
    except ValueError as err:
        print(f"refused: {err}", file=sys.stderr)
        return 1
    if args.gpu_cmd == "claim":
        gpu = load_ledger(fdir).get("gpu") or empty_gpu()  # a renewal from elsewhere keeps the claim's owner
        known = next((e.get("for") for e in holders(gpu) + gpu.get("queue", []) if e["slug"] == args.slug), None)
        if known and not kw.get("for_slug"):
            kw["inferred_for"] = known  # also when its reservation runs out before gpu_claim() looks
        tree = kw.get("for_slug") or kw.get("inferred_for") or args.slug
        if worktrees is not None and tree not in worktrees and args.pid is None:
            print(f"refused: {no_worktree(tree, me, tree_paths)}. A claim for no worktree needs `--pid`, the "
                  "process that uses the box", file=sys.stderr)
            return 1
        kw["clocked"] = supports_start(tree_paths.get(tree))
    if args.gpu_cmd == "start":
        return start_run(fdir, base, args.slug, args.grant, args.wait_minutes)
    liveness = GpuLiveness(base, me=me, claimant=args.slug if args.gpu_cmd == "claim" else None)
    code, message, out, gpu = gpu_transaction(fdir, args, now, kw, me, liveness)
    for line in out:
        print(line)
    if message:
        print(message, file=sys.stderr if code in (GPU_REFUSED, GPU_NO_CLAIM) else sys.stdout)
    if args.gpu_cmd == "claim" and args.wait and code in (GPU_GRANTED, GPU_QUEUED):
        sys.stdout.flush()
        return wait_for_grant(fdir, base, args.slug, wait_deadline(args, now), args.poll)
    shown = args.gpu_cmd in ("status", "queue")
    waits = None
    if shown or (args.gpu_cmd == "claim" and code == GPU_GRANTED):
        waits, error = live_holder_waits(base, gpu)
        if error:
            print(f"WARNING: {error}: cannot tell whether builds still run beside a timing claim")
        mine = (waits or {}).get(args.slug) if args.gpu_cmd == "claim" else None
        if mine and not any(is_clocked(h) for h in holders(gpu) if h["slug"] == args.slug):
            print(f"WAIT: {describe_builds(mine)} from before the claim; the lock holds new ones off, but start the "
                  f"timed run only once these end (`fleet.py gpu claim ... --wait` waits for them)")
    if shown:
        paused = []
        if gpu.get("quiet"):
            slots, _, slug_at = live_slots(base)
            paused = paused_lines(slots or [], slug_at)
        lines = gpu_lines(gpu, now, waits, paused, {e["slug"]: why for e in gpu.get("queue", [])
                                                    if e.get("passed_over") and (why := liveness.why_unused(e))})
        if args.gpu_cmd == "queue":
            lines = [line for line in lines if line.startswith("queue ")] or ["queue: empty"]
        for line in lines:
            print(line)
        window = active_window(gpu, now)
        state = "open now" if timing_allowed(now, 0, window) else f"opens {next_timing_start(now, 0, window):%H:%M}"
        print(f"timing window: {TIMING_START_HOUR:02d}:00-{TIMING_END_HOUR:02d}:00 local, {state}")
        for row in gpu_standing(gpu, now, process_alive):
            print(f"STANDING {row}")
    return code


# --- the staged task loop (#2048): launch per stage and provider, dispatch, usage, ledger -----

USAGE_MAX_AGE = 600  # seconds a gathered usage.json is reused: `agy usage` takes several seconds
CODEX_SESSIONS = Path.home() / ".codex" / "sessions"
SCRIPT_CHECKOUT = Path(__file__).resolve().parents[2]  # the goals version with the script that launches them
CLAUDE_USAGE = Path.home() / ".claude" / "usage-latest.json"


def stage_exes() -> dict[str, str]:
    """The three CLIs, each only if installed. A launch on a missing one is refused by name."""
    return {k: v for k, v in {"claude": shutil.which("claude"), "codex": shutil.which("codex"),
                              "agy": shutil.which("agy") or st.local_appdata_agy()}.items() if v}


def read_state(worktree: str) -> dict | None:
    path = Path(worktree) / st.STATE_FILE
    return st.parse_state(path.read_text(encoding="utf-8", errors="replace")) if path.is_file() else None


def newest_codex_lines(root: Path, files: int = 20) -> list[str]:
    """The newest Codex session log that carries a rate_limits reading (a window, not only another
    limit's nulls), as lines (the newest few files by mtime are read: a session that only started,
    or one refused at its limit, has none)."""
    if not root.is_dir():
        return []
    def mtime(path: Path) -> float:
        try:
            return path.stat().st_mtime
        except OSError:  # rotated away between the listing and the stat
            return 0.0
    for path in sorted(root.rglob("*.jsonl"), key=mtime, reverse=True)[:files]:
        try:
            lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
        except OSError:
            continue
        if st.codex_meter(lines).error is None:
            return lines
    return []


def gather_usage(fdir: Path, max_age: int = USAGE_MAX_AGE, refresh: bool = False) -> list[st.Meter]:
    """The three providers' meters, cached in usage.json for max_age seconds."""
    cache = fdir / "usage.json"
    if not refresh and cache.is_file() and time.time() - cache.stat().st_mtime < max_age:
        try:
            return [st.Meter(**m) for m in json.loads(cache.read_text(encoding="utf-8"))["meters"]]
        except (ValueError, KeyError, TypeError):
            pass
    try:
        claude = st.claude_meter(json.loads(CLAUDE_USAGE.read_text(encoding="utf-8")) if CLAUDE_USAGE.is_file() else None)
    except (ValueError, OSError) as err:  # the status line rewrites it constantly: a read can catch it half-written
        claude = st.Meter("claude", error=f"{CLAUDE_USAGE.name} unreadable: {type(err).__name__}")
    meters = [claude, st.codex_meter(newest_codex_lines(CODEX_SESSIONS))]
    agy = stage_exes().get("agy")
    if not agy:
        meters += [st.Meter(name, error="agy is not installed") for name in st.AGY_POOLS.values()]
    else:
        try:
            out = subprocess.run([agy, "usage"], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=90)
            meters += st.agy_meters(out.stdout)
        except subprocess.TimeoutExpired:
            meters += [st.Meter(name, error="`agy usage` timed out") for name in st.AGY_POOLS.values()]
        except OSError as err:
            meters += [st.Meter(name, error=f"cannot start `agy usage`: {err}") for name in st.AGY_POOLS.values()]
    save(cache, {"at": now_iso(), "meters": [vars(m) for m in meters]})
    return meters


def state_snapshot(worktree: str) -> tuple[dict | None, float | None, str | None]:
    """STATE.md's header, mtime and stamp (st.state_stamp) from one read, (None, None, None) when
    the worktree has none. The bytes and the mtime come from the same open handle, and a write
    during the read (the mtime or size moved) reads again. A writer can also pause partway through
    a UTF-8 character in the notes, leaving stable bytes and a complete but premature `done`."""
    path = Path(worktree) / st.STATE_FILE
    for _ in range(5):
        try:
            with open(path, "rb") as handle:
                before = os.fstat(handle.fileno())
                data = handle.read()
                after = os.fstat(handle.fileno())
        except FileNotFoundError:
            return None, None, None
        if (before.st_mtime_ns, before.st_size) != (after.st_mtime_ns, after.st_size) or len(data) != after.st_size:
            reason = "kept changing while it was read"
        else:
            try:
                text = data.decode("utf-8")
            except UnicodeDecodeError as err:
                reason = f"contains invalid UTF-8 at byte {err.start}"
            else:
                return st.parse_state(text), after.st_mtime_ns / 1e9, st.state_stamp(data, after.st_mtime_ns)
        time.sleep(0.05)
    raise RuntimeError(f"{path} {reason}")


def state_stamp(worktree: str) -> str | None:
    """STATE.md's stamp (st.state_stamp) in this worktree, None when it has none."""
    return state_snapshot(worktree)[2]


def weekly_snapshot(meters: list[st.Meter]) -> dict:
    return {m.name: m.weekly for m in meters if not m.error}


@dataclass(frozen=True)
class RunStatus:
    alive: bool
    handoff: str | None = None
    stamp: str | None = None


def run_status(run: dict, live: list[dict], worktree: str | None = None) -> RunStatus:
    """A Claude `--bg` stage is alive while its session is busy or blocked, and also while it is idle
    without having handed over: a session waiting on a background build sits idle
    (next_quiet_ticks), and may have written a `status: working` checkpoint first. It is finished
    once it is gone, or idle with its own terminal STATE.md handoff (done or blocked).
    Every other stage is a process, alive while its pid runs
    with the same start time."""
    if run.get("session_id") and run.get("background"):
        mine = [s for s in live if session_status(s) not in TERMINAL_SESSIONS
                and (s.get("id") or s.get("sessionId") or "").startswith(run["session_id"])]
        if any(session_status(s) in ("busy", "blocked") for s in mine):
            return RunStatus(True)
        if not mine:
            return RunStatus(False)
        if not worktree:
            return RunStatus(True)
        try:
            state, mtime, stamp = state_snapshot(worktree)
        except (RuntimeError, OSError):
            return RunStatus(True)  # still being written: decide on the next pass
        if state and state.get("status") in ("done", "blocked") and st.handed_over(run, state, mtime, stamp):
            return RunStatus(False, state["status"], stamp)
        return RunStatus(True)
    return RunStatus(bool(run.get("pid")) and process_alive(run["pid"], run.get("pid_start")))


def run_alive(run: dict, live: list[dict], worktree: str | None = None) -> bool:
    return run_status(run, live, worktree).alive


def stage_tokens(run: dict, worktree: str) -> str | None:
    """What the stage spent: Claude in input-token equivalents (its transcript), Codex in tokens
    (its session log). agy logs no usage: its quota meter is the measure."""
    if run["provider"] == "claude" and run.get("session_uuid"):
        want = project_dir_name(worktree).lower()
        for d in (CLAUDE_PROJECTS.glob("*") if CLAUDE_PROJECTS.is_dir() else []):
            path = d / f"{run['session_uuid']}.jsonl"
            if d.name.lower() == want and path.is_file():
                units = st.claude_units(path.read_text(encoding="utf-8", errors="replace").splitlines())
                return f"{units / 1e6:.1f} M units"
    if run["provider"] == "codex" and run.get("log"):
        err = Path(run["log"] + ".err.log")
        match = re.search(r"session id:\s*([0-9a-f-]{36})", err.read_text(encoding="utf-8", errors="replace")) if err.is_file() else None
        found = sorted(CODEX_SESSIONS.rglob(f"*{match.group(1)}.jsonl")) if match and CODEX_SESSIONS.is_dir() else []
        if found:
            used = st.codex_tokens(found[-1].read_text(encoding="utf-8", errors="replace").splitlines())
            if used:
                return f"{used.get('input_tokens', 0) / 1e6:.1f}M in/{used.get('output_tokens', 0) / 1e6:.2f}M out"
    return None


def finalize_runs(ledger: dict, live: list[dict], meters: list[st.Meter], paths: dict[str, str],
                  publish: bool = True) -> tuple[list[str], list[tuple[str, dict, RunStatus]]]:
    """Close every stage run that is no longer alive: its end time, the meters after it, its tokens.
    With `publish` false (a `dispatch` preview, run on a copy of the ledger) it copies no
    FINDINGS.md. Return idle sessions for cleanup after the ledger has been saved and unlocked."""
    lines = []
    cleanup = []
    for slug, runs in ledger.get("stages", {}).items():
        for run in runs:
            if run.get("ended"):
                continue
            status = run_status(run, live, paths.get(slug))
            if status.alive:
                continue
            if run.get("stage") == "B" and isinstance(run.get("review_replaced"), str):
                # The goal asks a same-provider review to open with this line; C copies it into the PR
                # body. Written into the run's own file, which C restores, whether or not FINDINGS.md
                # is copied in this pass (a C still running, a worktree not listed). Until it is
                # written the run stays open, so neither FINDINGS.md nor C sees the review without it;
                # `exited_at` keeps when it really ended (its wall time, its meters, the capacity it
                # no longer takes). A preview keeps such a run open too: it writes nothing.
                if not publish and run.get("exited_at"):
                    continue
                try:
                    if publish and (found := completed_review(run)):
                        text = found.read_text(encoding="utf-8", errors="replace")
                        if (disclosed := st.with_disclosure(text, run["review_replaced"])) != text:
                            found.write_text(disclosed, encoding="utf-8", newline="\n")
                except OSError as err:
                    run.setdefault("exited_at", now_iso())
                    run.setdefault("usage_after", weekly_snapshot(meters))
                    lines.append(f"warning: {slug}: cannot add the same-provider line to its findings, so the "
                                 f"review is not published and C waits; retried next pass: {err}")
                    continue
            run["ended"] = run.pop("exited_at", None) or now_iso()
            fixing = any(r.get("stage") == "C" and not r.get("ended") for r in runs)
            if run.get("stage") == "B" and slug in paths and not fixing:
                # C restores its selected review separately and refuses to start if that copy fails.
                target = Path(paths[slug]) / st.FINDINGS_FILE
                try:
                    if found := completed_review(run):
                        if publish:
                            with temporary_sibling(target) as tmp:
                                shutil.copyfile(found, tmp)
                                os.replace(tmp, target)
                        lines.append(f"findings {slug}: {found.name} -> {st.FINDINGS_FILE}")
                except OSError as err:
                    lines.append(f"warning: {slug}: cannot publish {target}: {err}")
            run.setdefault("usage_after", weekly_snapshot(meters))  # kept when taken as it exited
            try:
                run["tokens"] = stage_tokens(run, paths.get(slug, "")) if slug in paths else None
            except (OSError, ValueError, TypeError, AttributeError) as err:
                # A rotated file or an unexpected JSON usage shape cannot undo a completed run.
                run["tokens"] = None
                lines.append(f"warning: {slug}: token data unavailable: {err}")
            lines.append(f"stage-ended {slug}: {run['stage']} on {run['provider']} ({run.get('model')})")
            if publish and status.handoff:
                cleanup.append((slug, run, status))
    return lines, cleanup


def stop_finished_session(slug: str, run: dict, status: RunStatus, worktree: str) -> list[str]:
    """A `--bg` stage that handed over sits idle in `claude agents` until stopped, and the next
    event's D starts beside it (three idle D sessions were seen at once on 2026-12-15). Its run is
    closed, so a session that handed over `status: done` is stopped; one that handed over
    `blocked` is left for the person to attach to, and said. A failed stop is said, not skipped."""
    reason = "unreadable"
    if status.handoff == "blocked":
        reason = "blocked"
    elif status.handoff == "done" and status.stamp:
        try:
            current = state_stamp(worktree)
        except (RuntimeError, OSError):
            current = None
        if current:
            reason = None if current == status.stamp else "changed"
    if reason:
        return [f"left {slug}: finished {run['stage']} session {run['session_id']} idle (STATE.md "
                f"{reason}); `claude stop {run['session_id']}` once it is no longer needed"]
    try:  # dispatch.lock is held: a hung stop must not hold up the fleet
        result = claude_command([claude_exe(), "stop", run["session_id"]], timeout=CLAUDE_COMMAND_SECONDS)
    except (RuntimeError, OSError, subprocess.TimeoutExpired) as err:
        return [f"warning {slug}: finished session {run['session_id']} not stopped ({type(err).__name__}: {err})"]
    if result.returncode != 0:
        return [f"warning {slug}: finished session {run['session_id']} not stopped "
                f"(claude stop failed, exit {result.returncode}: {result.stderr.strip()[:200]})"]
    return [f"stopped {slug}: finished {run['stage']} session {run['session_id']}"]


def spawn_detached(cmd: st.LaunchCommand, cwd: str) -> int:
    """Start a stage process that outlives this script (and the session that ran it)."""
    flags = 0
    if os.name == "nt":
        flags = subprocess.CREATE_NEW_PROCESS_GROUP | subprocess.CREATE_NO_WINDOW
    files = [open(f, mode, encoding="utf-8") if f else None
             for f, mode in ((cmd.stdin, "r"), (cmd.stdout, "w"), (cmd.stderr, "w"))]
    try:
        for extra in ((0x01000000,) if os.name == "nt" else ()) + (0,):  # CREATE_BREAKAWAY_FROM_JOB, if the job allows it
            try:
                proc = subprocess.Popen(cmd.argv, cwd=cwd, stdin=files[0] or subprocess.DEVNULL,
                                        stdout=files[1] or subprocess.DEVNULL, stderr=files[2] or subprocess.DEVNULL,
                                        creationflags=flags | extra, start_new_session=os.name != "nt", close_fds=True)
                return proc.pid
            except OSError:
                if not extra:
                    raise
        raise RuntimeError("unreachable")
    finally:
        for f in files:
            if f:
                f.close()


def handover_worker(worktree: str) -> tuple[str, str, str | None] | None:
    path = Path(worktree) / "HANDOVER.md"
    return st.handover_worker(path.read_text(encoding="utf-8", errors="replace")) if path.is_file() else None


def claude_review_pack(worktree: str, head: str, run_base: str, write: bool) -> str:
    """The goal note of a read-only Claude stage B (st.review_pack_note), after writing what it
    cannot run git or gh for beside the run: the diff; when HEAD has moved past `head`, every file
    the diff changes or a later commit changed, as it is at `head` (a file `head` does not have is
    left out); and the issues HANDOVER.md's title names. `head` may be abbreviated. With `write`
    False (a dry run) nothing is written and the issues are not fetched. Raises ValueError when the
    diff cannot be made: a review without its diff does not start."""
    paths = st.review_pack_paths(run_base)
    resolved = ws.run(["git", "-C", worktree, "rev-parse", "--verify", "--quiet", f"{head}^{{commit}}"], check=False)
    # Moved: a later commit, or an uncommitted edit to a tracked file (`git diff <head>` compares
    # `head` with the working tree, so it lists both): the reviewer must not read either as `head`.
    since = ws.run(["git", "-C", worktree, "diff", "--name-only", "-z", "--no-renames", head], check=False)
    moved = since.returncode != 0 or bool(since.stdout.strip("\0")) or ws.run(
        ["git", "-C", worktree, "rev-parse", "HEAD"], check=False).stdout.strip() != (
        resolved.stdout.strip() if resolved.returncode == 0 else head)
    handover = Path(worktree) / "HANDOVER.md"
    issues = st.handover_issues(handover.read_text(encoding="utf-8", errors="replace")) if handover.is_file() else []
    error = None
    if write:  # an earlier launch refused at this run index may have left a pack: none of it is this one's
        shutil.rmtree(paths["files"], ignore_errors=True)
        Path(paths["issues"]).unlink(missing_ok=True)
        diff = ws.run(["git", "-C", worktree, "diff", f"origin/master...{head}"], check=False)
        if diff.returncode != 0:
            raise ValueError(f"the review pack's `git diff origin/master...{head}` failed: {diff.stderr.strip()}")
        Path(paths["diff"]).write_text(diff.stdout, encoding="utf-8")
        if moved:
            names: dict[str, None] = {}
            for spec in (f"origin/master...{head}", head):
                # --no-renames: a later `git mv` lists its old path too, which `head` has. `-z`: a
                # path git would quote (non-ASCII) comes as it is, so `head:<path>` finds it.
                listed = ws.run(["git", "-C", worktree, "diff", "--name-only", "-z", "--no-renames", spec], check=False)
                if listed.returncode != 0:
                    raise ValueError(f"the review pack's `git diff --name-only {spec}` failed: {listed.stderr.strip()}")
                names.update(dict.fromkeys(n for n in listed.stdout.split("\0") if n))
            for name in names:
                if subprocess.run(["git", "-C", worktree, "cat-file", "-e", f"{head}:{name}"],
                                  capture_output=True).returncode != 0:
                    continue  # added after `head`, or deleted by its diff: nothing to read at `head`
                blob = subprocess.run(["git", "-C", worktree, "show", f"{head}:{name}"], capture_output=True)
                if blob.returncode != 0:
                    raise ValueError(f"the review pack's `git show {head}:{name}` failed")
                target = Path(paths["files"]) / name
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(blob.stdout)
        texts = []
        for number in issues:
            view = ws.run(["gh", "issue", "view", str(number), "--comments"], cwd=worktree, check=False)
            if view.returncode != 0:
                error = f"`gh issue view {number}` failed: {view.stderr.strip() or view.returncode}"
                break
            texts.append(f"# Issue #{number}\n\n{view.stdout}")
        if not error and issues:
            Path(paths["issues"]).write_text("\n\n".join(texts), encoding="utf-8")
    return st.review_pack_note(run_base, head, moved, issues, error)


def a_stage_provider(runs: list[dict], worktree: str = "") -> str:
    """Who ran (or runs) stage A: the recorded A run's provider, else HANDOVER.md's line, else Claude."""
    worker = handover_worker(worktree) if worktree else None
    return next((r["provider"] for r in reversed(runs) if r["stage"] == "A"), worker[0] if worker else "claude")


def stage_provider(stage: str, runs: list[dict], meters: list[st.Meter], exes: dict[str, str], wanted: str | None,
                   worktree: str = "", b_provider: str | None = None, *, state_provider: str | None = None,
                   notes: list[str] | None = None) -> str | None:
    """The provider of `stage_choice`, without the model."""
    return stage_choice(stage, runs, meters, exes, wanted, worktree, b_provider, state_provider=state_provider,
                        notes=notes)[0]


def stage_choice(stage: str, runs: list[dict], meters: list[st.Meter], exes: dict[str, str], wanted: str | None,
                 worktree: str = "", b_provider: str | None = None, *, state_provider: str | None = None,
                 notes: list[str] | None = None) -> tuple[str | None, str | None]:
    """(provider, model) a stage runs on. The provider: the caller's choice, except A's own
    provider for B; for B another provider than A's (`st.review_choice`: by quota and installed
    CLI, agy on whichever of its pools is under its line); for D the provider STATE.md's
    `provider:` names, else the newest hand launch's `--provider` (`pinned_provider`), while that
    one is installed and under its quota line; otherwise A's provider: the recorded A run's, else
    HANDOVER.md's line, else Claude. The model is the agy review model whose pool B's choice
    checked, else None (`st.stage_model` decides). A named D provider passed over, and each review
    candidate B skipped, is said in `notes`."""
    a_provider = a_stage_provider(runs, worktree)
    if wanted:
        return (None if stage == "B" and wanted == a_provider else wanted), None
    if stage == "D":
        pinned = next((r["provider"] for r in reversed(runs) if r.get("pinned_provider") and r.get("stage") != "B"), None)
        if state_provider and state_provider not in st.PROVIDERS and notes is not None:
            notes.append(f"STATE.md's `provider: {state_provider}` is not one of {', '.join(st.PROVIDERS)}: ignored")
        named, source = (state_provider, "STATE.md's `provider:`") if state_provider in st.PROVIDERS \
            else (pinned, "the last `launch --provider` of A, C or D")
        if named and named != a_provider:
            meter = {m.name: m for m in meters if not m.error}.get(stage_meter(stage, named, runs, worktree))
            why = "not installed" if named not in exes else "over its quota line" if meter and meter.over() else None
            if not why:
                return named, None
            if notes is not None:
                notes.append(f"{source} names {named}, which is {why}: stage D falls back to A's provider {a_provider}")
        return a_provider, None
    if stage != "B":
        return a_provider, None
    changed = ws.run(["git", "-C", worktree, "diff", "--name-only", "origin/master...HEAD"],
                     check=False).stdout.split() if worktree else []
    choice = st.review_choice(a_provider, {m.name: m for m in meters if not m.error}, set(exes),
                              st.engine_work(changed), b_provider)
    if notes is not None and choice.skipped:
        taken = f"stage B runs on {choice.provider}{f' {choice.model}' if choice.model else ''}" if choice.provider \
            else "stage B has no provider"
        if choice.same_provider:
            taken += " as a fresh session on stage A's provider (the cross-provider review is replaced)"
        notes.append(f"{taken}; skipped: {'; '.join(choice.skipped)}")
    return choice.provider, choice.model


STALE_HANDOFF = 3  # launch_stage's exit when STATE.md changed after the dispatch pass read it
GOAL_REFUSED = 6  # a launched Claude session refused its /goal (report_bg_state): it idles until stopped


def pending_launch(fdir: Path, slug: str) -> Path:
    return fdir / "runs" / f"{slug}.launching.json"


def launch_problem(fdir: Path, slug: str) -> str | None:
    path = pending_launch(fdir, slug)
    if path.exists():
        return (f"interrupted launch: check {path} against the ledger, worker and log before removing "
                "the marker (task-loop, Launching and the watcher)")
    return None


def launch_stage(base: str, fdir: Path, slug: str, worktree: str, stage: str, provider: str, model: str | None,
                 effort: str | None, events: list[str], event_text: str | None, meters: list[st.Meter],
                 dry_run: bool, head: str | None = None, *, expect_stamp: str | None = None,
                 pinned: bool = False) -> int:
    """Start one stage session and record it in the ledger's `stages` list (the per-PR ledger).
    `expect_stamp` is the STATE.md stamp an automatic launch was decided on. Recheck it before
    preparation and again just before spawning. Only locked edits serialize with the spawn.
    `pinned` records a provider named by hand (`launch --provider`), which a later D keeps."""
    exes = stage_exes()
    if provider not in exes:
        print(f"refused: the {provider} CLI is not installed (no {provider} on PATH)", file=sys.stderr)
        return 1
    try:
        state, _, stamp = state_snapshot(worktree)
    except (RuntimeError, OSError) as err:
        if expect_stamp is None:
            print(f"refused: {err}", file=sys.stderr)
            return 1
        state, stamp = None, None  # still being written: not the STATE.md this pass decided on
    if expect_stamp is not None and stamp != expect_stamp:
        print(f"deferred: STATE.md changed since this pass selected stage {stage}", file=sys.stderr)
        return STALE_HANDOFF
    if stage == "C" and (state or {}).get("head") != head:
        print(f"refused: STATE.md changed since selecting stage C for {head}", file=sys.stderr)
        return 1
    ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
    runs = ledger.get("stages", {}).get(slug, [])
    try:
        a_run = next((r for r in reversed(runs) if r.get("stage") == "A"), None)
        changed = ws.run(["git", "-C", worktree, "diff", "--name-only", "origin/master...HEAD"], check=False).stdout.split()
        model, effort, picked = st.launch_model(stage, provider, handover_worker(worktree), model, effort, a_run,
                                                engine=st.engine_work(changed), state_effort=(state or {}).get("effort"))
        for note in picked:
            print(f"note: {note}")
        replaced = None
        if stage == "B" and provider == a_stage_provider(runs, worktree):
            # Only the fallback gets here (a hand launch naming A's provider is refused): its goal says why.
            choice = st.review_choice(provider, {m.name: m for m in meters if not m.error}, set(exes),
                                      st.engine_work(changed))
            replaced = st.same_provider_line(provider, choice.skipped)
            note = st.same_provider_note(provider, choice.skipped)
            print(f"note: {note}")
            event_text = f"{event_text}\n\n{note}" if event_text else note
        goals = st.stage_goals((SCRIPT_CHECKOUT / st.GOALS_FILE).read_text(encoding="utf-8"))
        if stage in ("B", "C") and (not head or events != [f"stage:{stage}:{head[:12]}"]):
            raise ValueError(f"stage {stage} needs an event for the selected head")
        handoff = uuid4().hex if stage != "B" else None
        doc = Path(worktree) / st.LOOP_DOC
        doc_text = doc.read_text(encoding="utf-8") if doc.is_file() else None
        script_doc = (SCRIPT_CHECKOUT / st.LOOP_DOC).as_posix()
        loop_doc = st.loop_doc_for(st.LOOP_DOC, doc_text, script_doc)
        event_text = st.grant_doc_for(event_text, doc_text, script_doc)
        goal = st.goal_text(goals, stage, provider, slug, event_text, head, handoff=handoff, loop_doc=loop_doc)
    except (ValueError, OSError) as err:
        print(f"refused: {err}", file=sys.stderr)
        return 1
    runs_dir = fdir / "runs"
    runs_dir.mkdir(exist_ok=True)
    run_base = str(runs_dir / f"{slug}-{stage}-{st.next_run_index(runs, stage)}")
    uuid = str(uuid4()) if provider == "claude" and stage == "B" else None
    if provider == "claude" and stage == "B":
        try:
            goal = f"{goal}\n\n{claude_review_pack(worktree, head or '', run_base, write=not dry_run)}"
        except (ValueError, OSError) as err:
            print(f"refused: {err}", file=sys.stderr)
            return 1
    cmd = st.launch_command(provider, stage, slug, worktree, model, effort, goal, run_base, exes, uuid)
    shown = [a if a != goal else "'<goal>'" for a in cmd.argv]
    print(f"launch {slug} stage {stage} on {provider}: model {model}, effort {effort or '-'}, cwd {worktree}")
    print("  " + " ".join(shown) + (f" < {cmd.stdin}" if cmd.stdin else "") + (f" > {cmd.stdout}" if cmd.stdout else ""))
    found = head_findings(runs, head) if stage == "C" and not dry_run else None
    if dry_run:
        print("dry run: nothing started. Goal:\n" + goal)
        return 0
    if stage == "C" and not found:
        print(f"refused: no stage B review of {(head or 'none')[:12]} wrote findings for C to fix", file=sys.stderr)
        return 1
    Path(run_base + ".goal.txt").write_text(goal, encoding="utf-8")
    run = {"stage": stage, "provider": provider, "model": model, "effort": effort, "events": events,
           "started": now_iso(), "log": run_base, "meter": st.meter_for(provider, model),
           "usage_before": weekly_snapshot(meters), "state_before": stamp}
    if handoff:
        run["handoff"] = handoff
    if replaced:
        run["review_replaced"] = replaced  # finalize_runs puts it at the top of the findings
    if pinned:
        run["pinned_provider"] = True
    if stage == "B":
        # A detached process can die with a nonempty prefix of the review on stdout.
        if Path(st.run_findings(run_base)).exists():
            print(f"refused: archive orphaned findings at {st.run_findings(run_base)} first", file=sys.stderr)
            return 1
        run["review_ok"] = run_base + "." + uuid4().hex + ".ok"
        cmd.argv = [sys.executable, str(Path(__file__).with_name("fleet_review.py")), run["review_ok"], *cmd.argv]
    if provider == "claude":
        print(ensure_mcp_approval(base, Path(worktree)))
    # dispatch.lock covers both entry points. Leave the marker in place if we lose the
    # launcher between starting a worker and durably recording its identity.
    pending = pending_launch(fdir, slug)
    try:
        save(pending, run)
    except OSError as err:
        print(f"refused: cannot record launch at {pending}: {err}", file=sys.stderr)
        return 1
    # C restores its own B review. Every launch can depend on STATE.md's effort.
    findings = Path(worktree) / st.FINDINGS_FILE
    try:
        with temporary_sibling(findings) if found else nullcontext() as tmp:
            if found:
                shutil.copyfile(found, tmp)
            try:
                unchanged = state_stamp(worktree) == stamp
            except (RuntimeError, OSError):
                unchanged = False
            if not unchanged:
                pending.unlink()
                print(f"deferred: STATE.md changed while preparing stage {stage}", file=sys.stderr)
                return STALE_HANDOFF if expect_stamp is not None else 1
            if found:
                os.replace(tmp, findings)
    except OSError as err:
        pending.unlink(missing_ok=True)
        print(f"refused: cannot publish {findings}: {err}", file=sys.stderr)
        return 1
    if cmd.background:
        code, session_id, uuid, state = start_claude_bg(cmd.argv, worktree, pending, goal=True)
        if code:
            return code
        run.update(background=True, session_id=session_id, session_uuid=uuid)
        launch = {"session_id": session_id, "launched_at": run["started"], "model": model, "effort": effort,
                  "stage": stage}  # status, capacity, resume and pause read the session's model here
        if uuid:
            launch["session_uuid"] = uuid
    else:
        try:
            pid = spawn_detached(cmd, worktree)
        except OSError as err:
            pending.unlink()
            print(f"launch failed: {cmd.argv[0]}: {err}", file=sys.stderr)
            return 1
        run.update(pid=pid, pid_start=process_start(pid), session_uuid=uuid)
        state = "started"
        print(f"pid {pid}; log {run_base}.*")
    with ledger_lock(fdir):
        ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
        ledger.setdefault("stages", {}).setdefault(slug, []).append(run)
        if cmd.background:
            ledger.setdefault("launches", {})[slug] = launch
        save(fdir / "ledger.json", ledger)
    pending.unlink()
    return report_bg_state(run["session_id"], run.get("session_uuid"), state, worktree) if cmd.background else 0


def cmd_launch(args, base: str, repo: str) -> int:
    """Whole-loop and staged launches. Under dispatch.lock unless a dry run: the watcher's pass and a manual
    launch both check for a live run, allocate the run's paths, spawn and record it, so they must
    not interleave."""
    return serialized_command(base, launch_locked, args, base, repo, dry_run=args.dry_run)


IDLE_SESSION_MINUTES = 10  # an idle session nobody typed to for this long, in a worktree that handed over


def finished_idle(session: dict, worktree: str | None) -> bool:
    """An idle session that is not a stage run's, in a worktree whose STATE.md handed over `done` and
    waits for a GPU claim: its work is over by its own account, so it must not keep the grant's round
    from starting (#2158). Its transcript must be untouched for IDLE_SESSION_MINUTES, so a person
    reading its last answer is not cut off; one that cannot be found proves nothing."""
    if not worktree or session_status(session) != "idle":
        return False
    try:
        state = state_snapshot(worktree)[0]
    except (RuntimeError, OSError):
        return False
    if not state or state.get("status") != "done" or not st.holds_gpu_claim(state):
        return False
    path = transcript_path(worktree, session.get("sessionId") or session.get("uuid"))
    try:
        return path is not None and time.time() - path.stat().st_mtime >= IDLE_SESSION_MINUTES * 60
    except OSError:
        return False


def stop_idle_sessions(slug: str, here: list[dict], runs: list[dict], worktree: str) -> list[str]:
    """Before the next stage starts in a worktree that holds for a GPU claim: end its finished idle
    background sessions. An interactive one belongs to whoever opened it: it is left alone, and the
    stage runs beside it."""
    lines = []
    for s in here:
        if not session_owns_tree(s, runs) or not finished_idle(s, worktree):
            continue
        sid = s.get("id") or (s.get("sessionId") or "")[:8]
        if s.get("kind") != "background":
            lines.append(f"left {slug}: idle interactive session {sid}; its worktree handed over, so the next stage runs beside it")
            continue
        try:
            result = claude_command([claude_exe(), "stop", sid], timeout=CLAUDE_COMMAND_SECONDS)
            error = f"exit {result.returncode}: {result.stderr.strip()[:200]}" if result.returncode else None
        except (RuntimeError, OSError, subprocess.TimeoutExpired) as err:
            error = f"{type(err).__name__}: {err}"
        lines.append(f"warning {slug}: idle session {sid} not stopped ({error}); the next stage runs beside it" if error else
                     f"stopped {slug}: idle session {sid}, its worktree handed over and the next stage starts")
    return lines


def session_owns_tree(session: dict, runs: list[dict], worktree: str | None = None) -> bool:
    # An idle whole-loop worker may be waiting for a background job. Only staged workers
    # have a separate liveness check (run_status) that can prove an idle handoff. `worktree`:
    # ask STATE.md too (finished_idle).
    status = session_status(session)
    if status in TERMINAL_SESSIONS:
        return False
    if status != "idle":
        return True
    identity = session.get("sessionId") or session.get("uuid") or session.get("id") or ""
    if any(r.get("background") and r.get("session_id") and identity.startswith(r["session_id"]) for r in runs):
        return False
    return not finished_idle(session, worktree)


def launch_locked(args, base: str, repo: str) -> int:
    trees = [t for t in ws.list_worktrees(base) if t.branch == f"feature/{args.slug}"]
    if not trees:
        print(f"refused: no worktree on feature/{args.slug}", file=sys.stderr)
        return 1
    tree = trees[0]
    fdir = fleet_dir(base)
    if problem := launch_problem(fdir, args.slug):
        print(f"refused: {problem}", file=sys.stderr)
        return 1
    ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
    live = sessions()
    runs = ledger.get("stages", {}).get(args.slug, [])
    busy = [s.get("name") for s in live if norm(s.get("cwd", "")) == norm(tree.path) and session_owns_tree(s, runs, tree.path)]
    running = [r for r in runs if not r.get("ended") and run_alive(r, live, tree.path)]
    if busy or running:
        print(f"refused: a session already runs there: {busy or [r['stage'] + ' ' + r['provider'] for r in running]}", file=sys.stderr)
        return 1
    if not args.ignore_hold and on_hold(ledger, args.slug, repo):
        print(f"refused: {args.slug} is held ({ledger['holds'][args.slug]}). Pass --ignore-hold only on the user's word.",
              file=sys.stderr)
        return 1
    if not args.stage:
        return launch_whole_locked(args, base, repo, tree, fdir)
    if args.stage == "A":
        ws.classify(tree, base, repo)
        # A relaunch of an interrupted A finds its own uncommitted edits: the new session keeps
        # them (its goal reads STATE.md and `git status` first), so a dirty tree is no refusal then.
        relaunch = tree.status == "incomplete-dirty" and any(r.get("stage") == "A" for r in runs)
        if tree.status != "incomplete-standby" and not relaunch:
            print(f"refused: stage A starts a standby worktree, or relaunches an interrupted A; {args.slug} is "
                  f"{tree.status}", file=sys.stderr)
            return 1
    if args.stage == "D" and not args.event:
        print("refused: a stage D launch needs --event TEXT (dispatch passes the one it saw)", file=sys.stderr)
        return 1
    if args.stage != "D" and args.event is not None and not args.event.strip():
        print("refused: --event cannot be empty", file=sys.stderr)
        return 1
    if args.stage == "B" and args.provider and args.provider == a_stage_provider(runs, tree.path):
        print(f"refused: stage B runs on another provider than stage A's ({args.provider}): task-loop, the stages",
              file=sys.stderr)
        return 1
    meters = gather_usage(fdir)
    if any(not r.get("ended") for r in runs):
        # A new handoff would make an idle predecessor look live again. Close only this
        # worktree's rows, reloading under ledger.lock to preserve concurrent ledger edits.
        # A preview uses the private snapshot already loaded above and publishes nothing.
        with nullcontext() if args.dry_run else ledger_lock(fdir):
            if not args.dry_run:
                ledger = load(fdir / "ledger.json", {})
                runs = ledger.get("stages", {}).get(args.slug, [])
            lines, cleanup = finalize_runs({"stages": {args.slug: runs}}, live, meters, {args.slug: tree.path},
                                           publish=not args.dry_run)
            if lines and not args.dry_run:
                save(fdir / "ledger.json", ledger)
        for slug, run, status in cleanup:
            lines.extend(stop_finished_session(slug, run, status, tree.path))
        if not args.dry_run:
            for line in lines:
                print(line)
        if any(not r.get("ended") for r in runs):
            print("refused: a predecessor is still running", file=sys.stderr)
            return 1
    notes: list[str] = []
    state_now = state_snapshot(tree.path)[0] or {}
    provider, chosen_model = stage_choice(args.stage, runs, meters, stage_exes(), args.provider, tree.path,
                                          state_provider=state_now.get("provider"), notes=notes)
    for note in notes:
        print(note)
    if not provider:
        print("refused: no provider other than stage A's is installed and under its quota line (the skips are "
              "named above)", file=sys.stderr)
        return 1
    state_head = state_now.get("head")
    if args.stage == "C" and not (state_head and findings_ready(runs, state_head)):
        # C fixes the findings of STATE.md's head: dispatch starts it only once that head's B run wrote
        # them, and a hand launch is held to the same.
        print(f"refused: no closed stage B review of STATE.md's head ({(state_head or 'none')[:12]}) wrote "
              f"findings. If a B run for it has finished, `fleet.py dispatch --apply` closes it in the ledger; "
              f"otherwise `fleet.py launch {args.slug} --stage B` first", file=sys.stderr)
        return 1
    head = state_head if args.stage == "C" else tree.head  # C is keyed on the head its findings reviewed
    key = {"A": ["stage:A"], "D": [f"manual:{now_iso()}"]}.get(args.stage, [f"stage:{args.stage}:{head[:12]}"])
    code = launch_stage(base, fdir, args.slug, tree.path, args.stage, provider, args.model or chosen_model, args.effort,
                        key, args.event, meters, args.dry_run, head, pinned=bool(args.provider))
    if code == 0 and args.stage == "A" and not args.dry_run:
        with ledger_lock(fdir):
            ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
            ledger.get("holds", {}).pop(args.slug, None)
            save(fdir / "ledger.json", ledger)
    return code


def newest_coderabbit_review(repo: str, number: int) -> str | None:
    times = coderabbit_reviews(repo, number)
    return times[-1] if times else None


REPLIES_QUERY = (
    "query($o:String!,$r:String!,$n:Int!,$after:String){repository(owner:$o,name:$r){pullRequest(number:$n)"
    "{reviewThreads(first:100,after:$after){pageInfo{hasNextPage endCursor}"
    "nodes{isResolved comments(last:30){nodes{author{login} createdAt}}}}}}}"
)


def newest_open_reply(repo: str, number: int, since: str | None) -> str | None:
    """When CodeRabbit last answered on a thread it left open, at or after `since` (st.newest_open_reply)."""
    owner, name = repo.split("/", 1)
    threads, after = [], None
    while True:
        args = ["api", "graphql", "-f", f"query={REPLIES_QUERY}", "-F", f"o={owner}", "-F", f"r={name}", "-F", f"n={number}"]
        if after:
            args += ["-f", f"after={after}"]
        data = gh_call(args)
        page = (((data.get("data") or {}).get("repository") or {}).get("pullRequest") or {}).get("reviewThreads") \
            if isinstance(data, dict) and not data.get("errors") else None
        if not isinstance(page, dict):
            raise RuntimeError(f"review threads of #{number}: no pullRequest.reviewThreads in the reply")
        threads += page.get("nodes") or []
        info = page.get("pageInfo") or {}
        if not info.get("hasNextPage"):
            return st.newest_open_reply(threads, set(ci.CODERABBIT_LOGINS), since)
        if not info.get("endCursor") or info["endCursor"] == after:
            raise RuntimeError(f"review threads of #{number}: hasNextPage without a new cursor")
        after = info["endCursor"]


def worktree_head(worktree: str) -> str:
    """The worktree's checked-out commit, read now; "" when git cannot tell."""
    return ws.run(["git", "-C", worktree, "rev-parse", "HEAD"], check=False).stdout.strip()


def completed_review(run: dict) -> Path | None:
    # A legacy transcript can be a prefix from a stopped review. Only the wrapper proves exit zero.
    if not run.get("log") or not run.get("review_ok") or not Path(run["review_ok"]).is_file():
        return None
    path = Path(st.run_findings(run["log"]))
    return path if path.is_file() and path.stat().st_size > 0 else None


def latest_review(runs: list[dict], key: str) -> dict | None:
    return next((r for r in reversed(runs) if r.get("stage") == "B" and key in (r.get("events") or [])), None)


def head_findings(runs: list[dict], head: str | None) -> Path | None:
    """The findings file of the newest ended stage B run launched for this head
    (`stage:B:<head>`), if it wrote one."""
    if not head:
        return None
    key = f"stage:B:{head[:12]}"
    run = latest_review(runs, key)
    return completed_review(run) if run and run.get("ended") else None


def findings_ready(runs: list[dict], head: str | None) -> bool:
    """The newest stage B run launched for this head (`stage:B:<head>`) has ended and wrote a
    findings file of its own, which finalize_runs copied to FINDINGS.md. Reading the run's own file
    ties the findings to the head C will fix: a FINDINGS.md that an older head's review left, or
    that its late finalisation overwrote, does not count, and a dispatch preview (which copies
    nothing) sees what an applied pass would."""
    return head_findings(runs, head) is not None


@contextmanager
def dispatch_lock(fdir: Path, wait: float = 120.0):
    """One dispatch pass at a time across the machine: the watcher and a hand-run `dispatch --apply`
    each read the ledger's handled events at their start, and a Claude launch takes up to a minute
    to be recorded, so two overlapping passes could start the same stage twice."""
    deadline = time.monotonic() + wait
    with open(fdir / "dispatch.lock", "a+b") as handle:
        while not _try_lock(handle):
            if time.monotonic() > deadline:
                raise RuntimeError("another dispatch pass has held dispatch.lock for over "
                                   f"{wait:.0f} s; not dispatching beside it")
            time.sleep(1.0)
        try:
            yield
        finally:
            _unlock(handle)


def dispatch(base: str, repo: str, apply: bool, max_age: int | None,
             b_provider: str | None = None) -> tuple[list[st.Decision], list[str]]:
    """One pass of the event dispatcher over every worktree on the staged loop (under dispatch.lock
    when it may launch)."""
    if not apply:
        return dispatch_pass(base, repo, False, max_age, b_provider)
    with dispatch_lock(fleet_dir(base)):
        return dispatch_pass(base, repo, True, max_age, b_provider)


def planned_model(stage: str, provider: str, runs: list[dict], worktree: str) -> str | None:
    """The model a dispatched launch of `stage` on `provider` would run: launch_stage's own choice
    (st.launch_model, with the roster's fallback for a stopped, trial or other-stage model of A),
    so the quota pool and the capacity weight checked are the launch's. None: the launch is refused."""
    a_run = next((r for r in reversed(runs) if r.get("stage") == "A"), None)
    try:
        changed = ws.run(["git", "-C", worktree, "diff", "--name-only", "origin/master...HEAD"],
                         check=False).stdout.split() if provider == "agy" else []
        return st.launch_model(stage, provider, handover_worker(worktree), None, None, a_run,
                               engine=st.engine_work(changed))[0]
    except ValueError:
        return None


def stage_meter(stage: str, provider: str, runs: list[dict], worktree: str) -> str:
    """The meter a stage draws on: agy's pool follows the model the stage would run."""
    if provider != "agy":
        return provider
    return st.meter_for(provider, planned_model(stage, provider, runs, worktree))


def dispatch_pass(base: str, repo: str, apply: bool, max_age: int | None,
                  b_provider: str | None) -> tuple[list[st.Decision], list[str]]:
    fdir = fleet_dir(base)
    ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
    remote = gather_view(fdir, base, repo, ledger, None, max_age, deep=False)
    live = sessions()
    cur = attach_local(remote, base, ledger, None, live)
    meters = gather_usage(fdir)
    paths = {slug: rec["path"] for slug, rec in cur["worktrees"].items()}
    by_name = {m.name: m for m in meters}
    exes = stage_exes()
    promoted_now: set[str] = set()
    with ledger_lock(fdir):
        ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
        before = json.dumps(ledger, sort_keys=True)
        # A preview decides on what an applied pass would see, but in memory: no run is closed in
        # the ledger and no FINDINGS.md is written.
        log, cleanup = finalize_runs(ledger, live, meters, paths, publish=apply)
        # After finalize_runs: a foreground review that ended is no longer counted for capacity.
        load_now = capacity(cur)["load"] + foreground_claude_load(ledger)
        if apply:  # a claim queued with --not-before is promoted here too, not only by a saving `status`
            now = local_now()
            gpu = ledger.setdefault("gpu", empty_gpu())
            log += expire(gpu, now, process_alive)
            liveness = GpuLiveness(base, ledger, live=live)
            log += reclaim(gpu, now, liveness.live_owner, liveness.gpu_process,
                           lambda claim: gpu_run_waits(base, gpu, claim), liveness.gone)
            # After the reclaim: the places it freed are the ones a launchable claim can take.
            launchable, blocked = gpu_round_starts(fdir, cur, ledger, gpu, meters, by_name, exes, b_provider,
                                                   load_now, repo, now, in_use=liveness.usable,
                                                   startable=liveness.startable)
            liveness.launchable = launchable  # the claims whose round starts in this pass
            held_before = set(holder_slugs(gpu))
            skipped: list[str] = []
            promote(gpu, now, liveness.usable, skipped, liveness.clear)
            promoted_now = {owner(h) for h in holders(gpu) if (h["slug"], grant_of(h)) not in held_before}
            # Only promoted here: dispatch_one reports the launch, and gives the grant back when the
            # launch is refused before any worker starts.
            log += [f"gpu-promoted {owner(h)}: " + ("for its GPU round, which this pass launches when due"
                                                     if h["slug"] in launchable else "its live session holds it")
                    for h in holders(gpu) if (h["slug"], grant_of(h)) not in held_before]
            for h in holders(gpu):  # an older fleet.py's claim waits for builds on its own time: give it back
                if h["kind"] == "timing" and not is_clocked(h) and not h.get("acked_at") and not is_reserved(h) \
                        and gpu_run_waits(base, gpu, h):
                    log += restart_wait(gpu, h, now)
            for slug in skipped:
                if next((e for e in gpu["queue"] if e["slug"] == slug), {}).get("blocked_since"):
                    log.append(f"gpu-waits {slug}: a build that cannot be frozen runs; the box stays usable, and the "
                               f"claim takes it after {DRAIN_AFTER_MINUTES} min")
                    continue
                why = blocked.get(gpu_owner_of(gpu, slug))
                for e in gpu["queue"]:
                    if e["slug"] == slug and e.get("passed_over"):  # for `gpu status`, which cannot ask this pass
                        e["passed_over"].pop("why", None)
                        e["passed_over"].update({"why": why} if why else {})
                log.append(f"gpu-not-promoted {slug}: no live session in its worktree"
                           + (f", and its GPU round cannot start now: {why}" if why else ""))
            log += liveness.notes()
            if log or json.dumps(ledger, sort_keys=True) != before:
                save(fdir / "ledger.json", ledger)
    for slug, run, status in cleanup:
        log.extend(stop_finished_session(slug, run, status, paths[slug]))
    decisions = []
    # A worktree promoted in this pass goes first: the capacity it was promoted on is still free.
    for slug, rec in sorted(cur["worktrees"].items(), key=lambda item: (item[0] not in promoted_now, item[0])):
        try:
            decision, launched_weight = dispatch_one(base, repo, fdir, slug, rec, ledger, meters, by_name, exes,
                                                     apply, b_provider, load_now, log, cur, live_sessions=live)
        except Exception as err:  # noqa: BLE001  (one worktree's failure must not starve the rest)
            decision, launched_weight = st.Decision(slug, "report", text=f"dispatch failed: {type(err).__name__}: {err}"), 0.0
        if decision is not None:
            decisions.append(decision)
        load_now += launched_weight
    return decisions, log


def foreground_claude_load(ledger: dict) -> float:
    """The Claude capacity the ledger's running foreground stage runs take: a stage-B `claude -p`
    is no listed session, so `capacity` does not count it. A review held open only for its
    disclosure line (`exited_at`) has no process left and takes none."""
    return sum(MODEL_WEIGHTS.get(model_family(r.get("model")) or "", 1.0)
               for runs in ledger.get("stages", {}).values() for r in runs
               if not r.get("ended") and not r.get("exited_at") and r.get("provider") == "claude"
               and not r.get("background"))


def gpu_owner_of(gpu: dict, slug: str) -> str:
    entry = next((e for e in gpu.get("queue", []) if e["slug"] == slug), None)
    return owner(entry) if entry else slug


def gpu_run_waits(base: str, gpu: dict, claim: dict) -> bool | None:
    """A timing holder's run still waits for builds that started before it (so it cannot have
    acknowledged yet); None when the build lock cannot be read."""
    if claim.get("kind") != "timing":
        return False
    waits, error = live_holder_waits(base, gpu)
    return None if error else bool((waits or {}).get(claim["slug"]))


GRANT_PROBE = "<a grant this pass would give>"  # gpu_round_starts asks decide() about a grant not yet given


def gpu_round_starts(fdir: Path, cur: dict, ledger: dict, gpu: dict, meters: list[st.Meter], by_name: dict, exes: dict,
                     b_provider: str | None, load_now: float, repo: str, now: datetime,
                     in_use=None, startable=None) -> tuple[set[str], dict[str, str]]:
    """The queued GPU claims of worktrees with no session that this pass may promote, because the
    grant's stage D round starts at once (#2100), and for every other such worktree why not. A
    worktree's round can start when it is on the staged loop, `holds:` a GPU claim, is not held and
    has no interrupted launch, `decide()` would launch the grant's D round (not for a blocked,
    working or interrupted stage, nor for a PR the fleet view and STATE.md disagree on), and D's
    provider is installed, under its quota line, with a model the roster allows. The promotion goes
    only to these claims or to a live session: #1759's 180-min grant went to a worktree whose D was
    deferred for Claude capacity.

    The places promote() fills at `now` are simulated, claim by claim in the order it picks them (a
    claim requeued for an unacknowledged grant after the others, at night timing claims first, else
    queue order). A claim `in_use(claim)` already counts as usable (a live session, a hand claim
    with a running --pid) fills its place with no Claude weight. A sessionless worktree's claim takes
    a place only when it is of the kind `holds:` names, its worktree holds no other place (a D round
    answers one grant), and its D round's Claude weight still fits under CAPACITY_CAP. Only the
    claims that took a place are returned, so promote(), which gives places only to them or to live
    sessions, never grants a round that does not start (two shareable claims both granted for the
    last free slot left one grant idle)."""
    window = active_window(gpu, now)
    night = timing_window_end(now, window) is not None
    first, second = gpu.get("holder"), gpu.get("co_holder")
    if not first:
        first, second = second, None
    placed, blocked = set(), {}
    rounds: dict[str, tuple[float, str | None]] = {}  # worktree -> (its D round's Claude weight, the kind `holds:` names)
    holding = {owner(h) for h in (first, second) if h}  # a worktree holding a place gets no second one
    load = load_now

    def free_place(entry: dict) -> str | None:
        if not claim_allowed(entry, now, window):
            return None
        if not first:
            return "first"
        return "second" if not second and not is_reserved(first) and can_share(first, entry) else None

    def take(entry: dict, where: str) -> None:
        nonlocal first, second
        if where == "first":
            first = entry
        else:
            second = entry
        holding.add(owner(entry))

    for entry in sorted(gpu.get("queue", []), key=lambda e: (bool(e.get("requeued_at")),
                                                             not (night and e["kind"] == "timing"))):
        slug = owner(entry)
        if startable is not None and not startable(entry):
            continue  # it stays queued for now (may_start), so the place goes to the next claim
        if in_use is not None and in_use(entry):
            if where := free_place(entry):
                take(entry, where)  # its own session uses the grant: no round to launch, but the place is taken
            continue
        if slug not in rounds and slug not in blocked:
            why, weight, kind = gpu_round_problem(fdir, cur, ledger, slug, entry, meters, by_name, exes, b_provider, repo)
            if why:
                blocked[slug] = why
            else:
                rounds[slug] = (weight, kind)
        if slug in blocked or slug in holding:
            continue
        weight, kind = rounds[slug]
        if kind and entry["kind"] != kind:
            continue  # the round dispatch_one starts is for the kind `holds:` names: this grant would sit idle
        where = free_place(entry)
        if not where:
            continue
        if weight and load + weight > CAPACITY_CAP:  # a Codex or agy round takes no Claude slot
            blocked[slug] = capacity_full(load, weight)
            continue
        take(entry, where)
        load += weight
        placed.add(entry["slug"])
    for slug in rounds.keys() - {owner(e) for e in gpu.get("queue", []) if e["slug"] in placed} - blocked.keys():
        blocked[slug] = ("no claim of it of the kind STATE.md holds for, allowed now, reaches a free GPU place in "
                         "this pass")
    return placed, blocked


def capacity_full(load: float, weight: float) -> str:
    return f"Claude capacity is full (load {load:g} + {weight:g} > {CAPACITY_CAP:g})"


def gpu_round_problem(fdir: Path, cur: dict, ledger: dict, slug: str, entry: dict, meters: list[st.Meter], by_name: dict,
                      exes: dict, b_provider: str | None, repo: str) -> tuple[str | None, float, str | None]:
    """(why the grant of `entry` would start no stage D round for the worktree `slug`, or None; that
    round's Claude weight; the claim kind `holds:` names). Everything but Claude capacity, which
    gpu_round_starts counts."""
    rec = cur["worktrees"].get(slug)
    if not rec or rec.get("kind") != "feature":
        return "it is no feature worktree of the fleet", 0.0, None
    try:
        state, state_mtime, stamp = state_snapshot(rec["path"])
    except (RuntimeError, OSError) as err:
        return f"STATE.md unreadable: {err}", 0.0, None
    if not state or not st.holds_gpu_claim(state):
        return "it is not on the staged loop holding for a GPU claim, so no round starts by itself", 0.0, None
    if problem := launch_problem(fdir, slug):
        return problem, 0.0, None
    if on_hold(ledger, slug, repo):
        return "it is held", 0.0, None
    runs = ledger.get("stages", {}).get(slug, [])
    pr = cur["prs"].get(str(rec.get("open_pr"))) if rec.get("open_pr") else None
    if (rec.get("open_pr") and pr is None) or (state.get("pr") and str(state["pr"]) != str(rec.get("open_pr") or "")):
        # dispatch_one reports such a worktree instead of deciding it: a grant would start nothing.
        return "the fleet view and STATE.md disagree about its PR, so no round starts until a person checks", 0.0, None
    probe = st.decide(slug, state, held=False, live=any(not r.get("ended") for r in runs), pr=pr,
                      newest_review=None, gpu_grant=GRANT_PROBE, handled={k for r in runs for k in r.get("events", [])},
                      interrupted=st.interrupted_run(runs, state, state_mtime, stamp), gpu_claim=entry["slug"],
                      gpu_kind=entry.get("kind"))
    if probe.action != "launch" or probe.stage != "D":
        return f"a grant would start no round: {probe.text or probe.action}", 0.0, None
    # Capacity at load 0: only the quota line can refuse here; gpu_round_starts counts the Claude slots.
    provider, chosen, weight, why = stage_capacity("D", runs, rec["path"], state, meters, by_name, exes, b_provider, 0.0)
    if not why and provider not in exes:
        why = f"stage D's provider {provider} is not installed"
    if not why and not (chosen or planned_model("D", provider, runs, rec["path"])):
        why = f"no model the roster allows for stage D on {provider} (launch_model refuses it)"
    return why, weight, st.held_gpu_kind(state)


def stage_capacity(stage: str, runs: list[dict], path: str, state: dict, meters: list[st.Meter], by_name: dict,
                   exes: dict, b_provider: str | None, load_now: float,
                   notes: list[str] | None = None) -> tuple[str | None, str | None, float, str | None]:
    """(provider, chosen model, Claude capacity weight, why it cannot launch now) for a stage
    launch: the provider stage_choice picks, its meter under the quota line, and for Claude the
    capacity cap. `why` None: it can launch now."""
    provider, chosen_model = stage_choice(stage, runs, meters, exes, None, path, b_provider,
                                          state_provider=state.get("provider"), notes=notes)
    if not provider:  # only B has no provider: the note names each one skipped and why
        return None, None, 0.0, "; ".join(notes or []) or "no provider may review, stage A's own included"
    meter = by_name.get(st.meter_for(provider, chosen_model) if chosen_model else stage_meter(stage, provider, runs, path))
    if meter and meter.over():
        return provider, chosen_model, 0.0, f"{provider} ({meter.name}) is over its quota line"
    weight = 0.0
    if provider == "claude":
        weight = MODEL_WEIGHTS.get(model_family(planned_model(stage, provider, runs, path)) or "", 1.0)
        if load_now + weight > CAPACITY_CAP:
            return provider, chosen_model, weight, capacity_full(load_now, weight)
    return provider, chosen_model, weight, None


def closing_gate_problem(repo: str, number: int, head: str) -> str | None:
    """A cached green view nominates a candidate. Confirm it on GitHub before routing the closing D."""
    fresh = run_json(["gh", "pr", "view", str(number), "--repo", repo, "--json",
                      "state,headRefOid,mergeable,statusCheckRollup"])
    if not fresh or fresh.get("state") != "OPEN" or not (fresh.get("headRefOid") or "").startswith(head):
        return "PR closed, unreadable or at another head"
    if not fresh.get("statusCheckRollup"):
        return "no checks reported"
    _, missing = gate_status({"mergeable": fresh.get("mergeable"),
                              "checks": summarize_checks(fresh["statusCheckRollup"]),
                              "threads": unresolved_threads(repo, number)})
    return ", ".join(missing) or None


def dispatch_one(base: str, repo: str, fdir: Path, slug: str, rec: dict, ledger: dict, meters: list[st.Meter],
                 by_name: dict, exes: dict, apply: bool, b_provider: str | None, load_now: float, log: list[str],
                 cur: dict, *, live_sessions: list[dict] | None = None) -> tuple[st.Decision | None, float]:
    """One worktree's decision, and the capacity weight it added by launching a Claude stage."""
    if rec.get("kind") != "feature":
        return None, 0.0
    if problem := launch_problem(fdir, slug):
        return st.Decision(slug, "report", text=problem), 0.0
    try:
        state, state_mtime, stamp = state_snapshot(rec["path"])  # one read: header, mtime and stamp agree
    except RuntimeError as err:
        return st.Decision(slug, "wait", text=f"deferred: {err}"), 0.0
    runs = ledger.get("stages", {}).get(slug, [])
    # The summary keeps only one session. An idle staged predecessor can hide another owner.
    here = ([rec["session"]] if rec.get("session") else []) if live_sessions is None else [
        s for s in live_sessions if norm(s.get("cwd", "")) == norm(rec["path"])]
    if refused := refused_whole_goal(ledger.get("launches", {}).get(slug), here, rec["path"]):
        return st.Decision(slug, "report", text=refused), 0.0
    if not state and not runs:
        return None, 0.0  # not on the staged loop (no STATE.md, or a free-form one with no header)
    pr = cur["prs"].get(str(rec.get("open_pr"))) if rec.get("open_pr") else None
    newest = reply = None
    if pr and state and state.get("next") in ("D", "done"):
        try:
            newest = newest_coderabbit_review(repo, rec["open_pr"])
        except RuntimeError as err:
            log.append(f"warning: CodeRabbit reviews of #{rec['open_pr']} unknown: {err}")
        if pr.get("threads"):
            try:
                reply = newest_open_reply(repo, rec["open_pr"], st.thread_round_start(runs))
            except RuntimeError as err:
                log.append(f"warning: CodeRabbit replies on #{rec['open_pr']} unknown: {err}")
    busy = any(session_owns_tree(s, runs, rec["path"]) for s in here)
    held = on_hold(ledger, slug, repo)
    live = busy or any(not r.get("ended") for r in runs)
    if live and (refused := refused_goal(runs, rec["path"], here)):
        return st.Decision(slug, "report", text=refused), 0.0
    if not (live or held):  # decide() waits on a live session or a hold before anything it would report
        if rec.get("open_pr") and pr is None and (state or {}).get("next") != "done":
            # Without the PR's snapshot decide() would take the branch for one with no PR (a GPU round
            # told not to push, a D told there is no PR): say so instead.
            return st.Decision(slug, "report", text=f"PR #{rec['open_pr']} is open but not in the fleet view (it "
                                                    f"reads the newest {OPEN_PR_LIMIT} open PRs): decide this "
                                                    "worktree by hand"), 0.0
        if (state or {}).get("pr") and not rec.get("open_pr") and state.get("next") != "done":
            # The view may predate the PR (an applied pass reuses one for --max-age): a GPU round would
            # be told not to push, a D that there is no PR. Not decided on a view that contradicts STATE.md.
            return st.Decision(slug, "report", text=f"STATE.md names PR #{state['pr']}, but the fleet view has no "
                                                    "open PR for the branch (a view read before the PR opened, or "
                                                    "the PR is closed): not decided; a fresh view decides it, or "
                                                    f"check `gh pr view {state['pr']}`"), 0.0
        if (state or {}).get("pr") and rec.get("open_pr") and str(state["pr"]) != str(rec["open_pr"]) \
                and state.get("next") != "done":
            # A replacement PR opened inside the view's --max-age: deciding on the old PR's checks,
            # reviews and threads could emit its gate for the branch while the new PR's still run.
            return st.Decision(slug, "report", text=f"STATE.md names PR #{state['pr']}, but the fleet view shows PR "
                                                    f"#{rec['open_pr']} for the branch (a view read before a "
                                                    "replacement PR opened, or a STATE.md not updated for it): not "
                                                    "decided; a fresh view decides it, or fix STATE.md's `pr:`"), 0.0
    handled = {k for r in runs for k in r.get("events", [])}
    gpu = gpu_claim_view(base, ledger.get("gpu") or empty_gpu(), slug, handled, local_now(), st.held_gpu_kind(state)) \
        if state and st.holds_gpu_claim(state) else {"gpu_grant": None}
    interrupted = st.interrupted_run(runs, state, state_mtime, stamp)
    head = (state or {}).get("head") or ""
    ready = findings_ready(runs, head)
    if not ready and (state or {}).get("next") in ("B", "C"):
        # Retire an unproven legacy review once. A failed wrapped retry still needs intervention.
        key = f"stage:B:{head[:12]}"
        last = latest_review(runs, key)
        if last and last.get("ended") and "review_ok" not in last:
            handled.discard(key)
    gate_key = f"gate:{head[:12]}"
    if state and state.get("next") == "D" and state.get("stage") == "D":
        # A closing worker can discover a rerun or thread and return to D at the same head.
        handled.discard(gate_key)
    decision = st.decide(slug, state, held=held, live=live,
                         findings_ready=ready, pr=pr, newest_review=newest,
                         handled=handled, interrupted=interrupted, newest_reply=reply, **gpu)
    if decision.action == "advance" or (decision.action == "launch" and decision.stage in ("B", "C")):
        # B reviews, and C fixes the findings of, the head STATE.md names: a commit made after it
        # (by hand, or a round that did not update STATE.md) would be reviewed under the wrong key,
        # or fixed from findings about another commit.
        actual = worktree_head(rec["path"])
        if len(state["head"]) < 12 or not actual.startswith(state["head"]):  # the event key's 12 characters at least
            return st.Decision(slug, "report", decision.stage, decision.events,
                               f"STATE.md names head {state['head'][:12]}, but the worktree is at "
                               f"{actual[:12] or 'an unreadable HEAD'}: not routed to stage {decision.stage}. Write "
                               f"STATE.md's `head:` for the commit to review (`fleet.py state {slug} --set head=HEAD`), "
                               "or check it out"), 0.0
    if decision.action == "advance":
        # Only `next:` moves: the stage that wrote STATE.md stays named, so its run still reads as
        # handed over if C is then deferred (a pre-PR GPU round D that returned to B with this head's
        # findings already written would otherwise read as a D that never wrote STATE.md).
        values = {"status": "done", "next": "C"} if runs and runs[-1].get("stage") != "B" \
            else {"stage": "B", "status": "done", "next": "C"}
        if apply:
            path = Path(rec["path"]) / st.STATE_FILE
            try:
                # Operator edits use state --set under this same dispatch.lock. Direct edits can
                # still race the write, so finish preparing the text before the last check.
                text = st.set_state(path.read_text(encoding="utf-8"), values)
                with temporary_sibling(path) as tmp:
                    tmp.write_text(text, encoding="utf-8", newline="\n")
                    if state_stamp(rec["path"]) != stamp:
                        return st.Decision(slug, "wait", "C", text="deferred: STATE.md changed before the advance"), 0.0
                    os.replace(tmp, path)
                written, _, stamp = state_snapshot(rec["path"])  # the launch below checks against this write
            except (RuntimeError, FileNotFoundError, ValueError):  # mid-write, replaced, or cut inside a UTF-8 character
                written = None
            except OSError as err:
                return st.Decision(slug, "wait", "C", text=f"deferred: cannot advance {path}: {err}"), 0.0
            if written != {**state, **values}:
                return st.Decision(slug, "wait", "C", text="deferred: STATE.md changed during the advance"), 0.0
        state = {**state, **values}
        decision = st.decide(slug, state, held=False, live=False, findings_ready=ready, pr=pr, newest_review=newest,
                             handled=handled, newest_reply=reply, **gpu)
    if decision.action != "launch":
        return decision, 0.0
    notes: list[str] = []
    provider, chosen_model, weight, why = stage_capacity(decision.stage, runs, rec["path"], state, meters, by_name,
                                                         exes, b_provider, load_now, notes)
    log.extend(f"{slug}: {note}" for note in notes)
    if why:
        return st.Decision(slug, "wait", decision.stage, decision.events, f"deferred: {why}"), 0.0
    if gate_key in decision.events:
        if problem := closing_gate_problem(repo, rec["open_pr"], pr["head"]):
            return st.Decision(slug, "wait", "D", text=f"closing gate deferred: {problem}"), 0.0
        if len(runs) >= 2 and all(gate_key in r.get("events", []) for r in runs[-2:]):
            return st.Decision(slug, "report", "D", text="closing D deferred twice at this head. Inspect STATE.md "
                                                       "and the last two runs before another manual D"), 0.0
    if not apply:
        return decision, 0.0
    grant = gpu.get("gpu_grant")
    # The kind the round's goal was written for: `holds:`'s, else the held claim's (a bare `holds: gpu pc`).
    if grant and f"gpu:{grant}" in decision.events and not gpu_grant_current(
            base, fdir, slug, gpu.get("gpu_claim"), grant, st.held_gpu_kind(state) or gpu.get("gpu_kind")):
        # Not launched, so the event stays unhandled: the next pass decides on the ledger as it is then.
        return st.Decision(slug, "wait", decision.stage, decision.events,
                           "deferred: the GPU claim changed after this pass read the ledger (a release or promotion)"), 0.0
    log.extend(stop_idle_sessions(slug, here, runs, rec["path"]))
    code = launch_stage(base, fdir, slug, rec["path"], decision.stage, provider, chosen_model, None, decision.events,
                        decision.text if decision.stage == "D" else None, meters, dry_run=False, head=state["head"],
                        expect_stamp=stamp)
    if code == STALE_HANDOFF:  # not launched, so the event stays unhandled: the next pass decides afresh
        text = "deferred: STATE.md changed after this pass read it"
        if grant and f"gpu:{grant}" in decision.events:
            # No worker started (launch_stage defers before its marker, or removes it): the grant goes
            # back to the head of the queue, and is promoted again only if the round can still start.
            text += "; " + requeue_unstarted_grant(fdir, slug, gpu.get("gpu_claim"), grant, len(runs), code, log)
        return st.Decision(slug, "wait", decision.stage, decision.events, text), 0.0
    if code == GOAL_REFUSED:
        return st.Decision(slug, "report", decision.stage, decision.events,
                           "the launched session refused its /goal and runs idle (see the launch output): stop it "
                           "with `claude stop <id>` from the ledger's launch, then hand the event over again"
                           + ("; it holds this round's GPU grant: release it" if grant and f"gpu:{grant}" in decision.events
                              else "")), 0.0
    if code not in (0, 2):
        text = f"launch failed (exit {code})"
        if grant and f"gpu:{grant}" in decision.events:
            text += "; " + requeue_unstarted_grant(fdir, slug, gpu.get("gpu_claim"), grant, len(runs), code, log)
        return st.Decision(slug, "report", decision.stage, decision.events, text), 0.0
    return decision, weight


def requeue_unstarted_grant(fdir: Path, slug: str, claim: str | None, grant: str, runs_before: int, code: int,
                            log: list[str]) -> str:
    """A GPU round's launch failed or was deferred: give its grant back to the queue when no worker can have
    started (launch_stage removed its launch marker and recorded no run), so the box does not sit
    idle under it until the ack timeout. A marker left in place means a worker may run: the grant
    stays, as for any launch the launcher cannot account for. Returns what was done."""
    if pending_launch(fdir, slug).exists():
        return "a worker may have started (its launch marker is still there), so the grant stays"
    with ledger_lock(fdir):
        ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
        if len(ledger.get("stages", {}).get(slug, [])) != runs_before:
            return "a run was recorded for it, so the grant stays"
        gpu = ledger.get("gpu") or empty_gpu()
        lines = requeue_grant(gpu, claim or "", grant, local_now(),
                              "its round's launch was deferred (STATE.md changed) before any worker started"
                              if code == STALE_HANDOFF else
                              f"its round's launch was refused (exit {code}) before any worker started",
                              keep_place=code == STALE_HANDOFF)
        if lines:
            ledger["gpu"] = gpu
            save(fdir / "ledger.json", ledger)
    log.extend(lines)
    return "grant requeued" if lines else "the grant no longer holds"


def gpu_grant_current(base: str, fdir: Path, slug: str, claim: str | None, grant: str, kind: str | None = None) -> bool:
    """The grant a dispatch pass decided on still holds in the ledger as it is now: the same claim
    (two shareable claims of one worktree promoted together share their grant time) at the same
    grant. The pass reads the ledger once, and a `gpu release` (which promotes the next claim) may
    have run since. A holder whose process ended counts as gone, as `expire` would make it. The
    window between this check and the launch is closed by the session itself: its goal runs
    `gpu ack` before any cell."""
    with ledger_lock(fdir):
        gpu = load(fdir / "ledger.json", {}).get("gpu") or empty_gpu()
    now = local_now()
    expire(gpu, now, process_alive)  # in memory only: this check saves nothing
    view = gpu_claim_view(base, gpu, slug, set(), now, kind)  # a renewal as another kind keeps the grant
    current = (view.get("gpu_claim"), view.get("gpu_grant")) == (claim, grant)
    if current:
        with ledger_lock(fdir):  # an older fleet.py's timing claim: its round starts now, with all its minutes
            ledger = load_ledger(fdir)
            h = next((h for h in holders(ledger.get("gpu") or {}) if grant_of(h) == grant), None)
            if h and h["kind"] == "timing" and not is_clocked(h) and not is_reserved(h):
                now = local_now()  # gpu_claim_view() looked at the build lock, which takes seconds
                if h.get("acked_at"):  # past the window no round starts, but a run may go on: reclaim() frees it
                    current = ends_in_window(ledger["gpu"], h, now)
                else:
                    notes = restart_wait(ledger["gpu"], h, now, launching=True)
                    for line in notes:
                        print(line, flush=True)
                    current = not notes
                save_ledger(fdir, ledger)
    return current


def fleet_gpu_owner(entry: dict) -> str:
    return entry.get("for") or entry.get("slug", "")


def gpu_claim_view(base: str, gpu: dict, slug: str, handled: set[str], now: datetime,
                   kind: str | None = None) -> dict:
    """This worktree's GPU claim as st.decide takes it (gpu_grant, gpu_claim, gpu_pending,
    gpu_problem). A held claim is a usable grant only inside its window and, for a timing claim,
    once every build that started before its promotion has ended: the check `gpu claim --wait`
    makes, since the build lock holds off only new builds. A queued or reserved claim is pending.
    A grant whose round already ran (its key handled) is passed through: decide() skips it. `kind`
    is the kind STATE.md holds for: a held claim of another kind (a correctness claim someone queued
    for a timing hold) is no grant for those cells, and is reported. `gpu_kind` is the held claim's
    own kind, which decide() uses when `holds:` names none."""
    holder = next((h for h in holders(gpu) if fleet_gpu_owner(h) == slug), None)
    if holder is None:
        queued = next((e for e in gpu.get("queue", []) if fleet_gpu_owner(e) == slug), None)
        return {"gpu_grant": None, "gpu_claim": queued["slug"] if queued else None,
                "gpu_pending": "queued" if queued else None}
    view = {"gpu_grant": None, "gpu_claim": holder["slug"], "gpu_kind": holder.get("kind")}
    grant = grant_of(holder)
    if kind and holder.get("kind") != kind and not is_reserved(holder):
        # Before the handled pass-through: a renewal as another kind keeps a handled grant's ID,
        # and would otherwise wait unreported.
        # A handled grant's round already ran: only a new grant starts another, so `holds:` alone is no fix.
        fix = "" if f"gpu:{grant}" in handled else ", or fix `holds:`"
        return {**view, "gpu_problem": f"GPU claim `{holder['slug']}` holds the box as {holder.get('kind')}, but "
                                       f"STATE.md holds for a {kind} run: its cells do not run under it. Release it "
                                       f"(`fleet.py gpu release {holder['slug']}`) and claim as {kind}{fix}"}
    if f"gpu:{grant}" in handled:
        return {**view, "gpu_grant": grant}
    if is_reserved(holder):
        return {**view, "gpu_pending": "reserved between runs"}
    view["gpu_start"] = is_clocked(holder)
    if holder.get("since") and claim_end(holder) <= now and not not_started(holder):
        return {**view, "gpu_problem": f"GPU claim `{holder['slug']}` ran out at {claim_end(holder):%H:%M} before a "
                                       f"round could run its cells: `fleet.py gpu release {holder['slug']}`, then "
                                       "claim it again for the next window"}
    if holder.get("kind") == "timing":
        waits, error = live_holder_waits(base, gpu)
        if error:
            return {**view, "gpu_pending": f"held, but running builds are unknown ({error}): not started on a box "
                                           "that may still be compiling"}
        ahead = (waits or {}).get(holder["slug"]) or []
        if ahead:
            return {**view, "gpu_pending": f"held, waiting for {describe_builds(ahead)}"}
    return {**view, "gpu_grant": grant}


def decision_line(d: st.Decision) -> str:
    what = {"launch": f"LAUNCH {d.stage}", "advance": "ADVANCE B->C", "wait": "wait", "report": "NEEDS A LOOK"}[d.action]
    return f"{d.slug}: {what}" + (f" - {d.text}" if d.text else "")


def cmd_dispatch(args, base: str, repo: str) -> int:
    decisions, log = dispatch(base, repo, args.apply, args.max_age, args.b_provider)
    for line in log:
        print(line)
    for d in decisions:
        print(decision_line(d) if args.apply or d.action != "launch" else decision_line(d) + "  (dry: --apply starts it)")
    if not decisions:
        print("no worktree on the staged loop")
    return 0


def gpu_news(base: str, now: datetime) -> set[str]:
    """What in the GPU ledger a pass could act on at once: a grant whose round has not started, and a
    claim that is due while the box is free. Empty when the ledger is unreadable: this runs outside
    the watcher's pass, so it must not end the watcher."""
    try:
        gpu = load_ledger(fleet_dir(base)).get("gpu") or empty_gpu()
        window = active_window(gpu, now)
        news = {f"grant:{grant_of(h)}" for h in holders(gpu) if h.get("promoted_at") and not h.get("acked_at")}
        if not holders(gpu):
            news |= {f"due:{e['slug']}:{e.get('queued_at')}" for e in gpu.get("queue", []) if claim_allowed(e, now, window)}
        return news
    except (OSError, RuntimeError, ValueError, KeyError, TypeError):
        return set()


def wait_for_pass(base: str, interval: float, seen: set[str], step: float = 5.0, sleep=time.sleep,
                  clock=time.monotonic) -> None:
    """The watcher's sleep, cut short when a GPU run could start (#2158): builds stand still between
    two timing runs until the next one starts, and a due claim behind a release would otherwise wait
    out the whole interval. `seen`: gpu_news() from before the last pass, so what came up while it ran
    is not missed (a grant that pass gave wakes it once more, which changes nothing)."""
    end = clock() + interval
    while (left := end - clock()) > 0:
        sleep(min(step, left))
        news = gpu_news(base, local_now())
        if news - seen:
            return
        seen &= news


def cmd_watch(args, base: str, repo: str) -> int:
    """The watcher: dispatch --apply every --interval seconds, forever (or --once). A script waits
    here so that no model waits on CI or CodeRabbit (#2048)."""
    while True:
        print(f"--- {datetime.now().astimezone().strftime('%a %H:%M:%S')}", flush=True)
        seen = gpu_news(base, local_now())
        try:
            st.refresh_roster()  # a model stopped since the last pass is not launched; an invalid roster fails the pass
            decisions, log = dispatch(base, repo, apply=True, max_age=args.max_age, b_provider=args.b_provider)
            for line in log + [decision_line(d) for d in decisions if d.action != "wait" or d.text.startswith("deferred")]:
                print(line, flush=True)
        except Exception as err:  # noqa: BLE001  (one bad pass must not end the watcher)
            print(f"dispatch failed: {type(err).__name__}: {err}", flush=True)
        try:  # the weekly new-model check (#2099): its report is for the orchestrator, which reads this log
            if models_check_due(fleet_dir(base), datetime.now(timezone.utc)):
                for line in models_check(base, record=True)[1]:
                    print(f"models-check {line}", flush=True)
        except Exception as err:  # noqa: BLE001
            print(f"models-check failed: {type(err).__name__}: {err}", flush=True)
        if args.once:
            return 0
        wait_for_pass(base, args.interval, seen)


def cmd_usage(args, base: str, repo: str) -> int:
    if args.models:
        return usage_models(args, base)
    meters = gather_usage(fleet_dir(base), refresh=args.refresh)
    print(json.dumps([vars(m) for m in meters], indent=2) if args.json else st.usage_table(meters))
    return 0


def usage_models(args, base: str) -> int:
    """`usage --models` (#2099): quota per worker-hour and per stage, per (model, effort), from the
    ledger's stage runs. `--write` records the numbers, dated, in the roster of this script's
    checkout (commit it from a worktree; the watcher's base checkout is not edited by hand)."""
    roster = st.roster()
    rows, left_out = fr.usage_rows(load_ledger(fleet_dir(base)).get("stages", {}), roster)
    print(json.dumps({"rows": rows, "left_out": left_out}, indent=2) if args.json else fr.usage_text(rows, left_out))
    if not args.write:
        return 0
    data = json.loads(fr.ROSTER_FILE.read_text(encoding="utf-8"))
    unmatched = fr.apply_usage(data, rows, local_now().date().isoformat())
    data["updated"] = local_now().date().isoformat()
    fr.parse_roster(data)  # never write a roster that would not load
    fr.ROSTER_FILE.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8", newline="\n")
    print(f"wrote the usage blocks of {fr.ROSTER_FILE}")
    for model in unmatched:
        print(f"warning: {model} ran but is not in the roster: its numbers were not recorded", file=sys.stderr)
    return 0


def list_models(provider: str, exes: dict[str, str], min_claude_major: int) -> list[str]:
    """The model ids a provider offers today. Raises RuntimeError when they cannot be listed."""
    if provider in ("agy", "codex"):
        if provider not in exes:
            raise RuntimeError(f"the {provider} CLI is not installed")
        argv = [exes["agy"], "models"] if provider == "agy" else [exes["codex"], "debug", "models"]
        try:
            result = subprocess.run(argv, capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120,
                                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        except (OSError, subprocess.TimeoutExpired) as err:
            raise RuntimeError(f"`{' '.join(argv[1:])}` failed: {err}") from err
        if result.returncode:
            raise RuntimeError(f"`{provider} {' '.join(argv[1:])}` exited {result.returncode}: {result.stderr.strip()[:200]}")
        try:
            ids = fr.parse_agy_models(result.stdout) if provider == "agy" else fr.parse_codex_models(result.stdout)
        except ValueError as err:
            raise RuntimeError(f"cannot read `{provider} {' '.join(argv[1:])}`: {err}") from err
        if not ids:
            raise RuntimeError(f"`{provider} {' '.join(argv[1:])}` listed no models")
        return ids
    import urllib.request
    key = os.environ.get("ANTHROPIC_API_KEY")
    if key:
        source = "https://api.anthropic.com/v1/models?limit=1000"
        request = urllib.request.Request(source, headers={"x-api-key": key, "anthropic-version": "2023-06-01"})
    else:  # the Claude CLI lists no models: Anthropic's own models page is the primary source
        source = CLAUDE_MODELS_PAGE
        request = urllib.request.Request(source, headers={"User-Agent": "olo-fleet-models-check"})
    try:
        with urllib.request.urlopen(request, timeout=30) as response:
            text = response.read().decode("utf-8", "replace")
    except OSError as err:
        raise RuntimeError(f"{source}: {err}") from err
    ids = fr.parse_claude_ids(text, min_claude_major)
    if not ids:
        raise RuntimeError(f"{source} named no Claude model of generation {min_claude_major} or later")
    return ids


CLAUDE_MODELS_PAGE = "https://platform.claude.com/docs/en/about-claude/models/overview"
MODELS_CHECK_FILE = "models_check.json"


def models_check(base: str, record: bool = False) -> tuple[int, list[str]]:
    """Diff each provider's listing against the roster; `record` (the watcher's weekly run) saves
    the result in the fleet dir, which also restarts the week. Exit 0: every listing matches; 3:
    something is new or vanished; 1: a listing failed."""
    roster = st.roster()
    majors = [int(m.group(2)) for x in roster.models if x.provider == "claude" and (m := fr.CLAUDE_ID.match(x.id))]
    results: dict = {}
    exes = stage_exes()
    for provider in st.PROVIDERS:
        try:
            results[provider] = fr.diff_listing(roster, provider, list_models(provider, exes, min(majors or [5])))
        except RuntimeError as err:
            results[provider] = str(err)
    lines = fr.check_lines(results)
    if record:
        save(fleet_dir(base) / MODELS_CHECK_FILE, {"checked_at": now_iso(), "lines": lines})
    failed = any(isinstance(r, str) for r in results.values())
    changed = any(not isinstance(r, str) and (r[0] or r[1]) for r in results.values())
    return (1 if failed else 3 if changed else 0), lines


def models_check_due(fdir: Path, now: datetime) -> bool:
    last = load(fdir / MODELS_CHECK_FILE, {}).get("checked_at")
    try:
        return not last or now - parse_time(last) >= timedelta(days=fr.CHECK_EVERY_DAYS)
    except (TypeError, ValueError):
        return True


def cmd_models(args, base: str, repo: str) -> int:
    """`models`: the roster's models; `models --check` diffs them against what each provider lists."""
    if args.check:
        code, lines = models_check(base)
        for line in lines:
            print(line)
        return code
    for m in st.roster().models:
        cap = f", cap {m.effort_cap}" if m.effort_cap else ""
        print(f"{m.provider:6} {m.id:30} {m.status:8} {m.meter:11} since {m.since}{cap}: {m.reason}")
    return 0


def fix_review_base(prompt: str) -> str:
    """`<base>.goal.txt` -> `<base>`: the findings and logs go beside the prompt."""
    return prompt[:-len(".goal.txt")] if prompt.endswith(".goal.txt") else str(Path(prompt).with_suffix(""))


def fix_reviewer_command(choice: st.ReviewChoice, prompt: str, worktree: str, exes: dict[str, str]) -> st.LaunchCommand:
    """The read-only command that reviews a fix diff on `choice`: stage B's command for that
    provider (Claude with read tools only, Codex `-s read-only`, agy in plan mode), the model and
    effort the roster's routing picks for a review, `prompt` on stdin and the findings beside it."""
    run_base = fix_review_base(prompt)
    model, effort = (choice.model, None) if choice.provider == "agy" else st.roster().pick(choice.provider, "B")[:2]
    model, effort, _ = st.roster().cap(choice.provider, model, effort)
    cmd = st.launch_command(choice.provider, "B", "fix-review", worktree, model, effort, "", run_base, exes)
    cmd.stdin = prompt
    if choice.provider == "claude":  # the prompt carries the diff: add its directory, not the runs directory
        at = cmd.argv.index("--add-dir")
        cmd.argv[at + 1] = os.path.dirname(os.path.abspath(prompt))
    return cmd


REVIEW_CHECKED = ("HEAD, and the content of every modified, untracked and ignored file `git status` lists "
                  "(STATE.md and FINDINGS.md among them; not the files inside an ignored directory)")


def worktree_mark(worktree: str, own: set[str]) -> tuple[str, dict[str, str]]:
    """What a read-only review must leave as it was (REVIEW_CHECKED): HEAD, and each path
    `git status --porcelain --untracked-files=all --ignored=matching` lists with its status and, for
    a file, a hash of its content, so a second write to an already dirty or ignored file shows. `-z`
    keeps a path git would quote (non-ASCII, `"`, `\\`) as it is on disk. The review's own output
    files (`own`, absolute) are left out."""
    import hashlib
    status = ws.run(["git", "-C", worktree, "status", "--porcelain=v1", "-z", "--untracked-files=all",
                     "--ignored=matching"], check=False).stdout
    marks: dict[str, str] = {}
    fields = iter(status.split("\0"))
    for entry in fields:
        if len(entry) < 4:
            continue
        code, path = entry[:2], entry[3:]
        if code[0] in "RC":
            next(fields, None)  # a rename's or copy's old path follows as its own field
        full = os.path.join(worktree, path)
        if norm(full) in own:
            continue
        digest = hashlib.sha256(Path(full).read_bytes()).hexdigest() if os.path.isfile(full) else "-"
        marks[path] = f"{code} {digest}"
    return ws.run(["git", "-C", worktree, "rev-parse", "HEAD"], check=False).stdout, marks


def run_fix_review(cmd: st.LaunchCommand, worktree: str, findings: str) -> tuple[int, str]:
    """Run a fix-diff review and check it: (exit code, the line that says what came of it). It fails
    when the reviewer exits nonzero, leaves `findings` empty (Codex writes them with
    --output-last-message, the others on stdout), or changed what `worktree_mark` records."""
    own = {norm(os.path.abspath(p)) for p in (cmd.stdout, cmd.stderr, findings) if p}
    # Codex writes `findings` itself (--output-last-message), apart from stdout: an earlier pass's
    # answer left there would pass for this one's when this one writes none.
    Path(findings).unlink(missing_ok=True)
    before = worktree_mark(worktree, own)
    with open(cmd.stdin, "rb") as stdin, open(cmd.stdout, "wb") as stdout, open(cmd.stderr, "wb") as stderr:
        code = subprocess.run(cmd.argv, cwd=worktree, stdin=stdin, stdout=stdout, stderr=stderr).returncode
    if worktree_mark(worktree, own) != before:
        return 1, (f"refused: the review changed HEAD or a file in {worktree} (checked: {REVIEW_CHECKED}): it "
                   "was not read-only; check `git status` and those files before anything else")
    if code != 0:
        return 1, f"refused: the reviewer exited {code}; its errors are in {cmd.stderr}"
    answer = Path(findings)
    if not answer.is_file() or not answer.read_text(encoding="utf-8", errors="replace").strip():
        return 1, f"refused: the reviewer answered nothing ({findings} is empty; errors in {cmd.stderr})"
    return 0, f"findings: {findings} (unchanged: {REVIEW_CHECKED})"


def cmd_fix_reviewer(args, base: str, repo: str) -> int:
    """`fix-reviewer --author P [--model M] --prompt FILE [--dry-run]`: who reviews a fix diff
    before its push (task-loop 5c), from the live meters; then runs that read-only review in the
    current worktree and checks it left HEAD and the worktree as they were. `--dry-run` only says
    who and how. Exit 1 when no pool under its line can take it or the review failed."""
    if args.author == "agy" and not args.model:
        # agy runs Claude and Gemini models: the family that wrote the fix decides who may review it.
        print("refused: --author agy needs --model, the agy model that wrote the fix (its family decides "
              "who may review it)", file=sys.stderr)
        return 1
    exes = stage_exes()
    meters = gather_usage(fleet_dir(base))
    choice = st.fix_review_choice(args.author, args.model, {m.name: m for m in meters if not m.error}, set(exes),
                                  unread={m.name: m.error for m in meters if m.error})
    for line in choice.skipped:
        print(f"skipped: {line}")
    if not choice.provider:
        print("refused: no provider under its quota line can review this fix now; push nothing until one can, or "
              "ask the owner", file=sys.stderr)
        return 1
    if choice.same_provider:
        print(f"note: every other model family was passed over: a fresh {choice.provider} session reviews (the "
              "same-provider rule, owner 2026-12-18); say so in STATE.md and the --fix-review record")
    worktree = os.getcwd()
    cmd = fix_reviewer_command(choice, args.prompt, worktree, exes)
    print(f"review on {choice.provider}{f' {choice.model}' if choice.model else ''}, read-only, in {worktree}:")
    print("  " + " ".join(cmd.argv) + f" < {cmd.stdin} > {cmd.stdout}")
    if args.dry_run:
        return 0
    code, line = run_fix_review(cmd, worktree, st.run_findings(fix_review_base(args.prompt)))
    print(line, file=sys.stderr if code else sys.stdout)
    return code


def pr_size(repo: str, number: int) -> int:
    data = run_json(["gh", "pr", "view", str(number), "--repo", repo, "--json", "additions,deletions"])
    return (data or {}).get("additions", 0) + (data or {}).get("deletions", 0) if isinstance(data, dict) else 0


def cmd_ledger(args, base: str, repo: str) -> int:
    fdir = fleet_dir(base)
    if (args.rate or args.fix_review is not None) and not args.slug:
        print("refused: --rate and --fix-review record for one worktree: name its slug", file=sys.stderr)
        return 1
    if args.fix_review is not None:
        tree = worktree_for(base, args.slug)
        if not tree:
            print(f"refused: no worktree for {args.slug}", file=sys.stderr)
            return 1
        head = ws.run(["git", "-C", tree.path, "rev-parse", "HEAD"]).stdout.strip()
        with ledger_lock(fdir):
            ledger = load_ledger(fdir)
            try:
                st.add_fix_review(ledger, args.slug, head, args.fix_review, datetime.now().astimezone().isoformat())
            except ValueError as err:
                print(f"refused: {err}", file=sys.stderr)
                return 1
            save_ledger(fdir, ledger)
    if args.rate:
        with ledger_lock(fdir):
            ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
            rating = ledger.setdefault("ratings", {}).setdefault(args.slug, {})
            for item in args.rate:
                who, _, value = item.partition("=")
                rating[who] = value
            save(fdir / "ledger.json", ledger)
    ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
    slugs = [args.slug] if args.slug else sorted(set(ledger.get("stages", {})) | set(ledger.get("fix_reviews", {})))
    for slug in slugs:
        runs = ledger.get("stages", {}).get(slug, [])
        tree = worktree_for(base, slug)
        state = read_state(tree.path) if tree else None
        pr = (state or {}).get("pr")
        print(f"{slug}" + (f"  PR #{pr}" if pr else ""))
        for row in st.stage_rows(runs) + st.fix_review_rows(ledger.get("fix_reviews", {}).get(slug, [])):
            print("  " + row)
        if pr and repo:
            try:
                rounds = len(coderabbit_reviews(repo, pr))
                threads = len(pr_threads(repo, pr))
                size = pr_size(repo, pr)
                print(f"  CodeRabbit rounds {rounds}; review threads {threads}; changed lines {size}; "
                      f"threads per 1k lines {st.review_density(threads, size)}")
            except RuntimeError as err:
                print(f"  PR numbers unknown: {err}")
        rating = ledger.get("ratings", {}).get(slug)
        if rating:
            print("  rating: " + ", ".join(f"{k} {v}" for k, v in sorted(rating.items())))
    return 0


def cmd_state(args, base: str, repo: str) -> int:
    tree = worktree_for(base, args.slug)
    if not tree:
        print(f"no worktree for {args.slug}", file=sys.stderr)
        return 1
    path = Path(tree.path) / st.STATE_FILE
    if args.set:
        try:
            with dispatch_lock(fleet_dir(base), wait=600.0):
                values = {}
                for item in args.set:
                    key, separator, value = item.partition("=")
                    if not separator or key not in st.STATE_KEYS or item.splitlines() != [item]:
                        raise RuntimeError(f"expected KEY=VALUE with KEY in {', '.join(st.STATE_KEYS)}, got {item!r}")
                    values[key] = value
                if values.get("provider") and values["provider"] not in st.PROVIDERS:
                    raise RuntimeError(f"provider `{values['provider']}` is not one of {', '.join(st.PROVIDERS)}")
                if values.get("pr") and st.pr_number(values["pr"]) is None:
                    raise RuntimeError("pr must be a decimal number (up to 20 digits, optional #)")
                if values.get("head") == "HEAD":
                    values["head"] = ws.run(["git", "-C", tree.path, "rev-parse", "HEAD"]).stdout.strip()
                text = st.set_state(path.read_text(encoding="utf-8") if path.is_file() else "", values)
                if problems := st.state_problems(st.parse_state(text)):
                    raise RuntimeError("; ".join(problems))
                with temporary_sibling(path) as tmp:
                    tmp.write_text(text, encoding="utf-8")
                    os.replace(tmp, path)
        except (RuntimeError, OSError, UnicodeError) as err:
            print(f"refused: {err}", file=sys.stderr)
            return 1
    state = read_state(tree.path)
    if state is None:
        print(f"{path}: none")
        return 1
    print("\n".join(f"{k}: {v}" for k, v in state.items()))
    problems = st.state_problems(state)
    for p in problems:
        print(f"PROBLEM: {p}")
    return 1 if problems else 0


def stage_lines(cur: dict, ledger: dict) -> list[str]:
    """STAGES: each worktree on the staged loop, its STATE.md header and its newest stage run."""
    out = []
    for slug, rec in sorted(cur["worktrees"].items()):
        state = read_state(rec["path"]) if rec.get("kind") == "feature" else None
        runs = ledger.get("stages", {}).get(slug, [])
        if not state and not runs:
            continue
        head = f"stage {state.get('stage', '?')} {state.get('status', '?')}, next {state.get('next', '?')}" if state else "no STATE.md"
        last = runs[-1] if runs else None
        tail = f"; last run {last['stage']} on {last['provider']} {'ended ' + last['ended'] if last.get('ended') else 'running'}" if last else ""
        out.append(f"{slug}: {head}{tail}")
    return out


def cmd_goal(args, base: str, repo: str) -> int:
    goal = extract_goal((Path(base) / START_WORK_SKILL).read_text(encoding="utf-8"))
    if not goal:
        print(f"no single /goal line in {START_WORK_SKILL}", file=sys.stderr)
        return 1
    print(goal)
    return 0


def find_base() -> str:
    """The base repository: from this script's own checkout, so a call from a directory outside
    any git checkout works (#1920 item 3), else from the current directory. Raises RuntimeError
    with one line when neither is a checkout."""
    for cwd in (str(Path(__file__).resolve().parent), None):
        result = ws.run(["git", "rev-parse", "--path-format=absolute", "--git-common-dir"], cwd=cwd, check=False)
        if result.returncode == 0 and result.stdout.strip():
            return str(Path(result.stdout.strip()).parent)
    raise RuntimeError(f"cannot find the repository: neither {Path(__file__).resolve().parent} nor the current "
                       "directory is inside a git checkout; run fleet.py from the repository or one of its worktrees")


class SingleValueAction(argparse.Action):
    """Refuse a repeated option instead of letting argparse silently discard the earlier value."""

    def __call__(self, parser, namespace, values, option_string=None):
        if getattr(namespace, self.dest, None) is not None:
            parser.error(f"{option_string} may be given only once (earlier value would be discarded)")
        setattr(namespace, self.dest, values)


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("status")
    p.add_argument("--json", action="store_true")
    p.add_argument("--no-save", action="store_true", help="do not replace the stored snapshot")
    p.add_argument("--max-age", type=int, metavar="SECONDS",
                   help="reuse the git/GitHub half of a view at most this old (the mod's refresh)")
    p = sub.add_parser("launch", help="start a worker session: the whole loop, or with --stage one stage of the staged loop")
    p.add_argument("slug")
    p.add_argument("--dry-run", action="store_true")
    p.add_argument("--ignore-hold", action="store_true")
    p.add_argument("--stage", choices=st.STAGES, help="one stage of the staged loop (task-loop.md); without it, the whole loop")
    p.add_argument("--provider", choices=st.PROVIDERS, help="default: A's provider; stage B another one than A's")
    p.add_argument("--model", help="default: A's run, else HANDOVER.md's line, else the roster's default "
                   "(.claude/fleet/models.json); refused when the roster does not list it or stopped it")
    p.add_argument("--effort")
    p.add_argument("--event", action=SingleValueAction,
                   help="stage D (required): the event the session handles; stages A-C (optional): "
                        "message from the orchestrator appended to the goal (refused without --stage or if repeated)")
    p = sub.add_parser("dispatch", help="the staged loop's event dispatcher: which stage each worktree needs next")
    p.add_argument("--apply", action="store_true", help="launch them (the watcher's call); without it, only print")
    p.add_argument("--max-age", type=int, default=150, metavar="SECONDS")
    p.add_argument("--b-provider", choices=st.PROVIDERS, help="stage B's provider when usable and not A's")
    p = sub.add_parser("watch", help="dispatch --apply every --interval seconds: the script that waits instead of a model")
    p.add_argument("--interval", type=int, default=300, metavar="SECONDS")
    p.add_argument("--b-provider", choices=st.PROVIDERS, help="stage B's provider when usable and not A's "
                   "(default: the roster's review order; Claude only under its review.claude_weekly_max weekly)")
    p.add_argument("--max-age", type=int, default=150, metavar="SECONDS")
    p.add_argument("--once", action="store_true")
    p = sub.add_parser("usage", help="the Claude, Codex and Antigravity quota meters in one table")
    p.add_argument("--json", action="store_true")
    p.add_argument("--refresh", action="store_true", help="ignore the 10-minute usage.json cache")
    p.add_argument("--models", action="store_true", help="quota per worker-hour and per stage, per (model, effort), "
                   "from the ledger's stage runs (#2099)")
    p.add_argument("--write", action="store_true", help="with --models: record the numbers in the roster's usage blocks")
    p = sub.add_parser("models", help="the model roster (.claude/fleet/models.json); --check diffs it against "
                       "what agy, Codex and Anthropic list today (the watcher runs it weekly)")
    p.add_argument("--check", action="store_true")
    p = sub.add_parser("fix-reviewer", help="who reviews a fix diff before its push (task-loop 5c): another model "
                       "family on a pool under its quota line, and the read-only command to run")
    p.add_argument("--author", required=True, choices=st.PROVIDERS, help="the provider that wrote the fix")
    p.add_argument("--model", help="the fix's model, for agy (its Opus pool is the Claude family)")
    p.add_argument("--prompt", required=True, help="the file holding the fix diff and the findings it answers")
    p.add_argument("--dry-run", action="store_true", help="say who reviews and how; run nothing")
    p = sub.add_parser("ledger", help="per-PR ledger: each stage's model, effort, hours, tokens and quota; CodeRabbit rounds")
    p.add_argument("slug", nargs="?")
    p.add_argument("--rate", nargs="+", metavar="WHO=N", help="record a rating, e.g. owner=4 agent=3")
    p.add_argument("--fix-review", metavar="TEXT", help="record the pre-push review of a fix diff at the "
                   "worktree's HEAD (task-loop 5c), e.g. \"self: 1, <other model's id>: 2, fixed: 3\"")
    p = sub.add_parser("state", help="print and check a worktree's STATE.md header; --set k=v updates it (head=HEAD resolves)")
    p.add_argument("slug")
    p.add_argument("--set", nargs="+", metavar="KEY=VALUE")
    p = sub.add_parser("hold")
    p.add_argument("slug")
    p.add_argument("--after-pr", type=int, nargs="+")
    p.add_argument("--note")
    p = sub.add_parser("release")
    p.add_argument("slug")
    sub.add_parser("goal")
    p = sub.add_parser("overview", help="one table: worktree, issues, model, session, PR, CI, threads, phase")
    p.add_argument("--json", action="store_true")
    p.add_argument("--max-age", type=int, default=150, metavar="SECONDS",
                   help="reuse a gathered view at most this old (default 150, as the mod)")
    p = sub.add_parser("backlog", help="issue_scores.py rank minus every issue in flight (the /start-work registry) "
                                       "and, unless --include-milestone, every milestone issue")
    p.add_argument("--include-milestone", action="store_true")
    p = sub.add_parser("ci", help="per-PR CI stage, finish estimate and push cost; cross-PR, master and nightly rows")
    csub = p.add_subparsers(dest="ci_cmd")
    for name in ("show", "rerun-infra", "nightly"):
        c = csub.add_parser(name)
        c.add_argument("--max-age", type=int, default=150, metavar="SECONDS")
        c.add_argument("--json", action="store_true")
    csub.choices["rerun-infra"].add_argument("--apply", action="store_true", help="re-run each infrastructure failure once")
    csub.choices["nightly"].add_argument("--file", action="store_true", help="file a scored issue per red nightly not yet filed")
    csub.add_parser("history", help="refresh the job-duration medians now")
    p = sub.add_parser("coderabbit", help="the review reset and one @coderabbitai review slot per limited or paused PR, closest to merge first")
    p.add_argument("action", nargs="?", choices=("slots", "findings", "posted"), default="slots",
                   help="findings: resolved CodeRabbit findings of recently merged PRs, and what recurs; "
                        "posted <PR>: record an `@coderabbitai review` just posted")
    p.add_argument("pr", nargs="?", type=int)
    p.add_argument("--days", type=int, help="findings only: the window of merged PRs (default 7)")
    p.add_argument("--json", action="store_true")
    p.add_argument("--max-age", type=int, default=150, metavar="SECONDS")
    p = sub.add_parser("note", help="record the message just sent a worker, so status can show whether it acted")
    p.add_argument("slug")
    p.add_argument("--text", required=True)
    p = sub.add_parser("pause", help="stop background workers and hold them (the 5-hour usage limit)")
    p.add_argument("slug", nargs="?")
    p.add_argument("--all", action="store_true")
    p.add_argument("--reason", required=True)
    p.add_argument("--kind", default="manual", help="what resume --held-for matches, e.g. usage")
    p.add_argument("--handoff-file", help="the worker's handoff (last commit, works, doesn't, next) to keep with the hold")
    p = sub.add_parser("resume", help="resume a worker by its FULL session id, stopping a running copy first")
    p.add_argument("slug", nargs="?")
    p.add_argument("--held-for", metavar="KIND", help="resume every worktree paused with --kind KIND")
    p.add_argument("--prompt")
    p.add_argument("--prompt-file")
    p.add_argument("--session", help="the full session UUID, when the ledger has none")
    p.add_argument("--dry-run", action="store_true")
    p = sub.add_parser("gpu", help="the owner's PC as a GPU box: one holder, a queue, timing only 23:00-08:00 local; server runs never claim")
    gsub = p.add_subparsers(dest="gpu_cmd", required=True)
    g = gsub.add_parser("claim", help="claim the owner's PC for a GPU run; --on server answers with the server's rules instead")
    g.add_argument("slug")
    g.add_argument("--on", dest="on", choices=GPU_PLACES, required=True,
                   help="where the run executes: pc = this machine, the owner's PC (claims it; timing only 23:00-08:00); "
                        "server = the olo-ci self-hosted runners via GitHub Actions (no claim, no 23:00 rule)")
    g.add_argument("--kind", choices=GPU_KINDS, required=True)
    g.add_argument("--minutes", "--max", dest="minutes", type=int, required=True,
                   help="the most the run may take: gpu-overdue and the 08:00 rule use it")
    g.add_argument("--estimate", type=int, help="what the run is expected to take: the queue estimates use it")
    g.add_argument("--ready", nargs="+", metavar="BINARY",
                   help="required for --kind timing: the prebuilt binaries the run measures. Each must be a file in a git "
                        "worktree whose compiled sources (C/C++, CMake, vcpkg, C#) did not change after it was built, "
                        "by a commit or an uncommitted edit: build and verify before claiming, never inside a grant")
    g.add_argument("--not-before", metavar="HH:MM", help="queue now, eligible from the next HH:MM")
    g.add_argument("--pid", type=int, help="the claim ends by itself when this process exits")
    g.add_argument("--shareable", action="store_true",
                   help="correctness only: may share the box with one other shareable correctness claim")
    g.add_argument("--for", dest="for_slug", metavar="WORKTREE_SLUG",
                   help="a side claim (e.g. <slug>-check) belongs to this worktree: its builds, status line and session. "
                        "Inferred when the claim is named <this worktree's slug>-<suffix>")
    g.add_argument("--wait", action="store_true",
                   help="block until the claim holds the box and, for timing, no other worktree's build still runs; "
                        "exit 3 on a timeout: queued after --minutes, or holding after 45 min of builds")
    g.add_argument("--poll", type=float, default=15.0, metavar="SECONDS", help="--wait's poll interval (default 15)")
    g.add_argument("--after-grant", metavar="GRANT",
                   help="a requeue by the round that held GRANT (`grant <GRANT>` in `gpu status`): never renews a holder "
                        "of this slug; exit 1 and nothing changed if it holds the box")
    g = gsub.add_parser("ready", help="check prebuilt binaries the way `claim --kind timing --ready` does; exit 1 names "
                                      "each one that is missing or older than a file changed after it was built")
    g.add_argument("binaries", nargs="+", metavar="BINARY")
    g = gsub.add_parser("release")
    g.add_argument("slug")
    g.add_argument("--grant", metavar="GRANT", help="only the holder under GRANT; a replacement grant is left untouched (exit 1)")
    g.add_argument("--hold-for", type=int, metavar="MIN",
                   help=f"the next run of a chain starts within MIN (1-{HOLD_FOR_MAX_MINUTES}) min: keep the box reserved, "
                        "idle, so no other worktree builds or claims in the gap")
    g = gsub.add_parser("extend", help="the holder keeps the box N more minutes from now, same kind and flags")
    g.add_argument("slug")
    g.add_argument("--grant", metavar="GRANT", help="only the holder under GRANT; a replacement grant is left untouched (exit 1)")
    g.add_argument("--minutes", "--max", dest="minutes", type=int, required=True)
    g = gsub.add_parser("ack", help="the holder's worker has seen it holds the box")
    g.add_argument("slug")
    g.add_argument("--grant", metavar="GRANT", help="acknowledge only this claim and grant, exit 1 if it changed or is reserved")
    g = gsub.add_parser("start", help="a timing run is ready to measure: freeze other worktrees' builds, wait for a quiet box, "
                                      "start the claim's clock (exit 0: measure now)")
    g.add_argument("slug")
    g.add_argument("--grant", metavar="GRANT", help="only the holder under GRANT (exit 1 otherwise)")
    g.add_argument("--wait-minutes", type=float, default=START_WAIT_MINUTES, metavar="N",
                   help=f"give up (exit 3) when the box is not quiet after N min (default {START_WAIT_MINUTES})")
    g = gsub.add_parser("window", help="the owner's one-night override: timing claims may start before 23:00")
    g.add_argument("--open-until", metavar="HH:MM")
    g.add_argument("--reason")
    g.add_argument("--close", action="store_true")
    g = gsub.add_parser("status")
    g.add_argument("--no-ack", action="store_true", help="show the GPU state without acknowledging any promotion")
    gsub.add_parser("queue")
    return parser


def main() -> int:
    # Claude's own output carries "·" and "❯"; a cp1252 Windows console would raise on print.
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(errors="replace")
    parser = build_parser()
    args = parser.parse_args()
    if args.cmd == "gpu" and args.gpu_cmd == "claim" and (args.minutes <= 0 or (args.estimate is not None and args.estimate <= 0)):
        parser.error("--minutes and --estimate must be positive")
    if args.cmd == "gpu" and args.gpu_cmd == "window" and not args.close and not (args.open_until and args.reason):
        parser.error("gpu window needs --open-until HH:MM and --reason, or --close")

    if args.cmd == "gpu" and args.gpu_cmd == "extend" and args.minutes <= 0:
        parser.error("--minutes must be positive")

    if args.cmd == "ci" and not args.ci_cmd:
        args.ci_cmd, args.max_age, args.json = "show", 150, False
    try:
        base = find_base()
    except RuntimeError as err:
        print(f"fleet.py: {err}", file=sys.stderr)
        return 1
    try:
        repo = ws.owner_repo(base)
    except RuntimeError as err:
        if args.cmd != "gpu":  # the GPU ledger is local state: it needs the repository, not GitHub
            print(f"fleet.py: {err}", file=sys.stderr)
            return 1
        repo = ""
    handler = {"status": cmd_status, "launch": cmd_launch, "hold": cmd_hold, "release": cmd_release, "goal": cmd_goal,
               "gpu": cmd_gpu, "note": cmd_note, "pause": cmd_pause, "resume": cmd_resume,
               "overview": cmd_overview, "backlog": cmd_backlog, "ci": cmd_ci, "coderabbit": cmd_coderabbit,
               "dispatch": cmd_dispatch, "watch": cmd_watch, "usage": cmd_usage, "ledger": cmd_ledger, "state": cmd_state,
               "models": cmd_models, "fix-reviewer": cmd_fix_reviewer}
    return handler[args.cmd](args, base, repo)


if __name__ == "__main__":
    sys.exit(main())
