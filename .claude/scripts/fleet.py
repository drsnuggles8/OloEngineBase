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
                                     takes no ledger lock: a promotion due now is shown, not made
  gpu claim <slug> --kind timing|correctness --minutes N
                                     take the GPU box, or join its queue. Exit 0 granted,
                                     3 queued, 4 refused (a timing claim outside 23:00-08:00)
  gpu release <slug>                 give the box up (or leave the queue); the next eligible
                                     queued claim becomes the holder. Exit 1 when <slug> has no
                                     claim: nothing was released
  gpu status | gpu queue             who holds the box, and who waits
  launch <slug> [--dry-run]          start a background worker session in a standby worktree
         [--ignore-hold]
  hold <slug> --after-pr N [N ...]   record a start condition: launch only once these PRs merged
       [--note TEXT]                 (--note alone records a hold only a person can clear)
  release <slug>                     drop a hold
  goal                               print the kickoff /goal (single source: start-work SKILL.md)

State lives in <git-common-dir>/olo-fleet/, beside the build-lock files: never committed,
shared by every worktree of the repository.
  ledger.json    holds, launches and the GPU claim (written by hold / release / launch / gpu,
                 under ledger.lock so two worktrees claiming at once do not lose a write)
  snapshot.json  the previous status, so the next one reports only what changed
  view.json      the last gathered status, for `status --max-age`; never diffed against
  view.lock      held by the one caller refreshing view.json

Read-only except for those two files, `launch` (starts a session, and may write the
worktree's git-ignored .claude/settings.local.json, see ensure_mcp_approval) and nothing
else: it never merges, closes, pushes or deletes. Run `git fetch --prune origin` first, as
for worktree_status.py.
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
import time
from contextlib import contextmanager
from datetime import datetime, timedelta, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import worktree_status as ws  # noqa: E402  (the shared gate; same directory)

START_WORK_SKILL = Path(".claude/skills/start-work/SKILL.md")
LAUNCH_SETTLE_SECONDS = 60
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


def session_record(raw: dict | None) -> dict | None:
    if not raw:
        return None
    return {"name": raw.get("name"), "id": raw.get("id") or (raw.get("sessionId") or "")[:8],
            "kind": raw.get("kind"), "status": session_status(raw),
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
            if label == "blocked":
                line += f"; `claude attach {session.get('id') or session.get('name')}`"
            if hold:
                line += f"; also {hold_text(hold)}"
        elif hold:
            line = f"{slug}: {hold_text(hold)}"
        else:
            line = f"{slug}: none"
        lines.append(line)
    return lines


# --- the GPU window -------------------------------------------------------------------------
# One holder of the GPU box at a time, an ordered queue, and the owner's rule (2026-11-29): timing
# and benchmark runs only between 23:00 and 08:00 local time; correctness runs any time. A
# correctness run under ~15 min may still go without a claim while no OloEngine-Tests, OloEditor
# or OloRuntime process runs. Every function takes `now` (an aware local datetime): the tests
# inject the clock.

GPU_KINDS = ("timing", "correctness")
TIMING_START_HOUR = 23
TIMING_END_HOUR = 8
GPU_GRANTED, GPU_QUEUED, GPU_REFUSED = 0, 3, 4  # exit codes; argparse already uses 2
GPU_NO_CLAIM = 1  # `gpu release` of a slug that holds nothing


def local_now() -> datetime:
    return datetime.now().astimezone().replace(microsecond=0)


def parse_time(iso: str) -> datetime:
    return datetime.fromisoformat(iso)


def timing_window_end(now: datetime) -> datetime | None:
    """08:00 ending the night `now` is in, or None in the daytime."""
    if now.hour >= TIMING_START_HOUR:
        return (now + timedelta(days=1)).replace(hour=TIMING_END_HOUR, minute=0, second=0, microsecond=0)
    if now.hour < TIMING_END_HOUR:
        return now.replace(hour=TIMING_END_HOUR, minute=0, second=0, microsecond=0)
    return None


def timing_allowed(now: datetime, minutes: int = 0) -> bool:
    """A timing run may start at `now` only inside 23:00-08:00 and must also end by 08:00."""
    end = timing_window_end(now)
    return end is not None and now + timedelta(minutes=minutes) <= end


def next_timing_start(now: datetime, minutes: int = 0) -> datetime:
    """The earliest time at or after `now` a timing run of `minutes` fits in the night."""
    if timing_allowed(now, minutes):
        return now
    start = now.replace(hour=TIMING_START_HOUR, minute=0, second=0, microsecond=0)
    return start if start > now else start + timedelta(days=1)


def empty_gpu() -> dict:
    return {"holder": None, "queue": []}


def claim_allowed(entry: dict, now: datetime) -> bool:
    return entry["kind"] != "timing" or timing_allowed(now, int(entry["minutes"]))


def claim_end(entry: dict) -> datetime:
    return parse_time(entry["since"]) + timedelta(minutes=int(entry["minutes"]))


def pick_next(queue: list[dict], now: datetime) -> int | None:
    """The queue index promote() takes at `now`: the first claim allowed then, in queue order."""
    return next((i for i, entry in enumerate(queue) if claim_allowed(entry, now)), None)


def promote(gpu: dict, now: datetime) -> dict | None:
    """With the box free, the first queued claim allowed right now becomes the holder. A timing
    claim that no longer fits before 08:00 stays queued for the next night, and the correctness
    claims behind it go first."""
    if gpu.get("holder"):
        return None
    i = pick_next(gpu.get("queue", []), now)
    if i is None:
        return None
    entry = gpu["queue"].pop(i)
    holder = {"slug": entry["slug"], "kind": entry["kind"], "minutes": entry["minutes"],
              "since": now.isoformat(), "queued_at": entry.get("queued_at")}
    gpu["holder"] = holder
    return holder


def gpu_claim(gpu: dict, slug: str, kind: str, minutes: int, now: datetime) -> tuple[int, str]:
    """Mutates gpu. Returns (exit code, message). A holder's re-claim sets its time left to
    `minutes` from now, keeping the original start."""
    if kind not in GPU_KINDS:
        raise ValueError(f"kind must be one of {GPU_KINDS}")
    if minutes <= 0:
        raise ValueError("minutes must be positive")
    if kind == "timing" and not timing_allowed(now, minutes):
        start = next_timing_start(now, minutes)
        why = "would run past 08:00" if timing_window_end(now) else "is daytime"
        if minutes > (TIMING_END_HOUR + 24 - TIMING_START_HOUR) * 60:
            return GPU_REFUSED, f"refused: a {minutes}-min timing run is longer than the whole 23:00-08:00 night"
        return GPU_REFUSED, (f"refused: timing runs only {TIMING_START_HOUR:02d}:00-{TIMING_END_HOUR:02d}:00 local and "
                             f"this {minutes}-min run {why}; next allowed start {start:%Y-%m-%d %H:%M}. "
                             "A correctness run may claim now.")
    holder = gpu.get("holder")
    if holder and holder["slug"] == slug:
        elapsed = max(0, int((now - parse_time(holder["since"])).total_seconds() // 60))
        holder.update(kind=kind, minutes=elapsed + minutes)
        return GPU_GRANTED, f"granted: {slug} holds the GPU ({kind}), now until ~{claim_end(holder):%H:%M}"
    queue = gpu.setdefault("queue", [])
    for entry in queue:
        if entry["slug"] == slug:
            entry.update(kind=kind, minutes=minutes)
            break
    else:
        queue.append({"slug": slug, "kind": kind, "minutes": minutes, "queued_at": now.isoformat()})
    promoted = promote(gpu, now)
    if promoted and promoted["slug"] == slug:
        promoted.pop("queued_at", None)  # granted at once: a claim, not a promotion
        return GPU_GRANTED, f"granted: {slug} holds the GPU ({kind}, {minutes} min); `fleet.py gpu release {slug}` when done"
    holder = gpu["holder"]
    pos = next(p for p, e in enumerate(gpu["queue"], start=1) if e["slug"] == slug)
    start = next(s for e, s in gpu_schedule(gpu, now) if e["slug"] == slug)
    behind = f"behind {holder['slug']} ({holder['kind']}, ends ~{claim_end(holder):%H:%M})" if holder else "for the night"
    return GPU_QUEUED, (f"queued: {slug} is #{pos} {behind}, estimated start ~{start:%Y-%m-%d %H:%M}; "
                        "`fleet.py gpu status` shows when it is yours")


def gpu_release(gpu: dict, slug: str, now: datetime) -> tuple[int, str]:
    """Mutates gpu. Returns (exit code, message). The holder releasing hands the box to the next
    allowed claim. A slug with no claim is an error (GPU_NO_CLAIM): a typo would otherwise leave the
    real claim held while its worker believes it let the box go (#1890)."""
    holder = gpu.get("holder")
    if holder and holder["slug"] == slug:
        gpu["holder"] = None
        promoted = promote(gpu, now)
        nxt = f"; {promoted['slug']} now holds it ({promoted['kind']})" if promoted else "; the box is free"
        return 0, f"released: {slug} gave up the GPU{nxt}"
    queue = gpu.get("queue", [])
    for i, entry in enumerate(queue):
        if entry["slug"] == slug:
            del queue[i]
            return 0, f"released: {slug} left the GPU queue"
    held = f"the holder is {holder['slug']}" if holder else "nobody holds the box"
    queued = ", ".join(e["slug"] for e in queue)
    return GPU_NO_CLAIM, (f"{slug} had no GPU claim ({held}{f'; queued: {queued}' if queued else ''}); "
                          "nothing was released. Check the slug: `fleet.py gpu status`")


def gpu_schedule(gpu: dict, now: datetime) -> list[tuple[dict, datetime]]:
    """Each queued claim with its estimated start, earliest first, by running promote()'s own
    choice forward from the holder's end: correctness claims go when the box frees, a timing claim
    when it fits in the night. An estimate from the claimed minutes, not a promise."""
    holder = gpu.get("holder")
    t = max(now, claim_end(holder)) if holder else now
    waiting = list(gpu.get("queue", []))
    out = []
    while waiting:
        i = pick_next(waiting, t)
        if i is None:  # only timing claims left, none fitting now: jump to the earliest night start
            t = min(next_timing_start(t, int(e["minutes"])) for e in waiting)
            continue
        entry = waiting.pop(i)
        out.append((entry, t))
        t = t + timedelta(minutes=int(entry["minutes"]))
    return out


def gpu_lines(gpu: dict, now: datetime) -> list[str]:
    holder = gpu.get("holder")
    lines = []
    if holder:
        left = int((claim_end(holder) - now).total_seconds() // 60)
        when = f"~{left} min left" if left >= 0 else f"OVERDUE by {-left} min"
        lines.append(f"holder {holder['slug']}: {holder['kind']}, {holder['minutes']} min from {holder['since']} ({when})")
    else:
        lines.append("holder: none (free)")
    for pos, (entry, start) in enumerate(gpu_schedule(gpu, now), start=1):
        lines.append(f"queue {pos}. {entry['slug']}: {entry['kind']}, {entry['minutes']} min, from ~{start:%Y-%m-%d %H:%M}")
    return lines


def gpu_events(prev: dict | None, cur: dict | None) -> list[str]:
    prev, cur = prev or empty_gpu(), cur or empty_gpu()
    ph, ch = prev.get("holder"), cur.get("holder")
    events = []
    prev_queued = {e["slug"] for e in prev.get("queue", [])}
    cur_queued = {e["slug"] for e in cur.get("queue", [])}
    same_holder = ph and ch and ph["slug"] == ch["slug"] and ph.get("since") == ch.get("since")
    if ph and not same_holder:
        events.append(f"gpu-released {ph['slug']} ({ph['kind']})")
    if ch and not same_holder:
        how = "gpu-promoted" if ch["slug"] in prev_queued or ch.get("queued_at") else "gpu-claimed"
        events.append(f"{how} {ch['slug']}: {ch['kind']}, {ch['minutes']} min")
    for slug in sorted(cur_queued - prev_queued):
        entry = next(e for e in cur["queue"] if e["slug"] == slug)
        events.append(f"gpu-queued {slug}: {entry['kind']}, {entry['minutes']} min")
    promoted = ch["slug"] if ch and not same_holder else None
    for slug in sorted(prev_queued - cur_queued - {promoted}):
        events.append(f"gpu-left-queue {slug}")
    return events


def gpu_standing(gpu: dict | None, now: datetime) -> list[str]:
    holder = (gpu or {}).get("holder")
    if holder and claim_end(holder) < now:
        over = int((now - claim_end(holder)).total_seconds() // 60)
        waiting = len((gpu or {}).get("queue", []))
        return [f"gpu-overdue {holder['slug']}: {holder['kind']} claim of {holder['minutes']} min is {over} min over"
                f"{f', {waiting} queued behind it' if waiting else ''}; ask it, or `fleet.py gpu release {holder['slug']}`"]
    return []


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


def standing_items(cur: dict, ledger: dict, now: datetime | None = None) -> list[str]:
    """What still needs someone right now, whether or not it changed."""
    items: list[str] = []
    for slug, tree in sorted(cur["worktrees"].items()):
        session = tree.get("session")
        if tree["status"] == "completed" and tree["kind"] != "detached":
            items.append(f"cleanup {slug}: completed ({tree.get('landed')}); /cleanup-worktree {slug}")
        if session and session.get("status") == "blocked":
            why = f" ({session['waiting_for']})" if session.get("waiting_for") else ""
            items.append(f"blocked {slug}: session '{session['name']}' waits on a prompt{why}; `claude attach {session.get('id') or session['name']}`")
        if tree["status"] == "incomplete-standby" and not session:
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
    items.extend(gpu_standing(ledger.get("gpu"), now or parse_time(cur["taken_at"])))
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
    for line in tree.wip_files:
        name = line[3:].strip().strip('"').split(" -> ")[-1]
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


def save(path: Path, data: dict) -> None:
    """Atomic replace. The temp name is the writer's own: every session's mod writes view.json,
    and two writers sharing one temp file moved each other's half-written file into place."""
    tmp = path.with_name(f"{path.name}.{os.getpid()}.{time.monotonic_ns()}.tmp")
    try:
        tmp.write_text(json.dumps(data, indent=2, sort_keys=True), encoding="utf-8")
        os.replace(tmp, path)
    finally:
        tmp.unlink(missing_ok=True)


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
    """Write the ledger, dropping a GPU state with no holder and no queue: a free box leaves no key."""
    if ledger.get("gpu") == empty_gpu():
        ledger.pop("gpu")
    save(fdir / "ledger.json", ledger)


def claude_exe() -> str:
    exe = shutil.which("claude")
    if not exe:
        raise RuntimeError("`claude` is not on PATH: cannot list or launch sessions")
    return exe


def sessions() -> list[dict]:
    """Every live session on this machine, interactive and background (`claude agents --json`)."""
    data = run_json([claude_exe(), "agents", "--json"])
    return data if isinstance(data, list) else []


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


PR_FIELDS = "number,title,url,isDraft,headRefName,headRefOid,mergeable,statusCheckRollup"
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


def gather_remote(base: str, repo: str, ledger: dict, prev: dict | None) -> dict:
    """The expensive half: git per worktree and GitHub. `status --max-age` reuses it."""
    trees = ws.list_worktrees(base)
    for tree in trees:
        ws.classify(tree, base, repo)

    snap: dict = {"taken_at": now_iso(), "base": base, "worktrees": {}, "prs": {}, "closed_prs": {}, "errors": []}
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

    for pr in run_json(["gh", "pr", "list", "--repo", repo, "--state", "open", "--limit", "50", "--json", PR_FIELDS]) or []:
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
        }
        entry["gate"], entry["gate_missing"] = gate_status(entry)
        snap["prs"][str(pr["number"])] = entry

    if prev:
        for num in prev.get("prs", {}).keys() - snap["prs"].keys():
            snap["closed_prs"][num] = pr_state(repo, int(num))

    merged: set[int] = set()
    for slug, hold in ledger.get("holds", {}).items():
        for n in hold.get("after_prs", []):
            if n not in merged and pr_state(repo, n) == "MERGED":
                merged.add(n)
    snap["ready_to_launch"] = sorted(
        slug for slug, hold in ledger.get("holds", {}).items()
        if hold_cleared(hold, merged) and snap["worktrees"].get(slug, {}).get("status") == "incomplete-standby"
    )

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
    paths = set()
    for slug, record in snap["worktrees"].items():
        paths.add(norm(record["path"]))
        record["session"] = session_record(by_cwd.get(norm(record["path"])))
        record["quiet_ticks"] = next_quiet_ticks((prev or {}).get("worktrees", {}).get(slug), record)
        record["session_state"] = session_label(record, ledger.get("holds", {}), slug)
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

def status_payload(prev: dict | None, cur: dict, ledger: dict, now: datetime) -> dict:
    """What `status --json` prints. Pure: test_fleet.py pins its keys."""
    return {
        "version": STATUS_JSON_VERSION,
        "now": now.isoformat(),
        "previous": (prev or {}).get("taken_at"),
        "events": diff_events(prev, cur),
        "standing": standing_items(cur, ledger, now),
        "sessions": session_lines(cur),
        "gpu": gpu_lines(cur.get("gpu") or empty_gpu(), now),
        "gpu_next": [{**entry, "start": start.isoformat()} for entry, start in gpu_schedule(cur.get("gpu") or empty_gpu(), now)],
        "snapshot": cur,
    }


def format_status(payload: dict) -> str:
    """The text the orchestrator reads. The header, EVENTS and STANDING are unchanged from before
    SESSIONS and GPU were added after them: a reader of the old output still finds its rows."""
    cur = payload["snapshot"]
    out = [f"fleet @ {cur['taken_at']}  (previous: {payload['previous'] or 'none'})  builds running: {cur['builds_running']}"]
    for title, rows, empty in (("EVENTS", payload["events"], "EVENTS: none (NO CHANGE)"),
                               ("STANDING", payload["standing"], "STANDING: none"),
                               ("SESSIONS", payload["sessions"], "SESSIONS: none"),
                               ("GPU", payload["gpu"], "GPU: none")):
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


def ledger_for_status(fdir: Path, now: datetime, no_save: bool) -> dict:
    """The ledger a status call shows. A queued claim waiting for a free box or for 23:00 is
    promoted here, not only by a release, but only by a saving call. `--no-save` (the olo-fleet
    mod's refresh, every session every 3 min) promotes a copy for display and never takes the
    ledger lock or writes the file (#1890): the mod never acts, and a busy lock cannot fail it."""
    if no_save:
        ledger = load_ledger(fdir)  # save() replaces the file atomically, so an unlocked read is whole
        promote(ledger.setdefault("gpu", empty_gpu()), now)
        return ledger
    with ledger_lock(fdir):
        ledger = load_ledger(fdir)
        if promote(ledger.setdefault("gpu", empty_gpu()), now):
            save_ledger(fdir, ledger)
    return ledger


@contextmanager
def view_refresh_lock(fdir: Path):
    """Yields True when this caller may gather the view, False when another refresh holds it.
    Non-blocking: when the shared view expires, every session's mod refresh arrives within the
    same minute, and before this lock each of them ran the full git + GitHub gather (#1890)."""
    with open(fdir / "view.lock", "a+b") as handle:
        won = _try_lock(handle)
        try:
            yield won
        finally:
            if won:
                _unlock(handle)


def gather_view(fdir: Path, base: str, repo: str, ledger: dict, prev: dict | None, max_age: int | None) -> dict:
    """The git/GitHub half of a status: a fresh-enough cached view, or one gather at a time.

    - `--max-age` (the mod): a cached view at most that old is reused. Past it, the caller that
      wins view.lock gathers and caches; a loser serves the stale view and says so. A loser with
      no view at all gathers itself rather than show nothing.
    - no `--max-age` (the orchestrator): always gathers, and a failure raises: a failing fleet.py
      is never a quiet tick. It caches the result only when no other refresh is writing.
    """
    cached = cached_view(fdir, max_age)
    if cached:
        return cached
    with view_refresh_lock(fdir) as won:
        if max_age and not won:
            stale = load_view(fdir)
            if stale.get("worktrees"):
                stale.setdefault("errors", []).append(
                    f"refresh already running elsewhere; showing the view from {stale.get('taken_at')}")
                return stale
        try:
            remote = gather_remote(base, repo, ledger, prev)
        except Exception as err:  # noqa: BLE001  (gh offline or unauthenticated, a git failure)
            if not max_age:
                raise
            stale = load_view(fdir)
            remote = stale if stale.get("worktrees") else local_worktrees(base)
            note = f"the view from {stale['taken_at']}" if stale.get("worktrees") else "worktrees from git only, no PRs"
            remote["errors"] = [f"git/GitHub half failed ({str(err).strip()[:200]}); showing {note}"]
            return remote
        if won:
            save(fdir / "view.json", remote)
        return remote


def cmd_status(args, base: str, repo: str) -> int:
    fdir = fleet_dir(base)
    now = local_now()
    ledger = ledger_for_status(fdir, now, args.no_save)
    prev = load(fdir / "snapshot.json", {}) or None
    remote = gather_view(fdir, base, repo, ledger, prev, args.max_age)
    cur = attach_local(remote, base, ledger, prev, sessions())
    payload = status_payload(prev, cur, ledger, now)
    if not args.no_save:
        save(fdir / "snapshot.json", cur)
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


def cmd_launch(args, base: str, repo: str) -> int:
    slug = args.slug
    trees = [t for t in ws.list_worktrees(base) if t.branch == f"feature/{slug}"]
    if not trees:
        print(f"refused: no worktree on feature/{slug}", file=sys.stderr)
        return 1
    tree = trees[0]
    ws.classify(tree, base, repo)
    if tree.status != "incomplete-standby":
        print(f"refused: {slug} is {tree.status}, not incomplete-standby ({'; '.join(tree.reasons)}). "
              "A started task is resumed, not relaunched: `claude --bg --resume <session-id>` from its worktree.",
              file=sys.stderr)
        return 1
    live = [s for s in sessions() if norm(s.get("cwd", "")) == norm(tree.path)]
    if live:
        print(f"refused: a session already runs there: {[s.get('name') for s in live]}", file=sys.stderr)
        return 1

    fdir = fleet_dir(base)
    ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
    hold = ledger.get("holds", {}).get(slug)
    if hold and not args.ignore_hold:
        merged = {n for n in hold.get("after_prs", []) if pr_state(repo, n) == "MERGED"}
        if not hold_cleared(hold, merged):
            print(f"refused: {slug} is held ({hold}); merged so far: {sorted(merged)}. "
                  "Pass --ignore-hold only on the user's word.", file=sys.stderr)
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
    goal = extract_goal((Path(base) / START_WORK_SKILL).read_text(encoding="utf-8"))
    if not goal:
        print(f"refused: could not find exactly one `/goal` line in {START_WORK_SKILL}", file=sys.stderr)
        return 1

    cmd = [claude_exe(), "--bg", "-n", slug, "--model", model, "--effort", effort, "--permission-mode", "auto", goal]
    print(f"launch {slug}: model {model}, effort {effort}, cwd {tree.path}")
    if args.dry_run:
        print("dry run: would also ensure MCP approval and run:", " ".join(cmd[1:-1]), "'<goal>'")
        return 0
    print(ensure_mcp_approval(base, Path(tree.path)))

    result = subprocess.run(cmd, cwd=tree.path, capture_output=True, text=True, encoding="utf-8", errors="replace")
    print(result.stdout.strip())
    session_id = parse_launch_id(result.stdout)
    if result.returncode != 0 or not session_id:
        print(f"launch failed (exit {result.returncode}): {result.stderr.strip()}", file=sys.stderr)
        return 1

    state = "?"
    deadline = time.monotonic() + LAUNCH_SETTLE_SECONDS
    while time.monotonic() < deadline:
        time.sleep(5)
        mine = [s for s in sessions() if (s.get("id") or "").startswith(session_id) or s.get("name") == slug]
        state = session_status(mine[0]) if mine else "not listed"
        if state in ("blocked", "busy"):
            break
    with ledger_lock(fdir):
        ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
        ledger.setdefault("launches", {})[slug] = {
            "session_id": session_id, "launched_at": now_iso(), "model": model, "effort": effort,
        }
        ledger.get("holds", {}).pop(slug, None)
        save(fdir / "ledger.json", ledger)
    print(f"session {session_id} state after launch: {state}")
    if state == "blocked":
        print(f"BLOCKED at startup: a dialog waits for a person. `claude attach {session_id}` to answer it.")
        return 2
    return 0


def cmd_hold(args, base: str, repo: str) -> int:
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
    print(f"held {args.slug}: {ledger['holds'][args.slug]}")
    return 0


def cmd_release(args, base: str, repo: str) -> int:
    fdir = fleet_dir(base)
    with ledger_lock(fdir):
        ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
        dropped = ledger.get("holds", {}).pop(args.slug, None)
        save(fdir / "ledger.json", ledger)
    print(f"released {args.slug}: {dropped}" if dropped else f"{args.slug} had no hold")
    return 0


def cmd_gpu(args, base: str, repo: str) -> int:
    fdir = fleet_dir(base)
    now = local_now()
    code, message = 0, None
    with ledger_lock(fdir):
        ledger = load(fdir / "ledger.json", {"holds": {}, "launches": {}})
        gpu = ledger.setdefault("gpu", empty_gpu())
        promoted = promote(gpu, now)
        if args.gpu_cmd == "claim":
            code, message = gpu_claim(gpu, args.slug, args.kind, args.minutes, now)
        elif args.gpu_cmd == "release":
            code, message = gpu_release(gpu, args.slug, now)
        if promoted or args.gpu_cmd in ("claim", "release"):
            save_ledger(fdir, ledger)
    if promoted:
        print(f"promoted: {promoted['slug']} now holds the GPU ({promoted['kind']})")
    if message:
        print(message, file=sys.stderr if code in (GPU_REFUSED, GPU_NO_CLAIM) else sys.stdout)
    if args.gpu_cmd in ("status", "queue"):
        lines = gpu_lines(gpu, now)
        for line in lines if args.gpu_cmd == "status" else lines[1:] or ["queue: empty"]:
            print(line)
        window = "open now" if timing_allowed(now) else f"opens {next_timing_start(now):%H:%M}"
        print(f"timing window: {TIMING_START_HOUR:02d}:00-{TIMING_END_HOUR:02d}:00 local, {window}")
    return code


def cmd_goal(args, base: str, repo: str) -> int:
    goal = extract_goal((Path(base) / START_WORK_SKILL).read_text(encoding="utf-8"))
    if not goal:
        print(f"no single /goal line in {START_WORK_SKILL}", file=sys.stderr)
        return 1
    print(goal)
    return 0


def main() -> int:
    # Claude's own output carries "·" and "❯"; a cp1252 Windows console would raise on print.
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(errors="replace")
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("status")
    p.add_argument("--json", action="store_true")
    p.add_argument("--no-save", action="store_true", help="do not replace the stored snapshot")
    p.add_argument("--max-age", type=int, metavar="SECONDS",
                   help="reuse the git/GitHub half of a view at most this old (the mod's refresh)")
    p = sub.add_parser("launch")
    p.add_argument("slug")
    p.add_argument("--dry-run", action="store_true")
    p.add_argument("--ignore-hold", action="store_true")
    p = sub.add_parser("hold")
    p.add_argument("slug")
    p.add_argument("--after-pr", type=int, nargs="+")
    p.add_argument("--note")
    p = sub.add_parser("release")
    p.add_argument("slug")
    sub.add_parser("goal")
    p = sub.add_parser("gpu", help="the GPU window: one holder, a queue, timing only 23:00-08:00 local")
    gsub = p.add_subparsers(dest="gpu_cmd", required=True)
    g = gsub.add_parser("claim")
    g.add_argument("slug")
    g.add_argument("--kind", choices=GPU_KINDS, required=True)
    g.add_argument("--minutes", type=int, required=True)
    g = gsub.add_parser("release")
    g.add_argument("slug")
    gsub.add_parser("status")
    gsub.add_parser("queue")
    args = parser.parse_args()
    if args.cmd == "gpu" and args.gpu_cmd == "claim" and args.minutes <= 0:
        parser.error("--minutes must be positive")

    base = ws.base_repo()
    repo = ws.owner_repo(base)
    handler = {"status": cmd_status, "launch": cmd_launch, "hold": cmd_hold, "release": cmd_release, "goal": cmd_goal,
               "gpu": cmd_gpu}
    return handler[args.cmd](args, base, repo)


if __name__ == "__main__":
    sys.exit(main())
