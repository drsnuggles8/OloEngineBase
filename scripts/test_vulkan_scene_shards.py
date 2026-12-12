"""The scene shards cover every case of the full filter exactly once (#1905)."""
import io
import json
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

from vulkan_scene_shards import main, parse_listing, partition, shard_filter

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

    def test_an_unweighted_suite_is_counted_and_named(self):
        (self.root / 'weights.json').write_text(json.dumps({'secondsPerSuite': {'MultiViewFoliage': 400}}), encoding='utf-8')
        code, _, err = self.run_main('--shard', '2', '--filter', FULL_FILTER)
        self.assertEqual(code, 0)
        self.assertIn('no measured weight', err)
        self.assertIn('EmptyScene', err)


if __name__ == '__main__':
    unittest.main()
