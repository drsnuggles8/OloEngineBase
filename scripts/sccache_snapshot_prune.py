"""Keep only the compiler cache entries this build used, so the saved snapshot stays in budget.

#1971: the hosted Windows job ran sccache at a 3200M cap that was also the Actions cache
snapshot budget. A build that changes most of the tree writes about a full object set (~2.9 GB) on
top of the ~3.2 GB it restored, so at that cap its early misses evicted the restored
objects it had not reached yet: 34 hits for 104 unchanged objects on master, 678 for 1447
on PR #1953. The job now runs sccache at a cap that holds both, and before the save this
script deletes every entry the build did not read or write. The snapshot is then this
build's object set, the one the next run restores, and its size is checked against the
budget the store arithmetic allows (docs/agent-rules/actions-cache-budget.md).

sccache 0.15 sets an entry's mtime when it serves a hit and writes new entries fresh, so an
entry whose mtime predates the mark taken before the build was neither. Verified locally
on 0.15.0: a hit moved its entry's mtime to now and left the other entry's alone.

#2213: the hosted Linux sanitizer jobs had the same fault for months. Their 1300M cap fell below
the object set as the tree grew, and a least-recently-used cache smaller than its object set
serves nothing: each miss evicts the entry the build needs next. Reproduced on 0.15.0 with 40
toy files at a cap of 85 % of their objects: 0 hits on every rebuild of unchanged sources, and
33 of 40 from the same directory once the cap was raised.

On Linux sccache also keeps a preprocessor cache in <cache>/preprocessor, with its own
accounting against the same cap. A hit there moves the entry's mtime the same way, so those
entries are pruned by the same rule.

A second build in the same job can have a small snapshot of its own (`mark --known`, then
`collect`): the entries that build used and the directory did not hold before. Windows.yml does
this for the KESTREL configuration, so the main snapshot can be saved before that build starts.
"""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import time

ENTRY = re.compile(r'[0-9a-f]{64}')
PREPROCESSOR = 'preprocessor'
SIZE = re.compile(r'(\d+)([KMGT]?)', re.IGNORECASE)
# sccache evicts to stay under its cap, so a directory this full has most likely evicted.
CAP_REACHED = 0.97


def entries(directory):
    """-> (entries, other_bytes). Entries are (path, size, mtime_ns) for <cache>/<x>/<y>/<64 hex>
    and <cache>/preprocessor/<x>/<y>/<z>/<64 hex>.

    Every other file is counted, not pruned: its bytes still go into the saved snapshot, so
    they count against the budget.
    """
    found, other_bytes = [], 0
    for path in Path(directory).rglob('*'):
        if not path.is_file():
            continue
        stat = path.stat()
        relative = path.relative_to(directory).parts
        depth = 5 if relative[0] == PREPROCESSOR else 3
        if len(relative) == depth and ENTRY.fullmatch(path.name):
            found.append((path, stat.st_size, stat.st_mtime_ns))
        else:
            other_bytes += stat.st_size
    return found, other_bytes


def object_bytes(found, directory):
    """The bytes sccache counts against its cap: the objects, without the preprocessor cache."""
    return sum(size for path, size, _ in found
               if path.relative_to(directory).parts[0] != PREPROCESSOR)


def parse_size(text):
    """sccache's own spelling of SCCACHE_CACHE_SIZE: a number with an optional K, M, G or T."""
    match = SIZE.fullmatch(text.strip())
    if not match:
        raise ValueError(f'{text!r} is not a cache size sccache accepts')
    return int(match[1]) * 1024 ** ' KMGT'.index(match[2].upper() or ' ')


def plan(found, since_ns, budget_bytes, other_bytes=0):
    """Pure core -> (remove, report). Untouched entries go; over budget, the earliest used go too.

    Newest first, the kept set stops at the first entry that does not fit, so everything
    dropped was used before everything kept.
    """
    touched = sorted((e for e in found if e[2] >= since_ns), key=lambda e: e[2], reverse=True)
    untouched = [e for e in found if e[2] < since_ns]
    kept_bytes, cut = other_bytes, len(touched)
    for index, entry in enumerate(touched):
        if kept_bytes + entry[1] > budget_bytes:
            cut = index
            break
        kept_bytes += entry[1]
    kept, over = touched[:cut], touched[cut:]
    report = {'entries': len(found), 'bytes': sum(e[1] for e in found) + other_bytes,
              'other_bytes': other_bytes,
              'touched_entries': len(touched), 'touched_bytes': sum(e[1] for e in touched),
              'kept_entries': len(kept), 'kept_bytes': kept_bytes,
              'untouched_removed': len(untouched),
              'over_budget_removed': len(over), 'over_budget_bytes': sum(e[1] for e in over),
              'budget_bytes': budget_bytes}
    return untouched + over, report


def mark(output, known=None):
    state = {'since_ns': time.time_ns()}
    if known is not None:
        state['known'] = sorted(path.name for path, _, _ in entries(known)[0])
    Path(output).write_text(json.dumps(state) + '\n', encoding='utf-8')


def collect(cache, mark_file, output, budget_bytes):
    """Copy the entries used since the mark, and not known at the mark, to a fresh directory."""
    state = json.loads(Path(mark_file).read_text(encoding='utf-8'))
    known = set(state['known'])
    found = [entry for entry in entries(cache)[0] if entry[0].name not in known]
    drop, report = plan(found, state['since_ns'], budget_bytes)
    dropped = {path for path, _, _ in drop}
    if output.exists():
        shutil.rmtree(output)
    for path, _, _ in found:
        if path not in dropped:
            target = output / path.relative_to(cache)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(path, target)
    return report


def prune(cache, mark_file, budget_bytes, run_cap=None):
    since_ns = json.loads(Path(mark_file).read_text(encoding='utf-8'))['since_ns']
    found, other_bytes = entries(cache)
    if not found and other_bytes:
        # A layout this script does not know (an sccache bump, a new subtree): pruning
        # nothing would save the whole run-cap directory into the shared store.
        raise ValueError(f'{cache} holds {other_bytes} bytes but no sccache entries this script '
                         'recognises; refusing to save a snapshot it cannot bound')
    if other_bytes >= budget_bytes:
        # Pruning entries cannot bring the snapshot under budget; deleting them would
        # only lose objects while the save still went over.
        raise ValueError(f'{cache} holds {other_bytes} bytes outside sccache entries, over the '
                         f'{budget_bytes}-byte snapshot budget on their own')
    run_cap_bytes = parse_size(run_cap) if run_cap else None
    remove, report = plan(found, since_ns, budget_bytes, other_bytes)
    report['object_bytes'] = object_bytes(found, cache)
    report['run_cap_reached'] = (run_cap_bytes is not None
                                 and report['object_bytes'] >= CAP_REACHED * run_cap_bytes)
    if report['touched_entries'] and not report['kept_entries']:
        # Other files fill the budget (or the newest entry alone overflows it): the
        # snapshot would hold no objects, and every run restoring it would go cold.
        raise ValueError(f"no entry this build used fits the {budget_bytes}-byte budget beside "
                         f'{other_bytes} bytes of other files; refusing to save an empty snapshot')
    for path, _, _ in remove:
        path.unlink()
    return report


def budget(args):
    return f'{args.budget_bytes}-byte snapshot budget'


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest='command', required=True)
    marker = commands.add_parser('mark', help='record the time before the build starts')
    marker.add_argument('--output', required=True)
    marker.add_argument('--known', help='cache directory whose present entries `collect` must leave out')
    collector = commands.add_parser('collect', help='copy the entries only this build added to a directory')
    collector.add_argument('--cache', required=True, type=Path)
    collector.add_argument('--mark', required=True)
    collector.add_argument('--output', required=True, type=Path)
    collector.add_argument('--budget-bytes', type=int, required=True)
    pruner = commands.add_parser('prune', help='delete the entries this build did not use')
    pruner.add_argument('--cache', required=True)
    pruner.add_argument('--mark', required=True)
    pruner.add_argument('--budget-bytes', type=int, required=True)
    pruner.add_argument('--run-cap', help='SCCACHE_CACHE_SIZE of the build; warn when it was reached')
    pruner.add_argument('--title', default='Compiler cache', help='heading in the job summary')
    args = parser.parse_args()
    if args.command == 'mark':
        mark(args.output, args.known)
        return 0
    if args.command == 'collect':
        try:
            report = collect(args.cache, args.mark, args.output, args.budget_bytes)
        except (OSError, ValueError, KeyError) as error:
            print(f'::error::compiler cache entries not collected, so they are not saved: {error}')
            return 1
        print(f"::notice::collected {report['kept_entries']} entries / {report['kept_bytes']} bytes")
        if report['over_budget_removed']:
            print(f"::warning::the build added {report['touched_bytes']} bytes of compiler cache, over its "
                  f"{budget(args)}; left out the {report['over_budget_removed']} entries it used earliest.")
        return 0
    try:
        report = prune(args.cache, args.mark, args.budget_bytes, args.run_cap)
    except (OSError, ValueError, KeyError) as error:
        print(f'::error::compiler cache snapshot not pruned, so it is not saved: {error}')
        return 1
    message = (f"snapshot keeps {report['kept_entries']} entries / {report['kept_bytes']} bytes of "
               f"{report['entries']} / {report['bytes']} (other files: {report['other_bytes']} bytes); removed {report['untouched_removed']} this "
               f"build did not use")
    print('::notice::' + message)
    if report['over_budget_removed']:
        # Loud, and the snapshot still saves: the next run then reports a shortfall on the
        # objects dropped here rather than restoring nothing at all.
        print(f"::warning::this build used {report['touched_bytes']} bytes of compiler cache plus "
              f"{report['other_bytes']} bytes of other files, over the "
              f"{report['budget_bytes']}-byte snapshot budget; dropped the {report['over_budget_removed']} "
              'entries it used earliest. Re-measure the object set and redo the store arithmetic in '
              'docs/agent-rules/actions-cache-budget.md.')
    if report['run_cap_reached']:
        print(f"::warning::the build filled sccache's {args.run_cap} run cap with "
              f"{report['object_bytes']} bytes of objects, so it evicted entries while it ran. A "
              'restored snapshot plus a whole new object set must fit: raise SCCACHE_CACHE_SIZE '
              'for the run (docs/agent-rules/sccache-cap-vs-object-set.md).')
    summary = os.environ.get('GITHUB_STEP_SUMMARY')
    if summary:
        with Path(summary).open('a', encoding='utf-8') as stream:
            stream.write(f'\n### {args.title} snapshot\n\n{message}\n\n'
                         f"Budget bytes: {report['budget_bytes']}; over-budget entries dropped: "
                         f"{report['over_budget_removed']}\n")
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
