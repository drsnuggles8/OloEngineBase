"""A pull request that changes only tooling or docs must start no engine build (#2213).

GitHub cannot share a `paths` list between workflow files, so the list is written out in every
workflow that builds the engine. This test holds the copies together and checks what they decide
for the kinds of change this repository really gets.
"""
from pathlib import Path
import re
import unittest

import yaml

WORKFLOWS = Path(__file__).resolve().parent.parent / '.github' / 'workflows'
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
        ['tools/OloHeaderTool/main.cpp'],
        ['OloEngine/tests/scripts/generate_test_catalogue.py'],
    )

    def test_tooling_and_docs_start_no_build(self):
        for workflow, (events, _) in SHARED.items():
            for changed in self.TOOLING:
                with self.subTest(workflow=workflow, changed=changed):
                    self.assertFalse(starts(triggers(workflow)[events[0]]['paths'], changed))

    def test_anything_a_build_or_a_test_reads_starts_them(self):
        for workflow, (events, _) in SHARED.items():
            for changed in self.PRODUCT + ([f'.github/workflows/{workflow}.yml'],):
                with self.subTest(workflow=workflow, changed=changed):
                    self.assertTrue(starts(triggers(workflow)[events[0]]['paths'], changed))

    def test_no_script_a_workflow_or_the_build_runs_is_called_a_script_test(self):
        # `!scripts/test_*.py` is only safe while nothing but the script tests has that name.
        for name in (path.name for path in Path(__file__).parent.glob('test_*.py')):
            with self.subTest(name=name):
                self.assertIn('unittest', (Path(__file__).parent / name).read_text(encoding='utf-8'))


if __name__ == '__main__':
    unittest.main()
