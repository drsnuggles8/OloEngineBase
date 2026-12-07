"""The saved snapshot must hold exactly the entries the build used, within its budget."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from sccache_snapshot_prune import plan

SINCE = 1_000


def entry(name, size, mtime_ns):
    return (Path(name), size, mtime_ns)


class PlanTest(unittest.TestCase):
    def test_entries_the_build_did_not_use_are_removed_and_used_ones_kept(self):
        old, hit, written = entry('old', 10, SINCE - 1), entry('hit', 20, SINCE), entry('new', 30, SINCE + 5)
        remove, report = plan([old, hit, written], SINCE, budget_bytes=1000)
        self.assertEqual(remove, [old])
        self.assertEqual((report['kept_entries'], report['kept_bytes']), (2, 50))
        self.assertEqual((report['untouched_removed'], report['over_budget_removed']), (1, 0))

    def test_a_used_set_over_budget_drops_the_earliest_used_and_reports_it(self):
        early, middle, late = entry('a', 40, SINCE), entry('b', 40, SINCE + 1), entry('c', 40, SINCE + 2)
        remove, report = plan([early, middle, late], SINCE, budget_bytes=80)
        self.assertEqual(remove, [early])
        self.assertEqual((report['kept_bytes'], report['over_budget_removed'], report['over_budget_bytes']),
                         (80, 1, 40))


    def test_over_budget_keeps_only_entries_used_after_every_dropped_one(self):
        # A smaller, older entry that would still fit is not kept past a larger newer one:
        # the warning says the earliest used were dropped, and that must stay true.
        oldest, middle, newest = entry('a', 10, SINCE), entry('b', 50, SINCE + 1), entry('c', 40, SINCE + 2)
        remove, report = plan([oldest, middle, newest], SINCE, budget_bytes=80)
        self.assertEqual(sorted(str(e[0]) for e in remove), ['a', 'b'])
        self.assertEqual((report['kept_entries'], report['kept_bytes']), (1, 40))

    def test_files_that_are_not_entries_count_against_the_budget(self):
        remove, report = plan([entry('a', 40, SINCE)], SINCE, budget_bytes=50, other_bytes=20)
        self.assertEqual((len(remove), report['kept_bytes'], report['over_budget_removed']), (1, 20, 1))


class PruneCliTest(unittest.TestCase):
    def run_script(self, *arguments, directory):
        environment = {k: v for k, v in os.environ.items() if k != 'GITHUB_STEP_SUMMARY'}
        return subprocess.run([sys.executable, str(Path(__file__).with_name('sccache_snapshot_prune.py')),
                               *arguments], env=environment, capture_output=True, text=True, timeout=10,
                              cwd=directory)

    def test_mark_then_prune_deletes_only_entries_older_than_the_mark(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            cache = root / 'cache'
            stale = cache / 'a' / 'b' / ('a' * 64)
            fresh = cache / 'c' / 'd' / ('c' * 64)
            other = cache / 'olo-object-manifest.json'
            for path in (stale, fresh, other):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b'x' * 8)
            os.utime(stale, ns=(10**9, 10**9))  # restored from a producer, never touched since
            os.utime(other, ns=(10**9, 10**9))  # not an sccache entry: never the prune's to delete
            mark = root / 'mark.json'
            self.assertEqual(self.run_script('mark', '--output', str(mark), directory=root).returncode, 0)
            since = json.loads(mark.read_text())['since_ns']
            os.utime(fresh, ns=(since + 10**6, since + 10**6))  # a hit or a write during the build
            result = self.run_script('prune', '--cache', str(cache), '--mark', str(mark),
                                     '--budget-bytes', '100', directory=root)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual((stale.exists(), fresh.exists(), other.exists()), (False, True, True))
            self.assertIn('keeps 1 entries / 16 bytes of 2 / 24 (other files: 8 bytes)', result.stdout)
            self.assertNotIn('::warning::', result.stdout)

    def test_an_over_budget_prune_warns(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            mark = root / 'mark.json'
            self.run_script('mark', '--output', str(mark), directory=root)
            since = json.loads(mark.read_text())['since_ns']
            for index, name in enumerate('ab'):
                path = root / 'cache' / name / name / (name * 64)
                path.parent.mkdir(parents=True)
                path.write_bytes(b'x' * 8)
                os.utime(path, ns=(since + (index + 1) * 10**6,) * 2)  # NTFS keeps 100 ns ticks
            result = self.run_script('prune', '--cache', str(root / 'cache'), '--mark', str(mark),
                                     '--budget-bytes', '8', directory=root)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('::warning::', result.stdout)
            self.assertFalse((root / 'cache' / 'a' / 'a' / ('a' * 64)).exists())
            self.assertTrue((root / 'cache' / 'b' / 'b' / ('b' * 64)).exists())

    def test_a_cache_with_no_recognisable_entries_is_refused_not_saved_whole(self):
        # An sccache layout this script does not know would otherwise prune nothing and
        # save the whole run-cap directory into the shared store.
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            unknown = root / 'cache' / 'v2' / 'objects' / 'deadbeef'
            unknown.parent.mkdir(parents=True)
            unknown.write_bytes(b'x' * 8)
            mark = root / 'mark.json'
            self.run_script('mark', '--output', str(mark), directory=root)
            result = self.run_script('prune', '--cache', str(root / 'cache'), '--mark', str(mark),
                                     '--budget-bytes', '100', directory=root)
            self.assertEqual(result.returncode, 1)
            self.assertIn('::error::', result.stdout)
            self.assertTrue(unknown.exists())

    def test_files_outside_entries_over_the_budget_alone_are_refused_before_any_delete(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            mark = root / 'mark.json'
            self.run_script('mark', '--output', str(mark), directory=root)
            since = json.loads(mark.read_text())['since_ns']
            used = root / 'cache' / 'a' / 'b' / ('a' * 64)
            used.parent.mkdir(parents=True)
            used.write_bytes(b'x' * 8)
            os.utime(used, ns=(since + 10**6,) * 2)
            (root / 'cache' / 'leftover.bin').write_bytes(b'x' * 200)
            result = self.run_script('prune', '--cache', str(root / 'cache'), '--mark', str(mark),
                                     '--budget-bytes', '100', directory=root)
            self.assertEqual(result.returncode, 1)
            self.assertIn('outside sccache entries', result.stdout)
            self.assertTrue(used.exists())

    def test_other_files_filling_the_budget_are_refused_instead_of_saving_no_objects(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            mark = root / 'mark.json'
            self.run_script('mark', '--output', str(mark), directory=root)
            since = json.loads(mark.read_text())['since_ns']
            used = root / 'cache' / 'a' / 'b' / ('a' * 64)
            used.parent.mkdir(parents=True)
            used.write_bytes(b'x' * 8)
            os.utime(used, ns=(since + 10**6,) * 2)
            (root / 'cache' / 'olo-object-manifest.json').write_bytes(b'x' * 95)
            for budget in ('95', '100'):  # equal to the other files; under them plus one entry
                with self.subTest(budget=budget):
                    result = self.run_script('prune', '--cache', str(root / 'cache'), '--mark', str(mark),
                                             '--budget-bytes', budget, directory=root)
                    self.assertEqual(result.returncode, 1, result.stdout)
                    self.assertIn('::error::', result.stdout)
                    self.assertTrue(used.exists())


if __name__ == '__main__':
    unittest.main()
