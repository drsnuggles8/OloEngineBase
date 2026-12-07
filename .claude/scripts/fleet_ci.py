"""GitHub Actions and CodeRabbit across the fleet: #1892 parts A (a CI section per open PR), D
(failures that span PRs, a red master, infrastructure re-runs, red nightlies) and E (CodeRabbit
slots), with #1891 item 16 (the CodeRabbit reset time).

Pure functions take the API data as arguments, so test_fleet_ci.py drives them with responses
recorded on 2026-11-30 (testdata/). The gatherers at the bottom take a `gh` callable (argv ->
parsed JSON or text) for the same reason. Nothing here posts, cancels or re-runs by itself:
`fleet.py ci rerun-infra --apply` and `ci nightly --file` are the only outward actions, and the
orchestrate skill §0 says when they are pre-authorized.
"""

from __future__ import annotations

import math
import re
from datetime import datetime, timedelta, timezone
from statistics import median

HISTORY_MAX_AGE = timedelta(hours=24)
HISTORY_RUNS_PER_WORKFLOW = 8
CROSS_PR_WINDOW = timedelta(hours=24)
NEW_LOGS_PER_GATHER = 5  # a job log is 2-30 MB: fetch a few new ones per gather, each once
CODERABBIT_SLOT_MINUTES = 45  # the fallback gap while the review history has too few refusals to fit one
CODERABBIT_FIT_MIN_PAIRS = 2  # refusals with a review before them that a fitted gap needs
CODERABBIT_FIT_LOOKBACK = timedelta(minutes=120)  # a review this long before a refusal still explains it
CODERABBIT_HISTORY_AGE = timedelta(hours=48)  # how long coderabbit_history.json keeps a review or a refusal
CODERABBIT_MAX_GAP = 60  # min: a longer `reset - review` is not that review's window (see quota_model)
CODERABBIT_FILE_LIMIT = 100
CODERABBIT_LOGINS = ("coderabbitai[bot]", "coderabbitai")


def parse_ts(value: str | None) -> datetime | None:
    """GitHub's `2026-11-30T06:26:37Z`; its zero time `0001-01-01T00:00:00Z` means not yet."""
    if not value or value.startswith("0001-"):
        return None
    return datetime.fromisoformat(value.replace("Z", "+00:00"))


def minutes(delta: timedelta) -> float:
    return delta.total_seconds() / 60


# --- A: the CI section --------------------------------------------------------------------

def check_key(workflow: str | None, name: str | None) -> str:
    return f"{workflow} / {name}" if workflow else (name or "?")


def job_ref(url: str | None) -> tuple[int, int] | None:
    """(run id, job id) from a check's detailsUrl `.../actions/runs/<run>/job/<job>`."""
    match = re.search(r"/actions/runs/(\d+)/job/(\d+)", url or "")
    return (int(match.group(1)), int(match.group(2))) if match else None


def job_samples(workflow: str, jobs: list[dict]) -> dict[str, list[float]]:
    """Successful jobs of one run -> {check key: [duration minutes]}."""
    out: dict[str, list[float]] = {}
    for job in jobs:
        start, end = parse_ts(job.get("started_at")), parse_ts(job.get("completed_at"))
        if job.get("conclusion") == "success" and start and end and end > start:
            out.setdefault(check_key(workflow, job.get("name")), []).append(round(minutes(end - start), 1))
    return out


def medians(samples: dict[str, list[float]]) -> dict[str, float]:
    return {key: round(median(values), 1) for key, values in samples.items() if values}


def pr_ci(rollup: list[dict], med: dict[str, float], now: datetime) -> dict:
    """One PR's in-flight CI from its statusCheckRollup: what runs, how far in, the estimated
    finish from the history medians, and what a push now throws away. A push into a running run
    cancels it (#1892: Windows runs were cancelled 79 min in on average)."""
    running, queued, unknown = [], [], []
    finish = None
    for item in rollup or []:
        if item.get("__typename") not in (None, "CheckRun"):
            continue
        status = (item.get("status") or "").upper()
        if status == "COMPLETED" or not status:
            continue
        key = check_key(item.get("workflowName"), item.get("name"))
        est = med.get(key)
        start = parse_ts(item.get("startedAt"))
        if status == "IN_PROGRESS" and start:
            elapsed = round(minutes(now - start))
            running.append({"check": key, "elapsed": elapsed, "median": est, "over": bool(est and elapsed > est)})
            end = start + timedelta(minutes=est) if est else None
        else:
            queued.append({"check": key, "median": est})
            end = now + timedelta(minutes=est) if est else None
        if end is None:
            unknown.append(key)
        else:
            end = max(end, now)
            finish = end if finish is None or end > finish else finish
    running.sort(key=lambda r: -r["elapsed"])
    cost = running[0] if running else None
    # One offset for every estimate: a start from GitHub is UTC, `now` is local; consumers (the mod's
    # clockTime) read the written hour, so write it in `now`'s zone.
    return {"running": running, "queued": len(queued), "finish": finish.astimezone(now.tzinfo).isoformat() if finish else None,
            "unknown": sorted(unknown), "push_cost": cost["elapsed"] if cost else 0,
            "push_cost_check": cost["check"] if cost else None}


def ci_line(number: str, ci: dict, local_tz) -> str | None:
    """`#1893: 7 running, 0 queued; longest Windows / build 134/~167 min; done ~10:40; a push now
    throws away ~134 min`. None when nothing runs."""
    if not ci["running"] and not ci["queued"]:
        return None
    parts = [f"#{number}: {len(ci['running'])} running, {ci['queued']} queued"]
    if ci["running"]:
        top = ci["running"][0]
        parts.append(f"longest {top['check']} {top['elapsed']}/{'~%g' % top['median'] if top['median'] else '?'} min"
                     + (" (past its median)" if top.get("over") else ""))
    if ci["finish"]:
        parts.append(f"done ~{datetime.fromisoformat(ci['finish']).astimezone(local_tz):%H:%M}"
                     + (f" (no history for {len(ci['unknown'])} check(s))" if ci["unknown"] else ""))
    else:
        parts.append("finish unknown (no history)")
    if ci["push_cost"]:
        parts.append(f"a push now throws away ~{ci['push_cost']} min ({ci['push_cost_check']})")
    return "; ".join(parts)


# --- D: reading a failed job's log --------------------------------------------------------

INFRA_SIGNATURES = (
    (re.compile(r"The runner has received a shutdown signal|lost communication with the server", re.I), "runner lost"),
    (re.compile(r"The hosted runner encountered an error|The self-hosted runner .* went offline", re.I), "runner error"),
    (re.compile(r"packages\.microsoft\.com.*\b403\b|\b403\b.*packages\.microsoft\.com", re.I), "apt 403 (packages.microsoft.com)"),
    (re.compile(r"vcpkg.*(?:connection reset|disconnected|failed to download|could not resolve)", re.I), "vcpkg download"),
    (re.compile(r"Could not resolve host|Temporary failure in name resolution|ECONNRESET", re.I), "network"),
    (re.compile(r"No space left on device", re.I), "disk full"),
)
GTEST_FAILED = re.compile(r"\[  FAILED  \] ([A-Za-z_][\w/]*\.[\w/]+)(?: \(\d+ ms\))?\s*$")
CTEST_FAILED = re.compile(r"^\s*\d+ - (\S+) \((?:Failed|Timeout|SEGFAULT|Subprocess aborted)\)")
PY_FAILED = re.compile(r"^(?:FAIL|ERROR): (test\w+) \(([\w.]+)\)")
COMPILE_ERROR = re.compile(r"([\w./\\-]+\.(?:cpp|h|hpp|c|cc|glsl|cs))[(:](\d+).*?\b(?:fatal )?error\b[ :]")
STEP_TIMEOUT = re.compile(r"The action '(.+?)' has timed out after (\d+) minutes")
GTEST_RUN = re.compile(r"\[ RUN      \] (\S+)")
GTEST_DONE = re.compile(r"\[ {7}OK \] (\S+)|\[  FAILED  \] (\S+)|\[  SKIPPED \] (\S+)")
STAMP = re.compile(r"^\d{4}-\d\d-\d\dT[\d:.]+Z ")


def parse_job_log(text: str) -> dict:
    """What failed in one job: test names (gtest, ctest, unittest), compile errors by file, a step
    timeout with the test that was running, and an infrastructure signature. Infrastructure counts
    only when no test or compile failure explains the job."""
    tests, compile_files, timeout, running = [], [], None, None
    for raw in text.splitlines():
        line = STAMP.sub("", raw)
        if m := GTEST_FAILED.search(line):
            if m.group(1) not in tests:
                tests.append(m.group(1))
        elif m := CTEST_FAILED.search(line) or PY_FAILED.search(line):
            if m.re is CTEST_FAILED:
                name = m.group(1)
            else:  # Python 3.11+ prints the full id in the parentheses; older ones only the class path
                name = m.group(2) if m.group(2).endswith("." + m.group(1)) else f"{m.group(2)}.{m.group(1)}"
            if name not in tests:
                tests.append(name)
        if m := COMPILE_ERROR.search(line):
            path = m.group(1).replace("\\", "/").rsplit("/OloEngineBase/", 1)[-1].lstrip("/")
            if path not in compile_files:
                compile_files.append(path)
        if m := GTEST_RUN.search(line):
            running = m.group(1)
        elif (m := GTEST_DONE.search(line)) and running in m.groups():
            running = None
        if m := STEP_TIMEOUT.search(line):
            timeout = {"step": m.group(1), "minutes": int(m.group(2)), "running": running}
    infra = None
    if not tests and not compile_files:
        infra = next((label for pattern, label in INFRA_SIGNATURES if pattern.search(text)), None)
    return {"tests": tests, "compile": compile_files, "timeout": timeout, "infra": infra}


def signatures(parsed: dict) -> list[str]:
    """Comparable failure names: `test X`, `compile X`, `timeout <step> (running X)`."""
    out = [f"test {t}" for t in parsed.get("tests", [])] + [f"compile {f}" for f in parsed.get("compile", [])]
    t = parsed.get("timeout")
    if t:
        out.append(f"timeout {t['step']}" + (f" (running {t['running']})" if t.get("running") else ""))
    return out


def cross_pr_rows(failures: dict[str, list[str]]) -> list[str]:
    """`failures`: source (`#1893`, `master`) -> signatures from its failed jobs within the window.
    A signature on two or more sources is one row: one ci-triage pass, every worker told."""
    seen: dict[str, list[str]] = {}
    for source, sigs in failures.items():
        for sig in set(sigs):
            seen.setdefault(sig, []).append(source)
    rows = []
    for sig, sources in sorted(seen.items()):
        if len(sources) >= 2:
            where = ", ".join(sorted(sources, key=lambda s: (s != "master", s)))
            rows.append(f"ci-cross-pr {sig}: failing on {where}; run one ci-triage pass and message every affected worker")
    return rows


# --- D: master and the nightlies ----------------------------------------------------------

RED_CONCLUSIONS = ("failure", "timed_out")  # red for master and the nightlies; cancelled/skipped are neither


def is_red(run: dict) -> bool:
    return run.get("conclusion") in RED_CONCLUSIONS


def completed_runs(runs: list[dict], events: tuple[str, ...]) -> dict[str, list[dict]]:
    """workflow name -> completed, not-cancelled master runs of these events, newest first."""
    out: dict[str, list[dict]] = {}
    for r in sorted(runs, key=lambda r: r["created_at"], reverse=True):
        if r.get("head_branch", "master") == "master" and r["event"] in events and r["status"] == "completed" \
                and r["conclusion"] not in ("cancelled", "skipped"):
            out.setdefault(r["name"], []).append(r)
    return out


def first_red(history: list[dict]) -> dict | None:
    """The oldest failure in the run of failures that ends at the newest run (newest-first input)."""
    first = None
    for r in history:
        if not is_red(r):
            break
        first = r
    return first


def nightly_rows(runs: list[dict]) -> list[dict]:
    """A scheduled master workflow red on its last two nights (different days) -> one record:
    workflow, the red days, the first red run. Replaces the bot's one-red-run trigger (#1879)."""
    out = []
    for name, history in sorted(completed_runs(runs, ("schedule",)).items()):
        by_day: dict[str, dict] = {}
        for r in history:  # newest first: keep each day's newest run
            by_day.setdefault(r["created_at"][:10], r)
        days = sorted(by_day, reverse=True)[:2]
        if len(days) == 2 and all(is_red(by_day[d]) for d in days):
            nightly = [by_day[d] for d in sorted(by_day, reverse=True)]  # each night's newest run, newest first
            out.append({"workflow": name, "days": sorted(days), "first_red": first_red(nightly), "latest": history[0]})
    return out


def master_red_rows(runs: list[dict], nightly_names: set[str]) -> list[str]:
    """The newest completed push or scheduled master run of a workflow failed. A workflow the
    nightly rule already reports is left to that row."""
    rows = []
    for name, history in sorted(completed_runs(runs, ("push", "schedule")).items()):
        latest = history[0]
        if not is_red(latest) or (latest["event"] == "schedule" and name in nightly_names):
            continue
        green = next((r for r in history if r["conclusion"] == "success"), None)
        rows.append(f"master-red {name}: the {latest['event']} run {latest['id']} on {latest['head_sha'][:9]} failed "
                    f"({latest['created_at'][:16]}Z); don't merge master into a branch until it is green"
                    + (f", or merge {green['head_sha'][:9]} (its last green run)" if green else ""))
    return rows


NIGHTLY_LABEL = "ci-nightly-red"  # the label scripts/nightly_red_streak.py files under; issue_scores counts it as Tier 1


def workflow_file(record: dict) -> str:
    return (record["latest"].get("path") or "").rsplit("/", 1)[-1]


def tracks(issue: dict, name: str, path: str) -> bool:
    """Exactly this workflow: its file name as a whole token in the title or body (how the
    red-streak bot names it), or the exact title `ci nightly --file` writes. A display name that
    is a prefix of another's (`Vulkan`, `Vulkan Software Conformance`) never matches."""
    text = f"{issue.get('title') or ''}\n{issue.get('body') or ''}"
    if path and re.search(rf"(?<![\w.-]){re.escape(path)}(?![\w-]|\.\w)", text):  # a trailing full stop is fine
        return True
    return (issue.get("title") or "") == nightly_title(name)


def tracking_issue(record: dict, issues: list[dict]) -> dict | None:
    """The open `ci-nightly-red` issue for this workflow, if any."""
    return next((i for i in issues if tracks(i, record["workflow"], workflow_file(record))), None)


def nightly_green_rows(runs: list[dict], issues: list[dict]) -> list[str]:
    """An open nightly issue whose workflow's newest scheduled master run is green: closing it is
    the user's, so it is a row recommending closure, never a close."""
    latest = {name: history[0] for name, history in completed_runs(runs, ("schedule",)).items()}
    rows = []
    for issue in issues:
        for name, run in sorted(latest.items()):
            path = (run.get("path") or "").rsplit("/", 1)[-1]
            if run["conclusion"] == "success" and tracks(issue, name, path):
                rows.append(f"nightly-green #{issue['number']}: {name} was green on {run['created_at'][:10]} "
                            f"(run {run['id']}); recommend closing #{issue['number']} in the notification")
                break
    return rows


def nightly_issue_body(record: dict, failures: list[str]) -> str:
    first = record["first_red"] or record["latest"]
    lines = [
        f"The scheduled **{record['workflow']}** (`{workflow_file(record) or '?'}`) run on `master` has been red on "
        f"{' and '.join(record['days'])} (two nights in a row; filed by `fleet.py ci nightly --file`, #1892 part D).",
        "",
        f"- first red run in this streak: {first['id']} on `{first['head_sha'][:9]}` ({first['created_at']})",
        f"- latest red run: {record['latest']['id']} on `{record['latest']['head_sha'][:9]}`",
        "",
        "What failed, from the job logs:" if failures else "The job logs named no test, compile error or step timeout: triage by hand.",
    ]
    lines += [f"- {f}" for f in failures]
    lines += ["", "<!-- olo-score:begin -->", "## Score", "```olo-score", "capability: 0", "craft: 0", "stability: 3",
              "decay: 2", "effort: 2", "confidence: 0.5", "learning: 1", "fun: 0", "kano: table-stakes", "blocked_by: []",
              "blocks: []", 'areas: ["Tests/CI"]', f"scored: {datetime.now(timezone.utc):%Y-%m-%d}", "```",
              "<!-- olo-score:end -->"]
    return "\n".join(lines) + "\n"


def nightly_title(workflow: str) -> str:
    return f"Nightly red: {workflow} has failed on master two nights in a row"


# --- D: infrastructure re-runs ------------------------------------------------------------

def rerun_candidates(failed_jobs: list[dict], runs: dict[int, dict], logged: dict) -> list[dict]:
    """Failed jobs whose log reads as infrastructure, in a completed first-attempt run nobody has
    re-run yet (a worker's own `gh run rerun --failed` makes the attempt 2, so it is skipped)."""
    out = []
    for job in failed_jobs:
        run = runs.get(job["run"])
        if not job.get("infra") or not run or str(job["run"]) in logged:
            continue
        if run.get("status") == "completed" and int(run.get("run_attempt", 1)) == 1:
            out.append(job)
    return out


# --- E: CodeRabbit ------------------------------------------------------------------------

# The cooldown in the main comment's "Next included review available in ..." is a run of "N unit" parts:
# "38 minutes", "1 minute", "59 seconds" (#1968: a seconds-only refusal read as an unknown reset and scheduled
# no slot), and joined forms such as "1 hour and 5 minutes".
_UNIT = r"\d+\s*(?:hours?|minutes?|seconds?)\b"
RESET = re.compile(rf"Next included review available in\s+({_UNIT}(?:\s*(?:,\s*)?(?:and\s+)?{_UNIT})*)", re.I)
RESET_PART = re.compile(r"(\d+)\s*(hour|minute|second)", re.I)
SUMMARY_MARK = "auto-generated comment: summarize by coderabbit.ai"
LIMITED_MARK = "auto-generated comment: rate limited by coderabbit.ai"
TOO_MANY = re.compile(r"Too many files!.*?contains (\d+) files", re.S | re.I)
# Auto-review paused: the block stays in the main comment for good and names a commit it has not
# reviewed only while one is pending ("Latest commit, not reviewed: <sha>"); after a review only
# "Last reviewed commit: <sha>" is left (#1945, #1962 edit histories, 2026-12).
PAUSED_MARK = "auto-generated comment: review paused by coderabbit.ai"
PAUSED_END = "end of auto-generated comment: review paused by coderabbit.ai"
PAUSED_BEHIND = re.compile(r"Latest commit, not reviewed:\s*([0-9a-f]{7,40})", re.I)
WAITING_STATES = ("limited", "paused")  # a review of the head is owed: each gets a slot


def main_comment(comments: list[dict]) -> dict | None:
    """CodeRabbit's first summary comment on the PR: it EDITS this one in place after a refused
    trigger, and its edit time is what the reset counts from. The reply to `@coderabbitai review`
    is not read: until 2026-12 it carried no time at all (memory pushing-does-not-burn-a-coderabbit-slot),
    and since then it names the same time as the main comment's edit ("More included reviews will be
    available in 59 seconds", #1960's 00:40Z refusal). A reply that first says "Review triggered"
    can also be edited into a refusal some seconds later, so it is no acceptance either: the
    CodeRabbit check run is."""
    mine = [c for c in comments if (c.get("user") or {}).get("login") in CODERABBIT_LOGINS and SUMMARY_MARK in (c.get("body") or "")]
    return min(mine, key=lambda c: c["created_at"]) if mine else None


def reset_delta(body: str) -> timedelta | None:
    """The cooldown CodeRabbit names in a limited comment, or None when it names none."""
    if not (m := RESET.search(body)):
        return None
    total = timedelta()
    for count, unit in RESET_PART.findall(m.group(1)):
        total += timedelta(**{unit.lower() + "s": int(count)})
    return total


def paused_block(body: str) -> str | None:
    """The "Reviews paused" block of a main comment, or None. Only its own lines say whether a
    commit is owed a review: the walkthrough below it may quote anything."""
    start = body.find(PAUSED_MARK)
    if start < 0:
        return None
    end = body.find(PAUSED_END, start + len(PAUSED_MARK))
    return body[start:end] if end >= 0 else body[start:]


def coderabbit_state(comments: list[dict]) -> dict:
    """limited (with `reset` = updated_at + N, or None when the time is missing or unparseable),
    paused (auto-review paused with a commit not reviewed: it needs a trigger, and names no reset),
    skipped-files, reviewed, or none. Billing lines in the comment are ignored on purpose: its
    "subscription is cancelled" line was false here (2026-11-30)."""
    main = main_comment(comments)
    if not main:
        return {"state": "none", "reset": None, "updated_at": None}
    body, updated = main.get("body") or "", main.get("updated_at")
    if m := TOO_MANY.search(body):
        return {"state": "skipped-files", "files": int(m.group(1)), "reset": None, "updated_at": updated}
    if LIMITED_MARK in body or "Review limit reached" in body:
        reset = None
        try:
            edited = parse_ts(updated)
        except (TypeError, ValueError):
            edited = None
        if (delta := reset_delta(body)) is not None and edited:
            reset = (edited + delta).isoformat()
        return {"state": "limited", "reset": reset, "updated_at": updated}
    if (block := paused_block(body)) and (m := PAUSED_BEHIND.search(block)):
        return {"state": "paused", "unreviewed": m.group(1), "reset": None, "updated_at": updated}
    return {"state": "reviewed", "reset": None, "updated_at": updated}


def repo_reset(states: dict[str, dict]) -> dict | None:
    """The quota is one for the repository: the newest edited limited comment carries the reset."""
    limited = [(s.get("updated_at") or "", num, s.get("reset")) for num, s in states.items() if s.get("state") == "limited"]
    if not limited:
        return None
    updated, num, reset = max(limited)  # the newest edit is the quota's current state, even when its time is unknown
    return {"reset": reset, "from_pr": num, "updated_at": updated}


DONE_CONCLUSIONS = ("SKIPPED",)  # a job its `if:` left out (#1903: the jobs `ci-full-checks` would enable)


def ci_green(checks: dict) -> bool:
    """The head's CI is done and green, CodeRabbit's own check aside (it reads NEUTRAL while limited).
    SKIPPED is done. Every other non-SUCCESS conclusion still blocks, NEUTRAL from any other check
    included: an Actions job never concludes NEUTRAL, so one would come from an app nobody here
    has read (#1907)."""
    other = [c for c in checks.get("other", []) if not c.lower().startswith("coderabbit")
             and c.rsplit("=", 1)[-1].upper() not in DONE_CONCLUSIONS]
    failed = [c for c in checks.get("failed", []) if not c.lower().startswith("coderabbit")]  # its own check, either list
    return not checks.get("pending") and not failed and not other and bool(checks.get("success"))


# --- E: the quota model from the review history (#1907) ------------------------------------

REVIEW_MARK = "auto-generated comment by CodeRabbit for review status"


def review_times(reviews: list[dict]) -> list[str]:
    """CodeRabbit's reviews of one PR (the PR reviews API) -> each review's `submitted_at`. A
    review carries the review-status marker; a thread reply (an empty review) and a "Review
    continued from previous batch" part of the same review do not."""
    return sorted(r["submitted_at"] for r in reviews
                  if (r.get("user") or {}).get("login") in CODERABBIT_LOGINS and safe_ts(r.get("submitted_at"))
                  and REVIEW_MARK in (r.get("body") or ""))


def safe_ts(value) -> datetime | None:
    """parse_ts, with a malformed value (a hand-edited history file, a half-written record) as None."""
    try:
        return parse_ts(value) if isinstance(value, str) else None
    except ValueError:
        return None


def refusal(num: str, state: dict) -> dict | None:
    """A limited main comment with a known reset -> one refusal record; None otherwise."""
    if state.get("state") != "limited" or not safe_ts(state.get("reset")):
        return None
    at = safe_ts(state.get("updated_at"))
    return {"pr": str(num), "at": at.isoformat(), "reset": state["reset"]} if at else None


def merge_history(history: dict, reviews: dict[str, list[str]], refusals: list[dict], now: datetime) -> dict:
    """coderabbit_history.json + what one gather saw -> the union without duplicates, minus entries
    older than CODERABBIT_HISTORY_AGE or without a readable time. A refusal stays after its PR's
    main comment is edited again (a review replaces the limit text): why the history is kept at all."""
    since = now - CODERABBIT_HISTORY_AGE
    incoming = {"reviews": [{"pr": str(num), "at": t} for num, times in reviews.items() for t in times],
                "refusals": list(refusals)}
    out = {}
    for key in ("reviews", "refusals"):
        rows: dict[tuple[str, datetime], dict] = {}
        for r in [*(history.get(key) or []), *incoming[key]]:
            at = safe_ts(r.get("at")) if isinstance(r, dict) else None
            if at and at >= since and (key == "reviews" or safe_ts(r.get("reset"))):
                rows.setdefault((str(r.get("pr")), at), {**r, "pr": str(r.get("pr")), "at": at.isoformat()})
        out[key] = [rows[k] for k in sorted(rows, key=lambda k: k[1])]
    return out


def max_in_window(times: list[datetime], window: timedelta) -> int:
    """The most of `times` (sorted) inside any window of this length."""
    return max((sum(1 for t in times[i:] if t - start < window) for i, start in enumerate(times)), default=0)


def quota_model(history: dict) -> dict:
    """The gap after a review before CodeRabbit takes the next one, fitted from the refusals.

    Each refusal names its reset; the review before it ended some minutes before that. The gap is
    the largest `reset - that review's submitted_at` (2026-11-30: 47-55 min; the quota reads as one
    review per hour counted from when a review starts, which the API does not show). Reviews per
    rolling 60 min are printed as evidence, not planned from: #1900's reviews ended at 12:32Z and
    13:25Z, 52 min apart, and still started an hour apart (the refusal between them named 13:19Z).
    Fewer than CODERABBIT_FIT_MIN_PAIRS refusals with a review before them: the fallback gap.

    A pair over CODERABBIT_MAX_GAP is set aside and printed, not fitted: an hour counted from a
    review's start ends less than an hour after it ended, so a longer gap means the reset is not
    that review's. The likely cause is CodeRabbit editing a still-limited main comment again
    (#1900's was edited at 13:46Z with no review), which moves `updated_at` and the reset with it.
    The plan never goes before the newest named reset either way."""
    reviews = sorted((t, str(r.get("pr"))) for r in history.get("reviews") or []
                     if isinstance(r, dict) and (t := safe_ts(r.get("at"))))
    refusals = sorted((r for r in history.get("refusals") or []
                       if isinstance(r, dict) and safe_ts(r.get("at")) and safe_ts(r.get("reset"))),
                      key=lambda r: safe_ts(r["at"]))
    pairs, outliers = [], []
    for r in refusals:
        at, reset = safe_ts(r["at"]), safe_ts(r["reset"])
        before = [(t, pr) for t, pr in reviews if t <= at and at - t <= CODERABBIT_FIT_LOOKBACK]
        if before and reset > before[-1][0]:
            t, pr = before[-1]
            exact = minutes(reset - t)  # the cap and the ceiling use it; `gap` is for the evidence line
            pair = {"refusal_pr": r["pr"], "refused_at": r["at"], "reset": r["reset"], "review_pr": pr,
                    "review_at": t.isoformat(), "gap": round(exact, 1), "exact": exact}
            (outliers if exact > CODERABBIT_MAX_GAP else pairs).append(pair)
    fitted = len(pairs) >= CODERABBIT_FIT_MIN_PAIRS
    gap = max(math.ceil(p["exact"]) for p in pairs) if fitted else CODERABBIT_SLOT_MINUTES
    return {"gap": gap, "fitted": fitted, "pairs": pairs, "outliers": outliers,
            "rolling60": max_in_window([t for t, _ in reviews], timedelta(minutes=60)),
            "last_reviews": [{"pr": pr, "at": t.isoformat()} for t, pr in reviews[-3:]],
            "last_refusal": refusals[-1] if refusals else None}


def post_gap(model: dict) -> int:
    """Minutes after a recorded `@coderabbitai review` before the next slot. A trigger starts its
    review, and the fitted quota counts an hour from a review's start, so a full CODERABBIT_MAX_GAP;
    the fallback gap while nothing is fitted."""
    return max(model["gap"], CODERABBIT_MAX_GAP) if model.get("fitted") else model["gap"]


def first_slot(now: datetime, reset: dict | None, model: dict, posts: dict[str, str]) -> datetime:
    """The earliest slot. Never before a named reset (the live newest one or the history's). The
    newest event decides the rest: a refusal newer than every review and trigger names the exact
    time (#1903: 16:27:24Z, where `last review + gap` said 16:33Z); a review that ended after it
    adds the model's gap to its end; a trigger after it adds post_gap to the trigger."""
    named = [t for r in (reset, model.get("last_refusal")) if r and (t := safe_ts(r.get("reset")))]
    start = max([now, *named])
    refused = max(filter(None, [safe_ts((reset or {}).get("updated_at")), safe_ts((model.get("last_refusal") or {}).get("at"))]),
                  default=None)
    last = safe_ts(model["last_reviews"][-1]["at"]) if model.get("last_reviews") else None
    if last and (not refused or last > refused):  # any review uses the quota: a push's, a trigger's, a new PR's
        start = max(start, last + timedelta(minutes=model["gap"]))
    post = max((datetime.fromisoformat(t) for t in posts.values()), default=None)
    if post and (not refused or post > refused):  # across ticks: the orchestrator's own last trigger
        start = max(start, post + timedelta(minutes=post_gap(model)))
    return start


FIX_CONCLUSIONS = ("FAILURE", "ERROR")  # a check that needs a code fix; CANCELLED or TIMED_OUT re-run on the same head


def head_will_change(pr: dict) -> str | None:
    """Why this head will change before a review of it is worth anything: a merge conflict (the
    merge push), or a check that needs a code fix. Not CodeRabbit's own check, and not CANCELLED
    or TIMED_OUT, which re-run on the same head (slot_rank puts those last). The conclusion comes
    from the rollup when the snapshot carries it; without one, every failed name counts."""
    if pr.get("mergeable") == "CONFLICTING":
        return "merge conflict"
    failed = {n for n in (pr.get("checks") or {}).get("failed", []) if not n.lower().startswith("coderabbit")}
    if pr.get("rollup") is not None:  # a CheckRun has name/conclusion, a StatusContext context/state
        seen = {i.get("name") or i.get("context") for i in pr["rollup"]}
        failed = {name for i in pr["rollup"] if (name := i.get("name") or i.get("context")) in failed
                  and (i.get("conclusion") or i.get("state") or "").upper() in FIX_CONCLUSIONS} | (failed - seen)
        # a failed name the rollup cannot place (a view written before it kept `context`) holds too
    return f"failed: {', '.join(sorted(failed))}" if failed else None


def slot_rank(num: str, pr: dict) -> tuple:
    """Closest to merge first, from structured data only (the gate's joined messages are never
    split: a check name may hold a comma): green CI (SKIPPED counts as done; a CANCELLED or
    TIMED_OUT check is not), then MERGEABLE (not UNKNOWN or BLOCKED), then the fewest checks still
    running, then the oldest PR. Threads do not count: the review is what they wait for."""
    checks = pr.get("checks") or {}
    return (0 if ci_green(checks) else 1, 0 if pr.get("mergeable", "MERGEABLE") == "MERGEABLE" else 1,
            len(checks.get("pending", [])), int(num))


def answered(state: dict, edited: datetime | None, posted: datetime, now: datetime, model: dict) -> bool:
    """Has CodeRabbit answered the trigger posted at `posted`? A limited main comment is edited only
    by a refusal, so an edit after the trigger is the answer. A paused one is also edited while a
    review runs, still naming the commit as not reviewed, so an edit proves nothing: the review's
    answer is the state leaving `paused` (the PR is then not waiting at all). A paused PR still
    waiting a full post_gap after its trigger got no review (a refusal in a reply only, or a lost
    trigger), and is ready again."""
    if state.get("state") == "paused":
        return now - posted >= timedelta(minutes=post_gap(model))
    return bool(edited) and edited >= posted


def slot_plan(prs: dict[str, dict], states: dict[str, dict], reset: dict | None, now: datetime,
              posts: dict[str, str] | None = None, model: dict | None = None) -> dict:
    """One `@coderabbitai review` per limited or paused PR (WAITING_STATES), the model's gap apart from first_slot, closest to
    merge first (slot_rank). Every review of the hour is used: running CI does not hold a slot back
    (the owner's rule, 2026-11-30), only head_will_change does: a review of a head about to change
    is wasted. Over 100 files: CodeRabbit skips it, so no slot, a flag."""
    posts = posts or {}
    model = model or quota_model({})
    gap = timedelta(minutes=model["gap"])
    unknown = bool(reset) and not reset.get("reset")
    start = first_slot(now, reset, model, posts)
    slots, ci_failed, flags, awaiting = [], [], [], []
    ready = []
    for num, pr in sorted(prs.items(), key=lambda kv: int(kv[0])):
        files = pr.get("files")
        if files and files > CODERABBIT_FILE_LIMIT:
            flags.append(f"coderabbit-too-many-files #{num}: {files} changed files (> {CODERABBIT_FILE_LIMIT} before "
                         ".coderabbit.yaml's path filters); expect a skip: review locally and say so")
            continue
        state = states.get(num, {})
        if state.get("state") not in WAITING_STATES:
            continue
        posted = posts.get(num)
        try:
            edited = parse_ts(state.get("updated_at"))
        except (TypeError, ValueError):
            edited = None  # unparseable is missing: the PR waits for CodeRabbit, it does not crash the plan
        if posted and not answered(state, edited, datetime.fromisoformat(posted), now, model):
            awaiting.append(num)  # triggered, and CodeRabbit has not answered yet
            continue
        if why := head_will_change(pr):
            ci_failed.append(f"{num} ({why})")  # its next push changes the head: no review of this one
            continue
        ready.append((slot_rank(num, pr), num))
    order = [num for _, num in sorted(ready)]
    if unknown:  # never turn an unknown reset into "now": list them, schedule nothing
        return {"slots": [], "ci_failed": ci_failed, "flags": flags, "reset": reset, "awaiting": awaiting,
                "unknown": order, "model": model}
    for i, num in enumerate(order):
        slots.append({"pr": num, "at": (start + gap * i).isoformat()})
    return {"slots": slots, "ci_failed": ci_failed, "flags": flags, "reset": reset, "awaiting": awaiting, "unknown": [],
            "model": model}


def clock(value: str | datetime, local_tz, seconds: bool = False) -> str:
    """`17:22 (16:22Z)`: the local hour a person reads and the UTC hour GitHub shows. A worker's
    UTC time read as local cost a refused trigger on 2026-11-30 (#1907). `seconds` for a time someone
    acts on (the reset, a slot): a reset from "59 seconds" shown as 00:41 reads as a minute to trigger
    in, up to 59 s before CodeRabbit accepts one (#1968)."""
    t = datetime.fromisoformat(value) if isinstance(value, str) else value
    fmt = "%H:%M:%S" if seconds else "%H:%M"
    return f"{t.astimezone(local_tz).strftime(fmt)} ({t.astimezone(timezone.utc).strftime(fmt)}Z)"


def model_line(model: dict, local_tz) -> str:
    """The model and its evidence, one line."""
    if model["fitted"]:
        gaps = "; ".join(f"#{p['review_pr']} ended {clock(p['review_at'], local_tz)}, #{p['refusal_pr']}'s refusal named "
                         f"{clock(p['reset'], local_tz)}: {p['gap']:g}" for p in model["pairs"])
        head = f"model: one review per {model['gap']} min after the last one ends, from {len(model['pairs'])} refusal(s) ({gaps})"
    else:
        head = (f"model: the {model['gap']} min fallback ({len(model['pairs'])} refusal(s) with a review before them; "
                f"{CODERABBIT_FIT_MIN_PAIRS} fit one)")
    if model.get("outliers"):
        head += "; set aside (over %d min, not that review's window): " % CODERABBIT_MAX_GAP + ", ".join(
            f"#{p['refusal_pr']}'s refusal {p.get('exact', p['gap']):.2f} after #{p['review_pr']}" for p in model["outliers"])
    last = ", ".join(f"#{r['pr']} {clock(r['at'], local_tz)}" for r in model.get("last_reviews", []))
    return (f"{head}; observed: at most {model.get('rolling60', 0)} review(s) ending in any rolling 60 min; "
            + (f"last reviews {last}" if last else "no review recorded"))


def coderabbit_lines(plan: dict, now: datetime, local_tz) -> list[str]:
    lines = []
    reset = plan.get("reset")
    if reset and not reset.get("reset"):
        lines.append(f"limited, reset time UNKNOWN (main comment of #{reset['from_pr']}, edited {reset['updated_at']}): "
                     "no slot is scheduled; read that comment")
        if plan.get("unknown"):
            lines.append("limited or paused, waiting for a known reset: " + ", ".join(f"#{n}" for n in plan["unknown"]))
    elif reset:
        at = datetime.fromisoformat(reset["reset"])
        when = f"reset {'passed' if at <= now else 'at'} {clock(at, local_tz, seconds=True)}"
        lines.append(f"{when}: main comment of #{reset['from_pr']}, edited {reset['updated_at']}")
    else:
        lines.append("no limited PR: no reset pending")
    if plan.get("model"):
        lines.append(model_line(plan["model"], local_tz))
    for s in plan["slots"]:
        lines.append(f"slot #{s['pr']}: `@coderabbitai review` at {clock(s['at'], local_tz, seconds=True)}")
    if plan["ci_failed"]:
        lines.append("limited or paused, its head will change first: " + ", ".join(f"#{n}" for n in plan["ci_failed"]))
    if plan.get("awaiting"):
        lines.append("triggered, waiting for CodeRabbit's answer: " + ", ".join(f"#{n}" for n in plan["awaiting"]))
    return lines + plan["flags"]


def coderabbit_due_rows(plan: dict, now: datetime) -> list[str]:
    rows = []
    for s in plan["slots"]:
        if datetime.fromisoformat(s["at"]) <= now:
            rows.append(f"coderabbit-due #{s['pr']}: its slot came (review limited or paused, head not about to change); post one `@coderabbitai review`, "
                        f"then `fleet.py coderabbit posted {s['pr']}`, and message the worker; the next slot is "
                        f"{post_gap(plan.get('model') or quota_model({}))} min after the trigger")
            break  # one trigger per tick: the next slot is a gap on
    return rows + plan["flags"]


# --- E: the weekly learning loop over resolved CodeRabbit findings -----------------------------

FINDING_TAG = re.compile(r"</picture>\s*([^*]+?)\*\*\s*·\s*\*\*([^*]+)\*\*(?:\s*·\s*\*\*([^*]+)\*\*)?")
FINDING_TITLE = re.compile(r"\s*\n\*\*((?:[^*\n]|\*(?!\*))+?)\*\*[ \t]*(?:\n|$)")  # right after the tag; a lone `*` is fine
FINDINGS_MIN_PRS = 3


def finding(body: str) -> dict | None:
    """CodeRabbit's tag line `**<icon> Minor** · **Functional Correctness** · **Quick win**` and the
    bold title under it. None for a comment without the tag (a reply, an older format)."""
    tag = FINDING_TAG.search(body or "")
    if not tag:
        return None
    title = FINDING_TITLE.match(body[tag.end():])
    return {"severity": tag.group(1).strip(), "category": tag.group(2).strip(),
            "effort": (tag.group(3) or "").strip(), "title": title.group(1).strip() if title else ""}


def recurring_findings(rows: list[tuple[int, str, dict]], area_of, min_prs: int = FINDINGS_MIN_PRS) -> list[dict]:
    """(PR, path, finding) of resolved threads -> each (category, area) seen on `min_prs` or more
    PRs, most PRs first: a candidate `.coderabbit.yaml` path instruction or agent rule, so workers
    get it right before review (#1892 E)."""
    groups: dict[tuple[str, str], dict] = {}
    for pr, path, f in rows:
        key = (f["category"], area_of(path) or "other")
        g = groups.setdefault(key, {"category": key[0], "area": key[1], "prs": set(), "count": 0, "examples": []})
        g["prs"].add(pr)
        g["count"] += 1
        if f["title"] and len(g["examples"]) < 3:
            g["examples"].append(f"#{pr} {path}: {f['title']}")
    out = [{**g, "prs": sorted(g["prs"])} for g in groups.values() if len(g["prs"]) >= min_prs]
    return sorted(out, key=lambda g: (-len(g["prs"]), -g["count"], g["category"], g["area"]))


def findings_report(rows: list[tuple[int, str, dict]], recurring: list[dict], days: int, prs: int,
                    min_prs: int = FINDINGS_MIN_PRS) -> list[str]:
    by_category: dict[str, int] = {}
    for _, _, f in rows:
        by_category[f["category"]] = by_category.get(f["category"], 0) + 1
    lines = [f"resolved CodeRabbit findings on {prs} PR(s) merged in the last {days} days: {len(rows)}"]
    lines += [f"  {n:4d}  {cat}" for cat, n in sorted(by_category.items(), key=lambda kv: -kv[1])]
    if not recurring:
        lines.append(f"no (category, area) on {min_prs}+ PRs: nothing to propose")
    for g in recurring:
        lines.append(f"PROPOSE a .coderabbit.yaml path instruction or agent rule: {g['category']} in {g['area']}, "
                     f"{g['count']} finding(s) on {len(g['prs'])} PRs ({', '.join(f'#{n}' for n in g['prs'])})")
        lines += [f"    e.g. {e}" for e in g["examples"]]
    return lines


# --- gatherers (the `gh` callable returns parsed JSON for `gh api` JSON and text for logs) ------

def gather_history(gh, repo: str) -> dict:
    """Job-duration samples from the newest successful runs of each workflow (one runs listing,
    then one jobs listing per sampled run: ~50 calls, once a day)."""
    runs = (gh(["api", f"repos/{repo}/actions/runs?status=success&per_page=100"]) or {}).get("workflow_runs", [])
    picked: dict[str, list[dict]] = {}
    for r in runs:
        if r["event"] in ("pull_request", "push", "schedule") and len(picked.setdefault(r["name"], [])) < HISTORY_RUNS_PER_WORKFLOW:
            picked[r["name"]].append(r)
    samples: dict[str, list[float]] = {}
    for name, chosen in picked.items():
        for r in chosen:
            jobs = (gh(["api", f"repos/{repo}/actions/runs/{r['id']}/jobs?per_page=100"]) or {}).get("jobs", [])
            for key, values in job_samples(name, jobs).items():
                samples.setdefault(key, []).extend(values)
    return {"taken_at": datetime.now(timezone.utc).replace(microsecond=0).isoformat(), "samples": samples}


def master_runs(gh, repo: str) -> list[dict]:
    keep = ("id", "name", "path", "event", "status", "conclusion", "created_at", "head_sha", "run_attempt", "head_branch")
    runs = (gh(["api", f"repos/{repo}/actions/runs?branch=master&per_page=100"]) or {}).get("workflow_runs", [])
    return [{k: r.get(k) for k in keep} for r in runs]
