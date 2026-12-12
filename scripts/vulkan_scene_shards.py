#!/usr/bin/env python3
"""Split the lavapipe scene suite across parallel jobs by measured time (#1905).

One job ran past its 150-minute scene step on slow hosted runners. The scene suites now
run in several jobs, and this script decides which suites each one runs:

    python scripts/vulkan_scene_shards.py --listing full_cases.txt \\
        --weights OloEngine/tests/vulkan_scene_weights.json --shards 2 --shard 1 \\
        --filter "<the full gtest filter>"
        -> prints the shard's gtest filter

    python scripts/vulkan_scene_shards.py --listing full_cases.txt --weights ... \\
        --shards 2 --shard 1 --check shard_cases.txt
        -> exits non-zero unless the shard's own listing is exactly its suites' cases

A suite is never split: its cases run in one process, in their order. Suites the weights
file lists `together` share a shard, as one unbroken run of the listing: the groom suite
measures the light after the process has rendered Forward, Forward+ and Deferred
(#1666), so it keeps the shadow-atlas suites whose Forward and clustered cases run just
before it. Groups go to the least-loaded shard, heaviest first, by the
measured seconds in the weights file. A suite with no weight fails the gate: a heavy
suite counted at a default could push a shard past its time limit unnoticed. Every job computes the
same partition from the same listing and weights, so each suite lands in exactly one
shard. A shard's filter is the full filter with the other shards' suites excluded, so
a case the full filter excludes stays excluded.
"""
import argparse
import json
import sys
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


def partition(suites, weights, shards, groups=()):
    """[[suite, ...] per shard], heaviest group first into the lightest shard.

    A suite outside every group is a group of one. Ties break by name and by shard index,
    so every caller gets the same answer.
    """
    grouped = {suite for group in groups for suite in group}
    units = [list(group) for group in groups if all(suite in suites for suite in group)]
    units += [[suite] for suite in suites if suite not in grouped]

    def weight(unit):
        return sum(weights.get(suite, DEFAULT_SECONDS) for suite in unit)

    loads = [0.0] * shards
    members = [[] for _ in range(shards)]
    for unit in sorted(units, key=lambda unit: (-weight(unit), unit[0])):
        target = min(range(shards), key=lambda index: (loads[index], index))
        members[target].extend(unit)
        loads[target] += weight(unit)
    return members, loads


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
    weights = table['secondsPerSuite']
    groups = table.get('together', [])
    problems = check_groups(suites, groups)
    for problem in problems:
        print(f'::error::{problem}', file=sys.stderr)
    if problems:
        return 1
    members, loads = partition(suites, weights, args.shards, groups)
    mine = members[args.shard - 1]

    for index, (names, load) in enumerate(zip(members, loads), start=1):
        cases = sum(len(suites[name]) for name in names)
        print(f'shard {index}/{args.shards}: {len(names)} suites, {cases} cases, ~{load / 60:.1f} min at the '
              f'weights\' runner speed{"  <- this job" if index == args.shard else ""}', file=sys.stderr)
    unweighted = sorted(suite for suite in suites if suite not in weights)
    if unweighted:
        # The run goes ahead with a default, so the suite still runs; the gate fails.
        level = 'error' if args.check is not None else 'warning'
        print(f'::{level}::no measured weight in {args.weights} for {", ".join(unweighted)}: counted as '
              f'{DEFAULT_SECONDS:.0f} s each. Time it on lavapipe and add it.', file=sys.stderr)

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
