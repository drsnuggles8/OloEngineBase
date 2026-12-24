"""A pull request that changes only tooling or docs must start no engine build (#2213).

GitHub cannot share a `paths` list between workflow files, so the list is written out in every
workflow that builds the engine. This test holds the copies together and checks what they decide
for the kinds of change this repository really gets.
"""
from pathlib import Path
import re
import subprocess
import unittest

import yaml

ROOT = Path(__file__).resolve().parent.parent
WORKFLOWS = ROOT / '.github' / 'workflows'
# Workflow -> the events whose `paths` must be the shared list, and patterns only it adds.
SHARED = {
    'Windows': (('pull_request', 'push'), ()),
    'asan': (('pull_request', 'push'), ('.github/sanitizer-suppressions/**',)),
    'steam-stub': (('pull_request', 'push'), ()),
    'vulkan-off': (('push',), ()),
    'SonarCloud': (('push',), ()),
}


def triggers(workflow):
    # PyYAML reads the bare key `on` as the boolean true.
    return yaml.safe_load((WORKFLOWS / f'{workflow}.yml').read_text(encoding='utf-8'))[True]


def without_comments(path):
    return '\n'.join(line for line in path.read_text(encoding='utf-8').splitlines()
                     if not line.lstrip().startswith(('#', '//', '*')))


def tracked(*paths):
    listing = subprocess.run(['git', 'ls-files', '--', *paths], cwd=ROOT, capture_output=True, text=True, check=True)
    return listing.stdout.splitlines()


def used_actions(text):
    """Our own actions a workflow uses, and the ones those use."""
    found, todo = {}, [text]
    while todo:
        for name in re.findall(r'uses: \./\.github/actions/([\w-]+)', todo.pop()):
            if name not in found:
                found[name] = without_comments(ROOT / '.github' / 'actions' / name / 'action.yml')
                todo.append(found[name])
    return list(found.values())


def to_regex(pattern):
    out = ''
    for token in re.split(r'(\*\*/|\*\*|\*)', pattern):
        out += {'**/': r'(?:.*/)?', '**': r'.*', '*': r'[^/]*'}.get(token, re.escape(token))
    return re.compile(out)


def starts(paths, changed):
    """GitHub's rule: a file counts when the last pattern that matches it is not a `!` one."""
    def counts(name):
        verdict = False
        for pattern in paths:
            if to_regex(pattern.removeprefix('!')).fullmatch(name):
                verdict = not pattern.startswith('!')
        return verdict
    return any(counts(name) for name in changed)


class SharedListTest(unittest.TestCase):
    def test_every_engine_build_carries_the_same_list(self):
        common = {}
        for workflow, (events, extra) in SHARED.items():
            own = f'.github/workflows/{workflow}.yml'
            for event in events:
                paths = triggers(workflow)[event]['paths']
                with self.subTest(workflow=workflow, event=event):
                    self.assertIn(own, paths)
                    for pattern in extra:
                        self.assertIn(pattern, paths)
                    self.assertNotIn('paths-ignore', triggers(workflow)[event])
                common[workflow, event] = [p for p in paths if p != own and p not in extra]
        reference = common['Windows', 'pull_request']
        for key, paths in common.items():
            with self.subTest(key=key):
                self.assertEqual(paths, reference)


class DecisionTest(unittest.TestCase):
    TOOLING = (
        ['.claude/scripts/fleet.py', 'scripts/test_build_lock.py', 'docs/process/task-loop.md'],
        ['.agents/skills/run-oloengine/build-lock.ps1', '.pre-commit-config.yaml'],
        ['.coderabbit.yaml'],
        ['OloEditor/KestrelProject/docs/AGENT_GUIDE.md', 'README.md', 'LICENSE'],
        ['.github/workflows/pre-commit.yml', '.github/ISSUE_TEMPLATE/bug.yml', '.github/renovate.json5'],
        ['OloEditor/KestrelProject/docs/content/reference/lattice-tower-niederhorn.jpg'],
        ['scripts/ci_times.py', 'scripts/issue_scores.py', 'scripts/check_docs_consistency.py'],
        ['scripts/build_graph_report.py'],
        ['OloEditor/SandboxProject/Assets/Scenes/TEST_SCENES.md', 'OloEditor/SandboxProject/Assets/Models/DriftBoat/README.md'],
        ['scripts/split-glb-nodes.py', 'scripts/cross-path-matrix-live.py', 'scripts/lifecycle-soak.ps1'],
        ['scripts/test_first_configure.py'],
        ['scripts/test_measure_link.py', 'scripts/test_build_graph_report.py', 'scripts/test_sccache_health.py'],
        ['scripts/perf/report-kestrel.py', 'scripts/steam/Publish-ToSteam.ps1', 'scripts/setup-olo-ci-host.sh'],
    )
    PRODUCT = (
        ['docs/README.md', 'OloEngine/src/OloEngine/Core/Base.h'],
        ['OloEditor/assets/shaders/PBR.glsl'],
        ['OloEditor/SandboxProject/Assets/Scenes/A.olo'],
        ['vcpkg.json'],
        ['cmake/CompilerCache.cmake'],
        ['.gitattributes'],
        ['.github/actions/setup-vcpkg/action.yml'],
        ['scripts/link-semaphore.py'],
        ['scripts/check_sccache_health.py'],
        ['docs/guides/real-terrain-import.md'],
        ['.claude/skills/run-oloengine/link-semaphore.ps1'],
        ['scripts/perf/acceptance-ground.json', 'scripts/perf/fixtures/RuntimeDogAndFern.olo'],
        ['scripts/steam/KestrelPackage.psm1'],
        ['tools/OloHeaderTool/main.cpp'],
        ['OloEngine/tests/scripts/generate_test_catalogue.py'],
    )

    def test_tooling_and_docs_start_no_build(self):
        # Every workflow, not only the ones with the shared list: build-memory.yml has a list of
        # its own and compiled the engine three times for a change to test_build_lock.py.
        checked = set()
        for path in sorted(WORKFLOWS.glob('*.yml')):
            text = without_comments(path)
            if 'cmake --build' not in text and 'clusterfuzzlite' not in path.stem:
                continue
            for event in ('pull_request', 'push'):
                if event not in triggers(path.stem):
                    continue
                checked.add(path.stem)
                for changed in self.TOOLING:
                    with self.subTest(workflow=path.stem, event=event, changed=changed):
                        self.assertFalse(starts(triggers(path.stem)[event]['paths'], changed))
        self.assertLessEqual({*SHARED, 'build-memory', 'clusterfuzzlite-pr'}, checked)

    def test_every_notice_an_asset_test_looks_for_starts_the_builds(self):
        # VegetationAssetContractTest and ImportedCorpusImportTest join these paths from a directory
        # listing or a manifest, so the comparison below cannot see them.
        notices = tracked('OloEditor/*/LICENSE.md', 'OloEditor/SandboxProject/Assets/Models/Vegetation/*/README.md')
        self.assertIn('OloEditor/SandboxProject/Assets/Models/Vegetation/fern/README.md', notices)
        self.assertIn('OloEditor/assets/models/DamagedHelmet/LICENSE.md', notices)
        for workflow, (events, _) in SHARED.items():
            paths = triggers(workflow)[events[0]]['paths']
            with self.subTest(workflow=workflow):
                self.assertEqual([name for name in notices if not starts(paths, [name])], [])

    def test_anything_a_build_or_a_test_reads_starts_them(self):
        for workflow, (events, _) in SHARED.items():
            for changed in self.PRODUCT + ([f'.github/workflows/{workflow}.yml'],):
                with self.subTest(workflow=workflow, changed=changed):
                    self.assertTrue(starts(triggers(workflow)[events[0]]['paths'], changed))

    def test_the_list_leaves_out_exactly_what_no_build_or_test_names(self):
        paths = triggers('Windows')['pull_request']['paths']
        everything = [name for name in tracked() if not re.fullmatch(r'scripts/test_[^/]*\.py', name)]
        left_out = [name for name in everything if not starts(paths, [name])]
        scripts = [name for name in everything if name.startswith('scripts/')]
        users = {}
        for workflow in SHARED:
            text = without_comments(WORKFLOWS / f'{workflow}.yml')
            text = re.sub(r"^\s*- '!?[^']*'$", '', text, flags=re.MULTILINE)
            users[workflow] = '\n'.join([text, *used_actions(text)])
        sources = tracked(':(glob)**/CMakeLists.txt', ':(glob)cmake/**/*.cmake', 'OloEngine/tests/*.cpp', 'OloEngine/tests/*.h',
                          'OloEditor/KestrelProject/Source/*.cpp', 'OloEditor/KestrelProject/Source/*.h')
        self.assertGreater(len(sources), 100)
        sources += ['.claude/skills/run-oloengine/link-semaphore.ps1',
                    *(name for name in scripts if name not in left_out and name.endswith(('.py', '.sh', '.ps1')))]
        users.update((name, without_comments(ROOT / name)) for name in sources)
        # Only a message for a person: provisioning, a skipped test, a failure text, a help text.
        message = re.compile(r'setup-olo-|GTEST_SKIP|<<|cross-path-matrix-live\.py, #1347')
        # A path joined from parts, `root / "assets" / "x.txt"`, reads as one.
        lines = {(user, re.sub(r'" */ *"', '/', line.strip())) for user, text in users.items() for line in text.splitlines()
                 if re.search(r'\.\w|import ', line) and not message.search(line)}
        # Files a build or test names by the path from the root.
        named = {path for _, line in lines for path in re.findall(r'(?:["\'}]|\.\./)/?([.\w][\w./-]+)["\']', line)}
        self.assertIn('docs/guides/mcp-diagnostics-server.md', named)
        # Named without reading the content: a string to parse, the marker of the repository root (only
        # deleting it matters, and every edit would start the builds), a failure text.
        only_named = {'.gitignore', 'CLAUDE.md', 'docs/agent-rules/vendor-golden-baseline-crosscheck.md'}
        self.assertEqual(sorted((named & set(left_out)) - only_named), [])
        for script in scripts:
            name = Path(script)
            use = re.compile(rf'(?<![\w-]){re.escape(name.name)}|(?:from|import) {re.escape(name.stem)}\b')
            used_by = [user for user, line in lines if name.stem in line and user != script and use.search(line)]
            with self.subTest(script=script):
                if script in left_out:
                    self.assertEqual(used_by, [])
                elif name.suffix in ('.py', '.sh', '.ps1', '.bat'):
                    self.assertTrue(used_by, 'no build or test uses it: leave it out in the five lists')


class ScriptTestsRunTest(unittest.TestCase):
    def test_every_script_test_runs_on_a_pull_request(self):
        # The builds no longer start for a test_*.py, so pre-commit.yml has to run each of them
        # or leave it to a hook or to the Windows workflow, which must start for that file.
        job = without_comments(WORKFLOWS / 'pre-commit.yml')
        self.assertIn('for suite in scripts/test_*.py; do', job)
        self.assertNotIn('paths', triggers('pre-commit')['pull_request'])
        hooks = without_comments(ROOT / '.pre-commit-config.yaml')
        windows = without_comments(WORKFLOWS / 'build-tooling-tests.yml')
        left_out = set(re.findall(r'scripts/(test_\w+\.py)', job))
        self.assertTrue(left_out)
        for name in left_out:
            with self.subTest(name=name):
                self.assertTrue((ROOT / 'scripts' / name).exists())
                run = f'unittest discover -s scripts -p {name}'
                self.assertTrue(run in hooks or run in windows and starts(
                    triggers('build-tooling-tests')['pull_request']['paths'], [f'scripts/{name}']))

    def test_a_script_test_is_a_unittest_suite(self):
        # `!scripts/test_*.py` is only safe while nothing but the script tests has that name.
        for name in (path.name for path in Path(__file__).parent.glob('test_*.py')):
            with self.subTest(name=name):
                self.assertIn('unittest', (Path(__file__).parent / name).read_text(encoding='utf-8'))


if __name__ == '__main__':
    unittest.main()
