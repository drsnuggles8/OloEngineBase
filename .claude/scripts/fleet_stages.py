"""The staged task loop's decisions (#2048): STATE.md, stage launches per provider, the event
dispatcher, the three usage meters and the per-PR ledger rows.

A task runs as short sessions per stage instead of one long one (docs/process/task-loop.md):

  A  implement + verify       -> STATE.md (stage A, next B)
  B  review, read-only, by another provider than A -> FINDINGS.md
  C  fix the findings + open the PR, a fresh session -> STATE.md (stage C, next D)
  D  one short session per event: a CodeRabbit review or open-thread answer, red CI, a merge
     conflict, a GPU grant

No model waits: `fleet.py watch` runs `dispatch --apply`, which reads each worktree's STATE.md,
its PR and the ledger and starts the next session. Everything here is pure or takes its I/O as
arguments, so test_fleet_stages.py pins it offline; fleet.py does the calls.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path

import fleet_roster

STAGES = ("A", "B", "C", "D")
PROVIDERS = ("claude", "codex", "agy")
STATE_FILE = "STATE.md"
FINDINGS_FILE = "FINDINGS.md"
STATE_KEYS = ("stage", "status", "next", "head", "pr", "provider", "effort", "holds", "handoff")
STATE_EFFORTS = ("low", "medium", "high", "xhigh")
REQUIRED_KEYS = ("stage", "status", "next", "head")
STATUSES = ("working", "done", "blocked")
NEXTS = ("B", "C", "D", "done")
GOALS_FILE = Path("docs/process/stage-goals.md")

# Every model choice comes from the roster, .claude/fleet/models.json (#2099): each provider's default
# when HANDOVER.md names another provider, agy's fix / review / engine-review models (agy's names
# carry the effort), the stage-B review order and Claude's weekly review line, and each model's
# effort cap (Gemini at medium at most and Codex at high, the owner's rules).
_ROSTER: fleet_roster.Roster | None = None
_ROSTER_STAMP: tuple[int, int] | None = None  # the file's (mtime_ns, size) when _ROSTER was read


def roster_stamp() -> tuple[int, int] | None:
    try:
        info = fleet_roster.ROSTER_FILE.stat()
    except OSError:
        return None
    return info.st_mtime_ns, info.st_size


def roster() -> fleet_roster.Roster:
    """The roster, read once per process (the watcher re-reads it each pass: `refresh_roster`). An
    invalid roster raises RosterError (a ValueError) naming every problem: a launch is refused with
    it rather than guessing a model."""
    global _ROSTER, _ROSTER_STAMP
    if _ROSTER is None:
        stamp = roster_stamp()
        _ROSTER = fleet_roster.load_roster(fleet_roster.ROSTER_FILE)
        _ROSTER_STAMP = stamp
    return _ROSTER


def refresh_roster() -> None:
    """The watcher's pass reads the roster as the file is now: a model the owner stopped since the
    last pass is not launched by a process that read it before. An invalid file raises RosterError
    and leaves no roster loaded, so the pass and every launch after it are refused until it is
    fixed, never run on the approvals it replaced."""
    global _ROSTER
    if _ROSTER is None or roster_stamp() != _ROSTER_STAMP:
        _ROSTER = None
        roster()


def agy_role(stage: str, engine: bool = False) -> str:
    """The roster's agy role for a stage: B reviews (engine work: engine_review), the rest fix."""
    return ("engine_review" if engine else "review") if stage == "B" else "fix"


def agy_model(role: str, stage: str | None = None) -> str:
    """agy's model for `role`: fix, review or engine_review,
    as the roster's routing picks it (`Roster.pick`) for `stage` (default: B for a review role, C
    for fix)."""
    return roster().pick("agy", stage or ("C" if role == "fix" else "B"), role)[0]


ENGINE_PATH = re.compile(r"^(OloEngine/|OloEditor/assets/shaders/)")


def engine_work(paths: list[str]) -> bool:
    """The branch touches the engine (renderer included) or its shaders."""
    return any(ENGINE_PATH.match(p.replace("\\", "/")) for p in paths)

# A timing grant's first measurement starts within this many minutes of its ack (#2082).
TIMING_START_MINUTES = 2

# A provider whose meter reads at or over these is not launched into (dispatch defers it).
QUOTA_LIMITS = {"five_hour": 90.0, "weekly": 95.0}


# --- STATE.md ---------------------------------------------------------------------------------

def pr_number(value: str) -> int | None:
    """Accept an optional # and decimal digits. Bound conversion even with Python's digit limit off."""
    digits = value.strip().removeprefix("#")
    return int(digits) if len(digits) <= 20 and digits.isdecimal() else None


def parse_state(text: str) -> dict:
    """The `key: value` header of STATE.md: every such line before the first `## ` heading, keys
    from STATE_KEYS only. The sections below it are prose for the next session, never parsed."""
    out: dict = {}
    for line in text.splitlines():
        if line.startswith("## "):
            break
        match = re.match(r"^\s*([a-z_]+)\s*:\s*(.*?)\s*$", line)
        if match and match.group(1) in STATE_KEYS:
            out[match.group(1)] = match.group(2)
    if "pr" in out:
        out["pr"] = pr_number(out["pr"])
    return out


def effort_problem(value: str | None) -> str | None:
    if value and value not in STATE_EFFORTS:
        return f"effort `{value}` is not one of {', '.join(STATE_EFFORTS)}"
    return None


def state_problems(state: dict) -> list[str]:
    """What a stage must fix before the dispatcher can act on its STATE.md."""
    problems = [f"missing `{k}:`" for k in REQUIRED_KEYS if not state.get(k)]
    if state.get("stage") and state["stage"] not in STAGES:
        problems.append(f"stage `{state['stage']}` is not one of {', '.join(STAGES)}")
    if state.get("status") and state["status"] not in STATUSES:
        problems.append(f"status `{state['status']}` is not one of {', '.join(STATUSES)}")
    if state.get("next") and state["next"] not in NEXTS:
        problems.append(f"next `{state['next']}` is not one of {', '.join(NEXTS)}")
    if state.get("provider") and state["provider"] not in PROVIDERS:  # stage D runs on it
        problems.append(f"provider `{state['provider']}` is not one of {', '.join(PROVIDERS)}")
    if problem := effort_problem(state.get("effort")):
        problems.append(problem)
    if state.get("stage") in ("C", "D") and not state.get("pr") and not pre_pr_gpu_round(state):
        problems.append(f"stage {state['stage']} has no `pr:` number")
    if state.get("next") == "done" and holds_gpu_claim(state):
        problems.append("`next: done` while `holds:` names the GPU: its cells are still owed "
                        "(run them, or write `holds: none` with the reason)")
    return problems


def holds_gpu_claim(state: dict) -> bool:
    """STATE.md says the stage queued a GPU claim and owes the cells it runs (task-loop 2c)."""
    return "gpu" in (state.get("holds") or "")


def held_gpu_kind(state: dict) -> str | None:
    """The claim kind `holds:` names (`holds: gpu pc timing`), or None when it names none."""
    if not holds_gpu_claim(state):
        return None
    return next((w for w in re.split(r"[\s,;()]+", state.get("holds") or "") if w in ("timing", "correctness")), None)


def pre_pr_gpu_round(state: dict) -> bool:
    """A stage D that ran a GPU grant before the PR existed (task-loop 2c) and handed the loop back
    to the stage it interrupted: `next: B` or `C`, no PR yet. Any other stage D needs its PR."""
    return state.get("stage") == "D" and state.get("next") in ("B", "C")


def set_state(text: str, values: dict) -> str:
    """Replace or add header keys, keeping every other line. A new file gets a title line."""
    lines = text.splitlines() if text.strip() else ["# STATE", ""]
    end = next((i for i, line in enumerate(lines) if line.startswith("## ")), len(lines))
    done = set()
    for i in range(end):
        match = re.match(r"^\s*([a-z_]+)\s*:", lines[i])
        if match and match.group(1) in values:
            lines[i] = f"{match.group(1)}: {values[match.group(1)]}"
            done.add(match.group(1))
    insert = [f"{k}: {v}" for k, v in values.items() if k not in done]
    at = end
    while at > 0 and not lines[at - 1].strip():
        at -= 1
    lines[at:at] = insert
    return "\n".join(lines).rstrip() + "\n"


# --- goals --------------------------------------------------------------------------------------

def stage_goals(text: str) -> dict[str, str]:
    """`## A` ... `## D` sections of stage-goals.md -> the goal text of each, one paragraph."""
    goals: dict[str, str] = {}
    current = None
    for line in text.splitlines():
        match = re.match(r"^## ([A-D])\s*$", line)
        if match:
            current = match.group(1)
            goals[current] = ""
        elif current and line.strip() and not line.startswith("<!--"):
            goals[current] = (goals[current] + " " + line.strip()).strip()
        elif current and goals[current] and not line.strip():
            current = None  # the goal is the first paragraph; notes may follow
    return goals


NON_CLAUDE_PREAMBLE = (
    "This session runs in {tool}. {probe} Follow the manual duties in AGENTS.md (build only through build-lock.ps1, "
    "one target per call; never a bare git push, always `git push -u origin feature/{slug}`; pre-commit by "
    "hand before each commit; no merge, no issue closing, no force push). Never post `@coderabbitai review` "
    "and never resolve review threads. Act on any MESSAGE FROM THE ORCHESTRATOR SESSION.\n\n"
)


ORCHESTRATOR_MESSAGE_PREFIX = "\n\nMessage from the orchestrator: "


def goal_text(goals: dict[str, str], stage: str, provider: str, slug: str, event: str | None = None,
              head: str | None = None, *, handoff: str | None = None,
              loop_doc: str | None = None) -> str:
    """The prompt a stage session starts with. Claude gets it as a `/goal` (the evaluator keeps the
    session going until the stage's exit condition) except stage B, a one-shot `claude -p`. `head`
    (B and C) is the commit the run is recorded for: B reviews it and C fixes its findings, even if
    HEAD moves after the launch. Stage D substitutes `event` into `{event}`; stages A-C append it
    after the stage body as `Message from the orchestrator: <event>`. `loop_doc`, when given,
    replaces `LOOP_DOC` in the stage body before `event` is substituted or appended."""
    if stage not in goals:
        raise ValueError(f"no `## {stage}` goal in {GOALS_FILE}")
    body = goals[stage].replace("{slug}", slug)
    if "{head}" in body:
        if not head:
            raise ValueError(f"a stage {stage} session needs the head it is recorded for")
        body = body.replace("{head}", head)
    if stage != "B":
        if not handoff or "{handoff}" not in body:
            raise ValueError(f"stage {stage} needs a handoff ID in its goal")
        body = body.replace("{handoff}", handoff)
    if loop_doc is not None:
        body = body.replace(LOOP_DOC, loop_doc)
    if stage == "D":
        if not event:
            raise ValueError("a stage D session needs its event")
        if "{event}" not in body:
            raise ValueError(f"stage D goal in {GOALS_FILE} has no `{{event}}` placeholder")
        body = body.replace("{event}", event)
    elif event is not None:
        note = event.strip()
        if not note:
            raise ValueError(f"stage {stage} --event cannot be empty")
        body = f"{body}{ORCHESTRATOR_MESSAGE_PREFIX}{note}"
    if goal_length(body) > GOAL_LIMIT:
        # Every goal must also be a valid Claude `/goal`, whichever provider runs it: a launch with a
        # longer one starts a session that refuses it and idles (four GPU rounds, 2026-12-18/19).
        raise ValueError(f"the stage {stage} goal is {goal_length(body)} characters; Claude Code's /goal takes at most "
                         f"{GOAL_LIMIT}. Shorten the event (a long instruction belongs in {LOOP_DOC})")
    if provider == "claude":
        return body if stage == "B" else f"/goal {body}"
    tool = {"codex": "Codex", "agy": "Antigravity"}[provider]
    probe = ("Run the Phase 0 probe as AGENTS.md requires. The trusted Codex hook adapter must refuse it "
             "(docs/agent-rules/codex-hook-adapter.md). Stop if that check fails." if provider == "codex" else
             "Skip the Phase 0 mod probe. Antigravity has no olo-* hooks.")
    return NON_CLAUDE_PREAMBLE.format(tool=tool, probe=probe, slug=slug) + body


LOOP_DOC = "docs/process/task-loop.md"
GRANT_ROUND = "The GPU grant round"  # task-loop.md's `###` section a grant round's event points to
GOAL_LIMIT = 4000  # Claude Code refuses a longer `/goal` condition ("Goal condition is limited to 4000 characters")
GOAL_REFUSED = "Goal condition is limited"


def goal_length(text: str) -> int:
    """The length Claude Code (JavaScript) measures: UTF-16 code units, two for a character
    outside the Basic Multilingual Plane, where Python's len() counts one."""
    return len(text.encode("utf-16-le")) // 2


def grant_round_ref(doc: str = LOOP_DOC) -> str:
    return f'"{GRANT_ROUND}" in {doc}'


def grant_doc_for(event: str | None, worktree_doc: str | None, script_doc: str) -> str | None:
    """A worktree based on a master older than the grant-round section: point a grant event at
    the script checkout's task-loop.md, which has it, instead of a copy without the branches."""
    if not event or worktree_doc is not None and f"\n### {GRANT_ROUND}\n" in worktree_doc:
        return event
    return event.replace(grant_round_ref(), grant_round_ref(script_doc))


def goal_outcome(transcript_lines: list[str]) -> tuple[bool | None, str]:
    """What Claude Code last answered a `/goal` in the session, from its transcript: (True, "") when
    it set the goal, (False, its answer) when it refused it, (None, "") when no answer is there yet.
    The last answer counts: a session resumed with a shorter `/goal` after a refusal works on."""
    outcome: tuple[bool | None, str] = (None, "")
    for line in transcript_lines:
        if '"goal"' not in line and GOAL_REFUSED not in line:
            continue
        try:
            entry = json.loads(line)
        except ValueError:
            continue
        run = entry.get("commandRun") if isinstance(entry, dict) else None
        content = entry.get("content") if isinstance(entry, dict) else None
        if not isinstance(content, str):
            continue
        answer = re.sub(r"</?local-command-std(?:out|err)>", "", content).strip()
        if isinstance(run, dict) and run.get("command") == "goal":
            outcome = (True, "") if answer.startswith("Goal set") else (False, answer)
        elif GOAL_REFUSED in answer:
            outcome = (False, answer)
    return outcome


def run_findings(run_base: str) -> str:
    return run_base + ".findings.md"


def loop_doc_for(goal: str, worktree_doc: str | None, script_doc: str) -> str:
    """A worktree based on a master older than the staged loop has a task-loop.md without
    `## The stages`: point its goal at the loop document that goes with these goals (the running
    script's checkout) instead of one that does not describe the stage it is told to follow."""
    if worktree_doc is not None and "\n## The stages" in worktree_doc:
        return goal
    head, sep, tail = goal.partition(ORCHESTRATOR_MESSAGE_PREFIX)
    return head.replace(LOOP_DOC, script_doc) + sep + tail


# --- providers ----------------------------------------------------------------------------------

@dataclass
class ReviewChoice:
    provider: str | None  # None: no provider may take the review now, A's own included
    model: str | None     # agy's model, whose pool was checked; None for Claude and Codex (stage_model decides)
    skipped: list[str]    # each candidate passed over, and why, in the order tried
    same_provider: bool = False  # every other provider was passed over: a fresh session on A's provider


SAME_PROVIDER_REVIEW = (
    "The cross-provider review was replaced (owner, 2026-12-18): no provider other than stage A's ({a}) could "
    "take it ({skipped}), so this review runs as a fresh {a} session that did not write the code. Begin your "
    "findings file with the line `{line}` Stage C copies that line into the PR body.")


def same_provider_line(a_provider: str, skipped: list[str]) -> str:
    """The line a same-provider stage B's findings open with: fleet.py records it on the run and
    puts it at the top of the findings when they are published, if the reviewer left it out."""
    return (f"Cross-provider review replaced: a fresh {a_provider} session reviewed; passed over: "
            f"{'; '.join(skipped) or 'none recorded'}.")


def same_provider_note(a_provider: str, skipped: list[str]) -> str:
    """The message a same-provider stage B's goal carries, naming what was passed over and why."""
    return SAME_PROVIDER_REVIEW.format(a=a_provider, skipped="; ".join(skipped) or "none recorded",
                                       line=same_provider_line(a_provider, skipped))


def with_disclosure(findings: str, line: str) -> str:
    """`findings` opening with `line`: unchanged when its first non-empty line is already it."""
    first = next((x.strip() for x in findings.splitlines() if x.strip()), "")
    return findings if first.strip("`") == line else f"{line}\n\n{findings}"


def review_block(provider: str, meter: "Meter | None") -> str | None:
    """Why `meter`'s provider may not take a review now, or None. An unread meter does not block.
    A review goes to the Claude plan only under the roster's `claude_weekly_max`: the plan also
    carries the orchestrator and every Claude stage until the weekly reset (owner, 2026-12-14)."""
    if not meter:
        return None
    if meter.over():
        return (f"{meter.name} is over its quota line (5h {_pct(meter.used('five_hour'))}, "
                f"week {_pct(meter.used('weekly'))})")
    weekly = meter.used("weekly") or 0
    line = roster().review_claude_weekly_max
    if provider == "claude" and weekly >= line:
        return f"claude's weekly use {weekly:g} % is at or over the review line {line:g} %"
    return None


def _pct(value: float | None) -> str:
    return "?" if value is None else f"{value:g} %"


def review_choice(a_provider: str, meters: dict[str, "Meter"], installed: set[str], engine: bool = False,
                  preferred: str | None = None) -> ReviewChoice:
    """Stage B runs on another provider than stage A: the watcher's `--b-provider` first when it is
    not A's; then Claude work -> agy, then Codex; Codex or agy work -> Claude, then the third one.
    A candidate is taken when it is installed and under its quota lines (Claude also under the
    roster's review line). agy has one meter per model pool, so each of its review models is
    tried, the one this work calls for first (engine work: Opus in agy's Claude pool; else Neon in
    its Gemini pool): a full Claude pool leaves Neon (#2082). The order and the models are the
    roster's. Every candidate passed over is named in `skipped`, so a deferral says why each one
    could not take it.

    When every other provider is passed over, the review runs on A's own provider, as a fresh
    session (owner, 2026-12-18): installed and under its quota line (the Claude review line does not
    apply to it), `same_provider` set. It defers only when A's provider cannot take it either."""
    order = list(roster().review_order[a_provider])
    if preferred in order:
        order.remove(preferred)
        order.insert(0, preferred)
    skipped: list[str] = []
    for provider in order:
        if provider not in installed:
            skipped.append(f"{provider} is not installed")
            continue
        review, engine_review = agy_model("review"), agy_model("engine_review")
        models = ((engine_review, review) if engine else (review, engine_review)) if provider == "agy" else (None,)
        for model in models:
            why = review_block(provider, meters.get(meter_for(provider, model)))
            if not why:
                return ReviewChoice(provider, model, skipped)
            skipped.append(f"{provider}{f' {model}' if model else ''}: {why}")
    if a_provider not in installed:
        return ReviewChoice(None, None, skipped + [f"{a_provider} (stage A's, the fallback) is not installed"])
    review, engine_review = agy_model("review"), agy_model("engine_review")
    models = ((engine_review, review) if engine else (review, engine_review)) if a_provider == "agy" else (None,)
    fallback = []
    for model in models:
        meter = meters.get(meter_for(a_provider, model))
        if not (meter and meter.over()):
            return ReviewChoice(a_provider, model, skipped, same_provider=True)
        fallback.append(f"{a_provider}{f' {model}' if model else ''} (stage A's, the fallback): {meter.name} is "
                        "over its quota line")
    return ReviewChoice(None, None, skipped + fallback)


def model_family(provider: str, model: str | None) -> str:
    """The model family that wrote or reviews something: Claude Code is Claude, Codex is GPT, and an
    agy model by its id (agy's Opus pool is Claude, its Gemini pool Gemini)."""
    if provider == "agy":
        model = model or roster().default("agy", "fix")[0]
        return "claude" if model.startswith("claude-") else "codex" if model.startswith("gpt-") else "gemini"
    return provider


def fix_review_choice(author: str, author_model: str | None, meters: dict[str, "Meter"],
                      installed: set[str], unread: dict[str, str] | None = None) -> ReviewChoice:
    """Who reviews a fix diff before its push (task-loop 5c): another model family than the one
    that wrote the fix, on a pool under its quota line (owner, 2026-12-19: a C round's review ran on
    Neon with agy's Gemini pool at its line). The candidates are the roster's review order from the
    author's provider, with agy's review and engine-review models before Codex when the author's own
    provider is agy; each is refused when its family is the author's or `review_block` blocks it.
    Unlike stage B, a pool with no reading in `meters` is refused too, naming its error from
    `unread` when there is one: under the line is a reading, not a guess.
    With every candidate passed over, a fresh session on the author's provider reviews, as for stage
    B (owner, 2026-12-18), while its pool reads under its line: `same_provider` set. On agy that is
    the fix's own model when the roster lets it review (approved, listed for stage B), else one of
    agy's review, engine-review and fix models that is."""
    unread = unread or {}
    family = model_family(author, author_model)
    providers = list(roster().review_order[author])
    if author == "agy":  # its other family's pool, before Codex (owner, 2026-12-23)
        providers.insert(providers.index("codex") if "codex" in providers else len(providers), author)
    skipped: list[str] = []

    def no_reading(name: str) -> str | None:
        meter = meters.get(name)
        if meter is None:
            return f"its quota meter {name} has no reading ({unread.get(name) or 'none gathered'})"
        if meter.used("five_hour") is None and meter.used("weekly") is None:
            return f"its quota meter {name} has no reading (neither window read)"
        return None

    def block(provider: str, model: str | None) -> str | None:
        name = meter_for(provider, model)
        return no_reading(name) or review_block(provider, meters[name])

    for provider in providers:
        if provider not in installed:
            skipped.append(f"{provider} is not installed")
            continue
        for model in (agy_model("review"), agy_model("engine_review")) if provider == "agy" else (None,):
            label = f"{provider}{f' {model}' if model else ''}"
            if model_family(provider, model) == family:
                skipped.append(f"{label}: the same model family ({family}) as the fix")
                continue
            why = block(provider, model)
            if not why:
                return ReviewChoice(provider, model, skipped)
            skipped.append(f"{label}: {why}")
    if author not in installed:
        return ReviewChoice(None, None, skipped + [f"{author} (the fix's own provider, the fallback) is not installed"])
    fallback = []
    for model in _own_provider_reviewers(author, author_model, fallback):
        label = f"{author}{f' {model}' if model else ''} (the fix's own provider, the fallback)"
        name = meter_for(author, model)
        meter = meters.get(name)
        if why := no_reading(name):
            fallback.append(f"{label}: {why}")
        elif meter.over():
            fallback.append(f"{label}: {meter.name} is over its quota line")
        else:
            return ReviewChoice(author, model, skipped + fallback, same_provider=True)
    return ReviewChoice(None, None, skipped + fallback)


def _own_provider_reviewers(author: str, author_model: str | None, refused: list[str]) -> list[str | None]:
    """The models a same-provider fix review may run on `author`: Claude and Codex take the
    roster's stage-B pick (None); agy the fix's own model when the roster lets it review, then
    agy's review, engine-review and fix models that may. Each one refused is named in `refused`."""
    if author != "agy":
        return [None]
    out: list[str | None] = []
    for model in dict.fromkeys(m for m in (author_model, agy_model("review"), agy_model("engine_review"),
                                           agy_model("fix")) if m):
        entry, level = roster().find("agy", model)
        why = "it is not in the roster" if entry is None else roster().fits(entry, "B", level)
        if why:
            refused.append(f"agy {model} (the fix's own provider, the fallback): {why}")
        else:
            out.append(model)
    return out


def handover_worker(text: str) -> tuple[str, str, str | None] | None:
    """HANDOVER.md's model line -> (provider, model, effort): `**Opus 5.5, effort high**` is
    Claude; `Astra 6.3, effort xhigh` Codex (gpt-6.3-astra); `**Gemini 4 Carbon, high**` agy
    (gemini-4-carbon-high, the effort is part of agy's model name), and a Gemini family with no
    version number too (`Gemini Helium, medium`: gemini-helium-medium). The bold is optional: a
    non-Claude HANDOVER leaves it off so the whole-loop `launch` does not read it as Claude's.
    The line under *Recommended model + effort* wins over a model named anywhere else."""
    section = re.search(r"^##\s*Recommended model.*?$(.*?)(?=^##\s|\Z)", text, re.IGNORECASE | re.MULTILINE | re.DOTALL)
    match = re.search(r"(?:^|\*\*|\n)\s*(Opus|Sonnet|Haiku|Fable|Astra|Sol|Gemini(?:\s+\d+(?:\.\d+)?)?\s+[A-Za-z]\w*)\s*(\d+(?:\.\d+)?)?\s*,"
                      r"\s*(?:effort\s+)?(low|medium|high|xhigh|max)\b", section.group(1) if section else text, re.IGNORECASE)
    if not match:
        return None
    family, version, effort = match.group(1), match.group(2), match.group(3).lower()
    lower = family.lower()
    if lower.startswith("gemini"):
        return "agy", "-".join(lower.split()) + f"-{effort}", None
    if lower in ("astra", "sol"):
        if version:
            return "codex", f"gpt-{version}-{lower}", effort
        default = roster().default("codex")[0]  # `Astra, effort high`: the roster's Codex default, if it is an Astra
        return ("codex", default, effort) if default.endswith(f"-{lower}") else None
    if not version:
        return None
    return "claude", f"claude-{lower}-{version.replace('.', '-')}", effort


def stage_pick(stage: str, provider: str, handover: tuple[str, str, str | None] | None,
               model: str | None = None, effort: str | None = None,
               a_run: dict | None = None, engine: bool = False, *,
               state_effort: str | None = None) -> tuple[str, str | None, str]:
    """(model, effort, where the model came from: explicit, a_run, handover or roster).
    Explicit arguments win. Outside B, apply STATE.md's effort before considering A's recorded run
    on this provider. Fall back to the matching HANDOVER.md line or the roster's defaults. Claude
    requires a model when the handover has no recommendation."""
    if problem := effort_problem(state_effort):
        raise ValueError(f"STATE.md: {problem}")
    if stage != "B":
        effort = effort or state_effort or None
    if model:
        return model, effort, "explicit"
    if a_run and stage != "B" and a_run.get("provider") == provider and a_run.get("model"):
        return a_run["model"], effort or a_run.get("effort"), "a_run"
    if handover and handover[0] == provider:
        return handover[1], effort or handover[2], "handover"
    if provider == "claude" and not handover:  # as `launch` does: never guess a worker's model without the line
        raise ValueError("no `**<Model> <ver>, effort <level>**` line in HANDOVER.md: pass --model")
    if provider == "agy":
        return agy_model(agy_role(stage, engine), stage), effort, "roster"
    default, default_effort, _ = roster().pick(provider, stage)
    return default, effort or default_effort, "roster"


def stage_model(stage: str, provider: str, handover: tuple[str, str, str | None] | None,
                model: str | None = None, effort: str | None = None,
                a_run: dict | None = None, engine: bool = False, *, state_effort: str | None = None) -> tuple[str, str | None]:
    """stage_pick's (model, effort), unchecked: what a stage would ask for."""
    return stage_pick(stage, provider, handover, model, effort, a_run, engine, state_effort=state_effort)[:2]


def launch_model(stage: str, provider: str, handover: tuple[str, str, str | None] | None,
                 model: str | None = None, effort: str | None = None,
                 a_run: dict | None = None, engine: bool = False, *,
                 state_effort: str | None = None) -> tuple[str, str | None, list[str]]:
    """(model, effort, notes) a stage launches with, checked against the roster (#2099): an id
    the roster does not list, or a stopped model, named by `--model` or HANDOVER.md is refused
    (RosterError, a ValueError naming the roster). A model inherited from A's recorded run gives way
    to HANDOVER.md's line or the roster's default, with a note, when it is stopped, a trial model
    (it runs only when named by hand: `--model` or HANDOVER.md) or not listed for this stage. Claude
    and Codex always get an effort: none chosen is the roster's default for the provider (an empty
    one would leave Codex at its profile's, above the cap): the routing pick's effort when the model
    is the pick's, else the roster's default. A roster fallback the routing changed (`Roster.pick`:
    the cheapest measured model that does good enough, owner 2026-12-19) carries a note. The effort
    is then lowered to the model's cap (Gemini medium, Codex high), with a note per change."""
    picked, chosen, source = stage_pick(stage, provider, handover, model, effort, a_run, engine, state_effort=state_effort)
    notes: list[str] = []
    try:
        entry = roster().check(provider, picked)
        if source == "a_run" and entry.status != "approved":
            raise fleet_roster.RosterError(f"{picked} is a {entry.status} model, which runs only when named by hand")
        if source == "a_run" and stage not in entry.stages:
            raise fleet_roster.RosterError(f"the roster lists {picked} for stage {', '.join(entry.stages)} only")
    except fleet_roster.RosterError as err:
        if source != "a_run":
            raise
        notes.append(f"stage A's model is not inherited ({err}): falling back")
        picked, chosen, source = stage_pick(stage, provider, handover, None, effort, None, engine, state_effort=state_effort)
        roster().check(provider, picked)
    try:
        routed_model, routed_effort, routed = roster().pick(provider, stage,
                                                            agy_role(stage, engine) if provider == "agy" else None)
    except fleet_roster.RosterError:
        if source == "roster":
            raise
        # A model named by hand, HANDOVER.md or A's run does not need the roster to have one for
        # the stage (a trial's stage A); the pick only gives an unset effort, which falls back below.
        routed_model = routed_effort = routed = None
    if source == "roster" and routed:
        notes.append(routed)
    if chosen is None and provider != "agy":
        chosen = routed_effort if picked == routed_model else roster().default(provider)[1]
    picked, chosen, capped = roster().cap(provider, picked, chosen)
    return picked, chosen, notes + capped


def cap_effort(provider: str, model: str, effort: str | None) -> tuple[str, str | None, list[str]]:
    """`model` and `effort` lowered to the roster's cap for that model, with a note per change."""
    return roster().cap(provider, model, effort)


# Stage B on Claude, and a Claude fix-diff review (task-loop 5c): plan mode does not stop a shell
# command from writing (Anthropic's permission-modes page), so the session gets only read tools,
# enforced by Claude Code: no shell, no edit or write tool, no MCP server, and the user, project and
# local settings (their allow rules and hooks, the Stop hook's pre-commit run among them) not loaded.
# Anything outside the worktree it must read lives in the `--add-dir` directories.
CLAUDE_REVIEW_TOOLS = "Read,Grep,Glob"


def claude_read_only_args(dirs: list[str]) -> list[str]:
    """The flags that make a `claude -p` review read-only (owner, 2026-12-19)."""
    args = ["--restricted", "--strict-mcp-config", "--tools", CLAUDE_REVIEW_TOOLS, "--permission-mode", "dontAsk"]
    return args + (["--add-dir", *dirs] if dirs else [])


def review_pack_paths(run_base: str) -> dict[str, str]:
    """Where a read-only Claude review finds what it cannot run git or gh for."""
    return {"diff": run_base + ".diff", "files": run_base + ".files", "issues": run_base + ".issues.md"}


def review_pack_note(run_base: str, head: str, moved: bool, issues: list[int], issues_error: str | None) -> str:
    """What a read-only Claude stage B's goal adds: where the diff, the files at `head` (when the
    working tree has moved past it) and the issues' text are, since it has no shell."""
    paths = review_pack_paths(run_base)
    parts = [f"This review has no shell and no write tool (Claude Code enforces it: `--tools {CLAUDE_REVIEW_TOOLS}`, "
             f"`--restricted`), so do not try git or gh. `git diff origin/master...{head}` is in {paths['diff']}."]
    if moved:
        parts.append(f"The working tree has moved past {head}: every file the diff changes, a later commit "
                     f"changed or an uncommitted edit changed, as it is at {head}, is under {paths['files']} (one missing there did not exist at "
                     f"{head}); read the working tree only for the other files.")
    else:
        parts.append(f"The working tree is at {head}: read and search the files there.")
    if issues_error:
        parts.append(f"The issue text could not be fetched ({issues_error}): judge the spec from HANDOVER.md and "
                     "say so at the top of your findings.")
    elif issues:
        parts.append(f"The issues HANDOVER.md's title names ({', '.join(f'#{n}' for n in issues)}), with their "
                     f"comments, are in {paths['issues']}.")
    else:
        parts.append("HANDOVER.md's title names no issue: judge the spec from HANDOVER.md.")
    return " ".join(parts)


def handover_issues(text: str) -> list[int]:
    """The issue numbers in HANDOVER.md's title line (`# <title> (#2099), ... (#2100)`)."""
    first = next((line for line in text.splitlines() if line.startswith("# ")), "")
    return [int(n) for n in dict.fromkeys(re.findall(r"#(\d+)", first))]


@dataclass
class LaunchCommand:
    argv: list[str]
    stdin: str | None = None      # a file fed to stdin (the goal), or None
    stdout: str | None = None     # where stdout goes (FINDINGS.md for a review), or None
    stderr: str | None = None
    background: bool = False      # `claude --bg`: the CLI detaches itself, run it and parse its id
    session_id: str | None = None
    notes: list[str] = field(default_factory=list)


def launch_command(provider: str, stage: str, slug: str, worktree: str, model: str, effort: str | None,
                   goal: str, run_base: str, exes: dict[str, str], session_uuid: str | None = None) -> LaunchCommand:
    """The process one stage session runs as. `run_base` is `<fleet dir>/runs/<slug>-<stage>-<n>`:
    the goal, the log and the error log sit beside it. Stage B never writes the worktree: Codex runs
    read-only and writes its last message to `<run_base>.findings.md`, agy runs in plan mode and
    Claude with read tools only (`claude_read_only_args`; the runs directory added for its review
    pack), each with stdout redirected there. The dispatcher copies nonempty findings to the worktree's
    FINDINGS.md only after the review runner records a successful exit."""
    findings = run_findings(run_base)
    goal_file = run_base + ".goal.txt"
    if provider == "claude":
        if stage != "B":
            return LaunchCommand([exes["claude"], "--bg", "-n", f"{slug}" if stage == "A" else f"{slug}-{stage}",
                                  "--model", model, "--effort", effort or "high", "--permission-mode", "auto", goal],
                                 background=True)
        return LaunchCommand([exes["claude"], "-p", "--model", model, "--effort", effort or "high",
                              *claude_read_only_args([os.path.dirname(run_base)]), "--output-format", "text"]
                             + (["--session-id", session_uuid] if session_uuid else []),
                             stdin=goal_file, stdout=findings, stderr=run_base + ".err.log", session_id=session_uuid)
    if provider == "codex":
        argv = [exes["codex"], "exec", "-C", worktree, "-m", model]
        if effort:
            argv += ["-c", f"model_reasoning_effort={effort}"]
        if stage == "B":
            argv += ["-s", "read-only", "--output-last-message", findings]
        else:
            argv += ["-s", "danger-full-access"]  # git push and gh need the network (the fleet's Astra runs)
        return LaunchCommand(argv + ["-"], stdin=goal_file, stdout=run_base + ".log", stderr=run_base + ".err.log")
    if provider == "agy":
        argv = [exes["agy"], "--dangerously-skip-permissions", "--model", model]
        if effort:
            argv += ["--effort", effort]
        if stage == "B":
            return LaunchCommand(argv + ["--mode", "plan", "--output-format", "text"], stdin=goal_file,
                                 stdout=findings, stderr=run_base + ".err.log")
        # No -p: print mode reads the prompt from stdin; `-p=` with stdin gives "empty prompt".
        return LaunchCommand(argv + ["--output-format", "stream-json"], stdin=goal_file,
                             stdout=run_base + ".log", stderr=run_base + ".err.log")
    raise ValueError(f"unknown provider {provider!r}")


# --- the dispatcher -----------------------------------------------------------------------------

@dataclass
class Decision:
    slug: str
    action: str                   # launch | advance (B finished: mark it, then C) | wait | report
    stage: str | None = None
    events: list[str] = field(default_factory=list)  # event keys this launch handles
    text: str = ""                # the event prose a stage D goal carries, or the report line


def failed_items(pr: dict, names: list[str] | None = None) -> list[str]:
    """The failed checks (or `names`) as sorted `name@startedAt` items, the identity a red-CI event
    is keyed on. A re-run of a failed job (fleet.py ci rerun-infra, `gh run rerun`) starts a new
    check, so a second failure at the same head is a new item. Only failed items (or items with no
    conclusion) count: a cancelled, stale or green item sharing the name (one job name in two
    workflows) adds none. A failed name the rollup cannot place, and an item with no start time,
    is `name@`: the same name failing twice without a time is one item."""
    failed = set((pr.get("checks") or {}).get("failed") or [] if names is None else names)
    items, placed = set(), set()
    for item in pr.get("rollup") or []:
        name = item.get("name") or item.get("context")
        if name in failed and (item.get("conclusion") or item.get("state") or "").upper() in NOT_A_CANCEL | {""}:
            items.add(f"{name}@{item.get('startedAt') or ''}")
            placed.add(name)
    return sorted(items | {f"{name}@" for name in failed - placed})


def ci_key(head: str, items: list[str]) -> str:
    """A red-CI event key: the head and its failed items as a JSON list, so no check name can
    split into two items (`linux|sonar` is one name, not `linux` and `sonar`)."""
    return f"ci:{head}:" + json.dumps(items, separators=(",", ":"))


def new_failures(items: list[str], handled: set[str], head: str) -> bool:
    """Some failed item at this head is in no handled `ci:` key of the head. Keying on the items
    and not on a newest time: a re-run that passes drops its item and leaves only handled ones, and
    a new failure (a later re-run, or a check that was green) brings an item no round saw. A key in
    another form (an older ledger's `ci:<head>:<time>`) covers nothing: at most one extra round."""
    prefix = f"ci:{head}:"
    seen: set[str] = set()
    for key in handled:
        if key.startswith(prefix):
            try:
                listed = json.loads(key[len(prefix):])
            except ValueError:
                continue
            if isinstance(listed, list):
                seen.update(i for i in listed if isinstance(i, str))
    return bool(set(items) - seen)


NOT_A_CANCEL = {"FAILURE", "ERROR", "TIMED_OUT", "STARTUP_FAILURE", "ACTION_REQUIRED"}  # a failure a session triages


def cancelled_checks(pr: dict) -> tuple[list[str], list[str]]:
    """The failed checks the rollup says were CANCELLED, and the run ids to re-run them. A cancel
    is not a failure: no code fixes it, and `ci rerun-infra` does not see it (it reads failed logs),
    so it is reported for a person or the orchestrator to re-run instead of starting a session.
    A failed name the rollup cannot place keeps counting as failed, and so does a name shared by a
    cancelled item and a failed one (one job name in two workflows)."""
    failed = set((pr.get("checks") or {}).get("failed") or [])
    items = [(item.get("name") or item.get("context"), item) for item in pr.get("rollup") or []]
    really = {name for name, item in items
              if (item.get("conclusion") or item.get("state") or "").upper() in NOT_A_CANCEL}
    names, runs = [], []
    for name, item in items:
        if name in failed and name not in really and (item.get("conclusion") or "").upper() == "CANCELLED":
            if name not in names:
                names.append(name)
            match = re.search(r"/actions/runs/(\d+)/", item.get("detailsUrl") or "")
            if match and match.group(1) not in runs:
                runs.append(match.group(1))
    return names, runs


def gpu_event(gpu_grant: str | None, holds_gpu: bool, return_to: str | None = None,
              claim: str = "<claim>", has_pr: bool = True, owner: str | None = None,
              kind: str | None = None, start: bool = False) -> list[tuple[str, str]]:
    """A granted GPU claim for a worktree whose STATE.md holds for it. `claim` is the claim's own
    slug, which `gpu release` takes (a side claim `<slug>-check --for <slug>` is not the worktree's
    slug); `owner` is the worktree's slug, which a side claim queued again keeps with `--for`.
    `return_to` is the stage (B or C) the claim interrupted (A queues a claim, task-loop 2c, or an
    open PR sent back to B): that session runs the cells and hands the loop back to it. `has_pr`
    says whether it may push: before the PR it commits and pushes nothing.

    The dispatcher read the grant from a ledger a `gpu release` may have changed since, so the
    session confirms it before any cell runs: `gpu ack --grant` checks the claim under lock, and the
    claim's `gpu status --no-ack` line must carry this grant's own ID (`grant <grant>`: a claim of
    the same slug released and granted again is another grant, with its own round), no reservation
    and no WAITING (builds that started before the grant still run). Every `gpu extend` and `gpu
    release` names the grant (`--grant`) and the requeue `--after-grant`, so none of them acts on a
    replacement grant of the same slug that took over between the round's own commands. A claim it
    cannot use is queued again the 2c way by the session itself, not handed to a person; the round's
    other events are handled either way.

    `kind` is the claim kind `holds:` names, else the held claim's own kind in the ledger; the
    requeue names it. A timing grant is for measuring only (#2082: #2059's
    worker spent 25+ min of a 120-min grant linking the editor): the round checks its prebuilt
    binaries with `gpu ready`, starts measuring within TIMING_START_MINUTES, and never compiles or
    links inside it; a binary that needs a build releases the grant and queues it again with
    `--ready` once built.

    `start` (#2158): a timing claim whose clock starts with `gpu start`, which freezes the builds and
    takes the ack's place; the round checks its binaries first, while builds still run. False for a
    claim of an older worktree, whose fleet.py and task-loop.md have only the ack.

    The event carries only what is particular to this grant (the claim, the grant and the round's
    ack, release and requeue commands, filled in); the branches are task-loop.md's GRANT_ROUND
    section, so the D goal stays under GOAL_LIMIT."""
    if not (gpu_grant and holds_gpu):
        return []
    side = f" --for {owner}" if owner and owner != claim else ""
    ready = " --ready <the binaries its status line names>" if kind == "timing" else ""
    requeue_kind = kind or "<the kind `holds:` names>"
    g = gpu_grant
    release = f"`fleet.py gpu release {claim} --grant {g}`"
    # The branches live in task-loop.md: with them inline the goal ran to ~6450 characters and
    # Claude Code's /goal refused it (GOAL_LIMIT), so four grant rounds started idle.
    text = (f"your GPU claim `{claim}` on the owner's PC is granted (grant `{g}`): run {grant_round_ref()} "
            f"with {'start' if start else 'ack'} `fleet.py gpu {'start' if start else 'ack'} {claim} --grant {g}`, release {release}, requeue `fleet.py gpu claim "
            f"{claim}{side} --on pc --kind {requeue_kind} --minutes <N>{ready} --after-grant {g}`")
    if start:
        text += (f". Timing grant: `fleet.py gpu ready` on its binaries first, then the start (up to 10 min; it freezes "
                 f"the builds and starts the clock), then measure within {TIMING_START_MINUTES} minutes and build nothing")
    elif kind == "timing":
        text += (f". Timing grant: measure only, with binaries `fleet.py gpu ready` passes, from within "
                 f"{TIMING_START_MINUTES} minutes of the ack")
    if return_to and has_pr:
        text += f". Push once and write `next: {return_to}` (the stage this claim interrupted)"
    elif return_to:
        text += f". No PR yet: commit, do not push, and write `next: {return_to}` (the stage this claim interrupted)"
    return [(f"gpu:{gpu_grant}", text)]


def newest_open_reply(threads: list[dict], bots: set[str], since: str | None) -> str | None:
    """The newest time CodeRabbit answered someone on a thread it leaves open: an unresolved thread
    whose last comment is the bot's and an earlier one is not (a thread holding only the review's own
    comment is the review event, not a reply). Only answers at or after `since`, the start of the
    newest round told to work the threads (`thread_round_start`): an older one was there for it. The reviews API carries these
    replies as empty reviews, which `review_times` drops, so without this a "not addressed" answer
    to a round's fix would wait for the next full review."""
    floor = datetime.fromisoformat(since.replace("Z", "+00:00")) if since else None
    newest = None
    for thread in threads:
        comments = [c for c in ((thread.get("comments") or {}).get("nodes") or []) if c.get("createdAt")]
        if thread.get("isResolved") or len(comments) < 2:
            continue
        authors = [(c.get("author") or {}).get("login") for c in comments]
        if authors[-1] not in bots or all(a in bots for a in authors[:-1]):
            continue
        at = comments[-1]["createdAt"]
        if floor and datetime.fromisoformat(at.replace("Z", "+00:00")) < floor:
            continue
        newest = max(newest or at, at)
    return newest


# Rounds told to read the open threads. A person's `launch --stage D --event` (a `manual:` key) is
# not counted: its goal may be about anything, and counting it would move the floor past an answer
# it never read. The cost of leaving it out is at most one extra D round for an answer it did read.
THREAD_EVENTS = ("review", "reply")


def thread_round_start(runs: list[dict]) -> str | None:
    """When the newest round that was told to work the review threads started: the floor for
    `newest_open_reply`. A red-CI, conflict or GPU round in between is not told about threads, so an
    answer that came before it is still unread."""
    return next((r.get("started") for r in reversed(runs)
                 if any(k.split(":", 1)[0] in THREAD_EVENTS for k in r.get("events") or [])), None)


EVENT_NAMES = 240  # characters of check names a CI event lists: the D goal must stay under GOAL_LIMIT


EVENT_BUDGET = 1500  # characters of event text one D round carries (GoalLimitTest: the D body plus this fits)


def fit_events(events: list[tuple[str, str]], budget: int = EVENT_BUDGET) -> list[tuple[str, str]]:
    """The events one D round takes, in their order, within `budget` characters joined: a GPU grant
    always (its box idles meanwhile), the rest while they fit. One left out stays unhandled, so the
    next pass starts a round for it: a goal over GOAL_LIMIT would start no round at all."""
    first = [e for e in events if e[0].startswith("gpu:")]
    kept = list(first)
    for event in events:
        if event not in first and goal_length("; ".join(t for _, t in [*kept, event])) <= budget:
            kept.append(event)
    return [e for e in events if e in kept]


def some(names: list[str], budget: int = EVENT_NAMES) -> str:
    """The names that fit in `budget` characters (always the first); the session reads the rest
    from `gh pr checks`."""
    shown: list[str] = []
    for name in names:
        if shown and len(", ".join([*shown, name])) > budget:
            break
        shown.append(name)
    more = len(names) - len(shown)
    return ", ".join(shown) + (f" and {more} more (`gh pr checks`)" if more > 0 else "")


def pr_events(pr: dict, newest_review: str | None, gpu_grant: str | None, holds_gpu: bool, handled: set[str],
              newest_reply: str | None = None, claim: str = "<claim>",
              owner: str | None = None, kind: str | None = None, start: bool = False) -> list[tuple[str, str]]:
    """The not-yet-handled events on a PR, as (key, prose). A red-CI event waits for every check to
    be terminal (task-loop 5a: a complete picture, one push); a CodeRabbit round, a CodeRabbit answer
    that leaves its thread open (`newest_open_reply`) and a conflict go at once (a push of review
    fixes does not wait for running CI). The closing gate never comes while STATE.md holds for a
    GPU claim: the cells it owes come first, through the grant."""
    out: list[tuple[str, str]] = []
    head = (pr.get("head") or "")[:12]
    if pr.get("mergeable") == "CONFLICTING":
        out.append((f"conflict:{head}", "the PR conflicts with master: merge origin/master (never rebase), rebuild, "
                                        "re-run the touched tests, push"))
    threads = pr.get("threads") or 0
    if newest_review and threads:
        out.append((f"review:{newest_review}", f"CodeRabbit reviewed at {newest_review}; {threads} unresolved review "
                                               "thread(s): fix or rebut each (task-loop 5e), push once"))
    if newest_reply and threads:
        out.append((f"reply:{newest_reply}", f"CodeRabbit answered a reply at {newest_reply} and left the thread "
                                             f"open ({threads} unresolved): read its follow-up, then fix or rebut "
                                             "(task-loop 5e), push once"))
    checks = pr.get("checks") or {}
    cancelled, _ = cancelled_checks(pr)
    failed = [n for n in checks.get("failed") or [] if n not in cancelled]
    items = failed_items(pr, failed)
    if failed and not checks.get("pending") and new_failures(items, handled, head):
        also = f" (cancelled, not failed: {some(cancelled, EVENT_NAMES // 3)})" if cancelled else ""
        out.append((ci_key(head, items), f"every check is terminal at {head} and these failed: {some(failed)}{also}. "
                                  "Classify each with the ci-triage agent or its manual equivalent (task-loop 5b) "
                                  "before touching code"))
    out += gpu_event(gpu_grant, holds_gpu, claim=claim, owner=owner, kind=kind, start=start)
    if pr.get("gate") and not out and not holds_gpu:
        # The happy path: green, MERGEABLE, no open thread. Someone still owes Phase 6 items 4-7
        # (re-review, matrix, bug accounting, design validation) and Phase 7, then `next: done`.
        out.append((f"gate:{head}", f"the machine half of the Phase 6 gate holds at {head} (MERGEABLE, every check "
                                    "SUCCESS, 0 unresolved threads): confirm items 4-7 on the PR body, post the "
                                    "self-review comment and run Phase 7 if the live gate still holds. Recheck "
                                    "items 1-3 before setting `next: done`. Otherwise keep `next: D`"))
    return [(k, t) for k, t in out if k not in handled]


def decide(slug: str, state: dict | None, *, held: bool, live: bool, findings_ready: bool = False,
           pr: dict | None, newest_review: str | None, gpu_grant: str | None, handled: set[str],
           quota_ok: bool = True, interrupted: str | None = None, newest_reply: str | None = None,
           gpu_claim: str | None = None, gpu_pending: str | None = None, gpu_problem: str | None = None,
           gpu_kind: str | None = None, gpu_start: bool = False) -> Decision:
    """What the dispatcher does for one worktree on the staged loop. Stage A is launched by the
    orchestrator (`launch --stage A`, under its capacity rule); this picks B, C and D. It never
    launches into a worktree with a live stage session, a hold, an unreadable STATE.md or a provider
    over its quota line, and never twice for the same event key. `interrupted` names a stage run
    that ended without writing its STATE.md (`interrupted_run`): it is reported, not relaunched.

    GPU: `gpu_grant` is a usable grant of this worktree's claim `gpu_claim`; `gpu_pending` says why
    a claim it has is not usable yet (queued, or held while earlier builds drain); `gpu_problem` is
    a claim a person must reschedule (its window ended before its round ran); `gpu_kind` is the
    held claim's kind in the ledger, which the grant's goal follows when `holds:` names no kind
    (`holds: gpu pc` for a timing claim still gets the timing-only rules and the `--ready` requeue);
    `gpu_start`: its clock starts with `gpu start` (gpu_event). A claim queued before
    the PR lets B and C go on (its grant interrupts them, task-loop 2c); after the PR it holds the
    closing gate off."""
    if live:
        return Decision(slug, "wait", text="a stage session is running")
    if held:
        return Decision(slug, "wait", text="held")
    if not state:
        if "stage:A" in handled:
            return Decision(slug, "report", text="stage A ended without writing STATE.md: read its log")
        return Decision(slug, "wait", text="no STATE.md")  # not on the staged loop
    problems = state_problems(state)
    if problems:
        return Decision(slug, "report", text="STATE.md: " + "; ".join(problems))
    if state["status"] == "blocked":
        return Decision(slug, "report", text=f"stage {state['stage']} is blocked: a person reads STATE.md")
    if interrupted:
        return Decision(slug, "report", text=interrupted)
    if state["status"] == "working":
        return Decision(slug, "report", text=f"stage {state['stage']} ended without finishing (no live session, "
                                             "status working): read its log before relaunching")
    head = state["head"][:12]
    nxt = state["next"]
    gpu = holds_gpu_claim(state)
    claim = gpu_claim or slug
    kind = held_gpu_kind(state) or gpu_kind
    if gpu and gpu_problem:
        return Decision(slug, "report", text=gpu_problem)
    if nxt != "done" and (nxt != "D" or not pr):  # a claim queued before the PR: its grant goes first
        # and hands back to B or C; an A that wrote `next: D` before any PR exists goes back to B.
        early = [e for e in gpu_event(gpu_grant, gpu, nxt if nxt in ("B", "C") else "B", claim, has_pr=bool(pr),
                                      owner=slug, kind=kind, start=gpu_start)
                 if e[0] not in handled]
        if early:
            return _gated(Decision(slug, "launch", "D", [k for k, _ in early], early[0][1]), quota_ok)
    if nxt == "B":
        if findings_ready and f"stage:B:{head}" in handled:  # this head's review wrote them
            return Decision(slug, "advance", "C", text="FINDINGS.md written: stage B done")
        return _gated(Decision(slug, "launch", "B", [f"stage:B:{head}"], "stage A done"), quota_ok, handled)
    if nxt == "C":
        if not findings_ready:  # a round (a GPU round's commit) or a person moved HEAD past the reviewed head
            return _gated(Decision(slug, "launch", "B", [f"stage:B:{head}"], f"no stage B review of {head} wrote "
                                   "findings: review this head before C fixes them"), quota_ok, handled)
        return _gated(Decision(slug, "launch", "C", [f"stage:C:{head}"], "review findings ready"), quota_ok, handled)
    if nxt == "done":
        return Decision(slug, "wait", text="done: the Phase 6 gate was met; merging is the owner's")
    if not pr:
        return Decision(slug, "report", text=f"next {nxt} but no open PR for the branch")
    if pr.get("gate") and not gpu:
        # A cached green view may predate a push to the same PR. STATE.md can use an abbreviated SHA.
        viewed = pr.get("head") or ""
        if len(state["head"]) < 12 or not viewed.startswith(state["head"]):
            return Decision(slug, "report", text=f"stale PR view at {viewed or 'unknown head'}, STATE.md names "
                                                 f"{state['head']}. Wait for a fresh view before closing")
    events = fit_events(pr_events(pr, newest_review, gpu_grant, gpu, handled, newest_reply, claim, owner=slug,
                                  kind=kind, start=gpu_start))
    if not events:
        if gpu and not gpu_grant and not gpu_pending:
            return Decision(slug, "report", text="STATE.md holds for a GPU claim the ledger does not have: queue "
                                                 "it again (`fleet.py gpu claim`), or write `holds: none` with the reason")
        checks = pr.get("checks") or {}
        cancelled, runs = cancelled_checks(pr)
        if cancelled and not checks.get("pending"):
            # Any real failure beside the cancellations already had its event.
            qualifier = ", none failed" if set(checks.get("failed") or []) <= set(cancelled) else ""
            rerun = "; ".join(f"`gh run rerun --failed {r}`" for r in runs) or "`gh run rerun --failed <run>`"
            return Decision(slug, "report", text=f"checks cancelled at {(pr.get('head') or '')[:12]}{qualifier}: {', '.join(cancelled)}. "
                                                 f"No session is launched for a cancel: re-run them ({rerun}) "
                                                 "once whoever cancelled them is done, or push")
        return Decision(slug, "wait", text="no new event" + (f"; GPU claim {gpu_pending}" if gpu and gpu_pending else ""))
    return _gated(Decision(slug, "launch", "D", [k for k, _ in events], "; ".join(t for _, t in events)), quota_ok)


def _gated(decision: Decision, quota_ok: bool, handled: set[str] | None = None) -> Decision:
    if handled and all(k in handled for k in decision.events):
        return Decision(decision.slug, "report", text=f"stage {decision.stage} was already launched for "
                                                      f"{', '.join(decision.events)} and did not finish its STATE.md")
    if not quota_ok:
        return Decision(decision.slug, "wait", decision.stage, decision.events, "deferred: provider over its quota line")
    return decision


# --- usage meters -------------------------------------------------------------------------------

@dataclass
class Meter:
    name: str
    five_hour: float | None = None   # percent used
    five_hour_reset: str | None = None
    weekly: float | None = None
    weekly_reset: str | None = None
    as_of: str | None = None
    error: str | None = None
    five_hour_reset_at: float | None = None  # epoch seconds: a reading taken before it is stale after it
    weekly_reset_at: float | None = None

    def used(self, window: str, now: float | None = None) -> float | None:
        """Percent used in `five_hour` or `weekly`, 0 once that window's reset has passed: a meter is
        only refreshed by a session on that provider, and a stale reading over the line would keep
        the dispatcher from ever starting one."""
        reset = getattr(self, f"{window}_reset_at")
        if reset and (now if now is not None else datetime.now(timezone.utc).timestamp()) >= reset:
            return 0.0
        return getattr(self, window)

    def over(self, now: float | None = None) -> bool:
        return any((self.used(w, now) or 0) >= limit for w, limit in QUOTA_LIMITS.items())


def _epoch(value) -> str | None:
    if not isinstance(value, (int, float)) or value <= 0:
        return None
    return datetime.fromtimestamp(value, timezone.utc).astimezone().strftime("%a %H:%M")


def claude_meter(data: dict | None) -> Meter:
    """`~/.claude/usage-latest.json`, written by the owner's status line from Claude Code's
    rate_limits: {saved_at, rate_limits: {five_hour: {used_percentage, resets_at}, seven_day: ...}}."""
    if not data:
        return Meter("claude", error="no ~/.claude/usage-latest.json (the status line writes it)")
    limits = data.get("rate_limits") or {}
    five, week = limits.get("five_hour") or {}, limits.get("seven_day") or {}
    return Meter("claude", five.get("used_percentage"), _epoch(five.get("resets_at")),
                 week.get("used_percentage"), _epoch(week.get("resets_at")), _epoch(data.get("saved_at")),
                 five_hour_reset_at=five.get("resets_at"), weekly_reset_at=week.get("resets_at"))


RATE_LIMITS = re.compile(r'"rate_limits"\s*:\s*\{')  # a non-null object; Codex writes it compact


def codex_meter(lines: list[str]) -> Meter:
    """The newest `rate_limits` with a window in Codex session logs (`~/.codex/sessions/**/*.jsonl`):
    windows by length, 300 min = five-hour, 10080 min = weekly. Codex also logs other limits with
    both windows null (`limit_id: "premium"`, the credits): those are no reading. Taken as one, the
    meter read empty, so under its line, while the weekly window stood at 100 % (2026-12-19)."""
    for line in reversed(lines):
        if not RATE_LIMITS.search(line):
            continue
        try:
            event = json.loads(line)
        except ValueError:
            continue
        limits = (event.get("payload") or {}).get("rate_limits") or {}
        if not any(isinstance(limits.get(k), dict) for k in ("primary", "secondary")):
            continue
        meter = Meter("codex", as_of=_iso_local(event.get("timestamp")))
        for window in (limits.get("primary"), limits.get("secondary")):
            if not window:
                continue
            key = "weekly" if window.get("window_minutes", 0) >= 7 * 24 * 60 else "five_hour"
            setattr(meter, key, window.get("used_percent"))
            setattr(meter, f"{key}_reset", _epoch(window.get("resets_at")))
            setattr(meter, f"{key}_reset_at", window.get("resets_at"))
        return meter
    return Meter("codex", error="no rate_limits in the newest Codex session logs")


def _iso_epoch(value: str | None) -> float | None:
    try:
        return datetime.fromisoformat((value or "").replace("Z", "+00:00")).timestamp()
    except ValueError:
        return None


def _iso_local(value: str | None) -> str | None:
    try:
        return datetime.fromisoformat((value or "").replace("Z", "+00:00")).astimezone().strftime("%a %H:%M")
    except ValueError:
        return None


AGY_POOLS = {"Gemini Models": "agy-gemini", "Claude and GPT models": "agy-claude"}


def agy_meters(text: str) -> list[Meter]:
    """`agy usage`: tab-separated `<pool>\\t<Weekly|Five Hour> Limit Remaining\\t<n>%\\t<reset>`.
    It reports what REMAINS; a meter shows what is used, so 100 - n."""
    meters = {name: Meter(name) for name in AGY_POOLS.values()}
    seen = False
    for line in text.splitlines():
        parts = [p.strip() for p in line.split("\t")]
        if len(parts) < 3 or parts[0] not in AGY_POOLS or not parts[2].endswith("%"):
            continue
        try:
            used = 100.0 - float(parts[2].rstrip("%"))
        except ValueError:
            continue
        seen = True
        meter = meters[AGY_POOLS[parts[0]]]
        reset = parts[3] if len(parts) > 3 and parts[3] else None
        key = "weekly" if parts[1].startswith("Weekly") else "five_hour" if parts[1].startswith("Five Hour") else None
        if key:
            setattr(meter, key, used)
            setattr(meter, f"{key}_reset", _iso_local(reset))
            setattr(meter, f"{key}_reset_at", _iso_epoch(reset))
    if not seen:
        return [Meter(name, error="`agy usage` printed no pool lines") for name in AGY_POOLS.values()]
    return list(meters.values())


def meter_for(provider: str, model: str | None) -> str:
    """The quota pool a launch draws on: the roster's `meter` for the model."""
    return roster().meter(provider, model)


def usage_table(meters: list[Meter]) -> str:
    def pct(v):
        return "?" if v is None else f"{v:g}%"
    rows = [f"{'meter':12}{'5h used':>9}  {'5h resets':10}{'week used':>10}  {'week resets':12}as of"]
    for m in meters:
        if m.error:
            rows.append(f"{m.name:12}{'?':>9}  {'':10}{'?':>10}  {'':12}{m.error}")
            continue
        flag = "  OVER" if m.over() else ""
        if any(getattr(m, w) != m.used(w) for w in QUOTA_LIMITS):
            flag += "  (a window reset since this reading: counted as 0)"
        rows.append(f"{m.name:12}{pct(m.five_hour):>9}  {m.five_hour_reset or '-':10}{pct(m.weekly):>10}  "
                    f"{m.weekly_reset or '-':12}{m.as_of or '?'}{flag}")
    return "\n".join(rows)


# --- the per-PR ledger --------------------------------------------------------------------------

UNIT_WEIGHTS = {"input_tokens": 1.0, "cache_creation_input_tokens": 1.25, "cache_read_input_tokens": 0.1, "output_tokens": 5.0}


def claude_units(lines: list[str]) -> float:
    """A Claude Code transcript's cost in input-token equivalents at list-price ratios (input 1,
    cache write 1.25, cache read 0.1, output 5). Streamed chunks share a message id and repeat the
    usage: count each id once, with its last usage."""
    by_id: dict[str, dict] = {}
    for line in lines:
        try:
            event = json.loads(line)
        except ValueError:
            continue
        message = event.get("message") or {}
        if event.get("type") != "assistant" or "usage" not in message:
            continue
        by_id[message.get("id") or str(len(by_id))] = message["usage"]
    return sum(sum(u.get(k, 0) * w for k, w in UNIT_WEIGHTS.items()) for u in by_id.values())


def codex_tokens(lines: list[str]) -> dict | None:
    """The last `total_token_usage` in a Codex session log."""
    for line in reversed(lines):
        if '"total_token_usage"' not in line:
            continue
        try:
            info = (json.loads(line).get("payload") or {}).get("info") or {}
        except ValueError:
            continue
        if info.get("total_token_usage"):
            return info["total_token_usage"]
    return None


def stage_rows(runs: list[dict]) -> list[str]:
    """One line per stage session of a worktree, from the ledger's `stages` list."""
    rows = [f"{'stage':6}{'provider':9}{'model':26}{'effort':8}{'wall h':>7}  {'tokens':>14}  {'quota':>12}  events"]
    for run in runs:
        wall = "running"
        if run.get("ended"):
            wall = f"{(_ts(run['ended']) - _ts(run['started'])).total_seconds() / 3600:.2f}"
        delta = quota_delta(run.get("usage_before"), run.get("usage_after"), run.get("meter"))
        rows.append(f"{run['stage']:6}{run['provider']:9}{(run.get('model') or '?')[:25]:26}{(run.get('effort') or '-'):8}"
                    f"{wall:>7}  {run.get('tokens') or '?':>14}  {delta:>12}  {', '.join(run.get('events') or [])}")
    return rows


def quota_delta(before: dict | None, after: dict | None, meter: str | None) -> str:
    """The weekly percentage points the stage's meter moved while it ran (other sessions on the same
    meter move it too: a ceiling, not a measurement)."""
    if not (before and after and meter and before.get(meter) is not None and after.get(meter) is not None):
        return "?"
    return f"{after[meter] - before[meter]:+.1f} pt wk"


def add_fix_review(ledger: dict, slug: str, head: str, text: str, at: str) -> dict:
    """Record a fix session's pre-push review of its own diff (task-loop 5c) in the ledger's
    `fix_reviews`, one entry per push: what the session and the other model found and fixed.
    The text is the session's own summary; empty text is refused."""
    if not text.strip():
        raise ValueError("--fix-review needs the result, e.g. \"self: 1, <other model's id>: 2, fixed: 3\"")
    entry = {"at": at, "head": head[:12], "text": text.strip()}
    ledger.setdefault("fix_reviews", {}).setdefault(slug, []).append(entry)
    return entry


def fix_review_rows(entries: list[dict]) -> list[str]:
    return [f"fix review {e.get('head', '?')} ({e.get('at', '?')}): {e.get('text', '')}" for e in entries]


def review_density(threads: int, changed_lines: int) -> str:
    if not changed_lines:
        return "?"
    return f"{threads / (changed_lines / 1000):.1f}"


def _ts(value: str) -> datetime:
    return datetime.fromisoformat(value.replace("Z", "+00:00"))


def state_stamp(data: bytes, mtime_ns: int) -> str:
    """What identifies one write of STATE.md: its mtime in nanoseconds and a hash of its bytes. A
    launch records it (`state_before`); a different stamp later means the file was written since."""
    return f"{mtime_ns}:{hashlib.sha256(data).hexdigest()[:16]}"


def handed_over(run: dict, state: dict | None, state_mtime: float | None, stamp: str | None) -> bool:
    """Only this run's terminal marker completes it. For launches before markers, keep the old
    stamp or mtime check so an upgrade does not strand a worker already running."""
    if not state or state.get("stage") != run.get("stage"):
        return False
    if "handoff" in run:
        return bool(run["handoff"]) and state.get("handoff") == run["handoff"] and state.get("status") in ("done", "blocked")
    if "state_before" in run:
        return stamp is not None and stamp != run["state_before"]
    if state_mtime is None or not run.get("started"):
        return False
    return state_mtime >= datetime.fromisoformat(run["started"]).timestamp()


def interrupted_run(runs: list[dict], state: dict | None, state_mtime: float | None,
                    stamp: str | None = None) -> str | None:
    """The newest stage run, if it ended without handing over (`handed_over`): a background stage
    (A, C, D) that left STATE.md unwritten since its launch or naming another stage. Its events stay
    handled, so without this the dispatcher would wait on a round that never finished. Stage B
    writes no STATE.md: `decide` sees a missing FINDINGS.md through its handled event."""
    last = runs[-1] if runs else None
    if not last or not last.get("ended") or last.get("stage") == "B" or not last.get("started"):
        return None
    if handed_over(last, state, state_mtime, stamp):
        return None
    if "handoff" in last:
        return (f"stage {last['stage']} ended without its terminal STATE.md handoff: read its log, then "
                "relaunch it (stage D: with the same --event)")
    return (f"stage {last['stage']} ({', '.join(last.get('events') or []) or 'no event'}) ended without writing "
            f"STATE.md: read its log, then relaunch it (stage D: with the same --event) or write its STATE.md by hand "
            f"with `stage: {last['stage']}`")


def next_run_index(runs: list[dict], stage: str) -> int:
    return 1 + sum(1 for r in runs if r.get("stage") == stage)


def local_appdata_agy() -> str | None:
    root = os.environ.get("LOCALAPPDATA")
    if not root:
        return None
    path = Path(root) / "agy" / "bin" / "agy.exe"
    return str(path) if path.is_file() else None
