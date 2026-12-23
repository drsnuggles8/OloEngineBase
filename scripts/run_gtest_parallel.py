"""Run one GoogleTest binary in several processes and write one merged XML report.

#2213: Kestrel-Tests under UBSan ran 750 cases in one process on a four-core runner. It took
28 minutes in the median and 109 at worst, and the UBSan test shards waited for it. Four cases
of one suite are over half of that time, so equal gtest shards would leave a runner core idle:
the cases named by --solo each get a process of their own, the rest run in chunks, and --jobs
workers take the next piece as they finish.

NOTHING MAY GO MISSING. The binary lists its cases first, and the run fails unless the reports
together name exactly those cases, whatever the exit codes say. A process that dies before it
writes its report therefore fails the run by name.

Cases must be independent of each other, as they are under ctest (docs/agent-rules/
testing-architecture.md rule 6).
"""
import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
from fnmatch import fnmatchcase
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

COUNTERS = ('tests', 'failures', 'disabled', 'errors')


def parse_listing(text):
    """`--gtest_list_tests` output -> full case names, without the disabled ones."""
    names, suite = [], None
    for line in text.splitlines():
        entry = line.split('#', 1)[0].rstrip()
        if not entry:
            continue
        if not line.startswith(' '):
            # The binary may print other lines first; only `Suite.` opens a suite.
            suite = entry if entry.endswith('.') and ' ' not in entry else None
        elif suite is not None:
            name = suite + entry.strip()
            if not any(part.startswith('DISABLED_') for part in name.replace('/', '.').split('.')):
                names.append(name)
    return names


def split(names, solo, chunks):
    """-> pieces in start order: every solo case alone, then the rest in `chunks` runs of names."""
    alone = [name for name in names if any(fnmatchcase(name, pattern) for pattern in solo)]
    taken = set(alone)
    rest = [name for name in names if name not in taken]
    size = max(1, -(-len(rest) // chunks))
    return [[name] for name in alone] + [rest[i:i + size] for i in range(0, len(rest), size)]


def case_name(case):
    return f"{case.get('classname')}.{case.get('name')}"


def merge(reports):
    """Report roots -> (one <testsuites> root, the case names in it)."""
    merged, names = ET.Element('testsuites', name='AllTests'), []
    totals = dict.fromkeys((*COUNTERS, 'skipped'), 0)
    seconds = 0.0
    for root in reports:
        for counter in COUNTERS:
            totals[counter] += int(root.get(counter, 0))
        seconds += float(root.get('time', 0))
        for suite in root.iter('testsuite'):
            merged.append(suite)
            # gtest writes this one on each suite and leaves it out of the root.
            totals['skipped'] += int(suite.get('skipped', 0))
            names += [case_name(case) for case in suite.iter('testcase')]
    for counter, value in totals.items():
        merged.set(counter, str(value))
    merged.set('time', f'{seconds:.3f}')
    return merged, names


def run_piece(binary, piece, directory, index):
    report, log = directory / f'piece-{index}.xml', directory / f'piece-{index}.log'
    started = time.monotonic()
    with log.open('wb') as stream:
        status = subprocess.run([binary, '--gtest_filter=' + ':'.join(piece), f'--gtest_output=xml:{report}'],
                                stdout=stream, stderr=subprocess.STDOUT, check=False).returncode
    return index, status, time.monotonic() - started, report, log


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--binary', required=True)
    parser.add_argument('--output', required=True, type=Path, help='the merged XML report')
    parser.add_argument('--jobs', type=int, default=os.cpu_count() or 1)
    parser.add_argument('--solo', action='append', default=[], metavar='GLOB',
                        help='cases that each run in their own process, started first')
    args = parser.parse_args()
    if args.jobs < 1:
        parser.error('--jobs must be at least 1')

    listing = subprocess.run([args.binary, '--gtest_list_tests'], capture_output=True, text=True, check=False)
    names = parse_listing(listing.stdout)
    if listing.returncode != 0 or not names:
        print(listing.stdout + listing.stderr)
        print(f'::error::{args.binary} --gtest_list_tests exited {listing.returncode} and listed {len(names)} cases')
        return 1
    for pattern in args.solo:
        if not any(fnmatchcase(name, pattern) for name in names):
            # A renamed suite would quietly put the long cases back into the chunks.
            print(f'::warning::--solo {pattern} matches no case of {Path(args.binary).name}')
    pieces = split(names, args.solo, args.jobs * 4)
    print(f'{len(names)} cases in {len(pieces)} processes, {args.jobs} at a time', flush=True)

    failed, reports = [], []
    with tempfile.TemporaryDirectory() as temporary, ThreadPoolExecutor(args.jobs) as pool:
        directory = Path(temporary)
        running = [pool.submit(run_piece, args.binary, piece, directory, index) for index, piece in enumerate(pieces)]
        for future in as_completed(running):
            index, status, seconds, report, log = future.result()
            piece = pieces[index]
            label = piece[0] if len(piece) == 1 else f'{piece[0]} and {len(piece) - 1} more'
            print(f"::group::{'ok' if status == 0 else f'EXIT {status}'} {seconds / 60:.1f} min: {label}")
            sys.stdout.write(log.read_text(encoding='utf-8', errors='replace'))
            print('::endgroup::', flush=True)
            if status != 0:
                failed.append(f'{label} (exit {status})')
            try:
                reports.append((index, ET.parse(report).getroot()))
            except (OSError, ET.ParseError) as error:
                failed.append(f'{label} wrote no readable report ({error})')
        merged, reported = merge([root for _, root in sorted(reports, key=lambda item: item[0])])

    args.output.parent.mkdir(parents=True, exist_ok=True)
    ET.ElementTree(merged).write(args.output, encoding='utf-8', xml_declaration=True)
    for problem, cases in (('listed but not reported', sorted(set(names) - set(reported))),
                           ('reported but not listed', sorted(set(reported) - set(names))),
                           ('reported more than once', sorted({n for n in reported if reported.count(n) > 1})
                            if len(reported) != len(set(reported)) else [])):
        if cases:
            failed.append(f"{len(cases)} cases {problem}: {', '.join(cases[:5])}")
    for problem in failed:
        print(f'::error::{problem}')
    print(f"{len(reported)} of {len(names)} cases reported, {merged.get('failures')} failures, "
          f"{merged.get('skipped')} skipped, {float(merged.get('time')) / 60:.1f} min of test time")
    return 1 if failed else 0


if __name__ == '__main__':
    raise SystemExit(main())
