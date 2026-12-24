"""The CI time report counts what ran, and nothing a cancelled queue makes look fast."""
from datetime import datetime, timedelta, timezone
import unittest
from unittest import mock

import ci_times
from ci_times import busy, cache_hits, every_attempt, fetch, job_table, load_lines, percentile, phase_table, phases, read_log, run_table

START = datetime(2026, 12, 19, tzinfo=timezone.utc)


def stamp(minute):
    return (START + timedelta(minutes=minute)).isoformat().replace('+00:00', 'Z')


def job(name, created, started, completed, conclusion='success', runner='hosted 1', labels=('ubuntu-24.04',)):
    return {'id': 7, 'name': name, 'conclusion': conclusion, 'created_at': stamp(created), 'started_at': stamp(started),
            'completed_at': stamp(completed), 'runner_name': runner, 'labels': list(labels), 'steps': []}


def run(conclusion='success', event='pull_request'):
    return {'id': 1, 'run_attempt': 1, 'name': 'Windows', 'event': event, 'status': 'completed', 'conclusion': conclusion,
            'run_started_at': stamp(0), 'head_branch': 'b'}


class ReportTest(unittest.TestCase):
    def test_a_run_ends_with_its_last_job_and_a_skipped_job_does_not_count(self):
        skipped = job('tests', 0, 900, 900, 'skipped', runner=None)
        rows = list(run_table([(run(), [job('build', 0, 10, 70), job('tests', 70, 90, 100), skipped])]))
        self.assertIn('| 1 | 100 min |', rows[2])

    def test_a_job_cancelled_in_the_queue_is_not_an_instant_start(self):
        data = [(run(), [job('build', 0, 30, 330)]),
                (run('cancelled'), [job('build', 0, 0, 200, 'cancelled', runner=None)])]
        rows = list(job_table(data, 'pull_request', floor=0))
        self.assertEqual(len(rows), 3)
        self.assertIn('| build | 1 | 300 min | 300 min | 30 min | 30 min |', rows[2])

    def test_a_slot_handed_over_is_one_slot(self):
        minute = timedelta(minutes=1)
        levels = busy([(START, START + minute), (START + minute, START + 2 * minute), (START, START + 2 * minute)])
        self.assertEqual({n: s for n, s in levels.items() if s}, {2: 120.0})

    def test_the_cancelled_share_is_of_the_minutes_that_ran(self):
        data = [(run(), [job('build', 0, 0, 300)]), (run('cancelled'), [job('build', 0, 0, 100, 'cancelled')]),
                (run(), [job('box', 0, 0, 50, labels=('self-hosted', 'olo-ci'))])]
        text = '\n'.join(load_lines(data))
        self.assertIn('**GitHub-hosted:** 400 job minutes', text)
        self.assertIn('25 % of the minutes in cancelled runs', text)
        self.assertIn('**Self-hosted:** 50 job minutes', text)

    def test_a_high_percentile_of_few_values_is_the_largest_one(self):
        self.assertEqual((percentile([7], .9), percentile([40, 31], .9), percentile(range(1, 11), .9)), (7, 40, 9))


def steps(*parts):
    """(name, minutes) -> consecutive steps from minute 0."""
    found, now = [], 0
    for name, length in parts:
        found.append({'name': name, 'conclusion': 'success', 'started_at': stamp(now), 'completed_at': stamp(now + length)})
        now += length
    return found


def line(minute, text):
    return f"{stamp(minute)[:19]}.1234567Z {text}\n"


class FetchTest(unittest.TestCase):
    def test_a_rerun_is_fetched_again(self):
        first = {**run('failure'), 'id': 5}
        second = {**first, 'run_attempt': 2, 'conclusion': 'success'}
        known = {}
        for listed, end in ((first, 10), (second, 300)):
            def pages(path, _key, listed=listed, end=end):
                return [listed] if 'created=' in path else [job('build', 0, 0, end, listed['conclusion'])]
            with mock.patch.object(ci_times, 'pages', pages):
                [(found, jobs)] = fetch([START.date()], known)
                self.assertEqual((found['conclusion'], jobs[0]['completed_at']), (listed['conclusion'], stamp(end)))
        with mock.patch.object(ci_times, 'pages', lambda path, _key: [second] if 'created=' in path else self.fail(path)):
            fetch([START.date()], known)


class AttemptTest(unittest.TestCase):
    def test_the_load_counts_each_execution_of_a_rerun_once(self):
        failed, kept = job('tests', 0, 0, 100, 'failure'), job('build', 0, 0, 200)
        again = {**job('tests', 300, 300, 350), 'id': 9}
        # The rerun lists the job it did not repeat too, under a new id.
        data = [({**run(), 'run_attempt': 2}, [{**kept, 'id': 8}, again]), (run(), [job('build', 0, 0, 10)])]
        known = {}
        with mock.patch.object(ci_times, 'pages', lambda path, _key: [failed, kept]), \
                mock.patch.object(ci_times, 'api', lambda path: '{"conclusion": "cancelled"}'):
            load = every_attempt(data, known)
        self.assertEqual([(found['conclusion'], [one['name'] for one in jobs]) for found, jobs in load],
                         [('cancelled', ['tests', 'build']), ('success', ['tests']), ('success', ['build'])])
        text = '\n'.join(load_lines(load))
        self.assertIn('**GitHub-hosted:** 360 job minutes', text)
        self.assertIn('83 % of the minutes in cancelled runs', text)
        self.assertEqual(every_attempt(data, known), load)


class PhaseTest(unittest.TestCase):
    STEPS = (('Run actions/checkout@1', 2), ('Verify the ON path is actually enabled', 1), ('Build tests', 60),
             ('Save cache', 4), ('Run tests', 5))

    def test_the_compile_lines_split_a_build_step(self):
        log = (line(1, '[1/9] Building CXX object not/in/a/build/step.obj') + line(8, '[1/9] Building CXX object a.obj')
               + line(20, '[5/9] Linking CXX static library a.lib') + line(50, '[8/9] Building C object b.obj')
               + line(63, '[9/9] Linking CXX executable a.exe'))
        found = read_log(log, steps(*self.STEPS))
        self.assertEqual(phases({'steps': steps(*self.STEPS)}, found['spans']),
                         {'setup': 8, 'compile': 42, 'link': 13, 'tests': 5, 'other': 4})

    def test_a_job_without_a_build_has_setup_and_tests(self):
        found = phases({'steps': steps(('Setup Linux build environment', 5), ('Run tests under TSan', 30), ('Upload', 1))}, {})
        self.assertEqual((found['setup'], found['compile'], found['tests'], found['other']), (5, 0, 30, 1))

    def test_the_hits_are_the_jobs_own(self):
        def sccache(hits, misses):
            return line(1, f'Cache hits        {hits}') + line(1, f'Cache misses       {misses}') + line(1, f'Cache hits (C/C++)  {hits}')

        def ccache(hits, calls):
            return line(1, f'Cacheable calls:  {calls} / 999 (100.0%)') + line(1, f'  Hits:   {hits} / {calls} (1%)')
        self.assertEqual(cache_hits(sccache(0, 0) + sccache(393, 2375) + sccache(90, 20)), (393, 2768))
        self.assertEqual(cache_hits(sccache(0, 0) + sccache(5, 2279) + sccache(393, 2375)), (5, 2284))
        self.assertEqual(cache_hits(ccache(1000, 5000) + ccache(1060, 7300)), (60, 2300))
        own = line(1, 'ccache --show-log-stats -v')
        self.assertEqual(cache_hits(ccache(10, 50) + own + ccache(1200, 2300)), (1200, 2300))
        self.assertEqual(cache_hits(ccache(10, 50) + own), (0, 0))
        self.assertIsNone(cache_hits(line(1, 'no compiler cache on this runner (hosted arm)')))

    def test_the_table_joins_shards_and_names_a_build_without_a_cache(self):
        build = {**job('build', 0, 10, 82), 'steps': steps(*self.STEPS)}
        shards = [{**job(f'tests {n}/2', 82, 90, 90 + n * 10), 'id': n, 'steps': steps(('Run tests', n * 10))} for n in (1, 2)]
        rows = list(phase_table([(run(), [build, *shards])], {7: {'spans': {}, 'cache': None}}))[2:]
        self.assertEqual(rows, ['| Windows | build | 1 | 10 | 3 | 60 | 0 | 5 | 4 | no cache |',
                                '| Windows | tests (2 shards) | 2 | 8 | 0 |  |  | 15 | 0 |  |'])
        boxed = {**build, 'id': 8}
        [row] = list(phase_table([(run(), [build, boxed])], {7: {'spans': {}, 'cache': None}, 8: {'spans': {}, 'cache': [1, 4]}}))[2:]
        self.assertIn('| 25 % (25-25) in 1 jobs, the rest had none |', row)


if __name__ == '__main__':
    unittest.main()
