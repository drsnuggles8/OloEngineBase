#!/usr/bin/env python3
"""Split a test run across parallel jobs by measured time (#1905).

One job ran past its 150-minute scene step on slow hosted runners. The lavapipe scene
suites now run in several jobs, and so does the AMD nightly (#2106,
OloEngine/tests/amd_suite_weights.json). This script decides which suites each one runs:

    python scripts/vulkan_scene_shards.py --listing full_cases.txt \\
        --weights OloEngine/tests/vulkan_scene_weights.json --shards 2 --shard 1 \\
        --filter "<the full gtest filter>"
        -> prints the shard's gtest filter

    python scripts/vulkan_scene_shards.py --listing full_cases.txt --weights ... \\
        --shards 2 --shard 1 --check shard_cases.txt --report vulkan_scene.xml
        -> exits non-zero unless the shard's own listing is exactly its suites' cases and
           every suite has a weight; for one without, it prints the line to add, with the
           seconds this shard's report measured

A suite is never split: its cases run in one process, in their order. Suites the weights
file lists `together` share a shard, as one unbroken run of the listing: the groom suite
measures the light after the process has rendered Forward, Forward+ and Deferred
(#1666), so it keeps the shadow-atlas suites whose Forward and clustered cases run just
before it. Groups go to the least-loaded shard, heaviest first, by the
measured seconds in the weights file. A suite with no weight fails the gate: a heavy
suite counted at a default could push a shard past its time limit unnoticed. The AMD nightly runs
over 2,000 suites, most of them in milliseconds: a weights file with `defaultSeconds` lists only
the heavy ones, and the rest count as that. Every job computes the
same partition from the same listing and weights, so each suite lands in exactly one
shard. A shard's filter is the full filter with the other shards' suites excluded, so
a case the full filter excludes stays excluded.
"""
import argparse
import json
import math
import sys
import xml.etree.ElementTree as ElementTree
from pathlib import Path

from vulkan_ray_query_coverage import _CASE_LINE, _SUITE_LINE

# A suite the weights file does not know: about a typical scene suite.
DEFAULT_SECONDS = 60.0


def parse_listing(text):
    """{suite: [case, ...]} in listing order, ignoring the engine's log lines."""
    suites = {}
    current = None
    for line in text.splitlines():
        suite_match = _SUITE_LINE.match(line)
        if suite_match:
            current = suite_match.group(1)
            suites.setdefault(current, [])
            continue
        case_match = _CASE_LINE.match(line)
        if case_match and current is not None:
            suites[current].append(case_match.group(1))
        elif not case_match:
            current = None
    return suites


def check_groups(suites, groups):
    """Problems with the `together` groups: a member the listing lacks, or members that are
    not one unbroken run in the order the group names them (the listing order is the run
    order). A suite running between two members would go wherever its weight sends it,
    and the later members would then run after a different history."""
    order = list(suites)
    problems = []
    for group in groups:
        if not group:
            problems.append('an empty together group')
            continue
        missing = [suite for suite in group if suite not in suites]
        if missing:
            problems.append(f'together group {group}: not in the scene filter: {", ".join(missing)}')
            continue
        positions = [order.index(suite) for suite in group]
        if positions != list(range(positions[0], positions[0] + len(group))):
            between = [order[index] for index in range(min(positions), max(positions) + 1) if order[index] not in group]
            detail = f'other suites run between them: {", ".join(between)}' if between else 'they run in another order'
            problems.append(f'together group {group}: not one unbroken run in the filter; {detail}')
    return problems


def _is_non_negative_finite_number(value):
    return not isinstance(value, bool) and isinstance(value, (int, float)) and math.isfinite(value) and value >= 0


def check_weights(raw_weights):
    """Validate `secondsPerSuite` ({suite: non-negative finite seconds})."""
    if not isinstance(raw_weights, dict):
        return {}, ['secondsPerSuite must be an object mapping suite names to seconds']
    parsed = {}
    problems = []
    for suite, value in raw_weights.items():
        if not isinstance(suite, str) or not suite:
            problems.append(f'secondsPerSuite key {suite!r} must be a non-empty suite name')
            continue
        if not _is_non_negative_finite_number(value):
            problems.append(f'secondsPerSuite[{suite!r}] must be a non-negative finite number, got {value!r}')
            continue
        parsed[suite] = float(value)
    return parsed, problems


def check_overhead(raw_overhead, shards):
    """Validate optional `shardOverheadSeconds` ({'1': seconds, ...}) for non-scene job steps."""
    if raw_overhead is None:
        return {}, []
    if not isinstance(raw_overhead, dict):
        return {}, ['shardOverheadSeconds must be an object mapping 1-based shard numbers to seconds']
    parsed = {}
    problems = []
    for key, value in raw_overhead.items():
        if not isinstance(key, str) or not key.isascii() or not key.isdigit() or str(int(key)) != key:
            problems.append(f'shardOverheadSeconds key {key!r} is not a canonical 1-based shard number')
            continue
        shard_index = int(key)
        if not 1 <= shard_index <= shards:
            problems.append(f'shardOverheadSeconds shard {shard_index} is not in 1..{shards}')
            continue
        if not _is_non_negative_finite_number(value):
            problems.append(f'shardOverheadSeconds[{key!r}] must be a non-negative finite number, got {value!r}')
            continue
        parsed[shard_index] = float(value)
    return parsed, problems


def partition(suites, weights, shards, groups=(), overhead=None, default=DEFAULT_SECONDS):
    """[[suite, ...] per shard], heaviest group first into the lightest shard.

    A suite outside every group is a group of one. Optional `overhead` ({1-based shard: seconds})
    seeds a shard's initial load with non-scene steps that run in the same job (e.g. shard 1's
    L7 Vulkan and fallback steps), so all shards finish together. Ties break by name and by shard
    index, so every caller gets the same answer.
    """
    grouped = {suite for group in groups for suite in group}
    units = [list(group) for group in groups if all(suite in suites for suite in group)]
    units += [[suite] for suite in suites if suite not in grouped]

    def weight(unit):
        return sum(weights.get(suite, default) for suite in unit)

    loads = [0.0] * shards
    if overhead:
        for shard_index, seconds in overhead.items():
            if isinstance(shard_index, bool) or not isinstance(shard_index, int) or not 1 <= shard_index <= shards:
                raise ValueError(f'overhead shard {shard_index!r} is not in 1..{shards}')
            if not _is_non_negative_finite_number(seconds):
                raise ValueError(f'overhead for shard {shard_index} must be non-negative finite, got {seconds!r}')
            loads[shard_index - 1] = float(seconds)
    members = [[] for _ in range(shards)]
    for unit in sorted(units, key=lambda unit: (-weight(unit), unit[0])):
        target = min(range(shards), key=lambda index: (loads[index], index))
        members[target].extend(unit)
        loads[target] += weight(unit)
    return members, loads


def report_seconds(report):
    """{suite: seconds} from a gtest XML report; empty when the run died before writing one."""
    if report is None or not Path(report).is_file():
        return {}
    try:
        root = ElementTree.parse(report).getroot()
    except ElementTree.ParseError:
        return {}
    return {suite.get('name'): float(suite.get('time', 0)) for suite in root.iter('testsuite')}


def missing_weight_message(suite, weights_path, shard_of, shard, shards, measured, weights):
    """What to add for a suite with no weight. The weights are seconds on a median hosted
    runner and runners differ about 5x, so a measurement counts relative to the suites
    beside it that have a weight."""
    head = f'{weights_path} has no weight for {suite}'
    if shard_of != shard:
        return f'{head}: shard {shard_of}/{shards} runs it, and its log names the seconds to add'
    known = [name for name in measured if weights.get(name, 0) > 0]
    if suite not in measured or not known:
        return f'{head}, and this run has no time for it: time it on lavapipe and add it to secondsPerSuite'
    speed = sum(measured[name] for name in known) / sum(weights[name] for name in known)
    if speed <= 0:
        return f'{head}, and this run has no time for it: time it on lavapipe and add it to secondsPerSuite'
    return (f'{head}. It took {measured[suite]:.1f} s on this runner, which needs {speed:.2f}x the weights: '
            f'add "{suite}": {max(1, round(measured[suite] / speed))} to secondsPerSuite')


def shard_filter(full_filter, excluded_suites):
    """The full filter with `excluded_suites` added to its negative patterns."""
    exclusions = ':'.join(f'{suite}.*' for suite in sorted(excluded_suites))
    if not exclusions:
        return full_filter
    if '-' in full_filter:
        positive, negative = full_filter.split('-', 1)
        negative = f'{negative}:{exclusions}' if negative else exclusions
        return f'{positive}-{negative}'
    return f'{full_filter}-{exclusions}'


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split('\n', 1)[0])
    parser.add_argument('--listing', required=True, help='--gtest_list_tests output for the FULL filter')
    parser.add_argument('--weights', required=True, help='JSON with secondsPerSuite')
    parser.add_argument('--shards', type=int, required=True)
    parser.add_argument('--shard', type=int, required=True, help='1-based')
    parser.add_argument('--filter', help='the full gtest filter; prints this shard\'s filter')
    parser.add_argument('--check', help='--gtest_list_tests output for this shard\'s filter')
    parser.add_argument('--report', help='with --check: this shard\'s gtest XML, to time a suite with no weight')
    args = parser.parse_args(argv)
    if not 1 <= args.shard <= args.shards:
        parser.error(f'--shard {args.shard} is not in 1..{args.shards}')
    if (args.filter is None) == (args.check is None):
        parser.error('give exactly one of --filter and --check')

    suites = parse_listing(Path(args.listing).read_text(encoding='utf-8', errors='replace'))
    if not suites:
        print('the full listing names no suite', file=sys.stderr)
        return 1
    table = json.loads(Path(args.weights).read_text(encoding='utf-8'))
    if not isinstance(table, dict):
        print('::error::weights file must be a JSON object', file=sys.stderr)
        return 1
    weights, weight_problems = check_weights(table.get('secondsPerSuite'))
    groups = table.get('together', [])
    if not isinstance(groups, list) or any(not isinstance(group, list) for group in groups):
        group_problems = ['together must be a list of suite-name lists']
    else:
        group_problems = check_groups(suites, groups)
    overhead, overhead_problems = check_overhead(table.get('shardOverheadSeconds'), args.shards)
    default = table.get('defaultSeconds')
    default_problems = []
    if default is not None and not _is_non_negative_finite_number(default):
        default_problems = [f'defaultSeconds must be a non-negative finite number, got {default!r}']
    problems = weight_problems + group_problems + overhead_problems + default_problems
    for problem in problems:
        print(f'::error::{problem}', file=sys.stderr)
    if problems:
        return 1
    members, loads = partition(suites, weights, args.shards, groups, overhead,
                               DEFAULT_SECONDS if default is None else default)
    mine = members[args.shard - 1]

    for index, (names, load) in enumerate(zip(members, loads), start=1):
        cases = sum(len(suites[name]) for name in names)
        extra = overhead.get(index, 0.0)
        scene_load = load - extra
        timing = (f'~{load / 60:.1f} min ({round(scene_load)} s scene, {round(extra)} s overhead)'
                  if extra > 0 else f'~{load / 60:.1f} min')
        print(f'shard {index}/{args.shards}: {len(names)} suites, {cases} cases, {timing} at the '
              f'weights\' runner speed{"  <- this job" if index == args.shard else ""}', file=sys.stderr)
    # With a `defaultSeconds` the file says that it lists only the heavy suites.
    unweighted = sorted(suite for suite in suites if suite not in weights) if default is None else []
    if unweighted and args.check is None:
        # The run goes ahead with a default, so the suite still runs; the gate fails.
        print(f'::warning::no weight in {args.weights} for {", ".join(unweighted)}: counted as '
              f'{DEFAULT_SECONDS:.0f} s each. The gate after the run fails and names the seconds to add.', file=sys.stderr)
    elif unweighted:
        measured = report_seconds(args.report)
        for suite in unweighted:
            shard_of = next(index for index, names in enumerate(members, start=1) if suite in names)
            message = missing_weight_message(suite, args.weights, shard_of, args.shard, args.shards, measured, weights)
            print(f'::error::{message}', file=sys.stderr)

    if args.filter is not None:
        others = [suite for suite in suites if suite not in mine]
        print(shard_filter(args.filter.strip(), others))
        return 0

    # The shard listed exactly its own suites' cases: nothing another shard runs, and
    # nothing of its own missing. With every job checking this against the same full
    # listing, each case of the full filter runs in exactly one job.
    expected = {f'{suite}.{case}' for suite in mine for case in suites[suite]}
    listed = {f'{suite}.{case}' for suite, cases in parse_listing(
        Path(args.check).read_text(encoding='utf-8', errors='replace')).items() for case in cases}
    missing = sorted(expected - listed)
    extra = sorted(listed - expected)
    for name in missing:
        print(f'MISSING from shard {args.shard}: {name}')
    for name in extra:
        print(f'NOT shard {args.shard}\'s: {name}')
    if missing or extra or unweighted:
        return 1
    print(f'shard {args.shard}/{args.shards} lists exactly its {len(expected)} cases')
    return 0


if __name__ == '__main__':
    sys.exit(main())
