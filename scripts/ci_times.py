"""Where CI time goes, from the GitHub API: run times, job times, queueing and runner load.

    python scripts/ci_times.py 2026-12-19 2026-12-23 --phases --cache <directory outside the repo>

Prints Markdown. It needs `gh` with read access and about one API call per finished run; --cache
keeps what was fetched, so a second look at the same days costs almost none. The numbers in
docs/analysis/ci-times-2213.md came from this, and the "after" column has to come from it too:
two methods would measure their own difference.

Queueing is `started_at - created_at` of jobs that ran to success or failure. A job cancelled
before a runner took it reports a zero it never earned, so it is left out, not counted as fast.

The run, job and phase tables show the last attempt of a rerun. The runner load counts every attempt.
For the hosted and for our own machines it covers the time from the first to the last job there of the
runs created on the given days, so a rerun days later stretches it.

--phases splits the jobs of the slowest workflows into setup, compile, link and tests, and adds the
compiler cache hits. It downloads the log of every job that compiles (about 10 MB each), because
the API knows only whole steps:
  - "Compile" runs from the first to the last compile line of a build step. "Link" is the rest of
    that step, so it is the time after compiling, not every link: libraries are linked in between.
  - The hits are those of the main build: a second build in the job hits what the first one just
    compiled, so it is left out where the log has a count in between. On our own machines they are the ccache
    counters after the build minus those before it, or the job's own log where it kept one. The
    difference also holds what the other runner on that machine compiled meanwhile.
"""
import argparse
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
from datetime import date, datetime, timedelta
import json
from math import ceil
from pathlib import Path
import re
import subprocess
from statistics import median

REPOSITORY = 'drsnuggles8/OloEngineBase'
HOSTED_SLOTS = 20  # concurrent jobs GitHub gives a public repository on the free plan
RUN_FIELDS = ('id', 'run_attempt', 'name', 'event', 'status', 'conclusion', 'run_started_at', 'head_branch')
JOB_FIELDS = ('id', 'name', 'conclusion', 'created_at', 'started_at', 'completed_at', 'runner_name', 'labels')
STEP_FIELDS = ('name', 'conclusion', 'started_at', 'completed_at')
# The six slowest workflows of #2213, each with the event that shows it.
PHASES = {'Windows': 'pull_request', 'Sanitizers': 'pull_request', 'Vulkan Software Conformance': 'schedule',
          'SonarCloud Scan': 'push', 'Vulkan OFF (GL-only build)': 'pull_request', 'Steam (stub SDK)': 'pull_request'}
BUILD_STEP = re.compile(r'Build\b|Run build-wrapper')
TEST_STEP = re.compile(r'Run (?!actions/)|Verify |Require |Assert |Refuse |Smoke|Bake ')
COMPILE_LINE = re.compile(r'^(\S{19})\S*Z .*\] Building CX{0,2} object ', re.MULTILINE)


def api(path, *options):
    result = subprocess.run(['gh', 'api', *options, f'repos/{REPOSITORY}/{path}'], capture_output=True, check=False)
    if result.returncode:
        raise SystemExit(f"gh api {path}: {result.stderr.decode('utf-8', 'replace').strip()}")
    return result.stdout.decode('utf-8', 'replace')


def pages(path, key):
    found, page = [], 1
    while True:
        batch = json.loads(api(f'{path}&per_page=100&page={page}'))[key]
        found += batch
        if len(batch) < 100:
            return found
        page += 1


def attempt(run):
    """A rerun keeps the run's id and replaces its jobs and conclusion."""
    return f"{run['id']}-{run['run_attempt']}"


def trimmed(job):
    return {**{field: job[field] for field in JOB_FIELDS},
            'steps': [{field: step[field] for field in STEP_FIELDS} for step in job['steps']]}


def fetch(days, known):
    """-> [(run, [job, ...])] of every finished run created on those days."""
    runs = [run for day in days for run in pages(f'actions/runs?created={day}', 'workflow_runs')
            if run['status'] == 'completed']
    missing = [run for run in runs if attempt(run) not in known]
    with ThreadPoolExecutor(8) as pool:
        for run, jobs in zip(missing, pool.map(
                lambda run: pages(f"actions/runs/{run['id']}/attempts/{run['run_attempt']}/jobs?", 'jobs'), missing)):
            known[attempt(run)] = [trimmed(job) for job in jobs]
    return [({field: run[field] for field in RUN_FIELDS}, known[attempt(run)]) for run in runs]


def every_attempt(data, known):
    """-> [(run, [job, ...])] with the earlier attempts of the reruns, every job execution once."""
    found = []
    for run, latest in data:
        seen = set()
        for number in range(1, run['run_attempt'] + 1):
            one = {**run, 'run_attempt': number}
            jobs, path = latest, f"actions/runs/{run['id']}/attempts/{number}"
            if number < run['run_attempt']:
                key = attempt(one)
                if f'{key}-conclusion' not in known:
                    known[key] = [trimmed(job) for job in pages(f'{path}/jobs?', 'jobs')]
                    known[f'{key}-conclusion'] = json.loads(api(path))['conclusion']
                jobs, one['conclusion'] = known[key], known[f'{key}-conclusion']
            # A rerun of the failed jobs lists the others again, under new ids and with their old times.
            fresh = [job for job in jobs if (job['name'], job['started_at'], job['completed_at']) not in seen]
            seen.update((job['name'], job['started_at'], job['completed_at']) for job in fresh)
            found.append((one, fresh))
    return found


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


def cache_hits(log):
    """-> (hits, cacheable calls) of the job's main build, or None when it had no compiler cache."""
    def counts(name):
        return [int(n) for n in re.findall(rf'^\S+ {name} +(\d+)\s*$', log, re.MULTILINE)]
    sccache = [(hits, hits + misses) for hits, misses in zip(counts('Cache hits'), counts('Cache misses'))]
    if sccache:
        # One count is printed when the server starts, one after each build and one at the end. A
        # restarted server counts from zero.
        most = max(calls for _, calls in sccache)
        return next(pair for pair in sccache if 2 * pair[1] >= most)
    ccache = [(int(hits), int(calls)) for hits, calls in
              re.findall(r'Cacheable calls:.*\n\S+ +Hits: +(\d+) / +(\d+)', log)]
    if not ccache:
        return None
    # The first count is the shared counters, printed when the job sets ccache up.
    before, after = ccache[0], ccache[-1]
    if '--show-log-stats' in log:
        return after if len(ccache) > 1 else (0, 0)
    return after[0] - before[0], after[1] - before[1]


def read_log(log, steps):
    """What the phase table needs of a log: the compile span of each build step, and the cache hits."""
    stamps = [stamp + 'Z' for stamp in COMPILE_LINE.findall(log)]
    spans = {}
    for step in steps:
        inside = [stamp for stamp in stamps if step['started_at'] <= stamp <= step['completed_at']]
        if BUILD_STEP.match(step['name']) and inside:
            spans[step['name']] = [min(inside), max(inside)]
    return {'spans': spans, 'cache': cache_hits(log)}


def phases(job, spans):
    """-> minutes of the job by phase."""
    steps = [step for step in job['steps'] if step['started_at'] and step['completed_at']]
    built = [index for index, step in enumerate(steps) if BUILD_STEP.match(step['name'])]
    tested = [index for index, step in enumerate(steps) if TEST_STEP.match(step['name'])]
    work = (built or tested or [len(steps)])[0]
    total = dict.fromkeys(('setup', 'compile', 'link', 'tests', 'other'), 0.0)
    for index, step in enumerate(steps):
        length = minutes(step['started_at'], step['completed_at'])
        if index in built:
            first, last = spans.get(step['name'], (step['started_at'], step['completed_at']))
            total['setup'] += minutes(step['started_at'], first)
            total['compile'] += minutes(first, last)
            total['link'] += minutes(last, step['completed_at'])
        else:
            total['setup' if index < work else 'tests' if index in tested else 'other'] += length
    return total


def compiles(job):
    return any(BUILD_STEP.match(step['name']) and step['conclusion'] == 'success' for step in job['steps'])


def fetch_logs(data, known):
    """-> {job id: read_log(...)} of the successful jobs that compile."""
    jobs = [job for run, jobs in data if PHASES.get(run['name']) == run['event']
            for job in jobs if job['conclusion'] == 'success' and compiles(job)]
    with ThreadPoolExecutor(6) as pool:
        def read(job):
            key = f"log-{job['id']}"
            if key not in known:
                known[key] = read_log(api(f"actions/jobs/{job['id']}/logs", '--allow-escape-sequences'), job['steps'])
            return job['id'], known[key]
        return dict(pool.map(read, jobs))


def phase_table(data, logs):
    rows = defaultdict(list)
    for run, jobs in data:
        if PHASES.get(run['name']) == run['event']:
            for job in jobs:
                if job['conclusion'] == 'success' and ran(job):
                    rows[run['name'], re.sub(r' \d+/(\d+)$', r' (\1 shards)', job['name'])].append(job)
    yield '| Workflow | Job | Jobs | Queue | Setup | Compile | Link | Tests | Other | Cache hits (lowest to highest) |'
    yield '|---|---|---:|---:|---:|---:|---:|---:|---:|---:|'
    for name in PHASES:
        for (workflow, title), jobs in rows.items():
            length = [minutes(job['started_at'], job['completed_at']) for job in jobs]
            if workflow != name or median(length) < 3:
                continue
            split = [phases(job, logs.get(job['id'], {}).get('spans', {})) for job in jobs]
            built = any(compiles(job) for job in jobs)
            cells = [f'{median(part[phase] for part in split):.0f}' if built or phase not in ('compile', 'link') else ''
                     for phase in ('setup', 'compile', 'link', 'tests', 'other')]
            rates = [100 * hits / calls for hits, calls in
                     (logs[job['id']]['cache'] or (0, 0) for job in jobs if job['id'] in logs) if calls]
            hits = f'{median(rates):.0f} % ({min(rates):.0f}-{max(rates):.0f})' if rates else 'no cache' if built else ''
            if rates and len(rates) < len(jobs):
                hits += f' in {len(rates)} jobs, the rest had none'
            queue = median(minutes(job['created_at'], job['started_at']) for job in jobs)
            yield f"| {workflow} | {title} | {len(jobs)} | {queue:.0f} | {' | '.join(cells)} | {hits} |"


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('first', type=date.fromisoformat, help='first day, YYYY-MM-DD (UTC)')
    parser.add_argument('last', type=date.fromisoformat, help='last day')
    parser.add_argument('--cache', type=Path, help='directory that keeps the fetched jobs')
    parser.add_argument('--phases', action='store_true', help='split the slowest jobs by phase; reads their logs')
    parser.add_argument('--event', default='pull_request', help='event of the job table')
    parser.add_argument('--floor', type=float, default=250, help='leave out jobs under this many minutes in all')
    args = parser.parse_args()
    if args.last < args.first:
        parser.error('the last day is before the first')
    days = [args.first + timedelta(days=n) for n in range((args.last - args.first).days + 1)]
    store = args.cache / 'ci-times.json' if args.cache else None
    known = json.loads(store.read_text(encoding='utf-8')) if store and store.exists() else {}
    try:
        data = fetch(days, known)
        logs = fetch_logs(data, known) if args.phases else {}
        load = every_attempt(data, known)
    finally:
        if store:
            args.cache.mkdir(parents=True, exist_ok=True)
            store.write_text(json.dumps(known), encoding='utf-8')
    print(f'## CI from {args.first} to {args.last}: {len(data)} finished runs\n')
    print('\n'.join(run_table(data)), '\n')
    print('\n'.join(job_table(data, args.event, args.floor)), '\n')
    if args.phases:
        print('Medians in minutes.\n')
        print('\n'.join(phase_table(data, logs)), '\n')
    print('\n'.join(load_lines(load)))


if __name__ == '__main__':
    main()
