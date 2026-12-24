"""The parallel gtest runner must run every case exactly once and never pass a lost one."""
from pathlib import Path
import subprocess
import sys
import tempfile
import textwrap
import unittest
import xml.etree.ElementTree as ET

from run_gtest_parallel import merge, parse_listing, split

SCRIPT = Path(__file__).with_name('run_gtest_parallel.py')

LISTING = """Running main() from somewhere.cpp
Alpha.
  One
  Two
  DISABLED_Three
Long/Param.
  Case/Slow  # GetParam() = 8-byte object <01-00>
  Case/Fast  # GetParam() = 8-byte object <02-00>
DISABLED_Beta.
  One
"""

# Behaves like a gtest binary for the three flags the runner uses.
FAKE = r'''
import sys
from xml.sax.saxutils import quoteattr
listing = {listing!r}
flags = dict(a.lstrip('-').split('=', 1) if '=' in a else (a.lstrip('-'), '') for a in sys.argv[1:])
if 'gtest_list_tests' in flags:
    print(listing); raise SystemExit(0)
cases = flags['gtest_filter'].split(':')
print('running', *cases)
if {crash!r} in cases:
    raise SystemExit(139)
cases = [c for c in cases if c != {lose!r}]
failures = sum(c == {fail!r} for c in cases)
body = ''.join('<testcase name=%s classname=%s><properties><property name="p" value="%d"/></properties></testcase>'
               % (quoteattr(c.split('.', 1)[1]), quoteattr(c.split('.', 1)[0]), i) for i, c in enumerate(cases))
open(flags['gtest_output'].split(':', 1)[1], 'w').write(
    '<testsuites tests="%d" failures="%d" disabled="0" errors="0" time="1.5"><testsuite name="s">%s</testsuite></testsuites>'
    % (len(cases), failures, body))
raise SystemExit(1 if failures else 0)
'''


class ListingTest(unittest.TestCase):
    def test_disabled_cases_and_suites_are_left_out_and_parameter_comments_dropped(self):
        self.assertEqual(parse_listing(LISTING),
                         ['Alpha.One', 'Alpha.Two', 'Long/Param.Case/Slow', 'Long/Param.Case/Fast'])

    def test_solo_cases_come_first_and_every_case_lands_in_exactly_one_piece(self):
        names = [f'S.{i}' for i in range(10)] + ['Long.A', 'Long.B']
        pieces = split(names, ['Long.*'], chunks=4)
        self.assertEqual(pieces[:2], [['Long.A'], ['Long.B']])
        self.assertEqual(sorted(sum(pieces, [])), sorted(names))
        self.assertLessEqual(len(pieces), 2 + 4)

    def test_merging_adds_the_counters_and_keeps_every_suite(self):
        roots = [ET.fromstring('<testsuites tests="1" failures="1" time="2"><testsuite><testcase name="a" classname="S"/>'
                               '</testsuite></testsuites>'),
                 # The attributes of a real report: `skipped` is on the suites, never on the root.
                 ET.fromstring('<testsuites tests="3" failures="0" disabled="0" errors="0" time="3">'
                               '<testsuite name="S" tests="2" skipped="1"><testcase name="b" classname="S"/>'
                               '<testcase name="d" classname="S" result="skipped"/></testsuite>'
                               '<testsuite name="T" tests="1" skipped="1"><testcase name="c" classname="T"/></testsuite></testsuites>')]
        merged, names = merge(roots)
        self.assertEqual((merged.get('tests'), merged.get('failures'), merged.get('skipped'), merged.get('time')),
                         ('4', '1', '2', '5.000'))
        self.assertEqual(names, ['S.a', 'S.b', 'S.d', 'T.c'])


class RunTest(unittest.TestCase):
    def run_fake(self, crash='', lose='', fail='', solo=('Long/*',)):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            fake = root / 'fake.py'
            fake.write_text(textwrap.dedent(FAKE).format(listing=LISTING, crash=crash, lose=lose, fail=fail),
                            encoding='utf-8')
            if sys.platform == 'win32':
                binary = root / 'fake.cmd'
                binary.write_text(f'@"{sys.executable}" "{fake}" %*\r\n', encoding='utf-8')
            else:
                binary = root / 'fake'
                binary.write_text(f'#!/bin/sh\nexec "{sys.executable}" "{fake}" "$@"\n', encoding='utf-8')
                binary.chmod(0o755)
            output = root / 'out' / 'merged.xml'
            result = subprocess.run([sys.executable, str(SCRIPT), '--binary', str(binary), '--output', str(output),
                                     '--jobs', '2', *(f'--solo={pattern}' for pattern in solo)],
                                    capture_output=True, text=True, timeout=60, check=False)
            return result, ET.parse(output).getroot() if output.exists() else None

    @unittest.skipIf(sys.platform == 'win32', 'cmd.exe splits an argument at "="')
    def test_a_green_run_reports_every_case_once_in_one_file(self):
        result, report = self.run_fake()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(sorted(f"{c.get('classname')}.{c.get('name')}" for c in report.iter('testcase')),
                         sorted(parse_listing(LISTING)))
        self.assertIsNotNone(report.find(".//testcase[@classname='Alpha'][@name='One']/properties/property"))
        self.assertIn('4 of 4 cases reported', result.stdout)

    @unittest.skipIf(sys.platform == 'win32', 'cmd.exe splits an argument at "="')
    def test_a_failure_a_crash_and_a_lost_case_each_fail_the_run_by_name(self):
        for arguments, message in (({'fail': 'Alpha.Two'}, 'exit 1'),
                                   ({'crash': 'Long/Param.Case/Slow'}, 'Long/Param.Case/Slow (exit 139)'),
                                   ({'lose': 'Alpha.One'}, '1 cases listed but not reported: Alpha.One')):
            with self.subTest(**arguments):
                result, _ = self.run_fake(**arguments)
                self.assertEqual(result.returncode, 1, result.stdout)
                self.assertIn(message, result.stdout)

    @unittest.skipIf(sys.platform == 'win32', 'cmd.exe splits an argument at "="')
    def test_a_solo_pattern_that_matches_nothing_warns(self):
        result, _ = self.run_fake(solo=('Renamed.*',))
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('::warning::--solo Renamed.* matches no case', result.stdout)


if __name__ == '__main__':
    unittest.main()
