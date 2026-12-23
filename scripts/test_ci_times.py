"""The CI time report counts what ran, and nothing a cancelled queue makes look fast."""
from datetime import datetime, timedelta, timezone
import unittest

from ci_times import busy, job_table, load_lines, percentile, run_table

START = datetime(2026, 12, 19, tzinfo=timezone.utc)


def stamp(minute):
    return (START + timedelta(minutes=minute)).isoformat().replace('+00:00', 'Z')


def job(name, created, started, completed, conclusion='success', runner='hosted 1', labels=('ubuntu-24.04',)):
    return {'name': name, 'conclusion': conclusion, 'created_at': stamp(created), 'started_at': stamp(started),
            'completed_at': stamp(completed), 'runner_name': runner, 'labels': list(labels)}


def run(conclusion='success', event='pull_request'):
    return {'id': 1, 'name': 'Windows', 'event': event, 'status': 'completed', 'conclusion': conclusion,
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


if __name__ == '__main__':
    unittest.main()
