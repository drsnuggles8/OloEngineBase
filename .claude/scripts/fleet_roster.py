"""The fleet's model roster (#2099): which models the fleet may launch, on which provider and quota
pool, at which effort, for which stages and work, and what each costs.

The roster is `.claude/fleet/models.json`; this module parses and validates it and answers the
questions fleet_stages.py and fleet.py ask: a provider's default model, the stage-B review order,
the effort cap, and whether a model may run at all. No model name is hard-coded outside the
roster and the tests.

    status   approved: the fleet may pick it (defaults and fallbacks pick only approved models)
             trial:    runs only when named by hand (`launch --model`, HANDOVER.md), for the trial
                       procedure in docs/process/model-guidelines.md
             stopped:  never runs; `since` and `reason` say who stopped it and why

agy names carry the effort in the model id (`gemini-4-neon-medium`): such an entry has
`effort_in_id: true`, its `id` is the stem, and its `efforts` are the suffixes agy offers.

Routing (owner, 2026-12-19): "stick with the most efficient models that still do good enough".
`Roster.pick` gives a stage the cheapest model and effort by measured quota per worker-hour on the
default's pool, among the approved models listed for the stage and its kind of work, at efforts up
to the cap, leaving out every effort the owner marked `not_good_enough`. The declared default is the
choice until another candidate has a measured rate below it. A default that may not run the stage
(agy's `fix` default for stage A: its Opus pool is listed for B, C and D) gives way to the first
approved model the roster lists for the stage, with a note; none at all is a RosterError.
"""

from __future__ import annotations

import json
import math
import re
from dataclasses import dataclass, field
from datetime import datetime
from pathlib import Path

ROSTER_FILE = Path(__file__).resolve().parents[1] / "fleet" / "models.json"
ROSTER_NAME = ".claude/fleet/models.json"
VERSION = 1
PROVIDERS = ("claude", "codex", "agy")
METERS = {"claude": ("claude",), "codex": ("codex",), "agy": ("agy-gemini", "agy-claude")}
EFFORTS = ("low", "medium", "high", "xhigh", "max")
STATUSES = ("approved", "trial", "stopped")
STAGES = ("A", "B", "C", "D")
WORK = ("implement", "review", "fix", "ui", "engine", "docs")
AGY_ROLES = ("fix", "review", "engine_review")  # agy's defaults: a fix stage, a review, a review of engine work
DATE = re.compile(r"^\d{4}-\d{2}-\d{2}$")
STAGE_WORK = {"A": "implement", "B": "review", "C": "fix", "D": "fix"}  # the kind of work a stage does
MIN_RATE_SAMPLES = 3  # a usage row with fewer runs is not yet a rate the routing compares
USAGE_DIGITS = 6  # stored measurements keep this many decimals: a 0.12-h run rounded to 2 is 4 % off


class RosterError(ValueError):
    """The roster file is invalid, or a model it names may not run."""


@dataclass(frozen=True)
class Model:
    id: str
    provider: str
    name: str
    meter: str
    efforts: tuple[str, ...]
    effort_cap: str | None
    effort_in_id: bool
    status: str
    since: str
    reason: str
    stages: tuple[str, ...]
    work: tuple[str, ...]
    guidelines: tuple[dict, ...] = ()
    usage: dict = field(default_factory=dict)
    not_good_enough: dict = field(default_factory=dict)  # effort -> the owner's note: routing never picks it

    def ids(self) -> list[str]:
        """Every id the provider's CLI knows this entry by."""
        return [f"{self.id}-{e}" for e in self.efforts] if self.effort_in_id else [self.id]


def effort_rank(effort: str) -> int:
    return EFFORTS.index(effort)


@dataclass
class Roster:
    models: list[Model]
    defaults: dict
    review_order: dict[str, tuple[str, ...]]
    review_claude_weekly_max: float
    updated: str
    path: str = ROSTER_NAME

    def find(self, provider: str, model_id: str) -> tuple[Model | None, str | None]:
        """(entry, the effort the id carries) for a provider's model id; (None, None) when unknown."""
        for m in self.models:
            if m.provider != provider:
                continue
            if not m.effort_in_id and m.id == model_id:
                return m, None
            if m.effort_in_id and model_id.startswith(m.id + "-") and model_id[len(m.id) + 1:] in m.efforts:
                return m, model_id[len(m.id) + 1:]
        return None, None

    def check(self, provider: str, model_id: str) -> Model:
        """The entry a launch of `model_id` on `provider` runs as. Raises RosterError, naming the
        roster, for an id it does not list and for a stopped model."""
        m, _ = self.find(provider, model_id)
        if m is None:
            known = ", ".join(i for x in self.models if x.provider == provider and x.status != "stopped" for i in x.ids())
            raise RosterError(f"model {model_id} on {provider} is not in the roster ({self.path}): add it with "
                              f"status trial to try it, or pick one it lists ({known})")
        if m.status == "stopped":
            raise RosterError(f"model {model_id} on {provider} is stopped in the roster ({self.path}) since "
                              f"{m.since}: {m.reason}")
        return m

    def default(self, provider: str, role: str | None = None) -> tuple[str, str | None]:
        """(model id, effort) the roster names for `provider`; agy by role (AGY_ROLES), with the
        effort inside the id."""
        d = self.defaults[provider]
        if provider == "agy":
            return d[role or "fix"], None
        return d["model"], d["effort"]

    def rate(self, m: Model, effort: str | None, stage: str | None = None) -> float | None:
        """Measured quota per worker-hour of `m` at `effort` (the ceiling every row has): over the
        runs of `stage` when given (`pct_per_run / wall_h_per_run` of its stage row), else over all
        its runs (`pct_per_hour`). None below MIN_RATE_SAMPLES runs. Rates compare only within one
        pool, and a stage's rate only with the same stage's: a review hour is not an implement hour."""
        row = ((m.usage or {}).get("by_effort") or {}).get(effort or "")
        if not isinstance(row, dict):
            return None
        if stage is not None:
            part = (row.get("stages") or {}).get(stage)
            if not isinstance(part, dict) or (part.get("runs") or 0) < MIN_RATE_SAMPLES:
                return None
            pct, hours = part.get("pct_per_run"), part.get("wall_h_per_run")
            ok = isinstance(pct, (int, float)) and isinstance(hours, (int, float)) and hours > 0
            return float(pct) / float(hours) if ok else None
        if (row.get("samples") or 0) < MIN_RATE_SAMPLES:
            return None
        value = row.get("pct_per_hour")
        return float(value) if isinstance(value, (int, float)) else None

    def fits(self, m: Model, stage: str, effort: str | None) -> str | None:
        """Why `m` at `effort` may not run `stage` by the roster, or None: it must be approved,
        listed for the stage and its work (STAGE_WORK), and the effort one of its own, up to its cap
        and not marked `not_good_enough`."""
        if m.status != "approved":
            return f"it is {m.status}"
        if stage not in m.stages or STAGE_WORK.get(stage, "") not in m.work:
            return f"it is not listed for stage {stage} ({STAGE_WORK.get(stage, '?')})"
        if effort is not None:
            if effort not in m.efforts or (m.effort_cap and effort_rank(effort) > effort_rank(m.effort_cap)):
                return f"effort {effort} is not allowed for it (cap {m.effort_cap})"
            if effort in m.not_good_enough:
                return f"the owner marked effort {effort} not_good_enough: {m.not_good_enough[effort]}"
        return None

    def stand_in(self, provider: str, stage: str, base: Model, level: str | None) -> tuple[Model, str | None]:
        """(entry, effort) that runs `stage` on `provider` when the default `base` may not: the first
        approved model the roster lists for it, on the default's pool first, at the default's effort
        when that fits, else the highest one up to its cap that the owner did not mark. Raises
        RosterError when none fits."""
        ordered = sorted((m for m in self.models if m.provider == provider), key=lambda m: m.meter != base.meter)
        for m in ordered:
            for e in ([level] if level else []) + sorted(m.efforts, key=effort_rank, reverse=True):
                if not self.fits(m, stage, e):
                    return m, e
        raise RosterError(f"no approved {provider} model in the roster ({self.path}) may run stage {stage} "
                          f"({STAGE_WORK.get(stage, '?')}): add one, or name a model by hand")

    def pick(self, provider: str, stage: str, role: str | None = None) -> tuple[str, str | None, str | None]:
        """(model id, effort, note) the routing principle gives `stage` on `provider` (agy by
        role): the declared default, unless an approved model listed for the stage and its work
        (STAGE_WORK), on the default's pool, at an effort up to its cap and not marked
        `not_good_enough`, has a lower measured rate than the default's own: on the stage's own runs
        when the default has enough of them (then a candidate without them is not compared), else
        over all runs. With no measured rate for the default there is nothing to compare: the
        default stands. A default that may not run the stage (`fits`) is first replaced by
        `stand_in`'s model, which the same comparison then starts from. `note` names a change."""
        model_id, effort = self.default(provider, role)
        base, in_id = self.find(provider, model_id)
        if base is None:
            return model_id, effort, None
        notes = []
        if why := self.fits(base, stage, in_id or effort):
            was = f"{model_id}{f' at {effort}' if effort else ''}"
            base, level = self.stand_in(provider, stage, base, in_id or effort)
            model_id, effort = (f"{base.id}-{level}", None) if base.effort_in_id else (base.id, level)
            in_id = level if base.effort_in_id else None
            notes.append(f"routing: the default {was} may not run stage {stage} ({why}): {model_id}"
                         f"{f' at {effort}' if effort else ''} instead, the first approved model the roster "
                         f"lists for it ({self.path})")
        basis = stage if self.rate(base, in_id or effort, stage) is not None else None
        best = self.rate(base, in_id or effort, basis)
        if best is None:
            return model_id, effort, "; ".join(notes) or None
        chosen, rate0 = (model_id, effort), best
        for m in self.models:
            if m.provider != provider or m.meter != base.meter:
                continue
            for e in m.efforts:
                if self.fits(m, stage, e):
                    continue
                r = self.rate(m, e, basis)
                if r is not None and r < best:
                    best, chosen = r, ((f"{m.id}-{e}", None) if m.effort_in_id else (m.id, e))
        if chosen == (model_id, effort):
            return model_id, effort, "; ".join(notes) or None
        shown = f"{chosen[0]}{f' at {chosen[1]}' if chosen[1] else ''}"
        over = f"stage {stage}'s runs" if basis else "all runs"
        notes.append(f"routing: {shown} ({best:.2g} %wk/h) for stage {stage} instead of the default "
                     f"{model_id}{f' at {effort}' if effort else ''} ({rate0:.2g} %wk/h), over {over}: "
                     f"the cheapest measured model that is not marked not_good_enough ({self.path})")
        return chosen[0], chosen[1], "; ".join(notes)

    def cap(self, provider: str, model_id: str, effort: str | None) -> tuple[str, str | None, list[str]]:
        """`model_id` and `effort` lowered to the entry's effort cap, with a note for each change. An
        id the roster does not list passes unchanged (check() refuses it)."""
        m, in_id = self.find(provider, model_id)
        if m is None or not m.effort_cap:
            return model_id, effort, []
        notes, limit = [], effort_rank(m.effort_cap)
        if in_id and effort_rank(in_id) > limit:
            capped = f"{m.id}-{m.effort_cap}"
            notes.append(f"{model_id} lowered to {capped}: {m.name} runs at effort {m.effort_cap} at most ({self.path})")
            model_id = capped
        if effort in EFFORTS and effort_rank(effort) > limit:
            notes.append(f"effort {effort} lowered to {m.effort_cap}: {m.name} runs at effort {m.effort_cap} at most "
                         f"({self.path})")
            effort = m.effort_cap
        return model_id, effort, notes

    def meter(self, provider: str, model_id: str | None) -> str:
        """The quota pool a launch draws on. agy splits by pool; an id the roster does not list
        falls back to its family prefix, so an unknown model still shows on a meter."""
        if provider != "agy":
            return provider
        m, _ = self.find(provider, model_id or "")
        if m is not None:
            return m.meter
        return "agy-claude" if (model_id or "").startswith(("claude-", "gpt-")) else "agy-gemini"


def _problems_for_model(i: int, raw: object) -> tuple[list[str], Model | None]:
    where = f"models[{i}]"
    if not isinstance(raw, dict):
        return [f"{where}: not an object"], None
    where = f"models[{i}] ({raw.get('provider')} {raw.get('id')})"
    problems = []
    for key in ("id", "provider", "name", "meter", "status", "since"):
        if not isinstance(raw.get(key), str) or not raw.get(key):
            problems.append(f"{where}: `{key}` must be a non-empty string")
    if problems:
        return problems, None
    provider, status = raw["provider"], raw["status"]
    if provider not in PROVIDERS:
        problems.append(f"{where}: provider must be one of {', '.join(PROVIDERS)}")
    elif raw["meter"] not in METERS[provider]:
        problems.append(f"{where}: meter {raw['meter']} is not one of {provider}'s pools ({', '.join(METERS[provider])})")
    if status not in STATUSES:
        problems.append(f"{where}: status must be one of {', '.join(STATUSES)}")
    if not DATE.match(raw["since"]):
        problems.append(f"{where}: `since` must be a YYYY-MM-DD date")
    reason = raw.get("reason") or ""
    if status in ("trial", "stopped") and not reason.strip():
        problems.append(f"{where}: a {status} model needs a `reason`")
    efforts = raw.get("efforts") or []
    if not isinstance(efforts, list) or any(e not in EFFORTS for e in efforts):
        problems.append(f"{where}: efforts must be a list of {', '.join(EFFORTS)}")
        efforts = []
    elif not efforts and status != "stopped":
        problems.append(f"{where}: a model that may run needs its `efforts`")
    cap = raw.get("effort_cap")
    if cap is not None and cap not in efforts:
        problems.append(f"{where}: effort_cap {cap} is not one of its efforts")
    in_id = bool(raw.get("effort_in_id"))
    if in_id and provider != "agy":
        problems.append(f"{where}: only agy carries the effort in the model id")
    for key, allowed in (("stages", STAGES), ("work", WORK)):
        values = raw.get(key) or []
        if not isinstance(values, list) or any(v not in allowed for v in values):
            problems.append(f"{where}: `{key}` must be a list of {', '.join(allowed)}")
        elif not values and status != "stopped":
            problems.append(f"{where}: a model that may run needs its `{key}`")
    guidelines = raw.get("guidelines") or []
    if not guidelines and status != "stopped":  # #2099: the provider's rules for every model that may run
        problems.append(f"{where}: a model that may run needs its `guidelines` (the provider's rules, with links)")
    for j, g in enumerate(guidelines if isinstance(guidelines, list) else [None]):
        if not (isinstance(g, dict) and isinstance(g.get("rule"), str) and g["rule"].strip()
                and str(g.get("source", "")).startswith("https://") and DATE.match(str(g.get("read", "")))):
            problems.append(f"{where}: guidelines[{j}] needs `rule`, an https `source` and a `read` date")
    usage = raw.get("usage") or {}
    if not isinstance(usage, dict):
        problems.append(f"{where}: `usage` must be an object")
        usage = {}
    problems += _usage_problems(where, usage)
    short = raw.get("not_good_enough") or {}
    if not (isinstance(short, dict) and all(k in efforts and isinstance(v, str) and v.strip() for k, v in short.items())):
        problems.append(f"{where}: `not_good_enough` maps one of its efforts to the owner's dated note")
        short = {}
    if problems:
        return problems, None
    return [], Model(raw["id"], provider, raw["name"], raw["meter"], tuple(efforts), cap, in_id, status,
                     raw["since"], reason, tuple(raw.get("stages") or ()), tuple(raw.get("work") or ()),
                     tuple(guidelines), usage, short)


def _number(value: object, integer: bool = False) -> bool:
    """A measurement routing reads: a finite number >= 0 (an int for a count), never a bool."""
    if isinstance(value, bool) or not isinstance(value, int if integer else (int, float)):
        return False
    return math.isfinite(value) and value >= 0


def _usage_problems(where: str, usage: dict) -> list[str]:
    """The measurements `Roster.rate` and `apply_usage` read, checked for shape and type: a missing
    one is fine (too few runs to compare), a wrong one is not (`"samples": "3"` would raise a
    TypeError inside a launch)."""
    by_effort = usage.get("by_effort")
    if by_effort is None:
        return []
    if not isinstance(by_effort, dict):
        return [f"{where}: usage.by_effort must map an effort to its measurements"]
    problems = []
    for effort, row in by_effort.items():
        at = f"{where}: usage.by_effort.{effort}"
        if not isinstance(row, dict):
            problems.append(f"{at} must be an object")
            continue
        for key, integer, nullable in (("samples", True, False), ("solo_samples", True, False),
                                       ("wall_h", False, False), ("solo_wall_h", False, False),
                                       ("pct_per_hour", False, False), ("solo_pct_per_hour", False, True)):
            if key in row and not (_number(row[key], integer) or (nullable and row[key] is None)):
                problems.append(f"{at}.{key} must be a {'count' if integer else 'finite number'} >= 0")
        stages = row.get("stages", {})
        if not isinstance(stages, dict):
            problems.append(f"{at}.stages must map a stage to its runs")
            continue
        for stage, part in stages.items():
            if not isinstance(part, dict):
                problems.append(f"{at}.stages.{stage} must be an object")
                continue
            for key, integer in (("runs", True), ("pct_per_run", False), ("wall_h_per_run", False)):
                if key in part and not _number(part[key], integer):
                    problems.append(f"{at}.stages.{stage}.{key} must be a {'count' if integer else 'finite number'} >= 0")
    return problems


def parse_roster(data: object, path: str = ROSTER_NAME) -> Roster:
    """Validate the whole file and collect every problem: one RosterError names them all."""
    if not isinstance(data, dict):
        raise RosterError(f"{path}: the roster must be a JSON object")
    problems: list[str] = []
    if data.get("version") != VERSION:
        problems.append(f"version must be {VERSION}")
    if not DATE.match(str(data.get("updated", ""))):
        problems.append("`updated` must be a YYYY-MM-DD date")
    models: list[Model] = []
    raw_models = data.get("models")
    if not isinstance(raw_models, list) or not raw_models:
        problems.append("`models` must be a non-empty list")
        raw_models = []
    seen: set[tuple[str, str]] = set()
    for i, raw in enumerate(raw_models):
        found, model = _problems_for_model(i, raw)
        problems += found
        if model is None:
            continue
        for model_id in model.ids():
            if (model.provider, model_id) in seen:
                problems.append(f"{model.provider} {model_id} is listed twice")
            seen.add((model.provider, model_id))
        models.append(model)
    roster = Roster(models, data.get("defaults") or {}, {}, 0.0, str(data.get("updated", "")), path)

    def approved(provider: str, model_id: object, effort: object, what: str) -> None:
        if not isinstance(model_id, str):
            problems.append(f"{what}: needs a model id")
            return
        m, in_id = roster.find(provider, model_id)
        if m is None:
            problems.append(f"{what}: {model_id} is not a {provider} model in the roster")
            return
        if m.status != "approved":
            problems.append(f"{what}: {model_id} is {m.status}; a default must be approved")
        level = in_id or effort
        if level is not None and (level not in m.efforts or (m.effort_cap and effort_rank(level) > effort_rank(m.effort_cap))):
            problems.append(f"{what}: effort {level} is not allowed for {model_id} (cap {m.effort_cap})")
        elif level is not None and level in m.not_good_enough:  # routing never picks a marked effort
            problems.append(f"{what}: effort {level} of {model_id} is marked not_good_enough; a default must not be")

    defaults = data.get("defaults")
    if not isinstance(defaults, dict):
        problems.append("`defaults` must be an object")
        defaults = {}
    for provider in ("claude", "codex"):
        d = defaults.get(provider)
        if not isinstance(d, dict):
            problems.append(f"defaults.{provider} must be an object with `model` and `effort`")
            continue
        if d.get("effort") not in EFFORTS:
            problems.append(f"defaults.{provider}.effort must be one of {', '.join(EFFORTS)}")
        approved(provider, d.get("model"), d.get("effort"), f"defaults.{provider}")
    agy = defaults.get("agy")
    if not isinstance(agy, dict):
        problems.append(f"defaults.agy must be an object with {', '.join(AGY_ROLES)}")
    else:
        for role in AGY_ROLES:
            approved("agy", agy.get(role), None, f"defaults.agy.{role}")
    review = data.get("review") or {}
    order = review.get("order") if isinstance(review, dict) else None
    if not isinstance(order, dict):
        problems.append("review.order must map each provider to the other two, in order")
        order = {}
    for provider in PROVIDERS:
        others = order.get(provider)
        if not isinstance(others, list) or sorted(others) != sorted(p for p in PROVIDERS if p != provider):
            problems.append(f"review.order.{provider} must list the other two providers")
        else:
            roster.review_order[provider] = tuple(others)
    weekly = review.get("claude_weekly_max") if isinstance(review, dict) else None
    if not isinstance(weekly, (int, float)) or not 0 < weekly <= 100:
        problems.append("review.claude_weekly_max must be a percentage")
    else:
        roster.review_claude_weekly_max = float(weekly)
    if problems:
        raise RosterError(f"{path} is invalid:\n  " + "\n  ".join(problems))
    return roster


def load_roster(path: Path = ROSTER_FILE) -> Roster:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except OSError as err:
        raise RosterError(f"cannot read the model roster {path}: {err}") from err
    except ValueError as err:
        raise RosterError(f"the model roster {path} is not valid JSON: {err}") from err
    return parse_roster(data, ROSTER_NAME if path == ROSTER_FILE else str(path))


# --- usage per model and effort, from the ledger (#2099) ----------------------------------------

def _hours(run: dict) -> float | None:
    try:
        start = datetime.fromisoformat(run["started"].replace("Z", "+00:00"))
        end = datetime.fromisoformat(run["ended"].replace("Z", "+00:00"))
    except (KeyError, TypeError, ValueError):
        return None
    return (end - start).total_seconds() / 3600


def _interval(run: dict) -> tuple[float, float] | None:
    try:
        return (datetime.fromisoformat(run["started"].replace("Z", "+00:00")).timestamp(),
                datetime.fromisoformat(run["ended"].replace("Z", "+00:00")).timestamp())
    except (KeyError, TypeError, ValueError):
        return None


def run_effort(run: dict, roster: Roster | None) -> str:
    """The effort a run used: its recorded effort, else the one its agy model id carries."""
    if run.get("effort"):
        return run["effort"]
    if roster is not None:
        _, in_id = roster.find(run.get("provider", ""), run.get("model") or "")
        if in_id:
            return in_id
    return "-"


def usage_rows(stages: dict[str, list[dict]], roster: Roster | None = None) -> tuple[list[dict], dict]:
    """Per (provider, model, effort): how far each finished stage run moved its meter's weekly
    percentage, over its wall hours. `stages` is the ledger's `stages` map. A run is a sample when
    both readings exist and the meter did not fall (a fall is a weekly reset inside the run). The
    meter also moves for every other session on it, so `pct_per_hour` is a ceiling; `solo_*` counts
    only runs no other finished fleet stage run overlapped on the same meter, a run left out as a
    sample included (it moved the meter all the same; the orchestrator and whole-loop sessions are
    still not visible). Returns (rows, counts of the runs left out and why)."""
    runs = [r for slug_runs in stages.values() for r in slug_runs if r.get("ended")]
    left_out = {"no meter readings": 0, "weekly reset inside the run": 0, "no wall time": 0}
    samples = []
    for run in runs:
        meter = run.get("meter")
        before, after = (run.get("usage_before") or {}).get(meter), (run.get("usage_after") or {}).get(meter)
        hours = _hours(run)
        if meter is None or before is None or after is None:
            left_out["no meter readings"] += 1
            continue
        if after < before:
            left_out["weekly reset inside the run"] += 1
            continue
        if not hours or hours <= 0:
            left_out["no wall time"] += 1
            continue
        samples.append((run, meter, after - before, hours, _interval(run)))
    spans = [(r, r.get("meter"), s) for r in runs if r.get("meter") and (s := _interval(r))]
    rows: dict[tuple[str, str, str], dict] = {}
    for run, meter, delta, hours, span in samples:
        solo = not any(other is not run and m == meter and span and s[0] < span[1] and span[0] < s[1]
                       for other, m, s in spans)
        key = (run.get("provider", "?"), run.get("model") or "?", run_effort(run, roster))
        row = rows.setdefault(key, {"provider": key[0], "model": key[1], "effort": key[2], "meter": meter,
                                    "samples": 0, "wall_h": 0.0, "pct": 0.0, "solo_samples": 0, "solo_wall_h": 0.0,
                                    "solo_pct": 0.0, "stages": {}})
        row["samples"] += 1
        row["wall_h"] += hours
        row["pct"] += delta
        if solo:
            row["solo_samples"] += 1
            row["solo_wall_h"] += hours
            row["solo_pct"] += delta
        stage = row["stages"].setdefault(run.get("stage", "?"), {"runs": 0, "pct": 0.0, "wall_h": 0.0})
        stage["runs"] += 1
        stage["pct"] += delta
        stage["wall_h"] += hours
    out = []
    for row in sorted(rows.values(), key=lambda r: (r["provider"], r["model"], r["effort"])):
        # Kept to USAGE_DIGITS, not 2: routing compares these, and usage_text rounds only what it shows.
        row["pct_per_hour"] = round(row["pct"] / row["wall_h"], USAGE_DIGITS)
        row["solo_pct_per_hour"] = round(row["solo_pct"] / row["solo_wall_h"], USAGE_DIGITS) if row["solo_wall_h"] else None
        row["stages"] = dict(sorted(row["stages"].items()))
        for stage in row["stages"].values():
            stage["pct_per_run"] = round(stage["pct"] / stage["runs"], USAGE_DIGITS)
            stage["wall_h_per_run"] = round(stage["wall_h"] / stage["runs"], USAGE_DIGITS)
            for k in ("pct", "wall_h"):
                stage.pop(k)
        for k in ("wall_h", "solo_wall_h"):
            row[k] = round(row[k], USAGE_DIGITS)
        row.pop("pct")
        row.pop("solo_pct")
        out.append(row)
    return out, left_out


def usage_text(rows: list[dict], left_out: dict) -> str:
    """`fleet.py usage --models`: one line per (provider, model, effort), then the stages."""
    head = (f"{'provider':9}{'model':26}{'effort':8}{'meter':11}{'runs':>5}{'wall h':>8}{'%wk/h':>7}"
            f"{'solo':>6}{'solo %wk/h':>11}  per stage: runs x %wk per run (h per run)")
    lines = [head]

    def shown(value: float) -> str:  # rounded for the report only: the rows keep USAGE_DIGITS
        return f"{round(value, 2):g}"

    for r in rows:
        solo = "-" if r["solo_pct_per_hour"] is None else shown(r["solo_pct_per_hour"])
        stages = ", ".join(f"{s} {v['runs']}x{shown(v['pct_per_run'])} ({shown(v['wall_h_per_run'])})"
                           for s, v in sorted(r["stages"].items()))
        lines.append(f"{r['provider']:9}{r['model'][:25]:26}{r['effort']:8}{r['meter']:11}{r['samples']:>5}"
                     f"{shown(r['wall_h']):>8}{shown(r['pct_per_hour']):>7}{r['solo_samples']:>6}{solo:>11}  {stages}")
    skipped = ", ".join(f"{n} {why}" for why, n in left_out.items() if n)
    lines.append("%wk/h: weekly-meter percentage points per wall hour of the run; the meter also moves for every "
                 "other session on it, so this is a ceiling. solo: runs no other fleet stage run overlapped on the "
                 "same meter (the orchestrator and whole-loop sessions are not visible to it).")
    if skipped:
        lines.append(f"left out: {skipped}")
    return "\n".join(lines)


def _merge_rows(a: dict, b: dict) -> dict:
    """Two usage rows of one roster entry and effort (`gemini-4-neon-low --effort medium` and
    `gemini-4-neon-medium` both run at medium) as one, weighted by their wall hours and runs."""
    def total(row: dict, rate: str, hours: str) -> float:
        return (row[rate] or 0.0) * row[hours]

    out = {"samples": a["samples"] + b["samples"], "wall_h": round(a["wall_h"] + b["wall_h"], USAGE_DIGITS),
           "solo_samples": a["solo_samples"] + b["solo_samples"],
           "solo_wall_h": round(a["solo_wall_h"] + b["solo_wall_h"], USAGE_DIGITS)}
    pct = total(a, "pct_per_hour", "wall_h") + total(b, "pct_per_hour", "wall_h")
    solo = total(a, "solo_pct_per_hour", "solo_wall_h") + total(b, "solo_pct_per_hour", "solo_wall_h")
    out["pct_per_hour"] = round(pct / (a["wall_h"] + b["wall_h"]), USAGE_DIGITS) if a["wall_h"] + b["wall_h"] else 0.0
    out["solo_pct_per_hour"] = round(solo / (a["solo_wall_h"] + b["solo_wall_h"]), USAGE_DIGITS) \
        if a["solo_wall_h"] + b["solo_wall_h"] else None
    stages: dict[str, dict] = {}
    for row in (a, b):
        for name, s in row["stages"].items():
            acc = stages.setdefault(name, {"runs": 0, "pct": 0.0, "wall_h": 0.0})
            acc["runs"] += s["runs"]
            acc["pct"] += s["pct_per_run"] * s["runs"]
            acc["wall_h"] += s["wall_h_per_run"] * s["runs"]
    out["stages"] = {name: {"runs": s["runs"], "pct_per_run": round(s["pct"] / s["runs"], USAGE_DIGITS),
                            "wall_h_per_run": round(s["wall_h"] / s["runs"], USAGE_DIGITS)}
                     for name, s in sorted(stages.items())}
    return out


def apply_usage(data: dict, rows: list[dict], measured: str) -> list[str]:
    """Write `rows` into the roster's `usage` blocks: per entry, by effort, with the date. Rows of
    one entry that ran at the same effort under different ids are merged, never overwritten. A row
    whose model the roster does not list is returned (the caller reports it). Each block's `seed`
    (a number known before the ledger had samples) is kept."""
    roster = parse_roster(data)
    unmatched = []
    merged: dict[tuple[str, str], dict[str, dict]] = {}
    for row in rows:
        m, _ = roster.find(row["provider"], row["model"])
        if m is None:
            unmatched.append(f"{row['provider']} {row['model']}")
            continue
        by_effort = merged.setdefault((m.provider, m.id), {})
        seen = by_effort.get(row["effort"])
        by_effort[row["effort"]] = _merge_rows(seen, row) if seen else row
    fresh = {key: {effort: {k: row[k] for k in ("samples", "wall_h", "pct_per_hour", "solo_samples",
                                                  "solo_pct_per_hour", "stages")}
                   for effort, row in by_effort.items()}
             for key, by_effort in merged.items()}
    for raw in data["models"]:
        by_effort = fresh.get((raw["provider"], raw["id"]))
        usage = raw.get("usage") or {}
        if by_effort is None and not usage:
            continue
        kept = {k: v for k, v in usage.items() if k == "seed"}
        raw["usage"] = {**kept, "measured": measured, "source": "fleet.py usage --models (the ledger's stage runs)",
                        "by_effort": by_effort or {}}
    return unmatched


# --- the new-model check (#2099) -----------------------------------------------------------------

CHECK_EVERY_DAYS = 7  # the watcher runs `models --check` this often
# Any family name, so a new family (`claude-nova-6`) is reported without a code edit; the words the
# docs pages put before a version that are not models are left out.
CLAUDE_ID = re.compile(r"\bclaude-(?!(?:code|agent|sdk|api|cli|desktop|app)-)([a-z]+)-(\d+)(?:-(\d{1,2}))?\b(?!-\d)")


def parse_agy_models(text: str) -> list[str]:
    """`agy models`: `<id>\\t<display name>` per line after a "Fetching..." line."""
    return [line.split("\t", 1)[0].strip() for line in text.splitlines() if "\t" in line and line.split("\t", 1)[0].strip()]


def parse_codex_models(text: str) -> list[str]:
    """`codex debug models`: the catalog JSON; the models it lists to users (visibility `list`)."""
    data = json.loads(text)
    models = data.get("models") if isinstance(data, dict) else data
    if not isinstance(models, list):
        raise ValueError("no `models` list in the Codex catalog")
    return [m["slug"] for m in models if isinstance(m, dict) and m.get("slug") and m.get("visibility", "list") == "list"]


def parse_claude_ids(text: str, min_major: int) -> list[str]:
    """Claude model ids (`claude-opus-5-5`) in an API listing or a docs page, from `min_major` on:
    older generations and dated snapshot ids are not the fleet's business."""
    found = []
    for match in CLAUDE_ID.finditer(text):
        if int(match.group(2)) >= min_major and match.group(0) not in found:  # group 1 is the family
            found.append(match.group(0))
    return found


def diff_listing(roster: Roster, provider: str, listed: list[str]) -> tuple[list[str], list[str]]:
    """(new ids the provider lists and the roster does not, roster ids the provider no longer lists).
    A stopped entry that vanished is not reported: nothing runs it."""
    new = [i for i in listed if roster.find(provider, i)[0] is None]
    known = [i for m in roster.models if m.provider == provider and m.status != "stopped" for i in m.ids()]
    return new, [i for i in known if i not in listed]


def group_new(ids: list[str]) -> list[str]:
    """`gemini-helium-low`, `gemini-helium-high` -> `gemini-helium-*`: one line per new family."""
    stems: dict[str, list[str]] = {}
    for i in ids:
        stem, _, level = i.rpartition("-")
        key = f"{stem}-*" if level in EFFORTS and stem else i
        stems.setdefault(key, []).append(i)
    return list(stems)


def check_lines(results: dict[str, tuple[list[str], list[str]] | str]) -> list[str]:
    """The report: per provider, the new families (a trial question for the owner) and the vanished
    ids, or why the listing failed."""
    lines = []
    for provider, result in results.items():
        if isinstance(result, str):
            lines.append(f"{provider}: listing failed: {result}")
            continue
        new, gone = result
        if new:
            lines.append(f"{provider}: new: {', '.join(group_new(new))}: trial? (docs/process/model-guidelines.md, "
                         f"trial procedure; add with status trial to {ROSTER_NAME})")
        if gone:
            lines.append(f"{provider}: vanished: {', '.join(gone)}: still in the roster as runnable; stop them?")
        if not new and not gone:
            lines.append(f"{provider}: matches the roster")
    return lines
