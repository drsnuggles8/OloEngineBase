"""The saved snapshot must hold exactly the entries the build used, within its budget."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from sccache_snapshot_prune import parse_size, plan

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


class ParseSizeTest(unittest.TestCase):
    def test_sizes_are_read_the_way_sccache_reads_them(self):
        self.assertEqual([parse_size(text) for text in ('1500M', '6G', '6g', '2048')],
                         [1500 * 1024 ** 2, 6 * 1024 ** 3, 6 * 1024 ** 3, 2048])

    def test_a_size_sccache_would_not_accept_is_an_error(self):
        for text in ('', '6GB', '1.5G', 'G'):
            with self.subTest(text=text), self.assertRaises(ValueError):
                parse_size(text)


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

    def test_the_linux_preprocessor_cache_is_pruned_by_the_same_mark(self):
        # sccache 0.15 on Linux: <cache>/preprocessor/<x>/<y>/<z>/<64 hex>. Left alone it only
        # grows, and its bytes push objects out of the snapshot budget.
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            tree = root / 'cache' / 'preprocessor' / '1' / '2' / '3'
            tree.mkdir(parents=True)
            stale, used = tree / ('1' * 64), tree / ('2' * 64)
            stale.write_bytes(b'x' * 8)
            used.write_bytes(b'x' * 8)
            os.utime(stale, ns=(10**9, 10**9))
            mark = root / 'mark.json'
            self.run_script('mark', '--output', str(mark), directory=root)
            since = json.loads(mark.read_text())['since_ns']
            os.utime(used, ns=(since + 10**6,) * 2)
            result = self.run_script('prune', '--cache', str(root / 'cache'), '--mark', str(mark),
                                     '--budget-bytes', '100', directory=root)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual((stale.exists(), used.exists()), (False, True))
            self.assertIn('(other files: 0 bytes)', result.stdout)

    def test_a_build_that_filled_its_run_cap_warns_and_one_with_room_does_not(self):
        # Only objects count against sccache's cap: 200 bytes of preprocessor entries beside
        # 98 bytes of objects reach a 100-byte cap by objects alone, and never a 1K one.
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            mark = root / 'mark.json'
            self.run_script('mark', '--output', str(mark), directory=root)
            since = json.loads(mark.read_text())['since_ns']
            for path, size in ((Path('a') / 'b' / ('a' * 64), 98),
                               (Path('preprocessor') / '1' / '2' / '3' / ('b' * 64), 200)):
                path = root / 'cache' / path
                path.parent.mkdir(parents=True)
                path.write_bytes(b'x' * size)
                os.utime(path, ns=(since + 10**6,) * 2)
            for cap, warns in (('100', True), ('1K', False), ('250', False)):
                with self.subTest(cap=cap):
                    result = self.run_script('prune', '--cache', str(root / 'cache'), '--mark', str(mark),
                                             '--budget-bytes', '1000', '--run-cap', cap, directory=root)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertEqual('run cap' in result.stdout, warns, result.stdout)

    def test_an_unreadable_run_cap_is_refused_before_any_delete(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            stale = root / 'cache' / 'a' / 'b' / ('a' * 64)
            stale.parent.mkdir(parents=True)
            stale.write_bytes(b'x' * 8)
            os.utime(stale, ns=(10**9, 10**9))
            mark = root / 'mark.json'
            self.run_script('mark', '--output', str(mark), directory=root)
            result = self.run_script('prune', '--cache', str(root / 'cache'), '--mark', str(mark),
                                     '--budget-bytes', '100', '--run-cap', 'lots', directory=root)
            self.assertEqual(result.returncode, 1)
            self.assertIn('::error::', result.stdout)
            self.assertTrue(stale.exists())

    def test_collect_copies_only_what_the_second_build_added(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            cache, output, mark = root / 'cache', root / 'second', root / 'mark.json'

            def write(letter, size=8):
                path = cache / letter / letter / (letter * 64)
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b'x' * size)
                return path

            first = write('a')  # the main build's object
            self.run_script('mark', '--output', str(mark), '--known', str(cache), directory=root)
            since = json.loads(mark.read_text())['since_ns']
            restored_unused, restored_used, written = write('b'), write('c'), write('d')
            os.utime(restored_unused, ns=(10**9, 10**9))
            for path in (first, restored_used, written):  # the second build hits `a` too
                os.utime(path, ns=(since + 10**6,) * 2)
            (output / 'stale').mkdir(parents=True)  # last run's snapshot, restored here
            result = self.run_script('collect', '--cache', str(cache), '--mark', str(mark),
                                     '--output', str(output), '--budget-bytes', '100', directory=root)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertEqual(sorted(path.name[0] for path in output.rglob('*') if path.is_file()), ['c', 'd'])
            self.assertFalse((output / 'stale').exists())
            self.assertTrue(first.exists() and restored_unused.exists(), 'collect only copies')
            self.assertIn('collected 2 entries / 16 bytes', result.stdout)
            over = self.run_script('collect', '--cache', str(cache), '--mark', str(mark),
                                   '--output', str(output), '--budget-bytes', '8', directory=root)
            self.assertEqual((over.returncode, sum(path.is_file() for path in output.rglob('*'))), (0, 1), over.stdout)
            self.assertIn('::warning::', over.stdout)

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
