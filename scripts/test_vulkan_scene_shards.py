"""The scene shards cover every case of the full filter exactly once (#1905)."""
import io
import json
import re
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

from vulkan_scene_shards import check_overhead, check_weights, main, parse_listing, partition, shard_filter

# What OloEngine-Tests.exe --gtest_list_tests prints, engine log lines included.
LISTING = """[19:20:47] OloEngine: [Levers] active: OLO_RENDERGRAPH_DIAGNOSTICS=on (set at runtime)
MultiViewFoliage.
  MeadowReproducesAcrossRasterSettings
  EachViewDrawsTheMeadowASingleViewDrawsFromItsCamera
FoliageStableOrder.
  MainAndShadowDrawStableCardAndMeshStreams
AllPaths/HullFoamEvidenceTest.
  SuppressesTheHullInteriorAndPreservesTheShore/Forward_Plain  # GetParam() = 24-byte object
  SuppressesTheHullInteriorAndPreservesTheShore/Deferred_Plain  # GetParam() = 24-byte object
EmptyScene.
  RendererInitAndTickDoNotCrash
"""

WEIGHTS = {'MultiViewFoliage': 400, 'FoliageStableOrder': 300, 'AllPaths/HullFoamEvidenceTest': 250, 'EmptyScene': 1}

FULL_FILTER = 'MultiViewFoliage.*:FoliageStableOrder.*:AllPaths/HullFoamEvidenceTest.*:EmptyScene.*-MultiViewFoliage.SingleViewFoliageRepro:-'


class ShardFilesTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = Path(self.dir.name)
        (self.root / 'full.txt').write_text(LISTING, encoding='utf-8')
        (self.root / 'weights.json').write_text(json.dumps({'secondsPerSuite': WEIGHTS}), encoding='utf-8')

    def tearDown(self):
        self.dir.cleanup()

    def run_main(self, *args):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            code = main(['--listing', str(self.root / 'full.txt'), '--weights', str(self.root / 'weights.json'),
                         '--shards', '2', *args])
        return code, out.getvalue(), err.getvalue()

    def shard_listing(self, suites):
        """The listing a shard filter selecting `suites` would print."""
        parsed = parse_listing(LISTING)
        lines = []
        for suite in suites:
            lines.append(f'{suite}.')
            lines.extend(f'  {case}' for case in parsed[suite])
        return '\n'.join(lines) + '\n'

    def test_every_suite_lands_in_exactly_one_shard(self):
        suites = parse_listing(LISTING)
        members, loads = partition(suites, WEIGHTS, 2)
        flat = [suite for shard in members for suite in shard]
        self.assertCountEqual(flat, list(suites))
        self.assertEqual(len(flat), len(set(flat)))
        # Heaviest first into the lightest shard: 400 + 1 | 300 + 250.
        self.assertEqual(members, [['MultiViewFoliage', 'EmptyScene'], ['FoliageStableOrder', 'AllPaths/HullFoamEvidenceTest']])
        self.assertEqual(loads, [401, 550])

    def test_parameterised_cases_keep_their_suite(self):
        suites = parse_listing(LISTING)
        self.assertEqual(suites['AllPaths/HullFoamEvidenceTest'],
                         ['SuppressesTheHullInteriorAndPreservesTheShore/Forward_Plain',
                          'SuppressesTheHullInteriorAndPreservesTheShore/Deferred_Plain'])

    def test_a_shard_filter_excludes_only_the_other_shards_suites(self):
        code, out, _ = self.run_main('--shard', '1', '--filter', FULL_FILTER)
        self.assertEqual(code, 0)
        positive, negative = out.strip().split('-', 1)
        self.assertEqual(positive, FULL_FILTER.split('-', 1)[0])
        # The full filter's own exclusions stay, and shard 2's suites join them.
        self.assertTrue(negative.startswith('MultiViewFoliage.SingleViewFoliageRepro:-'))
        for suite in ('AllPaths/HullFoamEvidenceTest', 'FoliageStableOrder'):
            self.assertIn(f'{suite}.*', negative.split(':'))
        for suite in ('MultiViewFoliage', 'EmptyScene'):
            self.assertNotIn(f'{suite}.*', negative.split(':'))

    def test_a_filter_with_no_exclusions_gains_its_dash(self):
        self.assertEqual(shard_filter('A.*:B.*', ['B']), 'A.*:B.*-B.*')
        self.assertEqual(shard_filter('A.*', []), 'A.*')

    def test_the_check_passes_when_the_shard_listed_exactly_its_cases(self):
        (self.root / 'shard.txt').write_text(self.shard_listing(['MultiViewFoliage', 'EmptyScene']), encoding='utf-8')
        code, out, _ = self.run_main('--shard', '1', '--check', str(self.root / 'shard.txt'))
        self.assertEqual(code, 0, out)

    def test_the_check_fails_on_a_case_the_shard_dropped(self):
        listing = 'MultiViewFoliage.\n  MeadowReproducesAcrossRasterSettings\nEmptyScene.\n  RendererInitAndTickDoNotCrash\n'
        (self.root / 'shard.txt').write_text(listing, encoding='utf-8')
        code, out, _ = self.run_main('--shard', '1', '--check', str(self.root / 'shard.txt'))
        self.assertEqual(code, 1)
        self.assertIn('MISSING from shard 1: MultiViewFoliage.EachViewDrawsTheMeadowASingleViewDrawsFromItsCamera', out)

    def test_the_check_fails_on_a_case_another_shard_runs(self):
        listing = self.shard_listing(['MultiViewFoliage', 'EmptyScene', 'FoliageStableOrder'])
        (self.root / 'shard.txt').write_text(listing, encoding='utf-8')
        code, out, _ = self.run_main('--shard', '1', '--check', str(self.root / 'shard.txt'))
        self.assertEqual(code, 1)
        self.assertIn("NOT shard 1's: FoliageStableOrder.MainAndShadowDrawStableCardAndMeshStreams", out)

    def test_an_unweighted_suite_still_runs_but_fails_the_gate(self):
        (self.root / 'weights.json').write_text(json.dumps({'secondsPerSuite': {'MultiViewFoliage': 400}}), encoding='utf-8')
        code, out, err = self.run_main('--shard', '2', '--filter', FULL_FILTER)
        self.assertEqual(code, 0)
        self.assertNotIn('::', out, 'an annotation on stdout would become part of the filter')
        self.assertIn('::warning::no weight in', err)
        self.assertIn('EmptyScene', err)
        suites = parse_listing(LISTING)
        members, _ = partition(suites, {'MultiViewFoliage': 400}, 2)
        (self.root / 'shard.txt').write_text(self.shard_listing(members[1]), encoding='utf-8')
        code, _, err = self.run_main('--shard', '2', '--check', str(self.root / 'shard.txt'))
        self.assertEqual(code, 1)
        # One line per suite, so an annotation names each.
        for suite in ('AllPaths/HullFoamEvidenceTest', 'EmptyScene', 'FoliageStableOrder'):
            self.assertRegex(err, rf'(?m)^::error::.*weights\.json has no weight for {suite}\b')

    def test_the_gate_names_the_weight_to_add_from_the_shards_own_report(self):
        weights = {name: seconds for name, seconds in WEIGHTS.items() if name != 'EmptyScene'}
        (self.root / 'weights.json').write_text(json.dumps({'secondsPerSuite': weights}), encoding='utf-8')
        members, _ = partition(parse_listing(LISTING), weights, 2)
        runs_it = next(index for index, names in enumerate(members, start=1) if 'EmptyScene' in names)
        # A runner twice as slow as the weights: the new suite's 30 s are 15.
        rows = ''.join(f'<testsuite name="{name}" time="{30 if name == "EmptyScene" else 2 * weights[name]}"/>'
                       for name in members[runs_it - 1])
        report = self.root / 'report.xml'
        report.write_text(f'<testsuites>{rows}</testsuites>', encoding='utf-8')
        (self.root / 'shard.txt').write_text(self.shard_listing(members[runs_it - 1]), encoding='utf-8')
        check = ('--check', str(self.root / 'shard.txt'), '--report')
        code, _, err = self.run_main('--shard', str(runs_it), *check, str(report))
        self.assertEqual(code, 1)
        self.assertIn('add "EmptyScene": 15 to secondsPerSuite', err)

        # The other shard points at the one that measured it.
        code, _, err = self.run_main('--shard', str(3 - runs_it), *check, str(report))
        self.assertEqual(code, 1)
        self.assertIn(f'no weight for EmptyScene: shard {runs_it}/2 runs it', err)

        # The step was stopped before gtest wrote its report, or in the middle of it.
        for text in (None, '<testsuites>'):
            report.unlink(missing_ok=True)
            if text is not None:
                report.write_text(text, encoding='utf-8')
            code, _, err = self.run_main('--shard', str(runs_it), *check, str(report))
            self.assertEqual(code, 1)
            self.assertIn('this run has no time for it', err)

    def test_a_default_weight_counts_the_suites_the_file_leaves_out(self):
        doc = {'secondsPerSuite': {'MultiViewFoliage': 400}, 'defaultSeconds': 0.5}
        (self.root / 'weights.json').write_text(json.dumps(doc), encoding='utf-8')
        suites = parse_listing(LISTING)
        members, loads = partition(suites, doc['secondsPerSuite'], 2, default=0.5)
        self.assertEqual(loads, [400, 1.5])
        for shard in (1, 2):
            (self.root / 'shard.txt').write_text(self.shard_listing(members[shard - 1]), encoding='utf-8')
            code, out, err = self.run_main('--shard', str(shard), '--check', str(self.root / 'shard.txt'))
            self.assertEqual(code, 0, out + err)
            self.assertNotIn('::', err)
        for bad in (-1, 'fast', True):
            doc['defaultSeconds'] = bad
            (self.root / 'weights.json').write_text(json.dumps(doc), encoding='utf-8')
            code, _, err = self.run_main('--shard', '1', '--filter', FULL_FILTER)
            self.assertEqual(code, 1)
            self.assertIn('defaultSeconds must be', err)

    def test_a_together_group_shares_a_shard(self):
        groups = [['FoliageStableOrder', 'EmptyScene']]
        members, loads = partition(parse_listing(LISTING), WEIGHTS, 2, groups)
        self.assertEqual(members, [['MultiViewFoliage'], ['FoliageStableOrder', 'EmptyScene', 'AllPaths/HullFoamEvidenceTest']])
        self.assertEqual(loads, [400, 551])

    def test_a_together_group_out_of_run_order_or_missing_fails(self):
        doc = {'secondsPerSuite': WEIGHTS, 'together': [['FoliageStableOrder', 'MultiViewFoliage']]}
        (self.root / 'weights.json').write_text(json.dumps(doc), encoding='utf-8')
        code, _, err = self.run_main('--shard', '1', '--filter', FULL_FILTER)
        self.assertEqual(code, 1)
        self.assertIn('they run in another order', err)
        # Members in order, but another suite runs between them.
        doc['together'] = [['MultiViewFoliage', 'AllPaths/HullFoamEvidenceTest']]
        (self.root / 'weights.json').write_text(json.dumps(doc), encoding='utf-8')
        code, _, err = self.run_main('--shard', '1', '--filter', FULL_FILTER)
        self.assertEqual(code, 1)
        self.assertIn('other suites run between them: FoliageStableOrder', err)
        doc['together'] = [['MultiViewFoliage', 'NoSuchSuite']]
        (self.root / 'weights.json').write_text(json.dumps(doc), encoding='utf-8')
        code, _, err = self.run_main('--shard', '1', '--filter', FULL_FILTER)
        self.assertEqual(code, 1)
        self.assertIn('not in the scene filter: NoSuchSuite', err)
        doc['together'] = [[]]
        (self.root / 'weights.json').write_text(json.dumps(doc), encoding='utf-8')
        code, _, err = self.run_main('--shard', '1', '--filter', FULL_FILTER)
        self.assertEqual(code, 1)
        self.assertIn('::error::an empty together group', err)

    def test_shard_overhead_shifts_scene_work_away_from_heavier_job(self):
        # Without overhead: shard 1 takes [400, 1] = 401, shard 2 takes [300, 250] = 550.
        # With 200 s overhead on shard 1: 400 -> shard 2 (0 < 200), 300 -> shard 1 (200 < 400),
        # 250 -> shard 2 (400 < 500), 1 -> shard 1 (500 < 650).
        members, loads = partition(parse_listing(LISTING), WEIGHTS, 2, overhead={1: 200})
        self.assertEqual(members, [['FoliageStableOrder', 'EmptyScene'], ['MultiViewFoliage', 'AllPaths/HullFoamEvidenceTest']])
        self.assertEqual(loads, [501, 650])

        doc = {'secondsPerSuite': WEIGHTS, 'shardOverheadSeconds': {'1': 200}}
        (self.root / 'weights.json').write_text(json.dumps(doc), encoding='utf-8')
        code, out, err = self.run_main('--shard', '1', '--filter', FULL_FILTER)
        self.assertEqual(code, 0)
        self.assertIn('~8.3 min (301 s scene, 200 s overhead)', err)
        self.assertNotIn('::', out)
        (self.root / 'shard.txt').write_text(self.shard_listing(members[0]), encoding='utf-8')
        code, out, _ = self.run_main('--shard', '1', '--check', str(self.root / 'shard.txt'))
        self.assertEqual(code, 0, out)

        # Zero overhead is valid and uses the plain format.
        doc = {'secondsPerSuite': WEIGHTS, 'shardOverheadSeconds': {'1': 0}}
        (self.root / 'weights.json').write_text(json.dumps(doc), encoding='utf-8')
        code, _, err = self.run_main('--shard', '1', '--filter', FULL_FILTER)
        self.assertEqual(code, 0)
        self.assertNotIn('overhead', err)

    def test_malformed_shard_overhead_and_weights_fail_closed(self):
        bad_cases = [
            ([100], 'must be an object'),
            ({'0': 10}, 'not in 1..2'),
            ({'3': 10}, 'not in 1..2'),
            ({'01': 10}, 'canonical 1-based shard number'),
            ({'one': 10}, 'canonical 1-based shard number'),
            ({'1': -5}, 'non-negative finite number'),
            ({'1': True}, 'non-negative finite number'),
            ({'1': '10'}, 'non-negative finite number'),
            ({'1': float('inf')}, 'non-negative finite number'),
            ({'1': float('nan')}, 'non-negative finite number'),
        ]
        for bad, expected in bad_cases:
            doc = {'secondsPerSuite': WEIGHTS, 'shardOverheadSeconds': bad}
            (self.root / 'weights.json').write_text(json.dumps(doc), encoding='utf-8')
            code, _, err = self.run_main('--shard', '1', '--filter', FULL_FILTER)
            self.assertEqual(code, 1, f'expected failure for {bad!r}')
            self.assertIn(expected, err)

        for bad_overhead in ({0: 10}, {3: 10}, {True: 10}, {1: -1}, {1: True}, {1: float('nan')}):
            with self.assertRaises(ValueError):
                partition(parse_listing(LISTING), WEIGHTS, 2, overhead=bad_overhead)

        bad_weights = [
            ([400], 'must be an object'),
            ({'': 10}, 'non-empty suite name'),
            ({'MultiViewFoliage': -1}, 'non-negative finite number'),
            ({'MultiViewFoliage': True}, 'non-negative finite number'),
            ({'MultiViewFoliage': '400'}, 'non-negative finite number'),
            ({'MultiViewFoliage': float('inf')}, 'non-negative finite number'),
            ({'MultiViewFoliage': float('nan')}, 'non-negative finite number'),
        ]
        for bad, expected in bad_weights:
            doc = {'secondsPerSuite': bad}
            (self.root / 'weights.json').write_text(json.dumps(doc), encoding='utf-8')
            code, _, err = self.run_main('--shard', '1', '--filter', FULL_FILTER)
            self.assertEqual(code, 1, f'expected failure for {bad!r}')
            self.assertIn(expected, err)

        doc = {'secondsPerSuite': WEIGHTS, 'together': 'MultiViewFoliage'}
        (self.root / 'weights.json').write_text(json.dumps(doc), encoding='utf-8')
        code, _, err = self.run_main('--shard', '1', '--filter', FULL_FILTER)
        self.assertEqual(code, 1)
        self.assertIn('together must be a list of suite-name lists', err)

    def test_repo_weights_overhead_matches_workflow_shard_gating(self):
        repo_root = Path(__file__).resolve().parent.parent
        weights_doc = json.loads((repo_root / 'OloEngine/tests/vulkan_scene_weights.json').read_text(encoding='utf-8'))
        workflow = (repo_root / '.github/workflows/vulkan-software.yml').read_text(encoding='utf-8')

        # The matrix list is the one place the count is written; the rest reads its length.
        matrix_match = re.search(r'\n\s+shard: \[([\d, ]+)\]', workflow)
        self.assertIsNotNone(matrix_match, 'the shard matrix was not found in vulkan-software.yml')
        listed = [int(number) for number in matrix_match.group(1).split(',')]
        shards = len(listed)
        self.assertEqual(listed, list(range(1, shards + 1)))
        self.assertRegex(workflow, r'OLO_SCENE_SHARDS:\s*\$\{\{ strategy\.job-total \}\}')

        _, weight_problems = check_weights(weights_doc.get('secondsPerSuite'))
        self.assertEqual(weight_problems, [])
        overhead, overhead_problems = check_overhead(weights_doc.get('shardOverheadSeconds'), shards)
        self.assertEqual(overhead_problems, [])

        # Every non-scene test step gated to a specific matrix.shard in vulkan-software.yml
        # must match the shard carrying shardOverheadSeconds in vulkan_scene_weights.json.
        gated_shards = set()
        for step_name in (
            'Run the Vulkan suites under lavapipe',
            "Verify the reference tracer's raster fallback without ray queries",
        ):
            match = re.search(
                rf'- name: {re.escape(step_name)}\r?\n\s+if:[^\n]*matrix\.shard == (\d+)',
                workflow,
            )
            self.assertIsNotNone(match, f'could not find matrix.shard gate for {step_name!r}')
            gated_shards.add(int(match.group(1)))

        self.assertEqual(set(overhead), gated_shards)

    def test_shards_take_the_lfs_objects_of_one_fetching_job(self):
        # Every shard restoring for itself is one full LFS pull per shard on a cache miss.
        repo_root = Path(__file__).resolve().parent.parent
        workflow = (repo_root / '.github/workflows/vulkan-software.yml').read_text(encoding='utf-8')
        parts = re.split(r'\n  ([\w-]+):\n', workflow.split('\njobs:', 1)[1])
        jobs = dict(zip(parts[1::2], parts[2::2]))
        action = 'uses: ./.github/actions/restore-lfs-assets\n'
        users = {name: body for name, body in jobs.items() if action in body}
        self.assertEqual(set(users), {'lfs-objects', 'lavapipe'})
        self.assertNotIn('matrix:', users['lfs-objects'])
        self.assertRegex(users['lfs-objects'], action + r' +with:\n +artifact-name: lavapipe-lfs\n')
        self.assertNotIn('restore-artifact:', users['lfs-objects'])
        self.assertRegex(
            users['lavapipe'],
            action + r" +with:\n +artifact-name: lavapipe-lfs\n +restore-artifact: 'true'\n",
        )
        # A failed fetch must turn the shards red, not skip them.
        self.assertRegex(users['lavapipe'], r'(?m)^    needs: lfs-objects$')
        self.assertRegex(users['lavapipe'], r'(?m)^    if: \$\{\{ !cancelled\(\) \}\}$')


if __name__ == '__main__':
    unittest.main()
