"""The GPU window: who holds the GPU box, who waits, and when each claim may start.

The ledger is for ONE machine: the owner's PC (the dev box, RTX 4090), the one he games and works
on. Runs on the olo-ci server (the self-hosted Radeon runners, dispatched through GitHub Actions)
never claim it: `gpu claim --on server` answers with the server's rules and records nothing
(2026-12-13: a server timing run queued here sat behind the PC's 23:00 rule for hours while the
server was idle).

The owner's rule (2026-11-29), for the PC only: timing and benchmark runs only between 23:00 and
08:00 local time, start to finish; correctness runs any time. A correctness run under ~15 min may still go without a
claim while no OloEngine-Tests, OloEditor or OloRuntime process runs. Every function takes `now`
(an aware local datetime) so the tests inject the clock, and none touches a file: fleet.py loads
and saves the ledger around them.

Ledger shape (`ledger["gpu"]`), every key past `holder`/`queue` optional so a ledger written by an
older fleet.py loads unchanged, and an older fleet.py ignores what it does not know:

    holder      the claim that has the box, or None
    co_holder   a second claim sharing it; only two `shareable` correctness claims share (#1890 item 6)
    queue       claims waiting, in arrival order
    window      {"open_until", "opened_at", "reason"}: the owner's one-night override that opens
                the timing window early (#1890 item 1)

A claim: slug, kind, minutes (the MAX: gpu-overdue and the 08:00 rule use it), and optionally
estimate (what the queue estimates use), not_before (not eligible before this time), pid +
pid_start (the claim ends when that process exits), shareable, queued_at, and for a holder since, grant_id,
promoted_at (it became the holder by promotion, not at claim time) and acked_at (its worker has
seen that).

Added by #1920, each optional: `for` (the worktree slug a side claim such as `<slug>-check`
belongs to: its builds, its status line and its session are that worktree's), and `reserved_at`
(the holder released with `--hold-for`: the box stays its own, idle, until `since + minutes`, so a
chained run leaves no gap another worktree builds in). An older fleet.py reads a reservation as an
ordinary holder, and an older build-lock.ps1 still holds builds off behind it.

Added by #2100: `requeued_at` on a queued claim (its grant went unacknowledged for
ACK_TIMEOUT_MINUTES and it went back to the head of the queue: other ready claims go first). The
promotion itself takes a `usable(claim)` predicate from fleet.py: a claim is promoted only when its
worktree has a live session or the dispatcher can start one for the grant at once, and `reclaim`
frees a grant nobody uses. On 2026-12-18 the box sat idle under a grant three times (#1759 promoted
with no session, #2086's session idle while holding, #2070/#2075 planning to wait for hours).
`passed_over` on a queued claim, {since, why}: a free place it could have had went by because `usable`
refused it, first at `since` (#2158); `why` is the watcher's last reason its GPU round could not start.
`gpu status` says so.

Added by #2158, the quiet box. On a TIMING claim:

    clock           "quiet": the claim's minutes count from the start of its run, not from its grant.
                    Absent on a claim made by an older fleet.py, which keeps the old rules
    start_asked_at  `gpu start` asked the builds to stand still for this run
    start_id        names that request: two can be made in the same second
    quiet_at        they did: the run measures, and `since` is rewritten to this moment, so every
                    reader of `since + minutes`, older scripts included, sees the run's real end
    blocked_since   (queued) it was due, but a build that cannot be frozen was running
    waited_at       last seen waiting for such a build while it held the box
    unused_since    its run looks over: no session and no GPU process in its worktree

and `gpu["quiet"]`, what every build-lock.ps1 obeys: {slug, for, grant, until, handover, limit}. A running
build of another worktree is frozen, and a waiting one of any worktree held off, until `until`, or
until the entry or its claim is gone. It exists only while a run settles or measures, plus a bounded
`handover` when the next timing claim is due already, so due runs share one quiet period (`limit`: its
latest end, whichever claim is next).
settle_quiet() derives it from the claims after every change; nothing else may keep it alive.
"""

from __future__ import annotations

from datetime import datetime, timedelta
from uuid import uuid4

GPU_KINDS = ("timing", "correctness")
TIMING_START_HOUR = 23
TIMING_END_HOUR = 8
NIGHT_MINUTES = (TIMING_END_HOUR + 24 - TIMING_START_HOUR) * 60
GPU_GRANTED, GPU_QUEUED, GPU_REFUSED = 0, 3, 4  # exit codes; argparse already uses 2
GPU_NO_CLAIM = 1  # `gpu release` / `gpu ack` of a slug that holds nothing
GPU_PLACES = ("pc", "server")  # `gpu claim --on`: the owner's PC holds a claim; the server never does

# The olo-ci server's own schedule (.github/workflows/gpu-conformance-amd.yml and
# gpu-sanitizers-amd.yml): its nightly GPU jobs start at 00:47 UTC and the last scheduled ones end
# around 09:00 UTC. gpu-conformance-amd.yml's concurrency group cancels a run still in progress when
# the next one starts in either direction: a dispatch running at 00:47 UTC is killed by the nightly,
# and a dispatch during the nightly kills the nightly. The two olo-ci slots share one card and no
# concurrency group spans both GPU workflows, so a timing run needs the other slot idle too.
SERVER_NIGHTLY_UTC = "00:47-09:00 UTC"


def server_run_message(kind: str) -> str:
    """What `gpu claim --on server` prints: no claim, the server's rules instead."""
    return (f"no claim recorded: a {kind} run on the olo-ci server does not use the owner's PC, and the PC's "
            "23:00-08:00 timing rule does not apply to it. Dispatch it now (`gh workflow run ...`), once no "
            "other GPU job runs on the server: its two runner slots share one card and nothing serialises "
            "their GPU jobs, so a timing run beside another GPU job measures nothing. Keep a server run out "
            f"of the server's own nightly, {SERVER_NIGHTLY_UTC}: don't dispatch while it runs (a dispatch of "
            "gpu-conformance-amd.yml cancels it), and finish before 00:47 UTC (the nightly cancels a run "
            "still going when it starts). "
            "If your task ALSO renders, measures or runs GPU tests on this PC, claim that part separately "
            "with `--on pc`.")
UNACKED_PROMOTION_MINUTES = 10  # a promoted worker silent this long becomes a standing row
ACK_TIMEOUT_MINUTES = 15  # a promotion unacknowledged this long goes back to the queue (#2100)
OVERDUE_GRACE_MINUTES = 10  # past its max by this much, an unused grant is reclaimed (#2100)
SETTLE_LEASE_SECONDS = 120  # `gpu start` renews the quiet it asked for; a crashed one lets builds go on (#2158)
HANDOVER_MINUTES = 10  # builds stay frozen this long after a timing run for the next due one to start
DRAIN_AFTER_MINUTES = 15  # a due timing claim behind a build that cannot be frozen takes the box after this
START_LIMIT_MINUTES = 60  # a grant whose run has not started by then goes back, GPU process or not
UNUSED_GRACE_MINUTES = 5  # a measuring claim with no session and no GPU process is over after this
HOLD_FOR_MAX_MINUTES = 30  # `release --hold-for`: a reservation between chained runs, not a parking spot


def parse_time(iso: str) -> datetime:
    return datetime.fromisoformat(iso)


def empty_gpu() -> dict:
    return {"holder": None, "queue": []}


def is_empty(gpu: dict | None) -> bool:
    """Keep scoped releases until the next claim of that slug, even while the box is free."""
    gpu = gpu or {}
    return not (gpu.get("holder") or gpu.get("co_holder") or gpu.get("queue") or gpu.get("window") or gpu.get("released")
                or gpu.get("quiet"))


def holders(gpu: dict) -> list[dict]:
    return [h for h in (gpu.get("holder"), gpu.get("co_holder")) if h]


def owner(entry: dict) -> str:
    """The worktree slug a claim belongs to: its `for`, else its own slug (#1920 item 5)."""
    return entry.get("for") or entry["slug"]


def is_reserved(entry: dict | None) -> bool:
    return bool(entry and entry.get("reserved_at"))


def is_clocked(entry: dict | None) -> bool:
    """A timing claim whose minutes count from its start on a quiet box (#2158)."""
    return bool(entry and entry.get("kind") == "timing" and entry.get("clock") == "quiet")


def not_started(entry: dict | None) -> bool:
    """A clocked claim whose run has not started: none of its minutes are used, so it cannot be overdue."""
    return is_clocked(entry) and not entry.get("quiet_at") and not is_reserved(entry)


def grant_of(entry: dict) -> str:
    """Keep the original event key for holders already in the ledger before grant IDs."""
    return entry.get("grant_id") or entry.get("since") or entry.get("promoted_at") or "held"


def _new_grant(holder: dict, now: datetime) -> None:
    """A new owner or a new run after a reservation invalidates the previous round's commands."""
    holder["grant_id"] = uuid4().hex
    holder["promoted_at"] = now.isoformat()
    holder.pop("acked_at", None)
    _stop_clock(holder)


def _stop_clock(entry: dict) -> None:
    for key in ("start_asked_at", "start_id", "quiet_at", "waited_at", "unused_since"):
        entry.pop(key, None)


def _other_grant(slug: str, h: dict | None, grant: str) -> str | None:
    """Why a command scoped to `grant` leaves `slug`'s claim alone, or None when `h` holds under it
    and is not reserved. A reservation (`release --hold-for`) keeps its grant but is a chain's next
    run, not the round's: a grant-scoped extend would end it, a grant-scoped release free it."""
    if h is None:
        return f"{slug} holds no GPU grant, not {grant}: left untouched"
    if grant_of(h) != grant:
        return f"{slug} holds the GPU under grant {grant_of(h)}, not {grant}: left untouched (another grant has a round of its own)"
    if is_reserved(h):
        return f"{slug} is reserved between runs under grant {grant}: left untouched (the reservation is a chain's next run)"
    return None


def max_minutes(entry: dict) -> int:
    return int(entry["minutes"])


def estimate_minutes(entry: dict) -> int:
    """The queue estimates use the estimate when the claim gave one, else the max."""
    return int(entry.get("estimate") or entry["minutes"])


# --- the timing window --------------------------------------------------------------------

def active_window(gpu: dict | None, now: datetime) -> dict | None:
    """The owner's override, when it covers `now`."""
    window = (gpu or {}).get("window")
    if not window:
        return None
    try:
        opened, until = parse_time(window["opened_at"]), parse_time(window["open_until"])
    except (KeyError, TypeError, ValueError):
        return None
    return window if opened <= now < until else None


def timing_window_end(now: datetime, window: dict | None = None) -> datetime | None:
    """When the timing window `now` is in closes, or None when `now` is outside it. An active
    override (`window`, already checked with active_window) keeps it open until its own end."""
    end = None
    if now.hour >= TIMING_START_HOUR:
        end = (now + timedelta(days=1)).replace(hour=TIMING_END_HOUR, minute=0, second=0, microsecond=0)
    elif now.hour < TIMING_END_HOUR:
        end = now.replace(hour=TIMING_END_HOUR, minute=0, second=0, microsecond=0)
    if window:
        until = parse_time(window["open_until"])
        if until > now:
            end = max(end, until) if end else until
    return end


def timing_allowed(now: datetime, minutes: float = 0, window: dict | None = None) -> bool:
    """A timing run may start at `now` only inside the window, and must also end inside it."""
    end = timing_window_end(now, window)
    return end is not None and now + timedelta(minutes=minutes) <= end


def next_timing_start(now: datetime, minutes: int = 0, window: dict | None = None) -> datetime:
    """The earliest time at or after `now` a timing run of `minutes` fits in a night."""
    if timing_allowed(now, minutes, window):
        return now
    start = now.replace(hour=TIMING_START_HOUR, minute=0, second=0, microsecond=0)
    return start if start > now else start + timedelta(days=1)


def window_at(gpu: dict, t: datetime) -> dict | None:
    return active_window(gpu, t)


# --- eligibility, promotion ---------------------------------------------------------------

def not_before(entry: dict) -> datetime | None:
    value = entry.get("not_before")
    return parse_time(value) if value else None


def claim_allowed(entry: dict, now: datetime, window: dict | None = None) -> bool:
    nb = not_before(entry)
    if nb and now < nb:
        return False
    return entry["kind"] != "timing" or timing_allowed(now, max_minutes(entry), window)


def earliest_allowed(entry: dict, t: datetime, gpu: dict) -> datetime:
    """The first time at or after `t` this claim is eligible: its not-before, then the night."""
    t = max(t, not_before(entry) or t)
    if entry["kind"] == "timing":
        t = next_timing_start(t, max_minutes(entry), window_at(gpu, t))
    return t


def pick_next(queue: list[dict], now: datetime, window: dict | None = None, usable=None,
              timing_only: bool = False) -> int | None:
    """The queue index promote() takes at `now`. In the daytime, the first allowed claim in queue
    order. At night a timing claim that fits goes before queued correctness claims, which can run
    in the daytime while it cannot (#1890 item 2: a 150-min correctness claim queued ahead of three
    timing runs would have pushed them to ~06:45).

    `usable(claim)` (#2100): False passes a claim over, keeping its place, because nobody would use
    the grant (no live session in its worktree and none the dispatcher can start now). None: every
    claim counts, as for the queue's estimated starts. A claim requeued for an unacknowledged grant
    goes after every other usable one. `timing_only`: builds stand still for the next timing run
    (a handover), so nothing else takes the box."""
    allowed = [i for i, entry in enumerate(queue)
               if claim_allowed(entry, now, window) and (entry["kind"] == "timing" or not timing_only)
               and (usable is None or usable(entry))]
    if not allowed:
        return None
    allowed = [i for i in allowed if not queue[i].get("requeued_at")] or allowed
    if timing_window_end(now, window) is not None:
        timing = [i for i in allowed if queue[i]["kind"] == "timing"]
        if timing:
            return timing[0]
    return allowed[0]


def claim_end(entry: dict) -> datetime:
    """When the claim's max runs out: the gpu-overdue line."""
    return parse_time(entry["since"]) + timedelta(minutes=max_minutes(entry))


def estimated_end(entry: dict, now: datetime) -> datetime:
    """When the holder is expected to finish: its estimate, never earlier than now."""
    start = now if not_started(entry) else parse_time(entry["since"])
    return max(now, start + timedelta(minutes=estimate_minutes(entry)))


# --- the quiet box (#2158) ----------------------------------------------------------------

def _holder_of_grant(gpu: dict, grant: str | None) -> dict | None:
    return next((h for h in holders(gpu) if grant and grant_of(h) == grant), None)


def _next_run(gpu: dict, now: datetime, clear=None) -> dict | None:
    """The clocked timing claim that could measure next: the holder when its run has not started, with
    the box free the first one due in the queue, and none while any other claim holds the box. A claim sent back for an unused grant does not count: builds
    would stand still for a worker that has shown it does not answer.

    `clear(claim)`: no build runs that this claim would have to wait out (GpuLiveness.clear). One that
    has to wait, for its own worktree's build or for one that cannot be frozen, is no next run: the
    others would stand still, and the box idle, for a run that cannot start. None: every claim counts."""
    window = active_window(gpu, now)

    def could(e: dict) -> bool:
        return claim_allowed(e, now, window) and (clear is None or clear(e))
    held = gpu.get("holder") or gpu.get("co_holder")
    if held:
        return held if not_started(held) and could(held) else None
    return next((e for e in gpu.get("queue", []) if is_clocked(e) and not e.get("requeued_at") and could(e)), None)


def is_measuring(gpu: dict, h: dict, now: datetime) -> bool:
    """`h`'s run has started and the builds still stand still for it. False once it overran: they went
    on, so what it measures from then on is not a quiet box's."""
    quiet = gpu.get("quiet") or {}
    return bool(h.get("quiet_at") and quiet.get("grant") == grant_of(h) and now < parse_time(quiet["until"]))


def in_handover(gpu: dict, now: datetime) -> bool:
    quiet = gpu.get("quiet")
    return bool(quiet and quiet.get("handover") and now < parse_time(quiet["until"]))


def settle_quiet(gpu: dict, now: datetime, clear=None) -> None:
    """Make `gpu["quiet"]` match the claims. Called by promote() and requeue_grant(), so after every
    release, withdrawal, expiry, reclaim and requeue, and by the commands that move a claim's end.
    Whatever takes a claim away must end here: the builds obey what is saved, and with no further
    fleet command nothing else lets them go on before `until`. `clear`: see _next_run(). None here: the
    caller has not looked at the builds, so it names no claim but the one named already, or builds
    would stand still for one that may have to wait.

    A run whose claim ended hands its quiet to the next due timing claim, whoever that is by then, for
    HANDOVER_MINUTES from its release or its end time, whichever was first: the builds stay frozen in
    between instead of running for a minute and freezing again. With none due, the entry goes and the
    builds go on. (A dead `--pid` process counts as a release when expire() sees it.)"""
    quiet = gpu.get("quiet")
    if not quiet:
        return
    if clear is None:
        def clear(e: dict) -> bool:
            return e["slug"] == quiet["slug"]
    if quiet.get("handover"):
        _hand_over(gpu, now, parse_time(quiet["limit"]), clear)
        return
    claim = _holder_of_grant(gpu, quiet.get("grant"))
    if claim is not None and is_clocked(claim):
        if claim.get("quiet_at"):  # measuring, or reserved between two runs: to the claim's own end
            quiet["until"] = claim_end(claim).isoformat()
            if now >= claim_end(claim) and not is_reserved(claim):
                gpu.pop("quiet")  # it overran: the builds go on, and its worker extends or releases
            return
        elif now < parse_time(quiet["until"]):
            return  # settling: `gpu start` renews this short lease until every build stands still
        else:
            claim.pop("start_asked_at", None)
            gpu.pop("quiet")
            return
    if not quiet.get("started"):
        gpu.pop("quiet")
        return
    _hand_over(gpu, now, min(now, parse_time(quiet["until"])) + timedelta(minutes=HANDOVER_MINUTES), clear)


def _hand_over(gpu: dict, now: datetime, limit: datetime, clear) -> None:
    """The builds stand still for the next run from now, and go on with none. To `limit` at most, and not
    past the last moment that run could still start in the window. Written anew at every look, because the
    next run can change (it withdraws, its worktree builds, or the box goes to the one behind it), and
    the lock and `gpu start` go by the slug and owner named here. A change never moves `limit`, or runs
    that withdraw one after another would keep the builds frozen."""
    nxt = _next_run(gpu, now, clear) if now < limit else None
    if nxt is None:
        gpu.pop("quiet")
        return
    window_end = timing_window_end(now, active_window(gpu, now))
    until = min(limit, (window_end or now) - timedelta(minutes=max_minutes(nxt)))
    gpu["quiet"] = {"slug": nxt["slug"], **({"for": nxt["for"]} if nxt.get("for") else {}), "grant": None,
                    "handover": True, "until": until.isoformat(), "limit": limit.isoformat()}


def ask_quiet(gpu: dict, slug: str, grant: str | None, now: datetime) -> tuple[int, str]:
    """`gpu start` asks every other worktree's build to stand still, and renews that until they do.
    Refused when `slug` does not hold a clocked claim under `grant` (None: whatever grant it holds)."""
    h = next((h for h in holders(gpu) if h["slug"] == slug), None)
    if h is None and grant is None:
        return GPU_NO_CLAIM, f"{slug} does not hold the GPU: nothing to start (`fleet.py gpu status`)"
    why = _other_grant(slug, h, grant if grant is not None else grant_of(h))
    if why:
        return GPU_NO_CLAIM, why
    if not is_clocked(h):
        return GPU_REFUSED, f"refused: {slug}'s {h['kind']} claim has no quiet start"
    if is_measuring(gpu, h, now):
        return GPU_GRANTED, f"{slug} is measuring already"
    if h.get("quiet_at"):  # it overran and the builds went on: a new start, with all its minutes
        _stop_clock(h)
    if not h.get("start_asked_at"):
        h["start_asked_at"], h["start_id"] = now.isoformat(), uuid4().hex
    h.setdefault("acked_at", now.isoformat())
    gpu["quiet"] = {"slug": slug, "grant": grant_of(h), "until": (now + timedelta(seconds=SETTLE_LEASE_SECONDS)).isoformat()}
    return GPU_GRANTED, f"{slug} asks for a quiet box"


def drop_quiet(gpu: dict, slug: str, grant: str) -> None:
    """Let the builds go on: `gpu start` cannot start this run now. That goes for the request it made
    and for the quiet the run before handed over to it. A measuring run keeps its quiet."""
    h = _holder_of_grant(gpu, grant)
    if h is not None and h["slug"] == slug and not h.get("quiet_at"):
        h.pop("start_asked_at", None)
        quiet = gpu.get("quiet") or {}
        if quiet.get("grant") == grant or (quiet.get("handover") and quiet.get("slug") == slug):
            gpu.pop("quiet")


def put_back_late(gpu: dict, h: dict, now: datetime) -> str | None:
    """A holder whose timing run has not started and no longer fits before the window closes: back to
    the queue for the next one, with all its minutes, and its quiet request dropped. Returns why, or
    None when it still fits. Every place that starts or restarts a timing claim's minutes, or lets it
    go on waiting for its start, asks this first: past the window it would hold the box in the daytime."""
    window, slug, grant = active_window(gpu, now), h["slug"], grant_of(h)
    if timing_allowed(now, max_minutes(h), window):
        return None
    drop_quiet(gpu, slug, grant)
    requeue_grant(gpu, slug, grant, now, "too late to start", keep_place=True)
    gpu.setdefault("released", {})[slug] = grant
    return _refusal(max_minutes(h), now, window, "") + f" {slug} is queued again for then"


def not_this_run(slug: str, h: dict) -> str:
    """Why `gpu start` starts nothing under this claim. A renewal as another kind keeps the grant, so a
    timing round can find its own grant on such a claim, and exit 0 would tell it to measure."""
    what = "under a timing claim of an older fleet.py" if h["kind"] == "timing" else f"for a {h['kind']} run (`gpu ack` acknowledges it)"
    return f"{slug} holds the GPU {what}, which has no quiet start: a timing run measures nothing under it"


def start_clock(gpu: dict, slug: str, grant: str, now: datetime, asked: str | None = None) -> tuple[int, str]:
    """Every build stands still: the run's minutes start now. A run that no longer fits before the
    window closes does not start (it would lose minutes): its claim goes back to the queue.

    `asked`: the claim's `start_id` when its caller looked at the builds. The caller looked
    outside the ledger lock, so the claim and its request are checked again here. GPU_QUEUED: the
    request is not the one the builds stand still for (its lease ran out, or the claim was renewed), so
    the box is not known to be quiet: ask and look again."""
    h = next((h for h in holders(gpu) if h["slug"] == slug), None)
    why = _other_grant(slug, h, grant)
    if why:
        return GPU_NO_CLAIM, why
    if not is_clocked(h):
        return GPU_NO_CLAIM, not_this_run(slug, h)
    if is_measuring(gpu, h, now):
        return GPU_GRANTED, f"{slug} is measuring already, until ~{claim_end(h):%H:%M}"
    late = put_back_late(gpu, h, now)
    if late:
        return GPU_REFUSED, late
    quiet = gpu.get("quiet") or {}
    if quiet.get("grant") != grant or now >= parse_time(quiet["until"]) or not h.get("start_asked_at") \
            or (asked is not None and h.get("start_id") != asked):
        return GPU_QUEUED, f"{slug}'s request for a quiet box has lapsed"
    h["quiet_at"] = h["since"] = now.isoformat()
    gpu["quiet"] = {"slug": slug, "grant": grant, "started": True, "until": claim_end(h).isoformat()}
    return GPU_GRANTED, (f"quiet: {slug} may measure now, its {max_minutes(h)} min run until ~{claim_end(h):%H:%M}; "
                         f"`fleet.py gpu release {slug}` the moment the last cell is done")


def ends_in_window(gpu: dict, h: dict, now: datetime) -> bool:
    """The minutes a claim has left, if any, lie inside the timing window."""
    left = (claim_end(h) - now).total_seconds() / 60
    return left > 0 and timing_allowed(now, left, active_window(gpu, now))


def restart_wait(gpu: dict, h: dict, now: datetime, launching: bool = False) -> list[str]:
    """A held timing claim of an older fleet.py (no `clock`) still waits for builds, or its round is
    `launching`: its minutes count from now, so that the wait costs it none. One that would then run
    past the window goes back to the queue instead (one line for the log). A launch may also keep the
    end the claim had, a pass earlier and so some minutes shorter, while that lies inside the window.
    Only for a claim nobody acknowledged: a session may be using the minutes of another."""
    if timing_allowed(now, max_minutes(h), active_window(gpu, now)):
        h["since"] = now.isoformat()
        return []
    if launching and ends_in_window(gpu, h, now):
        return []
    return requeue_grant(gpu, h["slug"], grant_of(h), now, "it can no longer run in this timing window", keep_place=True)


def can_share(holder: dict | None, entry: dict) -> bool:
    """Two plain correctness sweeps may share the box (24 GB of VRAM, image comparisons rather than
    times); never beside a timing claim, and only when both claims opted in with --shareable."""
    return bool(holder and holder.get("shareable") and entry.get("shareable")
                and holder["kind"] == "correctness" and entry["kind"] == "correctness")


def _as_holder(entry: dict, now: datetime, promoted: bool) -> dict:
    holder = {k: v for k, v in entry.items() if k not in ("queued_at", "requeued_at", "blocked_since", "passed_over")}
    holder["since"] = now.isoformat()
    holder["grant_id"] = uuid4().hex  # release and reacquisition can fall in the same second
    if promoted:
        holder["queued_at"] = entry.get("queued_at")
        holder["promoted_at"] = now.isoformat()
    return holder


def promote(gpu: dict, now: datetime, usable=None, skipped: list[str] | None = None, clear=None) -> dict | None:
    """Fill the free places: with the box free, the claim pick_next() chooses becomes the holder;
    beside a shareable holder, the first shareable correctness claim allowed now becomes the
    co-holder (one requeued for an unacknowledged grant only when no other one is). A timing claim that no longer fits before 08:00 stays queued for the next night,
    and the correctness claims behind it go first. Returns the first claim promoted, or None.

    `usable` (#2100, see pick_next): a claim it refuses keeps its place and is not promoted; each
    such claim that would otherwise have been eligible for a free place is named in `skipped`.
    `clear`: see _next_run(). None: every claim counts."""
    clear = clear or (lambda e: True)
    queue = gpu.setdefault("queue", [])
    window = active_window(gpu, now)
    settle_quiet(gpu, now, clear)
    first = None
    if not gpu.get("holder") and gpu.get("co_holder"):
        gpu["holder"], gpu["co_holder"] = gpu["co_holder"], None

    def pass_over(entry: dict, its_turn: bool) -> None:
        if its_turn:  # it would have had this place
            entry.setdefault("passed_over", {"since": now.isoformat()})
        if skipped is not None and entry["slug"] not in skipped:  # in queue order, each claim named once
            skipped.append(entry["slug"])
    if not gpu.get("holder"):
        if usable is not None:
            timing_only = in_handover(gpu, now)
            for n, e in enumerate(queue):
                if claim_allowed(e, now, window) and not usable(e):
                    pass_over(e, pick_next(queue, now, window, lambda x: x is e or usable(x), timing_only) == n)
        i = pick_next(queue, now, window, usable, timing_only=in_handover(gpu, now))
        if i is not None:
            gpu["holder"] = first = _as_holder(queue.pop(i), now, promoted=True)
    holder = gpu.get("holder")
    # A reservation (`release --hold-for`) keeps the box for its holder's next run: nobody joins it,
    # shareable or not. can_share() itself stays as it is: an active co-holder's renewal uses it.
    if holder and not gpu.get("co_holder") and not is_reserved(holder):
        candidates = [i for i, e in enumerate(queue) if can_share(holder, e) and claim_allowed(e, now, window)]
        sharers = [i for i in candidates if usable is None or usable(queue[i])]
        # As for the holder: a claim requeued for an unacknowledged grant goes after every other one.
        def turn(n: int) -> tuple[bool, int]:
            return bool(queue[n].get("requeued_at")), n
        i = min(sharers, key=turn, default=None)
        for n in candidates:
            if n not in sharers:
                pass_over(queue[n], i is None or turn(n) < turn(i))
        if i is not None:
            gpu["co_holder"] = _as_holder(queue.pop(i), now, promoted=True)
            first = first or gpu["co_holder"]
    if "co_holder" in gpu and not gpu["co_holder"]:
        gpu.pop("co_holder")
    if first is not None:
        settle_quiet(gpu, now, clear)  # the box may have gone to another claim than the builds stand still for
    return first


def expire(gpu: dict, now: datetime, alive) -> list[str]:
    """Drop what has ended by itself: a claim whose --pid process exited (`alive(pid, start)` says),
    a `release --hold-for` reservation past its end, and an override window past its end. Returns
    one line per drop; the caller promotes after."""
    notes = []
    for key in ("holder", "co_holder"):
        h = gpu.get(key)
        if h and h.get("pid") and not alive(int(h["pid"]), h.get("pid_start")):
            notes.append(f"gpu-auto-released {h['slug']}: its process {h['pid']} exited")
            # A round already running under this grant may still need to requeue its work.
            gpu.setdefault("released", {})[h["slug"]] = grant_of(h)
            gpu[key] = None
        elif is_reserved(h) and claim_end(h) <= now:
            notes.append(f"gpu-reservation-ended {h['slug']}: its --hold-for ran out at {claim_end(h):%H:%M} with no new claim")
            gpu[key] = None
    if gpu.get("co_holder") is None:
        gpu.pop("co_holder", None)
    kept = []
    for e in gpu.get("queue", []):
        if e.get("pid") and not alive(int(e["pid"]), e.get("pid_start")):
            notes.append(f"gpu-auto-released {e['slug']}: its process {e['pid']} exited while queued")
        else:
            kept.append(e)
    gpu["queue"] = kept
    window = gpu.get("window")
    if window:
        try:
            ended = parse_time(window["open_until"]) <= now
        except (KeyError, TypeError, ValueError):
            ended = True
        if ended:
            notes.append(f"gpu-window-closed: the override until {window.get('open_until')} ended")
            gpu.pop("window")
    return notes


def _requeue(gpu: dict, key: str, now: datetime) -> None:
    """The holder at `key` back at the head of the queue, marked `requeued_at` (every other usable
    claim goes first; its worktree re-claiming clears the mark)."""
    h = gpu[key]
    entry = {k: v for k, v in h.items() if k not in ("since", "grant_id", "promoted_at", "acked_at", "reserved_at")}
    _stop_clock(entry)
    entry["queued_at"] = h.get("queued_at") or h.get("since")
    entry["requeued_at"] = now.isoformat()
    gpu.setdefault("queue", []).insert(0, entry)
    gpu[key] = None


def requeue_grant(gpu: dict, slug: str, grant: str, now: datetime, why: str, keep_place: bool = False) -> list[str]:
    """A grant whose round never started (its launch was refused before any worker ran) back at the
    head of the queue, so it does not hold the box idle until the ack timeout. Only the claim
    `slug` still holding exactly `grant`; anything else changed since is left alone. `keep_place`
    (a launch deferred because STATE.md changed, not refused) leaves it unmarked at the head: the
    next promotion takes it first if its round can still start, and skips it if not."""
    for key in ("holder", "co_holder"):
        h = gpu.get(key)
        if h and h["slug"] == slug and grant_of(h) == grant and not is_reserved(h):
            _requeue(gpu, key, now)
            if keep_place:
                gpu["queue"][0].pop("requeued_at", None)
            if gpu.get("co_holder") is None:
                gpu.pop("co_holder", None)
            settle_quiet(gpu, now)  # not every caller promotes after
            return [f"gpu-requeued {slug}: grant {grant} went back to the head of the queue: {why}"]
    return []


def _reclaim_clocked(gpu: dict, key: str, now: datetime, live_owner, gpu_process, run_waits) -> str | None:
    """reclaim() for a clocked timing claim (#2158), whose minutes prove nothing before its start.

    - Not started ACK_TIMEOUT_MINUTES after it could have been, with no GPU process of its worktree:
      back to the queue, acknowledged or not (a session may acknowledge and then go idle). After
      START_LIMIT_MINUTES in any case. A build it has to wait for stops that count.
    - Not started and too late for the window: back to the queue for the next one, whatever it waits for.
    - Measuring, but its worktree has had neither a live session nor a GPU process for
      UNUSED_GRACE_MINUTES: the run crashed. Released, so frozen builds need not wait for its end."""
    h = gpu[key]
    slug, grant = h["slug"], grant_of(h)
    if not_started(h):
        late = put_back_late(gpu, h, now)
        if late:
            return f"gpu-requeued {slug}: grant {grant} started no run in time: {late}"
        if run_waits is not None and run_waits(h) is not False:
            h["waited_at"] = now.isoformat()
            return None
        idle_from = max(parse_time(h[k]) for k in ("promoted_at", "since", "waited_at") if h.get(k))
        idle = int((now - idle_from).total_seconds() // 60)
        if idle < ACK_TIMEOUT_MINUTES or (idle < START_LIMIT_MINUTES and gpu_process(h) is not False):
            return None
        _requeue(gpu, key, now)
        gpu.setdefault("released", {})[slug] = grant
        return (f"gpu-requeued {slug}: grant {grant} started no run in {idle} min; back at the head of the queue, "
                "behind every claim ready to run")
    if live_owner(owner(h)) is not False or gpu_process(h) is not False:
        h.pop("unused_since", None)
        return None
    h.setdefault("unused_since", now.isoformat())
    if now - parse_time(h["unused_since"]) < timedelta(minutes=UNUSED_GRACE_MINUTES):
        return None
    gpu.setdefault("released", {})[slug] = grant
    gpu[key] = None
    return (f"gpu-reclaimed {slug}: its timing run is over (no live session and no GPU process in its worktree for "
            f"{UNUSED_GRACE_MINUTES} min); grant {grant} released, builds go on")


def reclaim(gpu: dict, now: datetime, live_owner, gpu_process, run_waits=None, gone=None) -> list[str]:
    """Free a grant nobody uses (#2100). Returns one line per change; the caller promotes after.

    - Overdue: a holder past its max by OVERDUE_GRACE_MINUTES whose worktree runs no GPU process
      (`gpu_process(claim)` is False), with or without a live session (`live_owner(slug)`), is
      released. #2086 on 2026-12-18 ran 46 min over with its session idle and no test process. A
      GPU process still running keeps the grant, live session or not: releasing stops nothing,
      and the next holder's run would overlap it (the gpu-overdue row asks a person instead).
      A holder whose worktree is gone (`gone(slug)` is True: a removed worktree, or a claim made
      by hand under another name), whose processes therefore cannot be told (`gpu_process` None),
      and that names no `--pid` is released too: without this it held the box until someone
      released it by hand.
    - Ack timeout: a promotion unacknowledged for ACK_TIMEOUT_MINUTES, with no GPU process of its
      worktree running, goes back to the head of the queue, marked `requeued_at` so that every other
      usable claim goes first; its worktree re-claiming clears the mark. #1759 sat on a 180-min grant
      with no session for 25 min before anyone noticed.

    `run_waits(claim)`: a timing holder's run still waits for builds that started before its
    promotion, so its round cannot have started: True, or None (unknown), keeps it out of the ack
    timeout, which counts from the last time that was seen (`waited_at`).

    Every callback answers None when it cannot tell: an unknown never reclaims. A reservation
    (`release --hold-for`) is left to expire(). The released grant is recorded in `released`, so a
    round that starts late under it can still queue its work again (`--after-grant`)."""
    notes = []
    for key in ("holder", "co_holder"):
        h = gpu.get(key)
        if not h or is_reserved(h):
            continue
        slug, grant = h["slug"], grant_of(h)
        if is_clocked(h):
            line = _reclaim_clocked(gpu, key, now, live_owner, gpu_process, run_waits)
            if line:
                notes.append(line)
                continue
            if not_started(h):
                continue
        over = int((now - claim_end(h)).total_seconds() // 60)
        if over >= OVERDUE_GRACE_MINUTES:
            # Only a GPU process known not to run frees the box: releasing beside one still running
            # (a sweep that outlived its session, a run started by hand) stops nothing, and the next
            # holder's measurements would overlap it.
            live, running = live_owner(owner(h)), gpu_process(h)
            why = (("its worktree has no live session and runs no GPU process" if live is False else
                    "no GPU process of its worktree runs") if running is False else
                   "it has no worktree and no --pid, so nothing shows it in use"
                   if running is None and gone is not None and not h.get("pid") and gone(owner(h)) is True else None)
            if why:
                notes.append(f"gpu-reclaimed {slug}: its {h['kind']} claim of {h['minutes']} min is {over} min over "
                             f"and {why}; grant {grant} released")
                gpu.setdefault("released", {})[slug] = grant
                gpu[key] = None
                continue
        if h.get("promoted_at") and not h.get("acked_at") and not is_clocked(h):
            if run_waits is not None and run_waits(h) is not False:
                h["waited_at"] = now.isoformat()
                continue
            # From when its round could have started: the time it waited for builds is not silence.
            silent = int((now - max(parse_time(h[k]) for k in ("promoted_at", "waited_at") if h.get(k))).total_seconds() // 60)
            if silent >= ACK_TIMEOUT_MINUTES and gpu_process(h) is False:
                _requeue(gpu, key, now)
                gpu.setdefault("released", {})[slug] = grant
                notes.append(f"gpu-requeued {slug}: grant {grant} went unacknowledged for {silent} min; back at the "
                             "head of the queue, behind every claim ready to run")
    if gpu.get("co_holder") is None:
        gpu.pop("co_holder", None)
    return notes


# --- commands -----------------------------------------------------------------------------

def _refusal(kind_minutes: int, start_at: datetime, window: dict | None, label: str) -> str:
    end = timing_window_end(start_at, window)
    why = f"would run past {end:%H:%M}" if end else "is daytime"
    nxt = next_timing_start(start_at, kind_minutes, window)
    return (f"refused: timing runs only {TIMING_START_HOUR:02d}:00-{TIMING_END_HOUR:02d}:00 local"
            f"{' (or inside an owner window)' if window else ''} and this {kind_minutes}-min run {label}{why}; "
            f"next allowed start {nxt:%Y-%m-%d %H:%M}. A correctness run may claim now.")


START_HINT = ("; its minutes have not started and builds run on: right before the first measurement run "
              "`fleet.py gpu start {slug}`, which freezes them and starts the clock")


def gpu_claim(gpu: dict, slug: str, kind: str, minutes: int, now: datetime, *, estimate: int | None = None,
              not_before_at: datetime | None = None, pid: int | None = None, pid_start: str | None = None,
              shareable: bool = False, for_slug: str | None = None, inferred_for: str | None = None,
              after_grant: str | None = None, ready: list[str] | None = None, usable=None,
              clocked: bool = False, clear=None) -> tuple[int, str]:
    """Mutates gpu. Returns (exit code, message). `minutes` is the max; `estimate` (<= max) is what
    the queue estimates use. A holder's re-claim sets its time left from now, keeping its start, and
    ends a `release --hold-for` reservation: the next run of a chain. `for_slug` names the worktree
    a side claim belongs to (#1920 item 5); `inferred_for` is the caller's guess from its worktree,
    applied only to a claim that has no owner yet, so it never replaces an explicit --for.

    `after_grant`: a round that held that grant queues its claim again. Such a requeue never
    renews a holder (GPU_NO_CLAIM, nothing changed): a renewal keeps the holder's grant, so the
    round's own grant would come back already handled, and a replacement grant of the same slug
    would take the old round's kind and time. Nor does it rewrite a queued claim of the slug that
    someone else queued after the round released it.

    `ready`: the prebuilt binaries a timing run measures (`gpu claim --ready`, checked by the CLI,
    #2082), kept on the claim so `gpu status` and the grant's round name them.

    `usable`, `clear`: promote()'s predicates (#2100, #2158); the caller counts its own claim as usable.

    `clocked` (#2158): the claim's worktree has a fleet.py with `gpu start`, so a timing claim's
    minutes count from there and the grant alone holds no build off."""
    if kind not in GPU_KINDS:
        raise ValueError(f"kind must be one of {GPU_KINDS}")
    if minutes <= 0:
        raise ValueError("minutes must be positive")
    if estimate is not None and not 0 < estimate <= minutes:
        raise ValueError("estimate must be positive and at most the max minutes")
    if shareable and kind != "correctness":
        raise ValueError("only a correctness claim can be shareable")
    renewing = next((key for key in ("holder", "co_holder") if (gpu.get(key) or {}).get("slug") == slug), None)
    if renewing and after_grant is not None:
        why = _other_grant(slug, gpu[renewing], after_grant)
        if why is None:
            return GPU_NO_CLAIM, (f"{slug} still holds grant {after_grant}: `fleet.py gpu release {slug} --grant "
                                  f"{after_grant}` first, then queue it again; nothing was queued")
        return GPU_NO_CLAIM, f"a requeue never renews a holder: {why}; nothing was queued"
    if after_grant is not None and any(e["slug"] == slug for e in gpu.get("queue", [])):
        # Someone queued this slug after the round released it: that entry is theirs, kind and
        # --not-before included, and the requeue's purpose (a queued claim) already holds.
        return GPU_QUEUED, f"{slug} is already queued: the requeue after grant {after_grant} changed nothing"
    if after_grant is not None and gpu.get("released", {}).get(slug) != after_grant:
        return GPU_NO_CLAIM, f"{slug} has no matching release for grant {after_grant}, nothing was queued"
    if renewing:
        # A holder's renewal changes its claim NOW: a --not-before cannot defer it, and it must not
        # break a share (the other holder stays on the box).
        if not_before_at and not_before_at > now:
            return GPU_REFUSED, (f"refused: {slug} holds the GPU, and a renewal takes effect now; drop --not-before "
                                 f"(or release, then claim with --not-before)")
        other = gpu.get("co_holder" if renewing == "holder" else "holder")
        if other and not can_share(other, {"kind": kind, "shareable": shareable}):
            return GPU_REFUSED, (f"refused: {slug} shares the GPU with {other['slug']}; a renewal as {kind}"
                                 f"{'' if shareable else ' without --shareable'} would end the share. Renew as a shareable "
                                 "correctness claim, or release and claim again once the box is yours alone")
        not_before_at = None
    if kind == "timing":
        if minutes > NIGHT_MINUTES:
            return GPU_REFUSED, f"refused: a {minutes}-min timing run is longer than the whole 23:00-08:00 night"
        start_at = max(now, not_before_at) if not_before_at else now
        window = active_window(gpu, start_at)
        if not timing_allowed(start_at, minutes, window):
            label = f"from --not-before {start_at:%H:%M} " if not_before_at and not_before_at > now else ""
            return GPU_REFUSED, _refusal(minutes, start_at, window, label)

    fields = {"kind": kind, "minutes": minutes}
    extras = {"estimate": estimate, "not_before": not_before_at.isoformat() if not_before_at else None,
              "pid": pid, "pid_start": pid_start if pid else None, "shareable": shareable or None,
              "reserved_at": None, "requeued_at": None, "blocked_since": None, "passed_over": None, "ready": list(ready) if ready else None,
              "clock": "quiet" if clocked and kind == "timing" else None}

    def apply(entry: dict, elapsed: int = 0) -> None:
        entry.update(fields)
        entry["minutes"] = elapsed + minutes
        for key, value in extras.items():
            if value is None:
                entry.pop(key, None)
            else:
                entry[key] = value
        if estimate is not None:
            entry["estimate"] = elapsed + estimate

    def set_owner(entry: dict) -> None:
        # `for` is kept unless given: a renewal from another directory (the base repo, a baseline
        # worktree) must not turn a side claim into someone else's mid-run.
        if for_slug == slug:
            entry.pop("for", None)
        elif for_slug:
            entry["for"] = for_slug
        elif inferred_for and inferred_for != slug and not entry.get("for"):
            entry["for"] = inferred_for

    for key in ("holder", "co_holder"):
        h = gpu.get(key)
        if h and h["slug"] == slug:
            elapsed = max(0, int((now - parse_time(h["since"])).total_seconds() // 60))
            previous = owner(h)
            set_owner(h)
            moved, reserved = owner(h) != previous, is_reserved(h)
            # A run that is measuring keeps its clock. A claim that is not (reserved, not started, of
            # another kind or another worktree's until now) starts its run afresh, with all its minutes.
            fresh = clocked and kind == "timing" and (reserved or moved or not is_measuring(gpu, h, now))
            apply(h, 0 if fresh else elapsed)
            if fresh:
                h["since"] = now.isoformat()
                _stop_clock(h)
            if reserved or moved:
                _new_grant(h, now)
            elif not is_clocked(h):
                _stop_clock(h)
            settle_quiet(gpu, now, clear)
            h.pop("not_before", None)
            role = "holds" if key == "holder" else "shares"
            if fresh:
                return GPU_GRANTED, f"granted: {slug} {role} the GPU ({kind}, {minutes} min){START_HINT.format(slug=slug)}"
            return GPU_GRANTED, f"granted: {slug} {role} the GPU ({kind}), now until ~{claim_end(h):%H:%M}"

    # Consume the release only on admission. A refused timing claim can retry with --not-before.
    gpu.get("released", {}).pop(slug, None)
    queue = gpu.setdefault("queue", [])
    entry = next((e for e in queue if e["slug"] == slug), None)
    if entry is None:
        entry = {"slug": slug, "queued_at": now.isoformat()}
        queue.append(entry)
    set_owner(entry)
    apply(entry)
    promote(gpu, now, usable, clear=clear)
    for key, role in (("holder", "holds"), ("co_holder", "shares")):
        h = gpu.get(key)
        if h and h["slug"] == slug:
            for k in ("queued_at", "promoted_at"):  # granted at once: a claim, not a promotion
                h.pop(k, None)
            if is_clocked(h):
                return GPU_GRANTED, (f"granted: {slug} {role} the GPU ({kind}, {minutes} min"
                                     f"{f', ~{estimate} expected' if estimate else ''}){START_HINT.format(slug=slug)}")
            return GPU_GRANTED, (f"granted: {slug} {role} the GPU ({kind}, {minutes} min"
                                 f"{f', ~{estimate} expected' if estimate else ''}); `fleet.py gpu release {slug}` when done")
    holder = gpu.get("holder")
    pos = next(p for p, e in enumerate(gpu["queue"], start=1) if e["slug"] == slug)
    start = next(s for e, s in gpu_schedule(gpu, now) if e["slug"] == slug)
    if holder:
        behind = f"behind {holder['slug']} ({holder['kind']}, expected to end ~{estimated_end(holder, now):%H:%M})"
    elif not_before_at and not_before_at > now:
        behind = f"until --not-before {not_before_at:%H:%M}"
    elif gpu["queue"][pos - 1].get("blocked_since"):
        behind = "until a build that cannot be frozen has ended"
    elif in_handover(gpu, now):
        behind = "for the timing runs that are due now"
    else:
        behind = "for the night"
    return GPU_QUEUED, (f"queued: {slug} is #{pos} {behind}, estimated start ~{start:%Y-%m-%d %H:%M}; "
                        "`fleet.py gpu status` shows when it is yours")


def _elapsed_up(entry: dict, now: datetime) -> int:
    """Whole minutes since the claim started, rounded UP: `since + elapsed + N` then ends at least
    N minutes from now. Rounding down cut up to 59 s off an extension or a reservation."""
    seconds = max(0.0, (now - parse_time(entry["since"])).total_seconds())
    return int(-(-seconds // 60))


def _keep_for(gpu: dict, h: dict, minutes: int, now: datetime, what: str) -> tuple[int, str] | None:
    """Refusal text when `h` may not keep the box `minutes` more from now, else None. A timing
    claim stays inside the night (or the owner's window): past 08:00 it would hold every other
    worktree's build off in the daytime. Checked against the end actually stored."""
    if minutes <= 0:
        raise ValueError("minutes must be positive")
    if h["kind"] == "timing":
        window = active_window(gpu, now)
        end = parse_time(h["since"]) + timedelta(minutes=_elapsed_up(h, now) + minutes)
        if not timing_allowed(now, (end - now).total_seconds() / 60, window):
            end = timing_window_end(now, window)
            past = f"run past {end:%H:%M}" if end else "run in the daytime"
            return GPU_REFUSED, (f"refused: {what} {h['slug']}'s timing claim by {minutes} min would {past}; "
                                 f"timing runs stay inside {TIMING_START_HOUR:02d}:00-{TIMING_END_HOUR:02d}:00 or the owner's window")
    return None


def gpu_extend(gpu: dict, slug: str, minutes: int, now: datetime, grant: str | None = None, clear=None) -> tuple[int, str]:
    """Mutates gpu. The holder keeps the box `minutes` more from now, with its kind and flags
    (#1920 item 2: chained runs without a gap). Ends a reservation: the box is in use again.
    `grant`: only the holder under that grant, and not reserved (GPU_NO_CLAIM and nothing changed
    otherwise). `clear`: see _next_run(); its worktree may have started a build in the reservation."""
    h = next((h for h in holders(gpu) if h["slug"] == slug), None)
    why = _other_grant(slug, h, grant) if grant is not None else None
    if why:
        return GPU_NO_CLAIM, why + "; nothing extended"
    if h is None:
        return GPU_NO_CLAIM, f"{slug} does not hold the GPU; nothing to extend (`fleet.py gpu claim` it)"
    refusal = _keep_for(gpu, h, minutes, now, "extending")
    if refusal:
        return refusal
    if is_clocked(h) and not is_reserved(h) and not is_measuring(gpu, h, now):
        # Nothing is used yet, or it overran and the builds went on: `minutes` count from its start.
        if h.get("quiet_at"):
            _stop_clock(h)
            h["since"] = now.isoformat()
        h["minutes"] = minutes
    else:
        h["minutes"] = _elapsed_up(h, now) + minutes
    h.pop("estimate", None)  # the old estimate was for the old end; the extension's max is the new one
    if h.pop("reserved_at", None):
        _new_grant(h, now)
        if is_clocked(h):
            h["minutes"], h["since"] = minutes, now.isoformat()
    settle_quiet(gpu, now, clear)
    if not_started(h):
        return GPU_GRANTED, f"extended: {slug} holds the GPU ({h['kind']}, {minutes} min){START_HINT.format(slug=slug)}"
    return GPU_GRANTED, f"extended: {slug} holds the GPU ({h['kind']}) until ~{claim_end(h):%H:%M}"


def gpu_release(gpu: dict, slug: str, now: datetime, hold_for: int | None = None,
                grant: str | None = None, usable=None, clear=None) -> tuple[int, str]:
    """Mutates gpu. Returns (exit code, message). The holder releasing hands the box to the next
    allowed claim. A slug with no claim is an error (GPU_NO_CLAIM): a typo would otherwise leave the
    real claim held while its worker believes it let the box go (#1890).

    `hold_for` (#1920 item 2): the run is over but the next one in the chain starts within that
    many minutes. The holder keeps the box, idle and marked reserved, until then: the queue waits
    and a timing claim still holds other worktrees' builds off. Its next `gpu claim` (or `gpu
    extend`) takes the box straight back; with neither, expire() releases it at the end.

    `grant`: only the holder under that grant, and not reserved; a replacement grant of the same
    slug, its queued claim, or a reservation is left untouched (GPU_NO_CLAIM). `usable`, `clear`:
    promote()'s predicates for the claim that takes the box next (#2100, #2158)."""
    if grant is not None:
        why = _other_grant(slug, next((h for h in holders(gpu) if h["slug"] == slug), None), grant)
        if why:
            return GPU_NO_CLAIM, why + "; nothing was released"
    if hold_for is not None:
        if not 0 < hold_for <= HOLD_FOR_MAX_MINUTES:
            raise ValueError(f"--hold-for must be 1-{HOLD_FOR_MAX_MINUTES} min: a reservation bridges chained runs")
        h = next((h for h in holders(gpu) if h["slug"] == slug), None)
        if h is None:
            queued = any(e["slug"] == slug for e in gpu.get("queue", []))
            return GPU_NO_CLAIM, (f"{slug} {'is only queued' if queued else 'had no GPU claim'}: --hold-for keeps a held box; "
                                  "nothing was released")
        if is_reserved(h):
            return GPU_REFUSED, (f"refused: {slug} is already reserved until ~{claim_end(h):%H:%M}; a reservation bridges one "
                                 f"gap and is not renewed. Claim for the next run, or `fleet.py gpu release {slug}`")
        refusal = _keep_for(gpu, h, hold_for, now, "reserving")
        if refusal:
            return refusal[0], refusal[1] + "; nothing was released (release without --hold-for)"
        h["minutes"] = _elapsed_up(h, now) + hold_for
        h["reserved_at"] = now.isoformat()
        for key in ("estimate", "pid", "pid_start"):  # the run that owned them is over
            h.pop(key, None)
        settle_quiet(gpu, now)
        waiting = len(gpu.get("queue", []))
        return 0, (f"reserved: {slug}'s run is over and the box stays its own until ~{claim_end(h):%H:%M}"
                   f"{f' ({waiting} queued wait)' if waiting else ''}; `fleet.py gpu claim {slug} ...` takes it "
                   f"straight back, `fleet.py gpu release {slug}` frees it now")
    for key in ("holder", "co_holder"):
        h = gpu.get(key)
        if h and h["slug"] == slug:
            if grant is not None:
                gpu.setdefault("released", {})[slug] = grant
            gpu[key] = None
            promoted = promote(gpu, now, usable, clear=clear)
            if "co_holder" in gpu and not gpu["co_holder"]:
                gpu.pop("co_holder")
            rest = [f"{x['slug']} now holds it ({x['kind']})" for x in holders(gpu) if x is promoted]
            left = [f"{x['slug']} still {'holds' if x is gpu.get('holder') else 'shares'} it" for x in holders(gpu) if x is not promoted]
            nxt = "; " + "; ".join(rest + left) if rest or left else "; the box is free"
            return 0, f"released: {slug} gave up the GPU{nxt}"
    queue = gpu.get("queue", [])
    for i, entry in enumerate(queue):
        if entry["slug"] == slug:
            del queue[i]
            promote(gpu, now, usable, clear=clear)  # builds may have stood still for it alone, and the box been kept for it
            return 0, f"released: {slug} left the GPU queue"
    holder = gpu.get("holder")
    held = f"the holder is {holder['slug']}" if holder else "nobody holds the box"
    queued = ", ".join(e["slug"] for e in queue)
    return GPU_NO_CLAIM, (f"{slug} had no GPU claim ({held}{f'; queued: {queued}' if queued else ''}); "
                          "nothing was released. Check the slug: `fleet.py gpu status`")


def gpu_ack_grant(gpu: dict, slug: str, grant: str, now: datetime) -> tuple[int, str]:
    """Compare and acknowledge exactly one claim under the transaction's ledger lock."""
    h = next((h for h in holders(gpu) if h["slug"] == slug), None)
    why = _other_grant(slug, h, grant)
    if why:
        return GPU_NO_CLAIM, why
    if gpu_ack(gpu, slug, now, (slug, grant)):
        return 0, f"acknowledged: {slug} holds the GPU"
    return 0, f"{slug} holds the GPU; nothing to acknowledge"


def gpu_ack(gpu: dict, slug: str, now: datetime, scope: tuple[str, str] | None = None) -> bool:
    """The holder's worker has seen that it holds the box. True when that changed the ledger.
    `slug` is the claim's own slug or the worktree it is `for`: a worktree's command acknowledges
    every promotion of its claims (a side claim and its own claim may both hold, as sharers). A
    slug that names a side claim (one held `for` another worktree) acknowledges that claim alone,
    not a claim someone made `for` a worktree of the same name."""
    changed = False
    side = any(h["slug"] == slug and h.get("for") not in (None, slug) for h in holders(gpu))
    for h in holders(gpu):
        if scope is not None and (h["slug"], grant_of(h)) != scope:
            continue
        if (h["slug"] == slug or (not side and h.get("for") == slug)) and h.get("promoted_at") and not h.get("acked_at"):
            h["acked_at"] = now.isoformat()
            changed = True
    return changed


def open_window(gpu: dict, until: datetime, reason: str, now: datetime) -> str:
    """The owner's override: timing claims may start now and run until `until` (one night)."""
    if until <= now:
        raise ValueError("--open-until must be in the future")
    if until - now > timedelta(hours=24):
        raise ValueError("an override lasts one night: --open-until must be within 24 h")
    if not reason.strip():
        raise ValueError("--reason is required: the override is the owner's word")
    gpu["window"] = {"opened_at": now.isoformat(), "open_until": until.isoformat(), "reason": reason.strip()}
    return f"timing window open now until {until:%Y-%m-%d %H:%M} ({reason.strip()})"


# --- reading it ---------------------------------------------------------------------------

def gpu_schedule(gpu: dict, now: datetime) -> list[tuple[dict, datetime]]:
    """Each queued claim with its estimated start, earliest first, by running promote()'s own
    choice forward from the holder's expected end (its estimate): correctness claims go when the
    box frees, a timing claim when it fits in a night, a --not-before claim not before its time.
    Sharing is ignored, so a shareable claim's start is an upper bound. An estimate, not a promise."""
    current = holders(gpu)
    t = max([now] + [estimated_end(h, now) for h in current])
    waiting = list(gpu.get("queue", []))
    out = []
    while waiting:
        i = pick_next(waiting, t, window_at(gpu, t))
        if i is None:  # nothing eligible now: jump to the earliest time one becomes eligible
            t = min(earliest_allowed(e, t, gpu) for e in waiting)
            continue
        entry = waiting.pop(i)
        out.append((entry, t))
        t = t + timedelta(minutes=estimate_minutes(entry))
    return out


def _claim_text(entry: dict) -> str:
    parts = [entry["kind"], f"{max_minutes(entry)} min max" if entry.get("estimate") else f"{max_minutes(entry)} min"]
    if entry.get("estimate"):
        parts.append(f"~{entry['estimate']} expected")
    if entry.get("shareable"):
        parts.append("shareable")
    if entry.get("pid"):
        parts.append(f"ends with pid {entry['pid']}")
    if entry.get("for"):
        parts.append(f"for {entry['for']}")
    if entry.get("ready"):
        parts.append(f"measures {' '.join(entry['ready'])}")
    return ", ".join(parts)


def builds_ahead(claim: dict, slots: list[dict], slug_of_path) -> list[dict]:
    """The held build-lock slots a timing holder's run waits for. `slug_of_path(path)` maps a slot's
    worktree to its fleet slug. A held slot whose holder record is unreadable counts: it may be
    anyone's. A correctness claim waits for nothing, and neither does a reservation.

    A clocked claim (#2158) waits for the builds that are not standing still for it: before
    `gpu start` asks them to, those that cannot be frozen; after, every one not frozen for this grant,
    its own worktree's included, since that would compile into its run as well (the lock starts no
    further build of it from then on).

    A claim of an older fleet.py waits for every held slot not in its owner's worktree to end (#1920)."""
    if claim.get("kind") != "timing" or is_reserved(claim):
        return []
    me, asked, grant = owner(claim), claim.get("start_asked_at"), grant_of(claim)
    ahead, seen = [], set()
    for s in slots:
        if not s.get("held"):
            continue
        slug = slug_of_path(s["worktree"]) if s.get("worktree") else None
        if is_clocked(claim):
            still = s.get("paused_grant") == grant if asked else s.get("pausable") and slug != me
        else:
            still = slug == me
        # An exclusive build holds every slot under one pid: one build, named once.
        if not still and (s.get("pid") is None or s["pid"] not in seen):
            seen.add(s.get("pid"))
            why = s.get("pause_reason") if is_clocked(claim) and not s.get("pausable") else None
            ahead.append({**s, "slug": slug, **({"why": why} if why else {})})
    return ahead


def cannot_freeze(claim: dict, ahead: list[dict]) -> list[dict]:
    """Of builds_ahead(), those `gpu start` must wait out rather than ask to stand still: the lock
    never freezes the claim's own worktree's builds."""
    return [s for s in ahead if s.get("slug") == owner(claim) or not s.get("pausable")]


def may_start(entry: dict, blocked: bool, now: datetime) -> bool:
    """Whether a due clocked claim may take the box (#2158). While a build it would have to wait out
    runs (`blocked`), it stays queued, so correctness claims and builds use the box. After
    DRAIN_AFTER_MINUTES it takes the box all the same: the lock then lets no further build of that
    kind start, so the wait is bounded by the builds already running."""
    if not blocked:
        entry.pop("blocked_since", None)
        return True
    since = parse_time(entry.setdefault("blocked_since", now.isoformat()))
    return now - since >= timedelta(minutes=DRAIN_AFTER_MINUTES)


def describe_builds(slots: list[dict]) -> str:
    """Each build named by its worktree's slug: the lock records the build's cwd, often OloEditor/."""
    names = [(s.get("slug") or s.get("worktree") or "unknown worktree")
             + (f": cannot be frozen, {s['why']}" if s.get("why") else "")
             for s in slots]
    return f"{len(slots)} build{'s' if len(slots) != 1 else ''} still running ({', '.join(names)})"


def paused_lines(slots: list[dict], slug_of_path) -> list[str]:
    """What stands still, for whom and until when (#2158)."""
    lines, seen = [], set()
    for s in slots:
        if not s.get("held") or not s.get("paused_for") or s.get("pid") in seen:
            continue
        seen.add(s.get("pid"))
        who = (slug_of_path(s["worktree"]) if s.get("worktree") else None) or s.get("worktree") or "unknown worktree"
        lines.append(f"paused: {who}'s build (pid {s.get('pid')}) since {parse_time(s['paused_at']):%H:%M} for "
                     f"{s['paused_for']}, until {parse_time(s['paused_until']):%H:%M} at the latest")
    return lines


def gpu_lines(gpu: dict, now: datetime, waits: dict[str, list[dict]] | None = None,
              paused: list[str] | None = None, unused: dict[str, str] | None = None) -> list[str]:
    """`waits` maps a holder's slug to the builds_ahead() its run waits for; None = not read.
    `paused`: paused_lines(). `unused`: why a queued claim that was passed over would be again."""
    lines = []
    for key, label in (("holder", "holder"), ("co_holder", "sharing")):
        h = gpu.get(key)
        if h:
            left = int((claim_end(h) - now).total_seconds() // 60)
            when = f"~{left} min left" if left >= 0 else f"OVERDUE by {-left} min"
            if is_reserved(h):
                when = f"reserved between runs since {parse_time(h['reserved_at']):%H:%M}, ~{max(left, 0)} min left"
            ahead = (waits or {}).get(h["slug"])
            wait = f"; WAITING for {describe_builds(ahead)}: start the timed run once they end" if ahead else ""
            if not_started(h):
                when = "its minutes have not started" + (", asking builds to stand still" if h.get("start_asked_at") else "")
                wait = f"; WAITING for {describe_builds(ahead)}" if ahead else ""
            elif is_clocked(h) and not is_reserved(h):
                when = f"measuring since {parse_time(h['quiet_at']):%H:%M}, {when}"
                wait = f"; NOT QUIET: {describe_builds(ahead)}" if ahead else ""
            lines.append(f"{label} {h['slug']}: {_claim_text(h)} from {h['since']} ({when}), grant {grant_of(h)}{wait}")
        elif key == "holder":
            lines.append("holder: none (free)")
    if in_handover(gpu, now):
        lines.append(f"between timing runs: builds stand still for {gpu['quiet']['slug']} until "
                     f"{parse_time(gpu['quiet']['until']):%H:%M} at the latest")
    lines += paused or []
    for pos, (entry, start) in enumerate(gpu_schedule(gpu, now), start=1):
        nb = f", not before {not_before(entry):%H:%M}" if entry.get("not_before") else ""
        blocked = f", due since {parse_time(entry['blocked_since']):%H:%M} behind a build that cannot be frozen" \
            if entry.get("blocked_since") else ""
        if (unused or {}).get(entry["slug"]):
            blocked += f"; PASSED OVER since {parse_time(entry['passed_over']['since']):%Y-%m-%d %H:%M}: {unused[entry['slug']]}"
        lines.append(f"queue {pos}. {entry['slug']}: {_claim_text(entry)}{nb}, from ~{start:%Y-%m-%d %H:%M}{blocked}")
    window = active_window(gpu, now)
    if window:
        lines.append(f"timing window: owner override, open until {parse_time(window['open_until']):%Y-%m-%d %H:%M} ({window.get('reason', '')})")
    return lines


def gpu_events(prev: dict | None, cur: dict | None) -> list[str]:
    prev, cur = prev or empty_gpu(), cur or empty_gpu()
    events = []
    prev_queued = {e["slug"] for e in prev.get("queue", [])}
    cur_queued = {e["slug"] for e in cur.get("queue", [])}
    promoted = set()
    for key in ("holder", "co_holder"):
        ph, ch = prev.get(key), cur.get(key)
        same = ph and ch and ph["slug"] == ch["slug"] and grant_of(ph) == grant_of(ch)
        if ph and not same and not any(ph["slug"] == h["slug"] and grant_of(ph) == grant_of(h) for h in holders(cur)):
            events.append(f"gpu-released {ph['slug']} ({ph['kind']})")
        if ch and not same and not any(ch["slug"] == h["slug"] and grant_of(ch) == grant_of(h) for h in holders(prev)):
            how = "gpu-promoted" if ch["slug"] in prev_queued or ch.get("queued_at") else "gpu-claimed"
            share = " (sharing)" if key == "co_holder" else ""
            events.append(f"{how} {ch['slug']}{share}: {ch['kind']}, {ch['minutes']} min")
            promoted.add(ch["slug"])
    prev_reserved = {h["slug"]: h.get("reserved_at") for h in holders(prev)}
    for h in holders(cur):
        if is_reserved(h) and prev_reserved.get(h["slug"]) != h["reserved_at"]:
            events.append(f"gpu-reserved {h['slug']}: between runs until {claim_end(h):%H:%M}")
    for slug in sorted(cur_queued - prev_queued):
        entry = next(e for e in cur["queue"] if e["slug"] == slug)
        events.append(f"gpu-queued {slug}: {entry['kind']}, {entry['minutes']} min")
    for slug in sorted(prev_queued - cur_queued - promoted):
        events.append(f"gpu-left-queue {slug}")
    pw, cw = prev.get("window"), cur.get("window")
    if cw and cw != pw:
        events.append(f"gpu-window-opened until {cw.get('open_until')}: {cw.get('reason', '')}")
    elif pw and not cw:
        events.append("gpu-window-closed")
    return events


def gpu_standing(gpu: dict | None, now: datetime, alive=None) -> list[str]:
    """Rows that need someone: an overdue claim (past its max), a promotion nobody acknowledged
    for UNACKED_PROMOTION_MINUTES, a claim whose process exited (shown until a saving call drops
    it), and a timing claim the queue pushes past tonight's window."""
    gpu = gpu or empty_gpu()
    rows = []
    waiting = len(gpu.get("queue", []))
    for h in holders(gpu):
        if alive and h.get("pid") and not alive(int(h["pid"]), h.get("pid_start")):
            rows.append(f"gpu-process-gone {h['slug']}: process {h['pid']} exited; the next saving `fleet.py status` "
                        f"or `gpu` command releases the claim")
            continue
        if is_reserved(h):  # a reservation ends by itself at its end (expire): nothing to chase
            continue
        if claim_end(h) < now and not not_started(h):
            over = int((now - claim_end(h)).total_seconds() // 60)
            ask = f"ask worktree {owner(h)}'s session" if h.get("for") else "ask it"
            rows.append(f"gpu-overdue {h['slug']}: {h['kind']} claim of {h['minutes']} min is {over} min over"
                        f"{f', {waiting} queued behind it' if waiting else ''}; {ask}, or `fleet.py gpu release {h['slug']}`")
        if h.get("promoted_at") and not h.get("acked_at") and not h.get("start_asked_at"):
            silent = int((now - parse_time(h["promoted_at"])).total_seconds() // 60)
            if silent >= UNACKED_PROMOTION_MINUTES:
                rows.append(f"gpu-unacked {h['slug']}: promoted {silent} min ago and its worker has not acknowledged; "
                            f"message it (it may not poll), it acks with `fleet.py gpu {'start' if is_clocked(h) else 'ack'} {h['slug']} --grant {grant_of(h)}`")
    tonight_start = next_timing_start(now, 0, active_window(gpu, now))
    tonight_end = timing_window_end(tonight_start, active_window(gpu, tonight_start))
    for entry, start in gpu_schedule(gpu, now):
        if entry["kind"] == "timing" and tonight_end and start >= tonight_end and earliest_allowed(entry, now, gpu) < tonight_end:
            rows.append(f"gpu-timing-slips {entry['slug']}: the queue ahead pushes its {entry['minutes']}-min timing run "
                        f"past {tonight_end:%H:%M} to ~{start:%Y-%m-%d %H:%M}; reorder or shorten the claims ahead")
    return rows
