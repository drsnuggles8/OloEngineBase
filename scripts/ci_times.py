"""Where CI time goes, from the GitHub API: run times, job times, queueing and runner load.

    python scripts/ci_times.py 2026-12-19 2026-12-23 --cache <directory outside the repo>

Prints Markdown. It needs `gh` with read access and about one API call per finished run; --cache
keeps what was fetched, so a second look at the same days costs almost none. The numbers in
docs/analysis/ci-times-2213.md came from this, and the "after" column has to come from it too:
two methods would measure their own difference.

Queueing is `started_at - created_at` of jobs that ran to success or failure. A job cancelled
before a runner took it reports a zero it never earned, so it is left out, not counted as fast.
"""
import argparse
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
from datetime import date, datetime, timedelta
import json
from math import ceil
from pathlib import Path
import subprocess
from statistics import median

REPOSITORY = 'drsnuggles8/OloEngineBase'
HOSTED_SLOTS = 20  # concurrent jobs GitHub gives a public repository on the free plan
RUN_FIELDS = ('id', 'name', 'event', 'status', 'conclusion', 'run_started_at', 'head_branch')
JOB_FIELDS = ('name', 'conclusion', 'created_at', 'started_at', 'completed_at', 'runner_name', 'labels')


def api(path):
    result = subprocess.run(['gh', 'api', f'repos/{REPOSITORY}/{path}'], capture_output=True, check=False)
    if result.returncode:
        raise SystemExit(f"gh api {path}: {result.stderr.decode('utf-8', 'replace').strip()}")
    return json.loads(result.stdout)


def pages(path, key):
    found, page = [], 1
    while True:
        batch = api(f'{path}&per_page=100&page={page}')[key]
        found += batch
        if len(batch) < 100:
            return found
        page += 1


def fetch(days, cache):
    """-> [(run, [job, ...])] of every finished run created on those days."""
    store = cache / 'ci-times.json' if cache else None
    known = json.loads(store.read_text(encoding='utf-8')) if store and store.exists() else {}
    runs = [run for day in days for run in pages(f'actions/runs?created={day}', 'workflow_runs')
            if run['status'] == 'completed']
    missing = [run for run in runs if str(run['id']) not in known]
    with ThreadPoolExecutor(8) as pool:
        for run, jobs in zip(missing, pool.map(
                lambda run: pages(f"actions/runs/{run['id']}/jobs?filter=latest", 'jobs'), missing)):
            known[str(run['id'])] = [{field: job[field] for field in JOB_FIELDS} for job in jobs]
    if store:
        cache.mkdir(parents=True, exist_ok=True)
        store.write_text(json.dumps(known), encoding='utf-8')
    return [({field: run[field] for field in RUN_FIELDS}, known[str(run['id'])]) for run in runs]


def when(text):
    return datetime.fromisoformat(text.replace('Z', '+00:00'))


def minutes(start, end):
    return (when(end) - when(start)).total_seconds() / 60


def ran(job):
    return bool(job['runner_name'] and job['started_at'] and job['completed_at']
                and minutes(job['started_at'], job['completed_at']) > 0)


def percentile(values, share):
    ordered = sorted(values)
    return ordered[max(0, ceil(share * len(ordered)) - 1)]


def busy(spans):
    """[(start, end)] -> {number of spans open at once: seconds}."""
    # At one instant an end sorts before a start: a slot handed over is not two slots.
    events = sorted([(start, 1) for start, _ in spans] + [(end, -1) for _, end in spans])
    seconds, level, last = defaultdict(float), 0, None
    for moment, change in events:
        if last is not None:
            seconds[level] += (moment - last).total_seconds()
        level, last = level + change, moment
    return dict(seconds)


def run_table(data):
    walls = defaultdict(list)
    for run, jobs in data:
        ends = [job['completed_at'] for job in jobs if ran(job)]
        if run['conclusion'] == 'success' and ends:
            walls[run['name'], run['event']].append(minutes(run['run_started_at'], max(ends)))
    yield '| Workflow | Event | Successful runs | Median | 90 % | Longest |'
    yield '|---|---|---:|---:|---:|---:|'
    for (name, event), values in sorted(walls.items(), key=lambda item: -median(item[1])):
        yield (f'| {name} | {event} | {len(values)} | {median(values):.0f} min | '
               f'{percentile(values, .9):.0f} min | {max(values):.0f} min |')


def job_table(data, event, floor):
    jobs_by_name = defaultdict(list)
    for run, jobs in data:
        if run['event'] == event:
            for job in jobs:
                if job['conclusion'] in ('success', 'failure') and ran(job):
                    jobs_by_name[run['name'], job['name']].append(job)
    yield '| Workflow | Job | Runs | Median | 90 % | Median queue | Longest queue |'
    yield '|---|---|---:|---:|---:|---:|---:|'
    total = {key: sum(minutes(j['started_at'], j['completed_at']) for j in jobs) for key, jobs in jobs_by_name.items()}
    for key in sorted(total, key=total.get, reverse=True):
        if total[key] < floor:
            break
        length = [minutes(job['started_at'], job['completed_at']) for job in jobs_by_name[key]]
        queue = [minutes(job['created_at'], job['started_at']) for job in jobs_by_name[key]]
        yield (f'| {key[0]} | {key[1]} | {len(length)} | {median(length):.0f} min | {percentile(length, .9):.0f} min '
               f'| {median(queue):.0f} min | {max(queue):.0f} min |')


def load_lines(data):
    for title, wanted in (('GitHub-hosted', False), ('Self-hosted', True)):
        spans, by_workflow, lost = [], defaultdict(float), 0.0
        for run, jobs in data:
            for job in jobs:
                if ran(job) and ('self-hosted' in job['labels']) == wanted:
                    length = minutes(job['started_at'], job['completed_at'])
                    spans.append((when(job['started_at']), when(job['completed_at'])))
                    by_workflow[run['name'], run['event']] += length
                    lost += length if run['conclusion'] == 'cancelled' else 0
        if not spans:
            continue
        total, levels = sum(by_workflow.values()), busy(spans)
        time = sum(levels.values())
        yield (f'**{title}:** {total:.0f} job minutes, {sum(n * s for n, s in levels.items()) / time:.1f} jobs at once '
               f'on average, {100 * lost / total:.0f} % of the minutes in cancelled runs.')
        if not wanted:
            full = sum(s for n, s in levels.items() if n >= HOSTED_SLOTS - 1)
            yield f'{HOSTED_SLOTS - 1} or more of the {HOSTED_SLOTS} slots were busy {100 * full / time:.0f} % of the time.'
        yield ''
        for (name, event), value in sorted(by_workflow.items(), key=lambda item: -item[1])[:8]:
            yield f'- {name} ({event}): {100 * value / total:.0f} %'
        yield ''


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('first', type=date.fromisoformat, help='first day, YYYY-MM-DD (UTC)')
    parser.add_argument('last', type=date.fromisoformat, help='last day')
    parser.add_argument('--cache', type=Path, help='directory that keeps the fetched jobs')
    parser.add_argument('--event', default='pull_request', help='event of the job table')
    parser.add_argument('--floor', type=float, default=250, help='leave out jobs under this many minutes in all')
    args = parser.parse_args()
    if args.last < args.first:
        parser.error('the last day is before the first')
    days = [args.first + timedelta(days=n) for n in range((args.last - args.first).days + 1)]
    data = fetch(days, args.cache)
    print(f'## CI from {args.first} to {args.last}: {len(data)} finished runs\n')
    print('\n'.join(run_table(data)), '\n')
    print('\n'.join(job_table(data, args.event, args.floor)), '\n')
    print('\n'.join(load_lines(data)))


if __name__ == '__main__':
    main()
