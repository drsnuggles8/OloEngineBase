import { expect, mock, test } from 'claude-code/testing'
import type { On } from 'claude-code'

import { checkoutOf, sameLogPath } from '../hooks/ledger'
import { afterCall, beforeCall, forgetIdentity } from '../hooks/register'

// Beneath the plugin: git answers for a feature branch that changed a shader, a store in
// memory, and a tool layer that "runs" whatever it is asked.
function world(on: On, stdoutFor: (argv: string) => string) {
  const store = new Map<string, unknown>()
  on('store.get', ($, e) => ({ value: store.get(e.key) }))
  on('store.set', ($, e) => {
    store.set(e.key, e.value)
    return { value: undefined }
  })
  on('process.run', ($, e) => {
    const argv = e.argv.join(' ')
    const ok = (stdout: string) => ({ value: { exitCode: 0, stdout, stderr: '', isStdoutTruncated: false, isStderrTruncated: false } })
    if (argv.includes('--show-toplevel')) return ok('C:/repos/OloEngine-x\n')
    if (argv.includes('--abbrev-ref')) return ok('feature/x\n')
    if (argv.includes('diff --name-only')) return ok('OloEditor/assets/shaders/include/PBRCommon.glsl\n')
    return ok(stdoutFor(argv))
  })
  return store
}

const FAILED_TESTS = [
  '[==========] Running 2 tests from 1 test suite.',
  '[ RUN      ] Water.A',
  '[       OK ] Water.A (1 ms)',
  '[ RUN      ] Water.B',
  '[  FAILED  ] Water.B (1 ms)',
  '[==========] 2 tests from 1 test suite ran. (2 ms total)',
].join('\n')

test('a failing run is recorded and blocks gh pr create until a green re-run and a frame', async ($, on) => {
  mock.clock(on, { now: Date.UTC(2026, 9, 10, 12) })
  world(on, () => '')
  let output = FAILED_TESTS
  on('tool.call', () => ({ result: { stdout: output, stderr: '', interrupted: false }, text: output }))

  await $.tool.call({ tool: 'Bash', command: 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=Water.*' })
  const refused = await $.tool.call({ tool: 'Bash', command: 'gh pr create --title t --body "Debug run green."' })
  const why = String(refused.deny ?? refused.text)
  expect(why).toContain('olo-evidence refused')
  expect(why).toContain('Water.B')
  expect(why).toContain('renderer or shader code')

  output = FAILED_TESTS.replace('[  FAILED  ] Water.B (1 ms)', '[       OK ] Water.B (1 ms)')
  await $.tool.call({ tool: 'Bash', command: 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=Water.*' })
  await $.tool.call({ tool: 'Read', file_path: 'C:/repos/OloEngine-x/OloEditor/assets/tests/visual/Water_GL_Forward.png' })
  await $.tool.call({ tool: 'Bash', command: 'curl -s localhost:7391/mcp -d olo_screenshot' })

  output = 'https://github.com/o/r/pull/1'
  const allowed = await $.tool.call({ tool: 'Bash', command: 'gh pr create --title t --body "Debug run green."' })
  expect(allowed.deny).toBeUndefined()
  expect(allowed.text).toBe('https://github.com/o/r/pull/1')
})

test('a tee pipeline freezes the previous owners of both the complete log and the preview', async ($, on) => {
  forgetIdentity()
  mock.clock(on, { now: 1 })
  const store = world(on, () => '')
  on('fs.stat', () => ({ value: { kind: 'file', size: FAILED_TESTS.length, mtimeMs: 0, isLink: false } }))
  on('fs.read', () => ({ value: FAILED_TESTS }))
  on('tool.call', () => ({ result: { stdout: '', stderr: '', interrupted: false }, text: '' }))
  for (const file of ['full.log', 'preview.log']) {
    await $.tool.call({ tool: 'Bash', command: `ctest > ${file}` })
  }
  await $.tool.call({ tool: 'Bash', command: 'ctest | tee full.log | head -n 5 > preview.log' })
  const ledger = [...store.values()][0] as { runs: { logPath: string | null }[] }
  expect(ledger.runs.map(r => r.logPath)).toEqual([null, null, 'full.log'])
  await $.tool.call({ tool: 'Bash', command: 'ctest -R A | tee a.log && ctest -R B | tee b.log' })
  const updated = [...store.values()][0] as typeof ledger
  expect(updated.runs.slice(-2).map(r => r.logPath)).toEqual(['a.log', 'b.log'])
})

test('a later session sees the background test failure even after the notification log is gone', async ($, on) => {
  forgetIdentity()
  mock.session(on)
  mock.clock(on, { now: 1 })
  const store = world(on, () => '')
  let present = true
  let output = FAILED_TESTS.split('[  FAILED  ]')[0]
  on('fs.stat', () => {
    if (!present) throw new Error('gone')
    return { value: { kind: 'file', size: output.length, mtimeMs: 0, isLink: false } }
  })
  on('fs.read', () => ({ value: output }))
  const text = 'Command running in background with ID: b1. Output is being written to: C:/T/b1.output'
  on('tool.call', () => ({ result: { stdout: text, stderr: '', interrupted: false }, text }))
  await $.tool.call({ tool: 'Bash', command: 'OloEngine-Tests.exe --gtest_filter=Water.*' })
  const notify = (uuid: string, prefix: string, summary: string) => $.session.append({
    uuid, door: 'note', origin: { kind: 'tool', tool: 'Bash' },
    message: { type: 'user', role: 'user', content: [{ type: 'text', text:
      prefix + '<task-notification><output-file>C:/T/b1.output</output-file><status>completed</status><summary>' +
      summary + '</summary></task-notification>' }] },
  } as Parameters<typeof $.session.append>[0])
  const run = () => ([...store.values()][0] as { runs: { logPath: string | null }[] }).runs[0]
  await notify('a', '<task-notification><summary>Background command without a path</summary></task-notification>',
    'Agent "Audit" finished')
  expect(run().logPath).toBe('C:/T/b1.output')
  present = false
  await notify('unreadable', '', 'Background command "tests" completed (exit code 0)')
  expect(run().logPath).toBe('C:/T/b1.output')
  present = true
  await notify('running', '', 'Background command "tests" completed (exit code 0)')
  expect(run().logPath).toBe('C:/T/b1.output')
  output = FAILED_TESTS
  await notify('b', '<task-notification><summary>Agent finished</summary><output-file>a.output</output-file></task-notification>',
    'Background command "tests" completed (exit code 0)')
  expect(run().logPath).toBeNull()
  present = false
  forgetIdentity()
  const gate = await $.tool.call({ tool: 'Bash', command: 'gh pr create --title t --body "Debug run green."' })
  expect(String(gate.deny ?? gate.text)).toContain('Water.B')
})

test('ordinary commands are untouched and record nothing', async ($, on) => {
  mock.clock(on, { now: 1 })
  const store = world(on, () => '')
  on('tool.call', () => ({ result: { stdout: 'ok', stderr: '', interrupted: false }, text: 'ok' }))
  const r = await $.tool.call({ tool: 'Bash', command: 'git status' })
  expect(r.text).toBe('ok')
  expect(store.size).toBe(0)
})

test('a run that shares a log file with a later run keeps the outcome the log held for it', async ($, on) => {
  mock.clock(on, { now: Date.UTC(2026, 9, 10, 12) })
  world(on, () => '')
  // The log file both runs redirect into; the "tool" writes it when it runs.
  // Keyed the way the engine may hand a path on: either slash, any case.
  const key = (p: string) => p.replace(/\\/g, '/').toLowerCase()
  const files = new Map<string, string>()
  const seen: string[] = []
  on('fs.stat', ($, e) => {
    seen.push(e.path)
    const text = files.get(key(e.path))
    return text === undefined ? { deny: 'ENOENT' } : { value: { kind: 'file', size: text.length, mtimeMs: 0, isLink: false } }
  })
  on('fs.read', ($, e) => {
    const text = files.get(key(e.path))
    return text === undefined ? { deny: 'ENOENT' } : { value: text }
  })
  let nextLog = FAILED_TESTS
  on('tool.call', ($, e) => {
    const command = (e as { command?: string }).command ?? ''
    if (command.includes('> C:/t/run.log')) {
      files.set(key('C:/t/run.log'), nextLog)
    }
    return { result: { stdout: '', stderr: '', interrupted: false }, text: '' }
  })

  await $.tool.call({ tool: 'Bash', command: 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=Water.* > C:/t/run.log 2>&1' })
  nextLog = FAILED_TESTS.replace('[  FAILED  ] Water.B (1 ms)', '[       OK ] Water.B (1 ms)')
  await $.tool.call({ tool: 'Bash', command: 'build-cached/OloEngine/tests/Release/OloEngine-Tests.exe --gtest_filter=Water.* > C:/t/run.log 2>&1' })

  // The Debug run failed; the Release run's passing log must not stand in for it.
  const refused = await $.tool.call({ tool: 'Bash', command: 'gh pr create --title t --body "Debug run green." # OLO_LEDGER_INCOMPLETE' })
  const why = String(refused.deny ?? refused.text)
  expect(why).toContain('Debug')
  expect(why).toContain('Water.B')
})

test('a command starting with a comment line still freezes earlier evidence on its redirect log', async ($, on) => {
  mock.clock(on, { now: Date.UTC(2026, 9, 10, 12) })
  world(on, () => '')
  const key = (p: string) => p.replace(/\\/g, '/').toLowerCase()
  const files = new Map<string, string>()
  on('fs.stat', ($, e) => {
    const text = files.get(key(e.path))
    return text === undefined ? { deny: 'ENOENT' } : { value: { kind: 'file', size: text.length, mtimeMs: 0, isLink: false } }
  })
  on('fs.read', ($, e) => {
    const text = files.get(key(e.path))
    return text === undefined ? { deny: 'ENOENT' } : { value: text }
  })
  let nextLog = '0% tests passed, 1 tests failed out of 1\n\nThe following tests FAILED:\n\t  1 - ScopeA (Failed)\n'
  on('tool.call', ($, e) => {
    const command = (e as { command?: string }).command ?? ''
    if (command.includes('> C:/t/run.log')) {
      files.set(key('C:/t/run.log'), nextLog)
    }
    return { result: { stdout: '', stderr: '', interrupted: false }, text: '' }
  })

  await $.tool.call({ tool: 'Bash', command: 'ctest -C Debug -R A > C:/t/run.log 2>&1' })
  nextLog = '100% tests passed, 0 tests failed out of 1\n'
  await $.tool.call({ tool: 'Bash', command: '# run B\nctest -C Debug -R B > C:/t/run.log 2>&1' })

  const refused = await $.tool.call({ tool: 'Bash', command: 'gh pr create --title t --body "Tests green."' })
  const why = String(refused.deny ?? refused.text)
  expect(why).toContain('ScopeA')
  expect(why).not.toContain('ctest -R B')
})

test('a failure while recording never re-runs or fails the call it records', async ($, on) => {
  mock.clock(on, { now: 1 })
  on('store.get', () => ({ value: undefined }))
  on('store.set', () => {
    throw new Error('store unavailable')
  })
  on('process.run', ($, e) => {
    const argv = e.argv.join(' ')
    const out = argv.includes('--show-toplevel') ? 'C:/repos/x\n' : argv.includes('--abbrev-ref') ? 'feature/x\n' : ''
    return { value: { exitCode: 0, stdout: out, stderr: '', isStdoutTruncated: false, isStderrTruncated: false } }
  })
  let calls = 0
  on('tool.call', () => {
    calls += 1
    return { result: { stdout: 'ok', stderr: '', interrupted: false }, text: 'ok' }
  })
  const r = await $.tool.call({ tool: 'Bash', command: 'cmake --build build-cached --config Debug' })
  expect(r.text).toBe('ok')
  expect(calls).toBe(1)
})

// A store that takes `limit` characters of JSON in all, as the engine's takes 4 MiB, and a file system in memory.
function limitedWorld(on: On, limit: number, folders: Record<string, string[]>) {
  const store = new Map<string, string>()
  const files = new Map<string, string>()
  // The engine hands a hook the path as the system writes it: backslashes on Windows.
  const slashed = (path: string | undefined) => (path ?? '').replaceAll('\\', '/')
  const size = () => [...store].reduce((n, [k, v]) => n + k.length + v.length, 0)
  on('store.get', ($, e) => ({ value: store.has(e.key) ? JSON.parse(store.get(e.key)!) : undefined }))
  on('store.keys', () => ({ value: [...store.keys()] }))
  on('store.delete', ($, e) => {
    store.delete(e.key)
    return { value: undefined }
  })
  on('store.set', ($, e) => {
    const before = store.get(e.key)
    store.set(e.key, JSON.stringify(e.value))
    if (size() > limit) {
      if (before === undefined) store.delete(e.key)
      else store.set(e.key, before)
      return { deny: 'the store is over its limit' }
    }
    return { value: undefined }
  })
  on('fs.list', ($, e) => {
    const names = folders[slashed(e.path)]
    return names === undefined ? { deny: 'ENOENT' } : { value: names.map(name => ({ name, kind: 'dir' as const, size: 0, mtimeMs: 0, isLink: false })) }
  })
  on('fs.exists', ($, e) => ({ value: files.has(slashed(e.path)) }))
  on('fs.read', ($, e) => (files.has(slashed(e.path)) ? { value: files.get(slashed(e.path))! } : { deny: 'ENOENT' }))
  on('fs.write', ($, e) => {
    files.set(slashed(e.path), e.text)
    return { value: undefined }
  })
  on('ui.toast', () => ({ value: undefined }))
  on('process.run', ($, e) => {
    const argv = e.argv.join(' ')
    const out = argv.includes('--show-toplevel') ? 'C:/repos/OloEngine-full\n'
      : argv.includes('--abbrev-ref') ? 'feature/x\n'
        : argv.includes('--git-common-dir') ? 'C:/repos/Base/.git\n'
          : argv.includes('diff --name-only') ? 'OloEngine/src/OloEngine/Core/Base.cpp\n' : ''
    return { value: { exitCode: 0, stdout: out, stderr: '', isStdoutTruncated: false, isStderrTruncated: false } }
  })
  return { store, files }
}

const GONE = 'ledger:c:/repos/oloengine-gone|feature/gone'
const LIVING = 'ledger:c:/repos/oloengine-other|feature/other'
const UNPLUGGED = 'ledger:d:/games/oloengine-away|feature/away'
const filler = (n: number) => JSON.stringify({ runs: [], visuals: [{ at: 1, kind: 'png-viewed', what: 'x'.repeat(n) }] })

test('a full store archives the records of deleted worktrees and then takes the run', async ($, on) => {
  forgetIdentity()
  mock.clock(on, { now: 7 })
  const { store, files } = limitedWorld(on, 3000, { 'c:/repos': ['OloEngine-full', 'OloEngine-other', 'Base'] })
  store.set(GONE, filler(1800))
  store.set(LIVING, filler(400))
  store.set(UNPLUGGED, filler(300))
  const before = { gone: store.get(GONE), living: store.get(LIVING), unplugged: store.get(UNPLUGGED) }
  on('tool.call', () => ({ result: { stdout: FAILED_TESTS, stderr: '', interrupted: false }, text: FAILED_TESTS }))

  const ran = await $.tool.call({ tool: 'Bash', command: 'OloEngine-Tests.exe --gtest_filter=Water.*' })

  expect(ran.context ?? []).toEqual([])
  const mine = JSON.parse(store.get('ledger:c:/repos/oloengine-full|feature/x') ?? '{}') as { runs?: { captured: { failed: string[] } }[] }
  expect(mine.runs?.[0]?.captured.failed).toEqual(['Water.B'])
  expect(store.has(GONE)).toBe(false)
  expect(store.get(LIVING)).toBe(before.living)
  expect(store.get(UNPLUGGED)).toBe(before.unplugged)
  const archived = [...files].filter(([path]) => path.startsWith('C:/repos/Base/.git/olo-evidence/archive/'))
  expect(archived.length).toBe(1)
  const held = JSON.parse(archived[0]![1]) as { key: string; record: unknown }
  expect(held.key).toBe(GONE)
  expect(JSON.stringify(held.record)).toBe(before.gone)
})

test('a run a full store refuses is said at once and at the gate of a later session, until it is recorded', async ($, on) => {
  forgetIdentity()
  mock.clock(on, { now: 7 })
  const { store, files } = limitedWorld(on, 3000, { 'c:/repos': ['OloEngine-full', 'OloEngine-other', 'Base'] })
  store.set(LIVING, filler(2850))
  const passed = FAILED_TESTS.replace('[  FAILED  ] Water.B (1 ms)', '[       OK ] Water.B (1 ms)')
  on('tool.call', () => ({ result: { stdout: passed, stderr: '', interrupted: false }, text: passed }))

  const ran = await $.tool.call({ tool: 'Bash', command: 'OloEngine-Tests.exe --gtest_filter=Water.*' })
  expect((ran.context ?? []).join(' ')).toContain('the store is over its limit')
  // What a later session has: the file, not this module's memory.
  const note = [...files].filter(([path]) => path.includes('/olo-evidence/unrecorded/'))
  expect(note.length).toBe(1)
  expect(note[0]![1]).toContain('Water.*')

  const refused = await $.tool.call({ tool: 'Bash', command: 'gh pr create --title t --body "Done."' })
  const why = String(refused.deny ?? refused.text)
  expect(why).toContain('could not be recorded')
  expect(why).toContain('the store is over its limit')

  store.set(LIVING, filler(10))
  await $.tool.call({ tool: 'Bash', command: 'OloEngine-Tests.exe --gtest_filter=Water.*' })
  const allowed = await $.tool.call({ tool: 'Bash', command: 'gh pr create --title t --body "Done."' })
  expect(allowed.deny).toBeUndefined()
})

test('checkoutOf names the folder a checkout stood in', async () => {
  expect(checkoutOf(GONE)).toEqual({ parent: 'c:/repos', name: 'oloengine-gone' })
  expect(checkoutOf('ledger:c:/oloengine|master')).toEqual({ parent: 'c:/', name: 'oloengine' })
  expect(checkoutOf('ledger:/work|master')).toEqual({ parent: '/', name: 'work' })
  expect(checkoutOf('audit')).toBeUndefined()
})

test('sameLogPath keeps run.log and RUN.log distinct on case-sensitive paths, and freezeRunsOn respects it', async () => {
  expect(sameLogPath('/t/run.log', '/t/RUN.log', false)).toBe(false)
  expect(sameLogPath('C:/t/run.log', 'C:/t/RUN.log', true)).toBe(true)

  forgetIdentity()
  const store = new Map<string, unknown>()
  const fakeEngine = {
    process: {
      run: async (argv: readonly string[]) => {
        const line = argv.join(' ')
        if (line.includes('--show-toplevel')) return { exitCode: 0, stdout: '/repos/x\n', stderr: '' }
        if (line.includes('--abbrev-ref')) return { exitCode: 0, stdout: 'feature/x\n', stderr: '' }
        return { exitCode: 0, stdout: '', stderr: '' }
      },
    },
    fs: {
      stat: async () => ({ kind: 'file' as const, size: FAILED_TESTS.length }),
      read: async () => FAILED_TESTS,
      exists: async () => true,
    },
    store: {
      get: async (k: string) => store.get(k),
      set: async (k: string, v: unknown) => {
        store.set(k, v)
      },
    },
    clock: { now: async () => 1000 },
    ui: { toast: () => undefined },
    plugin: { root: '' },
  }
  await afterCall(
    fakeEngine as never,
    { tool: 'Bash', command: 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=Water.* > /t/run.log 2>&1', toolUseId: 't1' },
    { text: '', isError: false },
    { propagateErrors: true },
  )
  // On a case-sensitive filesystem, redirecting to /t/RUN.log must not freeze /t/run.log.
  await beforeCall(
    fakeEngine as never,
    'build-cached/OloEngine/tests/Release/OloEngine-Tests.exe --gtest_filter=Water.* > /t/RUN.log 2>&1',
    { imageViewsRecorded: false, caseInsensitivePaths: false },
    { propagateErrors: true },
  )
  const ledger = [...store.values()][0] as { runs: { logPath: string | null }[] }
  expect(ledger.runs[0]?.logPath).toBe('/t/run.log')

  // With propagateErrors, a store write failure throws; without it, Claude Code's best-effort path swallows it.
  const failingEngine = {
    ...fakeEngine,
    store: {
      get: async (k: string) => store.get(k),
      set: async () => {
        throw new Error('disk full')
      },
    },
  }
  let threw = false
  try {
    await afterCall(
      failingEngine as never,
      { tool: 'Bash', command: 'cmake --build build-cached --config Debug', toolUseId: 't2' },
      { text: 'ninja: no work to do.', isError: false },
      { propagateErrors: true },
    )
  } catch (error) {
    threw = String(error).includes('disk full')
  }
  expect(threw).toBe(true)
  await afterCall(
    failingEngine as never,
    { tool: 'Bash', command: 'cmake --build build-cached --config Debug', toolUseId: 't3' },
    { text: 'ninja: no work to do.', isError: false },
  )
})
