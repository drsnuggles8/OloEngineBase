"""Exercise the real Windows build gate with OS handles in isolated Git repos."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
import unittest
import unittest.mock

WRAPPER = Path(__file__).resolve().parents[1] / '.claude/skills/run-oloengine/build-lock.ps1'


def wait_for(predicate, timeout=20):
    deadline = time.monotonic() + timeout
    while not predicate():
        if time.monotonic() >= deadline:
            raise AssertionError('Timed out waiting for build-gate process')
        time.sleep(.05)


@unittest.skipUnless(os.name == 'nt' and shutil.which('pwsh'), 'Windows PowerShell gate')
class BuildLockExclusion(unittest.TestCase):
    def test_single_slot_request_observes_a_live_higher_slot(self):
        with tempfile.TemporaryDirectory(prefix='olo-build-gate-') as temporary:
            root = Path(temporary)
            subprocess.run(['git', 'init', '-q', str(root)], check=True)
            holder_script = root / 'holder.ps1'
            holder_script.write_text('''$lock=[IO.File]::Open('.git/olo-build.slot1.lock','OpenOrCreate','Write','Read')
try {
 $data=[Text.Encoding]::UTF8.GetBytes((@{command='cmake --build build-cached';pid=$PID;worktree=$PWD.Path}|ConvertTo-Json -Compress))
 $lock.Write($data,0,$data.Length); $lock.Flush()
 Set-Content ready yes
 while (-not (Test-Path release)) { Start-Sleep -Milliseconds 50 }
} finally { $lock.Dispose() }
''')
            with (root / 'holder.log').open('w') as holder_log, (root / 'waiter.log').open('w') as waiter_log:
                holder = subprocess.Popen(['pwsh', '-NoProfile', '-File', str(holder_script)], cwd=root,
                                          stdout=holder_log, stderr=subprocess.STDOUT)
                waiter = None
                try:
                    wait_for(lambda: (root / 'ready').exists())
                    waiter = subprocess.Popen(['pwsh', '-NoProfile', '-File', str(WRAPPER),
                        '-MaxConcurrent', '1', '-Jobs', '-1', '-PollSeconds', '1', '-NoParentWatch',
                        '-Command', 'Set-Content started yes'], cwd=root,
                        stdout=waiter_log, stderr=subprocess.STDOUT)
                    wait_for(lambda: (root / 'started').exists() or
                             'waiting' in (root / 'waiter.log').read_text())
                    self.assertFalse((root / 'started').exists(), 'Started while slot 1 was still held')
                    self.assertIn(f'held by pid={holder.pid}', (root / 'waiter.log').read_text())
                    (root / 'release').touch()
                    self.assertEqual(holder.wait(timeout=10), 0)
                    self.assertEqual(waiter.wait(timeout=15), 0)
                    self.assertTrue((root / 'started').exists(), 'Did not start after slot 1 released')
                finally:
                    (root / 'release').touch()
                    for process in (holder, waiter):
                        if process is not None:
                            try:
                                process.wait(timeout=15)
                            except subprocess.TimeoutExpired:
                                process.kill()
                                process.wait()

    def _assert_cached_admission(self, holder_limit):
        with tempfile.TemporaryDirectory(prefix='olo-build-gate-') as temporary:
            root = Path(temporary)
            subprocess.run(['git', 'init', '-q', str(root)], check=True)
            (root / 'payload.ps1').write_text("Set-Content ready yes\nwhile (-not (Test-Path release)) { Start-Sleep -Milliseconds 50 }\n")
            with (root / 'holder.log').open('w') as holder_log, (root / 'waiter.log').open('w') as waiter_log:
                common = ['pwsh', '-NoProfile', '-File', str(WRAPPER), '-Jobs', '-1',
                          '-PollSeconds', '1', '-NoParentWatch', '-ConcurrentMinFreeGB', '0']
                holder = subprocess.Popen([*common, '-MaxConcurrent', str(holder_limit), '-Command',
                    '& ./payload.ps1 # build-cached'], cwd=root, stdout=holder_log, stderr=subprocess.STDOUT)
                waiter = None
                try:
                    wait_for(lambda: (root / 'ready').exists())
                    waiter = subprocess.Popen([*common, '-MaxConcurrent', '2', '-Command',
                        'Set-Content started yes # build-cached'], cwd=root,
                        stdout=waiter_log, stderr=subprocess.STDOUT)
                    wait_for(lambda: (root / 'started').exists() or 'waiting' in (root / 'waiter.log').read_text())
                    if holder_limit == 1:
                        self.assertFalse((root / 'started').exists(), 'A second job joined an exclusive cached job')
                    else:
                        wait_for(lambda: (root / 'started').exists())
                        self.assertIsNone(holder.poll(), 'The first cached job should still be running')
                    (root / 'release').touch()
                    self.assertEqual(holder.wait(timeout=15), 0)
                    self.assertEqual(waiter.wait(timeout=15), 0)
                    self.assertTrue((root / 'started').exists())
                finally:
                    (root / 'release').touch()
                    for process in (holder, waiter):
                        if process is not None:
                            try:
                                process.wait(timeout=15)
                            except subprocess.TimeoutExpired:
                                process.kill()
                                process.wait()

    def test_later_cached_request_cannot_join_an_exclusive_cached_job(self):
        self._assert_cached_admission(1)

    def test_two_ordinary_cached_requests_can_still_overlap(self):
        self._assert_cached_admission(2)

    def test_cached_waiter_does_not_pass_an_exclusive_waiter(self):
        # #1386: an exclusive request at the head of the queue starved while cached
        # requests queued behind it took each slot as it freed.
        with tempfile.TemporaryDirectory(prefix='olo-build-gate-') as temporary:
            root = Path(temporary)
            subprocess.run(['git', 'init', '-q', str(root)], check=True)
            (root / 'hold.ps1').write_text(
                "param($Ready, $Release)\nSet-Content $Ready yes\n"
                "while (-not (Test-Path $Release)) { Start-Sleep -Milliseconds 50 }\n")
            common = ['pwsh', '-NoProfile', '-File', str(WRAPPER), '-Jobs', '-1',
                      '-PollSeconds', '1', '-NoParentWatch', '-ConcurrentMinFreeGB', '0']
            logs = {name: (root / f'{name}.log').open('w') for name in ('holder', 'exclusive', 'cached')}
            processes = []
            try:
                def start(name, limit, command):
                    processes.append(subprocess.Popen([*common, '-MaxConcurrent', str(limit), '-Command', command],
                                                      cwd=root, stdout=logs[name], stderr=subprocess.STDOUT))
                start('holder', 2, '& ./hold.ps1 holder_ready release_holder # build-cached')
                wait_for(lambda: (root / 'holder_ready').exists())
                start('exclusive', 1, '& ./hold.ps1 exclusive_started release_exclusive # build-cached')
                wait_for(lambda: 'waiting' in (root / 'exclusive.log').read_text())
                start('cached', 2, 'Set-Content cached_started yes # build-cached')
                wait_for(lambda: (root / 'cached_started').exists() or 'waiting' in (root / 'cached.log').read_text())
                time.sleep(3)  # three polls with slot 1 free
                self.assertFalse((root / 'cached_started').exists(), 'A cached waiter passed the exclusive waiter')
                (root / 'release_holder').touch()
                wait_for(lambda: (root / 'exclusive_started').exists())
                time.sleep(3)
                self.assertFalse((root / 'cached_started').exists(), 'A cached waiter joined the exclusive job')
                (root / 'release_exclusive').touch()
                wait_for(lambda: (root / 'cached_started').exists())
                for process in processes:
                    self.assertEqual(process.wait(timeout=15), 0)
            finally:
                for marker in ('release_holder', 'release_exclusive'):
                    (root / marker).touch()
                for process in processes:
                    try:
                        process.wait(timeout=15)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()
                for log in logs.values():
                    log.close()


@unittest.skipUnless(os.name == 'nt' and shutil.which('pwsh'), 'Windows PowerShell gate')
class BuildLockGpuTimingGate(unittest.TestCase):
    """#1890: a timing GPU claim in the fleet ledger holds another worktree's build off; the
    holder's own build, a correctness claim and a stale claim do not."""

    def run_gate(self, claim, expect_wait, release_after=None):
        with tempfile.TemporaryDirectory(prefix='olo-build-gate-') as temporary:
            root = Path(temporary)
            subprocess.run(['git', 'init', '-q', str(root)], check=True)
            locks = root / 'locks'
            ledger = locks / 'olo-fleet' / 'ledger.json'
            ledger.parent.mkdir(parents=True)
            me = lambda value: value.replace('<me>', root.name)  # noqa: E731  (the worktree's fleet slug)
            slug = claim.pop('slug', 'foliage')
            if 'for' in claim:
                claim['for'] = me(claim['for'])
            claim = {'slug': me(slug), 'kind': 'timing', 'minutes': 60,
                     'since': time.strftime('%Y-%m-%dT%H:%M:%S%z'), **claim}
            claim['since'] = claim['since'][:-2] + ':' + claim['since'][-2:]  # +0100 -> +01:00, as fleet.py writes
            ledger.write_text(json.dumps({'holds': {}, 'launches': {}, 'gpu': {'holder': claim, 'queue': []}}))
            with (root / 'build.log').open('w') as log:
                build = subprocess.Popen(['pwsh', '-NoProfile', '-File', str(WRAPPER), '-LockDir', str(locks),
                                          '-MaxConcurrent', '1', '-Jobs', '-1', '-PollSeconds', '1', '-NoParentWatch',
                                          '-Command', 'Set-Content started yes'], cwd=root, stdout=log, stderr=subprocess.STDOUT)
                try:
                    text = lambda: (root / 'build.log').read_text(errors='replace')  # noqa: E731
                    if expect_wait:
                        wait_for(lambda: 'timing GPU claim by' in text())
                        time.sleep(3)  # three polls under the claim
                        self.assertFalse((root / 'started').exists(), 'built while another worktree held a timing claim')
                        self.assertFalse(any((locks / 'olo-build-queue').glob('*.json')),
                                         'a gated waiter must step out of the queue so the holder can build')
                        ledger.write_text(json.dumps({'holds': {}, 'launches': {}}))  # `fleet.py gpu release`
                        wait_for(lambda: (root / 'started').exists())
                        self.assertIn('rejoining the build queue', text())
                    else:
                        wait_for(lambda: (root / 'started').exists())
                    self.assertEqual(build.wait(timeout=15), 0)
                    return text()
                finally:
                    if build.poll() is None:
                        build.kill()
                        build.wait()

    def test_another_worktrees_timing_claim_holds_the_build_until_released(self):
        log = self.run_gate({'slug': 'foliage'}, expect_wait=True)
        self.assertIn('held off', log.replace('holds the box', 'held off'))

    def test_the_holders_own_build_runs(self):
        log = self.run_gate({'slug': '<me>'}, expect_wait=False)
        self.assertNotIn('timing GPU claim by', log)

    def test_a_correctness_claim_does_not_gate(self):
        self.run_gate({'slug': 'pso', 'kind': 'correctness'}, expect_wait=False)

    def test_a_timing_claim_whose_pid_exited_does_not_gate(self):
        log = self.run_gate({'slug': 'foliage', 'pid': 999_999_9, 'pid_start': '1'}, expect_wait=False)
        self.assertIn('which has exited; not waiting for it', log)

    def test_a_timing_claim_whose_pid_runs_still_gates(self):
        me = subprocess.run(['pwsh', '-NoProfile', '-Command', f'(Get-Process -Id {os.getpid()}).StartTime.ToFileTimeUtc()'],
                            capture_output=True, text=True, check=True).stdout.strip()
        self.run_gate({'slug': 'foliage', 'pid': os.getpid(), 'pid_start': me}, expect_wait=True)

    def test_a_reservation_between_chained_runs_still_gates(self):
        # #1920 item 2: `gpu release --hold-for` keeps the holder, so the gap between runs is closed.
        self.run_gate({'slug': 'foliage', 'reserved_at': time.strftime('%Y-%m-%dT%H:%M:%S')}, expect_wait=True)

    def test_an_ended_reservation_does_not_gate_even_inside_the_grace(self):
        # #1920 review: a --hold-for reservation ends at its end; the 30-min stale grace is for runs.
        ended = time.strftime('%Y-%m-%dT%H:%M:%S%z', time.localtime(time.time() - 61 * 60))
        log = self.run_gate({'slug': 'foliage', 'since': ended, 'reserved_at': ended}, expect_wait=False)
        self.assertIn('between its runs has ended', log)

    def test_a_side_claim_for_this_worktree_does_not_gate_its_builds(self):
        # #1920 item 5: `gpu claim <slug>-check --for <slug>` is the worktree's own claim.
        log = self.run_gate({'slug': '<me>-check', 'for': '<me>'}, expect_wait=False)
        self.assertNotIn('timing GPU claim by', log)

    def test_a_claim_named_like_this_worktree_but_for_another_gates(self):
        # CodeRabbit on #1923: `gpu claim <me> --for render` is render's claim, so this
        # worktree's builds wait like anyone else's.
        self.run_gate({'slug': '<me>', 'for': 'render'}, expect_wait=True)

    def test_a_side_claim_without_for_gates_like_anyone_elses(self):
        # The control for the test above: the `for` field is what lets the build through.
        self.run_gate({'slug': '<me>-check'}, expect_wait=True)

    def test_a_stale_timing_claim_is_named_and_skipped(self):
        stale = time.strftime('%Y-%m-%dT%H:%M:%S%z', time.localtime(time.time() - 3 * 3600))
        log = self.run_gate({'slug': 'foliage', 'since': stale}, expect_wait=False)
        self.assertIn('treating it as stale and building', log)


LINK_WRAPPER = Path(__file__).resolve().parents[1] / '.claude/skills/run-oloengine/link-semaphore.ps1'
LINK_PY = Path(__file__).resolve().parent / 'link-semaphore.py'


def load_link_py():
    import importlib.util
    spec = importlib.util.spec_from_file_location('link_semaphore', LINK_PY)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class BigLinkDetection(unittest.TestCase):
    """The POSIX wrapper's output parsing (the .ps1 is exercised by the process test below)."""

    def test_outputs(self):
        link = load_link_py()
        self.assertTrue(link.is_big_link(['ld.lld', '-o', 'bin/OloEngine-Tests', 'a.o']))
        self.assertTrue(link.is_big_link(['lld-link.exe', '/nologo', '/out:bin\\Debug\\OloEditor.exe']))
        self.assertTrue(link.is_big_link(['c++', '-obin/OloServer']))
        self.assertTrue(link.is_big_link(['lld-link', '-out:OloEditor.exe']), 'not read as `-o ut:OloEditor.exe`')
        self.assertFalse(link.is_big_link(['c++', '-o', 'bin/OloEngine-LuaScriptCore.so']))
        self.assertFalse(link.is_big_link(['c++', 'a.o']))
        with unittest.mock.patch.dict(os.environ, {'OLO_LINK_BIG_TARGETS': ''}):
            self.assertFalse(link.is_big_link(['ld.lld', '-o', 'bin/OloEngine-Tests']))


@unittest.skipUnless(os.name == 'nt' and shutil.which('pwsh'), 'Windows link semaphore')
class BigLinkSerialisation(unittest.TestCase):
    """#1890: one `ninja OloEditor OloEngine-Tests` linked both at once (16.5 + 11.8 GiB) and the
    memory reaper killed other worktrees' builds. Two big links never overlap; two small ones still do."""

    def intervals(self, outputs):
        with tempfile.TemporaryDirectory(prefix='olo-link-gate-') as temporary:
            root = Path(temporary)
            fake = root / 'fake-link.ps1'
            fake.write_text("param($Tag)\n$s=(Get-Date).Ticks\nStart-Sleep -Milliseconds 2500\n"
                            "\"$s $((Get-Date).Ticks)\" | Set-Content \"$Tag.span\"\n")
            env = {**os.environ, 'OLO_LINK_SEMAPHORE_NAMESPACE': f'OloEngine.Link.test.{os.getpid()}.{time.time_ns()}',
                   'OLO_LINK_SEMAPHORE_SLOTS': '2'}
            procs = []
            for i, out in enumerate(outputs):
                procs.append(subprocess.Popen(['pwsh', '-NoProfile', '-File', str(LINK_WRAPPER), 'pwsh', '-NoProfile',
                                               '-File', str(fake), f'link{i}', f'/out:bin\\Debug\\{out}'],
                                              cwd=root, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True))
                time.sleep(0.3)
            logs = [p.communicate(timeout=60)[0] for p in procs]
            self.assertEqual([p.returncode for p in procs], [0] * len(procs), logs)
            spans = [tuple(int(x) for x in (root / f'link{i}.span').read_text().split()) for i in range(len(outputs))]
            return spans, logs

    @staticmethod
    def overlap(a, b):
        return a[0] < b[1] and b[0] < a[1]

    def test_two_big_links_run_one_after_the_other(self):
        (a, b), logs = self.intervals(['OloEditor.exe', 'OloEngine-Tests.exe'])
        self.assertFalse(self.overlap(a, b), 'two engine-sized links overlapped')
        self.assertIn('another big link is running', logs[1])

    def test_two_small_links_still_overlap(self):
        (a, b), _ = self.intervals(['OloEngine-LuaScriptCore.dll', 'GenerateBindings.exe'])
        self.assertTrue(self.overlap(a, b), 'the big-link rule must not serialise ordinary links')

    def test_a_small_link_runs_beside_a_big_one(self):
        (a, b), _ = self.intervals(['OloEditor.exe', 'OloHeaderTool.exe'])
        self.assertTrue(self.overlap(a, b))


if __name__ == '__main__':
    unittest.main()
