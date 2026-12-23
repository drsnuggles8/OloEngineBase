"""Exercise the real Windows build gate with OS handles in isolated Git repos."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
import unittest.mock

WRAPPER = Path(__file__).resolve().parents[1] / '.claude/skills/run-oloengine/build-lock.ps1'


# Only a failing test waits this long. On a busy box the lock script alone took up to 31 s to start.
def wait_for(predicate, timeout=60):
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


HELPER = WRAPPER.parent / 'build-pause.ps1'
LOCK_STATUS = Path(__file__).resolve().parents[1] / '.claude/scripts/lock-status.ps1'
HIDDEN = getattr(subprocess, 'CREATE_NO_WINDOW', 0)


def iso(seconds_from_now):
    value = time.strftime('%Y-%m-%dT%H:%M:%S%z', time.localtime(time.time() + seconds_from_now))
    return value[:-2] + ':' + value[-2:]


@unittest.skipUnless(os.name == 'nt' and shutil.which('pwsh'), 'Windows PowerShell gate')
class BuildPauses(unittest.TestCase):
    """#2158: the lock freezes its own running build while another worktree's timing run measures.
    The build here is a `ninja` that starts a child which writes a tick every 50 ms and ends, with
    exit code 7, once `finish` exists: a frozen build stops ticking, and one that was only slowed or
    killed cannot pass for it."""

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix='olo-build-pause-', ignore_cleanup_errors=True)
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        subprocess.run(['git', 'init', '-q', str(self.root)], check=True)
        self.locks = self.root / 'locks'
        self.ledger = self.locks / 'olo-fleet' / 'ledger.json'
        self.ledger.parent.mkdir(parents=True)
        (self.root / 'ticker.py').write_text(
            'import os, sys, time\n'
            'open("ticker.pid", "w").write(str(os.getpid()))\n'
            'with open("ticks", "a") as ticks:\n'
            '    while not os.path.exists("finish"):\n'
            '        ticks.write("x"); ticks.flush(); time.sleep(.05)\n'
            'sys.exit(7)\n')
        (self.root / 'bin').mkdir()
        # Two waiting cmd processes between the lock's shell and the ticker, as a real build has layers.
        (self.root / 'bin' / 'ninja.cmd').write_text(f'@cmd /d /c ""{sys.executable}" ticker.py"\r\n@exit /b %ERRORLEVEL%\r\n')
        self.wrapper = None
        self.addCleanup(self.stop)

    def stop(self):
        (self.root / 'finish').touch()
        if self.wrapper is not None and self.wrapper.poll() is None:
            try:
                self.wrapper.wait(timeout=20)
            except subprocess.TimeoutExpired:
                self.wrapper.kill()
                self.wrapper.wait()
        try:
            wait_for(lambda: not self.ticking(.5), timeout=10)
        except AssertionError:
            os.kill(int((self.root / 'ticker.pid').read_text()), 9)  # the pid this test's own child wrote

    def write_ledger(self, gpu):
        temporary = self.ledger.with_suffix('.tmp')
        temporary.write_text(json.dumps({'holds': {}, 'launches': {}, 'gpu': gpu}))
        os.replace(temporary, self.ledger)

    def measuring(self, *, minutes=60, until=3600, slug='foliage', **claim):
        """The ledger as `fleet.py gpu start` leaves it."""
        self.write_ledger({'queue': [], 'holder': {'slug': slug, 'kind': 'timing', 'clock': 'quiet', 'minutes': minutes, 'since': iso(0),
                                                   'quiet_at': iso(0), 'grant_id': 'g1', **claim},
                           'quiet': {'slug': slug, 'grant': 'g1', 'started': True, 'until': iso(until)}})

    def build(self, command='ninja -C build-cached', *extra, wait=True, min_free=0):
        log = (self.root / 'build.log').open('w')
        self.addCleanup(log.close)
        env = {**os.environ, 'PATH': f"{self.root / 'bin'};{os.environ['PATH']}"}
        self.wrapper = subprocess.Popen(
            ['pwsh', '-NoProfile', '-File', str(WRAPPER), '-LockDir', str(self.locks), '-Jobs', '-1', '-PollSeconds', '1',
             '-ParentPollSeconds', '1', '-PauseMinFreeGB', str(min_free), *extra, '-Command', command],
            cwd=self.root, env=env, stdout=log, stderr=subprocess.STDOUT, creationflags=HIDDEN)
        if wait:
            wait_for(self.ticking)

    def log(self):
        return (self.root / 'build.log').read_text(errors='replace')

    def ticks(self):
        path = self.root / 'ticks'
        return path.stat().st_size if path.exists() else 0

    def ticking(self, seconds=.4):
        before = self.ticks()
        time.sleep(seconds)
        return self.ticks() > before

    def wait_frozen(self):
        wait_for(lambda: '[build-lock] paused' in self.log())
        self.assertFalse(self.ticking(1.5), 'the build kept running while it was reported frozen')

    def slot(self):
        out = subprocess.run(['pwsh', '-NoProfile', '-File', str(LOCK_STATUS), '-CommonDir', str(self.locks)],
                             capture_output=True, text=True, check=True, creationflags=HIDDEN).stdout
        return next(s for s in json.loads(out)['slots'] if s['held'])

    def finish(self):
        (self.root / 'finish').touch()
        self.assertEqual(self.wrapper.wait(timeout=20), 7, 'the build\'s own exit code, unchanged by the pause')
        self.assertEqual(list((self.locks / 'olo-build-state').glob('*')), [], 'no pause state outlives its build')
        records = [json.loads(line) for line in (self.locks / 'olo-build-metrics.jsonl').read_text().splitlines()]
        return records[-1]

    def test_a_running_build_is_frozen_and_goes_on_after_the_release(self):
        self.build()
        self.assertTrue(self.slot()['pausable'])
        self.measuring()
        self.wait_frozen()
        slot = self.slot()
        self.assertEqual((slot['paused_for'], slot['paused_grant'], slot['pid']), ('foliage', 'g1', self.wrapper.pid))
        for key in ('acquired', 'paused_at', 'paused_until'):  # what every Python that runs fleet.py can parse
            self.assertRegex(slot[key], r'^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d[+-]\d\d:\d\d$', key)
        self.write_ledger({'holder': None, 'queue': []})  # `fleet.py gpu release`
        wait_for(self.ticking)
        self.assertIsNone(self.slot()['paused_grant'])
        record = self.finish()
        self.assertGreater(record['paused_s'], 1)
        self.assertLess(record['paused_s'], record['hold_s'])
        self.assertEqual([p['for'] for p in record['pauses']], ['foliage'])

    def test_a_reader_does_not_keep_a_resumed_build_on_record_as_frozen(self):
        self.build()
        self.measuring()
        self.wait_frozen()
        record = self.locks / 'olo-build-state' / f'{self.wrapper.pid}.json'
        reader = subprocess.Popen(
            ['pwsh', '-NoProfile', '-Command', f"$ErrorActionPreference = 'Stop'; $f = [IO.File]::Open('{record}', 'Open', 'Read', 'ReadWrite, Delete'); 'open'; "
             "[void] [Console]::In.ReadLine()"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, creationflags=HIDDEN)
        self.addCleanup(reader.communicate)
        self.assertEqual(reader.stdout.readline().strip(), 'open')
        self.write_ledger({'holder': None, 'queue': []})
        wait_for(self.ticking)
        self.assertIsNone(self.slot()['paused_grant'])
        self.assertTrue(self.slot()['pausable'])
        self.assertIsNone(reader.poll(), 'the record was open all along')
        self.finish()

    def test_the_end_of_the_claim_resumes_it_with_no_fleet_script_running(self):
        # A crashed watcher, dispatcher or timing session changes nothing in the ledger any more.
        self.build()
        self.measuring(until=6)
        self.wait_frozen()
        wait_for(self.ticking, timeout=15)
        self.finish()

    # A real fleet process beside the build: `gpu start` against this lock, ledger and pause state, with
    # its times shortened. `never`: the box never gets quiet, so the start keeps renewing its request.
    # Otherwise it goes on as the watcher, whose pass is left out (it would ask GitHub).
    FLEET = """
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
import fleet, fleet_gpu
root, never = sys.argv[2], sys.argv[3] == 'never'
fleet.common_dir = lambda base: str(Path(root) / 'locks')
fleet_gpu.max_minutes = lambda entry: 0.3
if never:  # no PowerShell in this loop: one slow look must not outlast the short lease
    fleet_gpu.SETTLE_LEASE_SECONDS = 8
    slot = dict(held=True, worktree='C:/repos/render', pid=1, pausable=True)
    fleet.live_slots = lambda base: ([slot], None, lambda path: 'render')
print('exit', fleet.start_run(Path(root) / 'locks/olo-fleet', root, 'foliage', 'g1', 5), flush=True)
fleet.st.refresh_roster = lambda: None
fleet.dispatch = lambda *a, **k: ([], [])
fleet.models_check_due = lambda *a, **k: False
fleet.cmd_watch(type('Args', (), dict(max_age=None, b_provider=None, interval=300, once=False)), root, '')
"""

    def fleet_process(self, mode):
        (self.root / 'fleet_process.py').write_text(self.FLEET)
        window = {'opened_at': iso(-60), 'open_until': iso(3600), 'reason': 'test'}
        self.write_ledger({'queue': [], 'window': window, 'holder': {'slug': 'foliage', 'kind': 'timing', 'clock': 'quiet', 'minutes': 1,
                                                                     'since': iso(0), 'grant_id': 'g1'}})
        log = (self.root / 'fleet.log').open('w')
        self.addCleanup(log.close)
        process = subprocess.Popen([sys.executable, 'fleet_process.py', str(LOCK_STATUS.parent), str(self.root), mode], cwd=self.root,
                                   stdout=log, stderr=subprocess.STDOUT, creationflags=HIDDEN)
        self.addCleanup(process.wait)
        self.addCleanup(process.kill)
        return process

    def test_killing_gpu_start_while_it_waits_resumes_it(self):
        self.build()
        process = self.fleet_process('never')
        self.wait_frozen()
        frozen = self.ticks()
        time.sleep(10)
        self.assertIsNone(process.poll(), (self.root / 'fleet.log').read_text())
        self.assertEqual(self.ticks(), frozen, 'alive, it renews its request past the first lease')
        process.kill()
        process.wait()
        wait_for(self.ticking, timeout=30)
        self.assertNotIn('quiet_at', self.ledger.read_text(), 'no minute of the claim was used')
        self.finish()

    def test_killing_the_dispatcher_during_the_run_resumes_it_at_the_claims_end(self):
        self.build()
        process = self.fleet_process('measure')
        self.wait_frozen()

        def watches():
            ended = process.poll()  # before the log is read: a process that ended has written all of it
            log = (self.root / 'fleet.log').read_text()
            self.assertIsNone(ended, 'the fleet process died:\n' + log)
            return '\n--- ' in log
        wait_for(watches)
        self.assertIn('exit 0', (self.root / 'fleet.log').read_text())
        process.kill()
        process.wait()
        self.assertIsNotNone(json.loads(self.ledger.read_text())['gpu']['quiet'], 'the dead process left its request behind')
        self.assertFalse(self.ticking(1), 'the run it started still measures')
        wait_for(self.ticking, timeout=60)
        self.finish()

    def test_killing_the_timing_run_resumes_it(self):
        run = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(120)'], creationflags=HIDDEN)
        self.addCleanup(run.wait)
        self.addCleanup(run.kill)
        start = subprocess.run(['pwsh', '-NoProfile', '-Command', f'(Get-Process -Id {run.pid}).StartTime.ToFileTimeUtc()'],
                               capture_output=True, text=True, check=True, creationflags=HIDDEN).stdout.strip()
        self.build()
        self.measuring(pid=run.pid, pid_start=start)
        self.wait_frozen()
        run.kill()
        wait_for(self.ticking, timeout=15)
        self.finish()

    def test_killing_the_lock_script_leaves_no_frozen_process(self):
        # The kernel lifts the suspension with the dead script's handles; nothing has to notice.
        self.build('ninja -C build-cached', '-NoParentWatch')
        self.measuring()
        self.wait_frozen()
        self.wrapper.kill()
        self.wrapper.wait()
        wait_for(self.ticking, timeout=5)
        # Its record is left behind: the next lock removes it, and nothing takes it for a live one.
        left = self.locks / 'olo-build-state' / f'{self.wrapper.pid}.json'
        self.assertTrue(left.exists())
        self.write_ledger({'holder': None, 'queue': []})
        self.build('cmake --version # not a build')
        self.assertEqual(self.wrapper.wait(timeout=20), 0)
        self.assertFalse(left.exists())

    def test_a_frozen_build_whose_session_is_gone_is_stopped(self):
        # The parent watch still works: its polls go on while the build is frozen.
        launcher = subprocess.Popen(
            ['pwsh', '-NoProfile', '-Command',
             f"$env:PATH='{self.root / 'bin'};'+$env:PATH; & pwsh -NoProfile -File '{WRAPPER}' -LockDir '{self.locks}' -Jobs -1 "
             f"-ParentPollSeconds 1 -PauseMinFreeGB 0 -Command 'ninja -C build-cached' *> build.log"],
            cwd=self.root, creationflags=HIDDEN)
        wait_for(self.ticking)
        self.measuring()
        self.wait_frozen_quietly()
        ticker = int((self.root / 'ticker.pid').read_text())
        launcher.kill()
        launcher.wait()
        wait_for(lambda: not self.running(ticker), timeout=20)

    def wait_frozen_quietly(self):
        wait_for(lambda: not self.ticking(1.5))

    @staticmethod
    def running(pid):
        return subprocess.run(['pwsh', '-NoProfile', '-Command', f'if (Get-Process -Id {pid} -EA Ignore) {{ exit 0 }} exit 1'],
                              creationflags=HIDDEN).returncode == 0

    def test_a_frozen_build_stays_frozen_from_one_timing_run_to_the_next(self):
        self.build()
        self.measuring()
        self.wait_frozen()
        frozen = self.ticks()
        self.write_ledger({'holder': None, 'queue': [], 'quiet': {'slug': 'pso', 'grant': None, 'handover': True, 'until': iso(60)}})
        time.sleep(3)
        self.write_ledger({'queue': [], 'holder': {'slug': 'pso', 'kind': 'timing', 'clock': 'quiet', 'minutes': 5, 'since': iso(0),
                                                   'grant_id': 'g2'},
                           'quiet': {'slug': 'pso', 'grant': 'g2', 'until': iso(60)}})
        wait_for(lambda: self.slot()['paused_grant'] == 'g2')
        self.assertEqual(self.ticks(), frozen, 'the build ran between two timing runs')
        self.write_ledger({'holder': None, 'queue': []})
        wait_for(self.ticking)
        self.assertEqual([p['for'] for p in self.finish()['pauses']], ['foliage, pso'])

    def test_an_unreadable_ledger_resumes_it(self):
        self.build()
        self.measuring()
        self.wait_frozen()
        self.ledger.write_text('{ not json')
        wait_for(self.ticking, timeout=15)
        self.assertIn('is unreadable', self.log())
        self.finish()

    def test_a_quiet_whose_claim_is_gone_freezes_nothing(self):
        # A fleet.py older than #2158 releases the claim and leaves the `quiet` it does not know.
        self.build()
        self.write_ledger({'holder': None, 'queue': [], 'quiet': {'slug': 'foliage', 'grant': 'g1', 'started': True, 'until': iso(3600)}})
        self.assertTrue(self.ticking(3))
        self.assertNotIn('[build-lock] paused', self.log())
        self.finish()

    def test_the_holders_own_build_is_not_frozen(self):
        self.build()
        self.measuring(slug=self.root.name)
        self.assertTrue(self.ticking(3))
        self.assertNotIn('[build-lock] paused', self.log())
        self.finish()

    def test_the_holders_own_waiting_build_does_not_start_into_its_run(self):
        self.measuring(slug='bench', **{'for': self.root.name})
        self.build(wait=False)
        wait_for(lambda: "this worktree's own timing GPU claim by bench" in self.log())
        time.sleep(2)
        self.assertEqual(self.ticks(), 0)
        # Between two runs of a chain the box is its own: it may build.
        self.measuring(slug='bench', **{'for': self.root.name}, reserved_at=iso(0))
        wait_for(self.ticking)
        self.finish()

    def test_the_next_runs_own_build_goes_on_through_the_handover(self):
        # Frozen for another run, then its own worktree's claim is next: that run waits for this build.
        self.build()
        self.measuring()
        self.wait_frozen()
        self.write_ledger({'holder': None, 'queue': [], 'quiet': {'slug': 'bench', 'for': self.root.name, 'grant': None, 'handover': True,
                                                                  'until': iso(60)}})
        wait_for(self.ticking)
        self.finish()

    def test_a_script_under_the_lock_is_not_frozen_and_says_so(self):
        self.build('cmd /d /c ninja.cmd # build-cached')
        self.measuring()
        self.assertTrue(self.ticking(3))
        slot = self.slot()
        self.assertEqual((slot['pausable'], slot['pause_reason']), (False, 'its command is not a plain build'))
        self.finish()

    def test_low_memory_leaves_the_build_running(self):
        self.build(min_free=100_000)
        self.measuring()
        wait_for(lambda: 'a frozen build keeps its memory' in self.log())
        self.assertTrue(self.ticking(2))
        self.assertFalse(self.slot()['pausable'])
        self.finish()

    def test_a_timing_claim_that_has_not_started_holds_no_build_off(self):
        claim = {'slug': 'foliage', 'kind': 'timing', 'clock': 'quiet', 'minutes': 60, 'since': iso(0), 'grant_id': 'g1'}
        self.write_ledger({'holder': claim, 'queue': []})
        self.build()
        self.assertNotIn('timing GPU claim', self.log())
        self.finish()

    def unstarted(self, since, **claim):
        self.write_ledger({'queue': [], 'holder': {'slug': 'foliage', 'kind': 'timing', 'clock': 'quiet', 'minutes': 5, 'since': iso(since),
                                                   'grant_id': 'g1', **claim}})

    def test_it_holds_off_a_new_build_it_could_not_freeze(self):
        # Its minutes count from its start: 20 min after the grant of a 5-min claim it still waits, and
        # one more such build after another would make that wait endless.
        self.unstarted(-20 * 60)
        self.build('cmd /d /c ninja.cmd # build-cached', wait=False)
        wait_for(lambda: 'timing GPU claim by foliage waits for builds that cannot be frozen' in self.log())
        self.unstarted(-120 * 60, waited_at=iso(-60))  # the watcher saw it wait a minute ago
        time.sleep(2)
        self.assertEqual(self.ticks(), 0)
        self.unstarted(-61 * 60)  # nobody has seen it for an hour: a dead claim stalls no build
        wait_for(self.ticking)
        self.assertIn('has started no run for 61 min', self.log())
        self.finish()

    def test_it_holds_off_a_new_build_there_is_no_memory_to_freeze(self):
        self.unstarted(0)
        self.build(wait=False, min_free=100_000)
        wait_for(lambda: 'a frozen build keeps its memory' in self.log())
        time.sleep(2)
        self.assertEqual(self.ticks(), 0)
        self.write_ledger({'holder': None, 'queue': []})
        wait_for(self.ticking)
        self.finish()

    def test_a_measuring_run_holds_off_a_new_build(self):
        self.measuring()
        self.build(wait=False)
        wait_for(lambda: 'timing GPU claim by foliage' in self.log())
        time.sleep(2)
        self.assertEqual(self.ticks(), 0)
        self.write_ledger({'holder': None, 'queue': []})
        wait_for(self.ticking)
        self.finish()


@unittest.skipUnless(os.name == 'nt' and shutil.which('pwsh'), 'Windows PowerShell gate')
class BuildPauseHelper(unittest.TestCase):
    """build-pause.ps1 on its own: what a lock script that hangs, and a step with a timeout, get."""

    def run_helper(self, body):
        with tempfile.TemporaryDirectory(prefix='olo-build-pause-') as temporary:
            root = Path(temporary)
            (root / 'tick.py').write_text('import sys, time\nwith open("ticks", "w") as t:\n'
                                          '    while True:\n        t.write("x"); t.flush(); time.sleep(.05)\n')
            # The child's parent exits at once: membership of the job, not a parent pid, finds it.
            (root / 'orphan.py').write_text('import subprocess, sys\nsubprocess.Popen([sys.executable, "tick.py", *sys.argv[1:]])\n')
            (root / 'cmake.exe').write_bytes(Path(sys._base_executable).read_bytes())
            script = root / 'test.ps1'
            script.write_text(f"$ErrorActionPreference = 'Stop'\n. '{HELPER}'\n$python = '{sys.executable}'\n" + """
$pause = [OloBuildPause]::new()
function Ticks { (Get-Item ticks).Length }
function Test-Ticking { $a = Ticks; Start-Sleep -Milliseconds 600; (Ticks) -gt $a }
try {
""" + body + """
} finally {
    $pause.Thaw()
    foreach ($member in $pause.List()) { Stop-Process -Id ([int]$member.Split(':')[0]) -Force -ErrorAction Ignore }
}
""")
            result = subprocess.run(['pwsh', '-NoProfile', '-File', str(script)], cwd=root, capture_output=True, text=True,
                                    timeout=60, creationflags=HIDDEN)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
            time.sleep(.5)
            return result.stdout.split()

    def test_a_lock_script_that_stops_renewing_loses_the_pause(self):
        out = self.run_helper("""
    & $python orphan.py; Start-Sleep 1
    Set-Content state paused
    [void] $pause.Freeze(3, (Join-Path $PWD 'state'))
    "frozen=$(-not (Test-Ticking))"; "state=$(Test-Path state)"
    Start-Sleep 4
    "ticking=$(Test-Ticking)"; "expired=$($pause.LeaseExpired)"; "state=$(Test-Path state)"
""")
        self.assertEqual(out, ['frozen=True', 'state=True', 'ticking=True', 'expired=True', 'state=False'])

    def test_a_record_that_is_open_when_the_lease_ends_is_deleted_as_soon_as_it_can_be(self):
        out = self.run_helper("""
    & $python orphan.py; Start-Sleep 1
    Set-Content state paused
    $reader = [IO.File]::Open((Join-Path $PWD 'state'), 'Open', 'Read', 'ReadWrite')
    [void] $pause.Freeze(2, (Join-Path $PWD 'state'))
    Start-Sleep 4
    "expired=$($pause.LeaseExpired)"; "state=$(Test-Path state)"
    $reader.Dispose(); Start-Sleep 2
    "state=$(Test-Path state)"
    # The lock script is back: what it publishes from now on is not the old pause's.
    Set-Content state again
    $reader = [IO.File]::Open((Join-Path $PWD 'state'), 'Open', 'Read', 'ReadWrite')
    [void] $pause.Freeze(1, (Join-Path $PWD 'state')); Start-Sleep 3
    $pause.Thaw(); $reader.Dispose(); Start-Sleep 2
    "state=$(Test-Path state)"
""")
        self.assertEqual(out, ['expired=True', 'state=True', 'state=False', 'state=True'])

    def test_reading_the_lock_does_not_keep_a_record_from_being_deleted(self):
        # The other way round: beside a handle with delete access, only a reader that shares deleting can open it.
        out = self.run_helper("""
    [void] (New-Item -ItemType Directory locks/olo-build-state)
    $record = Join-Path $PWD "locks/olo-build-state/$PID.json"
    @{ pausable = $true; paused_grant = 'g1'; startTicks = (Get-Process -Id $PID).StartTime.Ticks } | ConvertTo-Json | Set-Content $record
    $slot = [IO.File]::Open((Join-Path $PWD 'locks/olo-build.lock'), 'Create', 'Write', 'Read')
    $text = [Text.Encoding]::UTF8.GetBytes("{`"pid`":$PID}"); $slot.Write($text, 0, $text.Length); $slot.Flush()
    Add-Type -Namespace Test -Name Kernel -MemberDefinition @'
[DllImport("kernel32", CharSet = CharSet.Unicode)] public static extern IntPtr CreateFileW(string name, uint access, uint share, IntPtr security, uint how, uint flags, IntPtr template);
'@
    $deleter = [Test.Kernel]::CreateFileW($record, 0x10000, 7, 0, 3, 0, 0)
    "open=$($deleter -ne -1)"
    "grant=$((& '@STATUS@' -CommonDir (Join-Path $PWD 'locks') | ConvertFrom-Json).slots[0].paused_grant)"
    $slot.Dispose()
""".replace('@STATUS@', str(LOCK_STATUS)))
        self.assertEqual(out, ['open=True', 'grant=g1'])

    def test_a_step_with_a_timeout_is_not_frozen(self):
        # CMake kills a test binary that lists its tests for longer than DISCOVERY_TIMEOUT.
        env_note = "    $env:PYTHONHOME = '" + sys.base_prefix + "'; $env:PATH = '" + sys.base_prefix + ";' + $env:PATH\n"
        for step, why in (('-DTEST_DISCOVERY_TIMEOUT=120', 'test discovery'),
                          ('C:/x/OloEngine_Tests_20f1918d_Debug_discovery.cmake', 'test discovery'),
                          ('C:/x/OloSuiteDiscovery.cmake', 'test discovery'), ('--regenerate-during-build', 'a CMake regenerate')):
            with self.subTest(step):
                self.check_timed_step(env_note, step, why)

    def check_timed_step(self, env_note, step, why):
        out = self.run_helper(env_note + """
    $step = Start-Process -PassThru -NoNewWindow -FilePath (Join-Path $PWD 'cmake.exe') -ArgumentList 'tick.py', '@STEP@'
    Start-Sleep 2
    try { [void] $pause.Freeze(60, ''); 'froze' } catch { "refused=$($_.Exception.GetBaseException().Message -like '@WHY@*')" }
    "ticking=$(Test-Ticking)"; "count=$($pause.Count)"
""".replace('@STEP@', step).replace('@WHY@', why))
        self.assertEqual(out, ['refused=True', 'ticking=True', 'count=0'])


@unittest.skipUnless(os.name == 'nt' and shutil.which('pwsh'), 'Windows PowerShell gate')
class PausableCommands(unittest.TestCase):
    def test_only_a_plain_build_is_frozen(self):
        cases = {
            'cmake --build build-cached --target OloEditor --config Debug --parallel 6': True,
            'cmake --build build-cached --config Release --target A 2>&1 | Tee-Object x.log': True,
            '"C:\\Program Files\\CMake\\bin\\cmake.exe" --build build-cached': True,
            '& "C:\\tools\\ninja.exe" -C build-cached': True,
            '$env:PATH = "C:\\x;" + $env:PATH; cmake --build build-clang --target OloEditor': False,  # the `;` in the string
            '$env:CCACHE_RECACHE = "1"; cmake --build build-cached': True,
            'dotnet build a.csproj --nologo': True,
            'cmake --build a; cmake --build b': True,
            'cmake --preset dev-cached': False,
            'cmake --preset dev-cached && cmake --build build-cached': False,
            'cmake --build build-cached --target RUN_TESTS': False,
            './build-cached/Kestrel-Tests.exe --gtest_filter=X': False,
            'python build-cached/check.py': False,
            'wsl -- bash x.sh': False,
            '# nothing': False,
        }
        text = WRAPPER.read_text(encoding='utf-8')
        start = text.index('function Test-PausableCommand')
        function = text[start:text.index('\n}\n', start) + 3]
        with tempfile.TemporaryDirectory(prefix='olo-build-pause-') as temporary:
            script = Path(temporary) / 'cases.ps1'
            script.write_text(function + '\nGet-Content cases.json -Raw | ConvertFrom-Json | ForEach-Object { Test-PausableCommand $_ }\n',
                              encoding='utf-8')
            (Path(temporary) / 'cases.json').write_text(json.dumps(list(cases)))
            out = subprocess.run(['pwsh', '-NoProfile', '-File', str(script)], cwd=temporary, capture_output=True, text=True,
                                 check=True, creationflags=HIDDEN).stdout.split()
        self.assertEqual(dict(zip(cases, (o == 'True' for o in out), strict=True)), cases)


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

    def test_a_link_frozen_while_it_waits_keeps_waiting(self):
        # #2158: a frozen build's waiting link found its wait used up on resume and linked beside the
        # permit's holder. The freeze falls into the last seconds of its wait and outlasts them, and the
        # holder ends 2 s after the resume, while over 4 s of the wait are left.
        with tempfile.TemporaryDirectory(prefix='olo-link-gate-') as temporary:
            root = Path(temporary)
            (root / 'link.ps1').write_text('param($Tag, $Until)\nSet-Content "$Tag.on" x\n'
                                           'while ($Until -and -not (Test-Path $Until)) { Start-Sleep -Milliseconds 50 }\nSet-Content "$Tag.off" x\n')
            env = {**os.environ, 'OLO_LINK_SEMAPHORE_NAMESPACE': f'OloEngine.Link.test.{os.getpid()}.{time.time_ns()}',
                   'OLO_LINK_SEMAPHORE_SLOTS': '2', 'OLO_LINK_SEMAPHORE_TIMEOUT': '10'}
            link = f"& pwsh -NoProfile -File '{LINK_WRAPPER}' pwsh -NoProfile -File link.ps1"
            (root / 'frozen.ps1').write_text(
                f". '{HELPER}'\n$pause = [OloBuildPause]::new()\n"
                "$link = Start-Process -PassThru -NoNewWindow pwsh -ArgumentList '-NoProfile', '-File', 'waiter.ps1' -RedirectStandardOutput waiter.log\n"
                "while (-not (Select-String -Quiet 'another big link' waiter.log)) { Start-Sleep -Milliseconds 100 }\n"
                "Start-Sleep -Milliseconds 5400\n"
                "[void] $pause.Freeze(60, ''); Start-Sleep 8; $pause.Thaw()\n"
                "Start-Sleep 2; Set-Content let-go x\n"
                "$link.WaitForExit()\n")
            (root / 'waiter.ps1').write_text(f"{link} second link.ps1 /out:OloEditor.exe\n")
            holder = subprocess.Popen(['pwsh', '-NoProfile', '-Command', f'{link} first let-go /out:OloServer.exe'], cwd=root, env=env,
                                      stdout=subprocess.DEVNULL, creationflags=HIDDEN)
            try:
                wait_for(lambda: (root / 'first.on').exists())
                frozen = subprocess.run(['pwsh', '-NoProfile', '-File', 'frozen.ps1'], cwd=root, env=env, capture_output=True,
                                        text=True, timeout=60, creationflags=HIDDEN)
                self.assertEqual(frozen.returncode, 0, frozen.stderr)
                self.assertTrue((root / 'second.on').exists())
                self.assertGreaterEqual((root / 'second.on').stat().st_mtime, (root / 'first.off').stat().st_mtime,
                                        'it linked beside the holder')
                self.assertNotIn('timed out', (root / 'waiter.log').read_text())
            finally:
                (root / 'let-go').touch()
                self.assertEqual(holder.wait(timeout=40), 0)

    def test_two_small_links_still_overlap(self):
        (a, b), _ = self.intervals(['OloEngine-LuaScriptCore.dll', 'GenerateBindings.exe'])
        self.assertTrue(self.overlap(a, b), 'the big-link rule must not serialise ordinary links')

    def test_a_small_link_runs_beside_a_big_one(self):
        (a, b), _ = self.intervals(['OloEditor.exe', 'OloHeaderTool.exe'])
        self.assertTrue(self.overlap(a, b))


if __name__ == '__main__':
    unittest.main()
