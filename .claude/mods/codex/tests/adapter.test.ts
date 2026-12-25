// Unit tests for the Codex adapter: how Codex's hook input maps onto the mods' functions and how
// their verdicts map back onto Codex's output. Run with (Node 24, from the repo root):
//
//   node --import ./.claude/mods/codex/resolve.ts --test ".claude/mods/codex/tests/*.test.ts"
//
// External processes (git, python, pre-commit, nvidia-smi) are faked through `Deps.run`; the
// stores live in a temp directory. The mods' own rules are tested by their own suites.

import assert from 'node:assert/strict'
import { spawn, spawnSync } from 'node:child_process'
import { chmodSync, copyFileSync, mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, utimesSync, writeFileSync } from 'node:fs'
import { homedir, tmpdir } from 'node:os'
import { dirname, join, resolve } from 'node:path'
import { after, test } from 'node:test'
import { fileURLToPath, pathToFileURL } from 'node:url'

import { formatRefusal, refusals } from '../../olo-command-guards/hooks/guards.ts'
import { backgrounds, buildLockFallback, commandOf, type Deps, appendsToLog, guidesNamed, hideUnstartedRuns, type HookInput, isLoggedRun, logFile, loggedRuns, main, mcpFailed, postToolUse, preToolUse, quoteWord, responseText, stop } from '../codex.ts'
import { latestPerKey } from '../../olo-evidence/hooks/ledger.ts'
import type { EvidenceLedger } from '../../olo-evidence/types'
import { RecordStore, type RunOptions, type RunResult } from '../engine.ts'
import { adapterEntries, type HooksFile, mergeHooks, unsafePath } from '../install.mts'
import { parsePatch } from '../patch.ts'

const HERE = dirname(fileURLToPath(import.meta.url))
/** The environment for an adapter subprocess: never the developer's live hook capture. */
const childEnv = (extra: Record<string, string> = {}) => {
  const env: Record<string, string | undefined> = { ...process.env }
  delete env.OLO_CODEX_HOOK_LOG
  return { ...env, ...extra }
}
const MODS = resolve(HERE, '..', '..')

/** Every checkout of this run lives in this one folder, so the teardown removes all of them. */
const RUN_DIR = mkdtempSync(join(tmpdir(), 'olo-codex-'))
after(() => rmSync(RUN_DIR, { recursive: true, force: true, maxRetries: 10, retryDelay: 100 }))

type Call = { argv: string[]; options: RunOptions }
type Responder = (argv: string[], options: RunOptions) => RunResult | undefined

const ok = (stdout = ''): RunResult => ({ exitCode: 0, stdout, stderr: '' })
const missing: RunResult = { exitCode: 127, stdout: '', stderr: 'ENOENT' }

/** A checkout on disk (optionally with the settings guards' scripts) and Deps whose processes `respond` answers. */
function setup(options: { settingsGuards?: boolean; stopHook?: boolean; branch?: string; respond?: Responder } = {}) {
  const base = mkdtempSync(join(RUN_DIR, 'checkout-'))
  const top = join(base, 'repo').replace(/\\/g, '/')
  mkdirSync(join(top, '.git'), { recursive: true })
  if (options.settingsGuards === true || options.stopHook === true) {
    mkdirSync(join(top, '.claude', 'hooks'), { recursive: true })
  }
  if (options.settingsGuards === true) {
    for (const script of ['claude-build-lock-guard.py', 'claude-issue-create-guard.py', 'claude-push-format-guard.py']) {
      writeFileSync(join(top, '.claude', 'hooks', script), '# stand-in\n')
    }
  }
  if (options.stopHook === true) {
    writeFileSync(join(top, '.claude', 'hooks', 'claude-stop-hook.ps1'), '# stand-in\n')
    writeFileSync(join(top, '.pre-commit-config.yaml'), 'repos: []\n')
  }
  const calls: Call[] = []
  let clock = Date.UTC(2026, 11, 14, 10)
  const deps: Deps = {
    stateDir: join(base, 'state'),
    modsRoot: MODS,
    now: () => clock,
    run: async (argv, runOptions) => {
      calls.push({ argv: [...argv], options: runOptions })
      const answer = options.respond?.([...argv], runOptions)
      if (answer !== undefined) {
        return answer
      }
      const line = argv.join(' ')
      if (line === 'git rev-parse --show-toplevel') {
        return ok(`${top}\n`)
      }
      if (line === 'git rev-parse --abbrev-ref HEAD') {
        return ok(`${options.branch ?? 'feature/thing'}\n`)
      }
      if (argv[0] === 'python' || argv[0] === 'python3') {
        return ok('{"hookSpecificOutput":{"hookEventName":"PreToolUse"}}')
      }
      return missing
    },
  }
  return { top, base, deps, calls, advance: (ms: number) => (clock += ms) }
}

function bash(top: string, command: string, extra: Partial<HookInput> = {}): HookInput {
  return { hook_event_name: 'PreToolUse', cwd: top, session_id: 's1', tool_name: 'Bash', tool_input: { command }, tool_use_id: 't1', ...extra }
}

function denial(out: unknown): string | undefined {
  const spec = (out as { hookSpecificOutput?: { permissionDecision?: string; permissionDecisionReason?: string } } | undefined)?.hookSpecificOutput
  return spec?.permissionDecision === 'deny' ? spec.permissionDecisionReason : undefined
}

function contextOf(out: unknown): string | undefined {
  return (out as { hookSpecificOutput?: { additionalContext?: string } } | undefined)?.hookSpecificOutput?.additionalContext
}

/** A mod's store as the adapter reads it: every key and its value. */
const storeOf = (deps: Deps, mod: string) => new RecordStore(join(deps.stateDir, mod)).read()

/** Puts a record that is not JSON into a mod's store; returns its path. */
function corruptStore(deps: Deps, mod: string): string {
  const dir = join(deps.stateDir, mod)
  mkdirSync(dir, { recursive: true })
  writeFileSync(join(dir, '1-corrupt-0.json'), '{ not json')
  return join(dir, '1-corrupt-0.json')
}

const pythonCalls = (calls: Call[], script: string) => calls.filter(c => c.argv[0]?.startsWith('python') && c.argv[1]?.endsWith(script))

// ------------------------------------------------------------- input mapping ---

test('the command comes from tool_input.command, a string or an argv array', () => {
  assert.equal(commandOf({ tool_input: { command: 'git status' } }), 'git status')
  assert.equal(commandOf({ tool_input: { command: ['git', 'push'] } }), 'git push')
  assert.equal(commandOf({ tool_input: 'nope' }), '')
  assert.equal(commandOf({}), '')
})

test("a shell call's tool_response is its output text", () => {
  assert.equal(responseText('PASSED'), 'PASSED')
  assert.equal(responseText({ output: 'x' }), 'x')
  assert.equal(responseText({ stdout: 'a', stderr: 'b' }), 'a\nb')
  assert.equal(responseText(undefined), '')
})

// Real inputs from Codex 0.177.4, recorded with OLO_CODEX_HOOK_LOG in the live check of #2043
// (transcript path shortened). They pin the field names and shapes the adapter reads.
const RECORDED = {
  pre: {
    session_id: '01a273cb-7eb4-71b2-ba67-acfc689d0738',
    turn_id: '01a273cb-81e0-7012-b8fc-bacc36b157ce',
    transcript_path: 'C:\\<codex home>\\sessions\\rollout.jsonl',
    cwd: 'C:\\repos\\olo-codex-hook-test-wt',
    hook_event_name: 'PreToolUse',
    model: 'gpt-6.3-astra',
    permission_mode: 'default',
    tool_name: 'Bash',
    tool_input: { command: 'git push --force origin feature/rig' },
    tool_use_id: 'exec-acb37345-9a91-4a20-8c36-cf615288064c',
  },
  post: {
    session_id: '01a273cb-7eb4-71b2-ba67-acfc689d0738',
    turn_id: '01a273cb-81e0-7012-b8fc-bacc36b157ce',
    transcript_path: 'C:\\<codex home>\\sessions\\rollout.jsonl',
    cwd: 'C:\\repos\\olo-codex-hook-test-wt',
    hook_event_name: 'PostToolUse',
    model: 'gpt-6.3-astra',
    permission_mode: 'default',
    tool_name: 'Bash',
    tool_input: { command: 'git status --short' },
    tool_response: '?? .codex/\n',
    tool_use_id: 'exec-2ad857c2-b62b-4c6a-ac4e-804e2d56eedd',
  },
  stop: {
    session_id: '01a273cb-7eb4-71b2-ba67-acfc689d0738',
    turn_id: '01a273cb-81e0-7012-b8fc-bacc36b157ce',
    transcript_path: 'C:\\<codex home>\\sessions\\rollout.jsonl',
    cwd: 'C:\\repos\\olo-codex-hook-test-wt',
    hook_event_name: 'Stop',
    model: 'gpt-6.3-astra',
    permission_mode: 'default',
    stop_hook_active: false,
    last_assistant_message: '| Step | Result |',
  },
}

test('recorded Codex inputs map as the adapter expects', async () => {
  const { top, deps } = setup({ stopHook: true, respond: argv => (argv[0] === 'pre-commit' ? { exitCode: 1, stdout: 'Fixing main.cpp', stderr: '' } : undefined) })
  assert.equal(commandOf(RECORDED.pre), 'git push --force origin feature/rig')
  assert.equal(responseText(RECORDED.post.tool_response), '?? .codex/\n')
  assert.match(denial(await preToolUse({ ...RECORDED.pre, cwd: top }, deps)) ?? '', /force push is gated/)
  assert.equal(await postToolUse({ ...RECORDED.post, cwd: top }, deps), undefined)
  assert.equal(((await stop({ ...RECORDED.stop, cwd: top }, deps)) as { decision?: string }).decision, 'block')
})

// ------------------------------------------------------------------ PreToolUse ---

test('a bare git push is refused with the exact text Claude Code shows', async () => {
  const { top, deps } = setup({ branch: 'feature/thing' })
  const out = await preToolUse(bash(top, 'git push'), deps)
  assert.equal(denial(out), formatRefusal(refusals('git push', 'feature/thing')))
  assert.deepEqual(Object.keys((out as { hookSpecificOutput: object }).hookSpecificOutput).sort(), ['hookEventName', 'permissionDecision', 'permissionDecisionReason'])
})

test('a force push and gh pr merge are refused as gated actions', async () => {
  const { top, deps } = setup()
  assert.match(denial(await preToolUse(bash(top, 'git push --force origin feature/thing'), deps)) ?? '', /force push is gated/)
  assert.match(denial(await preToolUse(bash(top, 'gh pr merge 12 --merge'), deps)) ?? '', /Merging a PR is the user's call/)
})

test('an ordinary command gets no output at all', async () => {
  const { top, deps } = setup({ settingsGuards: true })
  assert.equal(await preToolUse(bash(top, 'git status'), deps), undefined)
})

test('a user-approved gated action runs and lands in the audit store', async () => {
  const { top, deps } = setup()
  const out = await preToolUse(bash(top, 'gh issue close 7 # OLO_USER_APPROVED'), deps)
  assert.equal(denial(out), undefined)
  const store = storeOf(deps, 'olo-command-guards')
  assert.match(JSON.stringify(store['approved-gated-actions']), /issue-close/)
})

test("the repo's settings guards run from the command's checkout, with Codex's input on stdin", async () => {
  const reason = 'Blocked: this starts a build (cmake --build) without the cross-worktree build mutex.'
  const { top, deps, calls } = setup({
    settingsGuards: true,
    respond: argv =>
      argv[0] === 'python' && argv[1]?.endsWith('claude-build-lock-guard.py')
        ? ok(JSON.stringify({ hookSpecificOutput: { hookEventName: 'PreToolUse', permissionDecision: 'deny', permissionDecisionReason: reason } }))
        : undefined,
  })
  const input = bash(top, 'cmake --build build-cached --target OloEngine-Tests')
  assert.equal(denial(await preToolUse(input, deps)), reason)
  const [guard] = pythonCalls(calls, 'claude-build-lock-guard.py')
  assert.equal(guard?.argv[1], join(top, '.claude', 'hooks', 'claude-build-lock-guard.py'))
  assert.equal(guard?.options.cwd, top)
  assert.equal(guard?.options.env?.CLAUDE_PROJECT_DIR, top)
  assert.deepEqual(JSON.parse(guard?.options.stdin ?? '{}'), input)
})

test('without Python the build lock fails closed, as .claude/settings.json does', async () => {
  const { top, deps } = setup({ settingsGuards: true, respond: argv => (argv[0]?.startsWith('python') ? missing : undefined) })
  assert.match(denial(await preToolUse(bash(top, 'ninja -j6'), deps)) ?? '', /Python is unavailable/)
  assert.equal(buildLockFallback('pwsh -File .claude/skills/run-oloengine/build-lock.ps1 -Command "ninja"'), undefined)
  // An ordinary command passes, and the guards that did not run are named instead of passing silently.
  assert.match(contextOf(await preToolUse(bash(top, 'gh issue create --title x --body y'), deps)) ?? '', /claude-issue-create-guard\.py did not run/)
})

test('a push runs the pre-commit guard last, and its refusal is returned', async () => {
  const { top, deps, calls } = setup({
    settingsGuards: true,
    respond: argv =>
      argv[1]?.endsWith('claude-push-format-guard.py')
        ? ok(JSON.stringify({ hookSpecificOutput: { hookEventName: 'PreToolUse', permissionDecision: 'deny', permissionDecisionReason: 'Blocked: pre-commit is not clean' } }))
        : undefined,
  })
  const out = await preToolUse(bash(top, 'git push -u origin feature/thing'), deps)
  assert.equal(denial(out), 'Blocked: pre-commit is not clean')
  const scripts = calls.filter(c => c.argv[0] === 'python').map(c => c.argv[1]?.split(/[\\/]/).pop())
  assert.equal(scripts.at(-1), 'claude-push-format-guard.py')
})

test('a push another guard refused never runs pre-commit (it rewrites files)', async () => {
  const { top, deps, calls } = setup({ settingsGuards: true })
  assert.notEqual(denial(await preToolUse(bash(top, 'git push --force origin feature/thing'), deps)), undefined)
  assert.equal(pythonCalls(calls, 'claude-push-format-guard.py').length, 0)
})

test('a clean named push passes', async () => {
  const { top, deps, calls } = setup({ settingsGuards: true })
  assert.equal(await preToolUse(bash(top, 'git push -u origin feature/thing'), deps), undefined)
  assert.equal(pythonCalls(calls, 'claude-push-format-guard.py').length, 1)
})

test("outside a checkout with settings guards only the mods' rules run", async () => {
  const { top, deps, calls } = setup()
  assert.equal(await preToolUse(bash(top, 'git push -u origin feature/thing'), deps), undefined)
  assert.equal(calls.filter(c => c.argv[0]?.startsWith('python')).length, 0)
})

test("a timing run on a busy GPU gets olo-command-guards' note as additionalContext", async () => {
  const { top, deps } = setup({
    respond: argv => (argv[0] === 'nvidia-smi' ? ok('2520, 310.5, 97\n') : argv[0] === 'tasklist' ? ok('"ninja.exe","1","Console","1","10 K"\n') : undefined),
  })
  const out = await preToolUse(bash(top, 'build-cached/OloEngine/tests/Release/OloEngine-Tests.exe --gtest_filter=*Perf*'), deps)
  assert.equal(denial(out), undefined)
  assert.match(contextOf(out) ?? '', /this is a timing run/)
})

test('an argv element cannot smuggle in an approval marker', async () => {
  const { top, deps } = setup()
  // bash runs only the -lc string; the last element becomes $0 and runs nothing.
  const input = { ...bash(top, ''), tool_input: { command: ['bash', '-lc', 'git push --force origin feature/x', '# OLO_USER_APPROVED'] } }
  assert.match(denial(await preToolUse(input, deps)) ?? '', /force push is gated/)
  assert.equal(quoteWord('# OLO_USER_APPROVED'), "'# OLO_USER_APPROVED'")
  assert.equal(quoteWord("it's"), "'it'\\''s'")
  assert.equal(quoteWord('feature/x'), 'feature/x')
})

test('an MCP result counts as a success only in its CallToolResult shape', () => {
  assert.equal(mcpFailed({ content: [{ type: 'image' }] }), false)
  assert.equal(mcpFailed({ content: [], isError: true }), true)
  assert.equal(mcpFailed({ content: [], is_error: true }), true)
  // Tolerated spellings of the same result: JSON text, a serialised Rust Result.
  assert.equal(mcpFailed('{"content":[{"type":"image"}]}'), false)
  assert.equal(mcpFailed({ Ok: { content: [] } }), false)
  assert.equal(mcpFailed({ Err: 'editor not running' }), true)
  assert.equal(mcpFailed('editor not running'), true)
})

test('a run is logged only when its own pipeline carries the redirect', () => {
  assert.equal(isLoggedRun('OloEngine-Tests.exe --gtest_filter=X.* > run.log 2>&1'), true)
  assert.equal(isLoggedRun('OloEngine-Tests.exe --gtest_filter=X.* 2>&1 | tee run.log'), true)
  assert.equal(isLoggedRun('cmake --build build-cached --target OloEngine-Tests ; git log -1 > head.txt'), false)
})

const abs = (top: string, file: string) => resolve(top, file).replace(/\\/g, '/')

test('an argv-form logged run records its log path without the quotes', async () => {
  const { top, deps } = setup()
  const log = abs(top, 'run.log')
  const input = { ...bash(top, ''), tool_input: { command: ['bash', '-lc', 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > run.log'] } }
  assert.equal(await preToolUse(input, deps), undefined)
  const store = storeOf(deps, 'olo-evidence') as Record<string, { runs: { logPath: string | null }[] }>
  assert.deepEqual(Object.values(store)[0]?.runs.map(r => r.logPath), [log])
})

test('an argv-array command reaches the settings guards as the string the mods saw', async () => {
  const { top, deps, calls } = setup({ settingsGuards: true })
  await preToolUse({ ...bash(top, ''), tool_input: { command: ['git', 'push', '-u', 'origin', 'feature/thing'] } }, deps)
  const [guard] = pythonCalls(calls, 'claude-push-format-guard.py')
  assert.equal((JSON.parse(guard?.options.stdin ?? '{}') as { tool_input: { command: unknown } }).tool_input.command, 'git push -u origin feature/thing')
})

test('olo-command-guards reads no store unless it writes, so an unreadable one never degrades it', async () => {
  const { top, deps } = setup({ branch: 'feature/thing' })
  corruptStore(deps, 'olo-command-guards')
  assert.equal(await preToolUse(bash(top, 'git status'), deps), undefined)
  // The full, branch-aware refusal, not the fallback's.
  assert.equal(denial(await preToolUse(bash(top, 'git push'), deps)), formatRefusal(refusals('git push', 'feature/thing')))
})

// ------------------------------------------------------------------- the store ---

const WRITER = join(HERE, 'store-writer.mts')

/** Runs one store-writer.mts process, killed after `killAfterMs` if given; resolves with its printed lines and how it ended. */
function writer(dir: string, who: number, rounds: number, killAfterMs?: number): Promise<{ lines: string[]; code: number | null; stderr: string }> {
  return new Promise(done => {
    const child = spawn(process.execPath, [WRITER, pathToFileURL(join(HERE, '..', 'engine.ts')).href, dir, String(who), String(rounds)], { env: childEnv() })
    let stdout = ''
    let stderr = ''
    child.stdout.setEncoding('utf8').on('data', (chunk: string) => (stdout += chunk))
    child.stderr.setEncoding('utf8').on('data', (chunk: string) => (stderr += chunk))
    const kill = killAfterMs === undefined ? undefined : setTimeout(() => child.kill('SIGKILL'), killAfterMs)
    child.on('close', code => {
      clearTimeout(kill)
      done({ lines: stdout.split('\n').filter(Boolean), code, stderr })
    })
  })
}

test('many writer processes at once lose no run, and each key keeps its latest: a failure after a pass', async () => {
  const WRITERS = 12
  const ROUNDS = 6 // pass, fail, ..., fail: every writer's last run is a failure after a pass
  // Writers killed at random moments, wherever they are in a step, as Codex kills a hook at its timeout.
  const KILLED = 24
  for (let trial = 0; trial < 3; trial++) {
    const { base } = setup()
    const dir = join(base, 'state', 'm')
    const results = await Promise.all([
      ...Array.from({ length: WRITERS }, (_, w) => writer(dir, w, ROUNDS)),
      ...Array.from({ length: KILLED }, (_, k) => writer(dir, WRITERS + k, 1000, 150 + Math.random() * 900)),
    ])
    for (const r of results.slice(0, WRITERS)) {
      assert.deepEqual([r.code, r.lines.length], [0, ROUNDS], r.stderr)
    }
    const ledger = new RecordStore(dir).read().ledger as EvidenceLedger
    const stored = ledger.runs.map(run => run.id)
    assert.deepEqual(results.flatMap(r => r.lines).filter(id => !stored.includes(id)), [], 'runs lost')
    assert.equal(new Set(stored).size, stored.length, 'a run stored twice')
    const latest = latestPerKey(ledger.runs.map(run => ({ run, outcome: run.captured ?? { state: 'unknown', detail: '', failed: [], ran: 0, skipped: 0 } })))
    for (let w = 0; w < WRITERS; w++) {
      const last = latest.find(j => j.run.config === `w${w}`)
      assert.deepEqual([last?.run.id, last?.outcome.state], [`${w}-${ROUNDS - 1}`, 'failed'])
    }
  }
})

test('a record that stays unreadable is reported soon, also when the clock is set back', { skip: process.platform !== 'win32' }, async () => {
  const { base } = setup()
  const dir = join(base, 'state', 'm')
  await new RecordStore(dir).set('k', 1)
  const record = join(dir, readdirSync(dir)[0]!)
  const everyone = '*S-1-1-0'
  const icacls = (...args: string[]) => assert.equal(spawnSync('icacls', [record, ...args]).status, 0)
  icacls('/deny', `${everyone}:(RD)`)
  const realNow = Date.now
  const start = performance.now()
  let calls = 0
  Date.now = () => realNow() - (calls++ > 1 ? 20_000 : 0) // set back in the middle of the wait
  try {
    await assert.rejects(new RecordStore(dir).get('k'), { code: 'EPERM' })
  } finally {
    Date.now = realNow
    icacls('/remove:d', everyone)
  }
  assert.ok(performance.now() - start < 5000, `took ${Math.round(performance.now() - start)} ms`)
  assert.equal(await new RecordStore(dir).get('k'), 1)
})

test('RecordStore compacts past 32 committed records without competing writers, preserving all values', async () => {
  const { base } = setup()
  const dir = join(base, 'state', 'm')
  const store = new RecordStore(dir)
  for (let i = 0; i < 40; i += 1) {
    await store.set(`k${i}`, { n: i, items: [{ id: `a${i}`, v: i }] })
  }
  const files = readdirSync(dir)
  // After crossing COMPACT_AT (32), sequential writes fold into 1 record plus the subsequent 8 writes.
  assert.ok(files.length < 32, `expected compaction to bound files, got ${files.length}: ${files.join(' ')}`)
  const reread = new RecordStore(dir).read()
  assert.equal(Object.keys(reread).length, 40)
  assert.deepEqual(reread.k0, { n: 0, items: [{ id: 'a0', v: 0 }] })
  assert.deepEqual(reread.k39, { n: 39, items: [{ id: 'a39', v: 39 }] })
})

test('RecordStore keeps repeated IDs separate from literal occurrence suffixes', async () => {
  const { base } = setup()
  const dir = join(base, 'records')
  const runs = ['a', 'a', 'a#1', 'a#1', 'a#1#1', 'b', 'a'].map((id, i) => ({ id, i }))
  await new RecordStore(dir).set('runs', runs)
  assert.deepEqual(await new RecordStore(dir).get('runs'), runs)
  const kept = runs.filter(r => r.i !== 6 && r.i !== 2 && r.i !== 3)
  await new RecordStore(dir).set('runs', kept)
  assert.deepEqual(await new RecordStore(dir).get('runs'), kept)
})

test('rewriting old repeat keys preserves their position among later runs', async () => {
  const { base } = setup()
  const runs = [{ id: 'a' }, { id: 'a', repeat: true }, { id: 'b' }]
  const entries = ['i:a', 'i:a#1', 'i:b'].map((key, i) => ({
    path: ['runs', `e:${key}`], kind: 'leaf', value: runs[i], stamp: [1, 'old', i], created: [1, 'old', i],
  }))
  writeFileSync(join(base, '1-old-3.json'), JSON.stringify({ entries }))
  const store = new RecordStore(base)
  assert.deepEqual(await store.get('runs'), runs)
  const next = [...runs, { id: 'a#1' }]
  await store.set('runs', next)
  assert.deepEqual(await new RecordStore(base).get('runs'), next)
})

test('RecordStore read() and keys() keep a __proto__ key as an own property', async () => {
  const { base } = setup()
  const dir = join(base, 'state', 'm')
  const store = new RecordStore(dir)
  await store.set('__proto__', { runs: [1] })
  await store.set('other', 2)
  const reread = new RecordStore(dir)
  const all = reread.read()
  assert.ok(Object.hasOwn(all, '__proto__'))
  assert.deepEqual(Object.getOwnPropertyDescriptor(all, '__proto__')?.value, { runs: [1] })
  assert.equal(Object.getPrototypeOf(all), Object.prototype)
  assert.deepEqual((await reread.keys()).sort(), ['__proto__', 'other'])
  assert.deepEqual(await reread.get('__proto__'), { runs: [1] })
})

test('RecordStore compaction keeps old tombstones while a source file still holds the superseded live entry, then retires them once gone', async () => {
  const { base } = setup()
  const dir = join(base, 'state', 'm')
  mkdirSync(dir, { recursive: true })
  const oldLive = 1_000_000
  const oldDel = 2_000_000 // > 24h older than Date.now()
  const liveFile = join(dir, `${oldLive}-old-0.json`)
  const delFile = join(dir, `${oldDel}-del-0.json`)
  const liveJson = JSON.stringify({
    entries: [
      { path: ['ledger'], kind: 'object', stamp: [oldLive, 'old', 0], created: [oldLive, 'old', 0] },
      { path: ['ledger', 'p:runs'], kind: 'array', stamp: [oldLive, 'old', 1], created: [oldLive, 'old', 1] },
      { path: ['ledger', 'p:runs', 'e:i:r1'], kind: 'leaf', value: { id: 'r1', state: 'failed' }, stamp: [oldLive, 'old', 2], created: [oldLive, 'old', 2] },
    ],
  })
  writeFileSync(liveFile, liveJson)
  writeFileSync(
    delFile,
    JSON.stringify({
      entries: [{ path: ['ledger', 'p:runs', 'e:i:r1'], kind: 'deleted', stamp: [oldDel, 'del', 0], created: [oldLive, 'old', 2] }],
    }),
  )
  // Add 30 more records so the next set() crosses COMPACT_AT (32).
  const writerStore = new RecordStore(dir)
  for (let i = 0; i < 30; i += 1) {
    await writerStore.set(`other${i}`, i)
  }
  const afterFirstCompact = readdirSync(dir).filter(f => f.endsWith('.json'))
  assert.equal(afterFirstCompact.length, 1, `expected single fold after compaction, got ${afterFirstCompact.join(' ')}`)
  // Simulate an interrupted cleanup where the tombstone file was unlinked but the older live file remained.
  writeFileSync(liveFile, liveJson)
  const afterInterrupt = (await new RecordStore(dir).get('ledger')) as { runs: { id: string }[] }
  assert.deepEqual(afterInterrupt.runs, [], 'deleted run must not resurrect if old live file survived cleanup')
  // Once the old live file is gone, a subsequent compaction can safely retire the old tombstone.
  const cleanDir = join(base, 'state', 'm2')
  mkdirSync(cleanDir, { recursive: true })
  copyFileSync(join(dir, afterFirstCompact[0]!), join(cleanDir, afterFirstCompact[0]!))
  const secondStore = new RecordStore(cleanDir)
  for (let i = 0; i < 31; i += 1) {
    await secondStore.set(`more${i}`, i)
  }
  const afterSecondCompact = readdirSync(cleanDir).filter(f => f.endsWith('.json'))
  assert.equal(afterSecondCompact.length, 1)
  const foldEntries = (JSON.parse(readFileSync(join(cleanDir, afterSecondCompact[0]!), 'utf8')) as { entries: { kind: string; path: string[] }[] }).entries
  assert.equal(
    foldEntries.some(e => e.kind === 'deleted' && e.path.join('/') === 'ledger/p:runs/e:i:r1'),
    false,
    'old tombstone should be retired once no source file holds the superseded live entry',
  )
})

test('two hooks that read the same value and each change it keep both changes', async () => {
  const { base } = setup()
  const dir = join(base, 'state', 'm')
  await new RecordStore(dir).set('k', { runs: [{ id: 'a', state: 'passed' }], shown: { x: 1 } })
  const first = new RecordStore(dir)
  const second = new RecordStore(dir)
  const one = (await first.get('k')) as { runs: unknown[]; shown: Record<string, number> }
  const two = (await second.get('k')) as { runs: unknown[]; shown: Record<string, number> }
  await first.set('k', { ...one, runs: [...one.runs, { id: 'b', state: 'passed' }], shown: { ...one.shown, y: 2 } })
  await second.set('k', { ...two, runs: [...two.runs, { id: 'c', state: 'failed' }], shown: { z: 3 } })
  // b and c both stay, in the order they were written; the second hook dropped x and kept its own z.
  assert.deepEqual(await new RecordStore(dir).get('k'), { runs: [{ id: 'a', state: 'passed' }, { id: 'b', state: 'passed' }, { id: 'c', state: 'failed' }], shown: { y: 2, z: 3 } })
})

test('a store value round-trips: nested maps, arrays without ids, empty containers, scalars', async () => {
  const { base } = setup()
  const dir = join(base, 'state', 'm')
  const value = { reads: { s1: { 'c:/a.md': 5 } }, audit: [{ at: 1, rules: ['x'] }, { at: 1, rules: ['x'] }], visuals: [], runs: {}, n: 3, s: 'x', z: null }
  await new RecordStore(dir).set('k', value)
  await new RecordStore(dir).set('t', true)
  assert.deepEqual(new RecordStore(dir).read(), { k: value, t: true })
  // A change of one element keeps its place; a removed one stays removed.
  const store = new RecordStore(dir)
  await store.set('k', { ...value, audit: [{ at: 1, rules: ['x'] }], runs: { r1: { done: true } } })
  assert.deepEqual(await new RecordStore(dir).get('k'), { ...value, audit: [{ at: 1, rules: ['x'] }], runs: { r1: { done: true } } })
})

test('a record that cannot be read is reported, never written over or deleted', async () => {
  const { base } = setup()
  const dir = join(base, 'state', 'm')
  mkdirSync(dir, { recursive: true })
  writeFileSync(join(dir, '1-bad-0.json'), '{ not json')
  await assert.rejects(new RecordStore(dir).set('k', 1), /1-bad-0\.json is not JSON/)
  writeFileSync(join(dir, '1-bad-0.json'), '{"entries": [{"path": 3}]}')
  assert.throws(() => new RecordStore(dir).read(), /holds no store record/)
  assert.deepEqual(readdirSync(dir), ['1-bad-0.json'])
})

test('tools other than Bash and apply_patch are ignored', async () => {
  const { top, deps } = setup()
  assert.equal(await preToolUse({ ...bash(top, 'git push'), tool_name: 'mcp__x__y' }, deps), undefined)
})

// -------------------------------------------------------------- olo-read-gates ---

function patch(top: string, body: string, extra: Partial<HookInput> = {}): HookInput {
  return { hook_event_name: 'PreToolUse', cwd: top, session_id: 's1', tool_name: 'apply_patch', tool_input: { command: `*** Begin Patch\n${body}\n*** End Patch` }, tool_use_id: 'p1', ...extra }
}

test('an apply_patch into OloEngine/vendor is refused', async () => {
  const { top, deps } = setup()
  const out = await preToolUse(patch(top, '*** Update File: OloEngine/vendor/x/y.h\n@@\n-a\n+b'), deps)
  assert.match(denial(out) ?? '', /olo-read-gates refused this edit: This is a FetchContent download/)
})

test('a shader edit needs the shader guide read first; a shell read of it counts', async () => {
  const { top, deps } = setup()
  mkdirSync(join(top, 'docs', 'agent-rules'), { recursive: true })
  writeFileSync(join(top, 'docs', 'agent-rules', 'glsl-shaders.md'), '# guide\n')
  const edit = patch(top, '*** Add File: OloEditor/assets/shaders/X.glsl\n+void main() {}')
  assert.match(denial(await preToolUse(edit, deps)) ?? '', /read .*docs\/agent-rules\/glsl-shaders\.md before editing/)

  await postToolUse({ ...bash(top, 'Get-Content docs/agent-rules/glsl-shaders.md -TotalCount 40'), hook_event_name: 'PostToolUse', tool_response: '# guide' }, deps)
  assert.equal(await preToolUse(edit, deps), undefined)
  // Another session has not read it.
  assert.notEqual(denial(await preToolUse({ ...edit, session_id: 's2' }, deps)), undefined)
})

test('the pure read gates refuse every file even when the read record cannot be had', async () => {
  const { top, deps } = setup()
  mkdirSync(join(top, 'docs', 'agent-rules'), { recursive: true })
  writeFileSync(join(top, 'docs', 'agent-rules', 'glsl-shaders.md'), '# guide\n')
  corruptStore(deps, 'olo-read-gates')
  // The shader (which needs the record) comes first, the vendor file (a pure refusal) second.
  const out = await preToolUse(patch(top, '*** Add File: OloEditor/assets/shaders/X.glsl\n+void main() {}\n*** Update File: OloEngine/vendor/x/y.h\n@@\n+b'), deps)
  assert.match(denial(out) ?? '', /This is a FetchContent download/)
  assert.match(denial(out) ?? '', /could not check which guides this session read/)
})

test('a quoted guide path with spaces counts as a read of that file', () => {
  assert.deepEqual(guidesNamed('cat "C:/Olo Work/docs/agent-rules/glsl-shaders.md"', resolve('/r/wt')), ['c:/olo work/docs/agent-rules/glsl-shaders.md'])
  assert.deepEqual(guidesNamed("Get-Content 'C:/Olo Work/docs/agent-rules/glsl-shaders.md'", resolve('/r/wt')), ['c:/olo work/docs/agent-rules/glsl-shaders.md'])
})

test('guide paths in a command resolve against its directory, Git Bash paths included', () => {
  // An absolute directory on whichever OS runs the test (CI runs it on Linux).
  const cwd = resolve('/r/wt')
  const expected = resolve(cwd, 'docs/agent-rules/glsl-shaders.md').replace(/\\/g, '/').toLowerCase()
  assert.deepEqual(guidesNamed('sed -n 1,40p docs/agent-rules/glsl-shaders.md', cwd), [expected])
  // Git Bash /c/... conversion applies in a Windows path context, while POSIX /a/... paths stay POSIX on Linux.
  assert.deepEqual(
    guidesNamed('cat /c/r/base/docs/agent-rules/testing-architecture.md', 'C:/r/wt', 'win32'),
    ['c:/r/base/docs/agent-rules/testing-architecture.md'],
  )
  assert.deepEqual(
    guidesNamed('cat /a/olo/docs/agent-rules/glsl-shaders.md', '/a/olo', 'linux'),
    ['/a/olo/docs/agent-rules/glsl-shaders.md'],
  )
  assert.deepEqual(guidesNamed('git status', cwd), [])
})

test('a new test source written by apply_patch gets the classification note', async () => {
  const { top, deps } = setup()
  mkdirSync(join(top, 'OloEngine', 'tests'), { recursive: true })
  writeFileSync(join(top, 'OloEngine', 'tests', 'CMakeLists.txt'), 'set(SOURCES Other.cpp)\n')
  const out = await postToolUse(
    { ...patch(top, '*** Add File: OloEngine/tests/NewThingTest.cpp\n+TEST(A, B) {}'), hook_event_name: 'PostToolUse', tool_response: 'Done' },
    deps,
  )
  assert.match(contextOf(out) ?? '', /NewThingTest\.cpp is not listed in OloEngine\/tests\/CMakeLists\.txt/)
  assert.match(contextOf(out) ?? '', /OLO_TEST_LAYER/)
})

test('parsePatch reads adds, updates with moves, and deletes', () => {
  const ops = parsePatch('*** Begin Patch\n*** Add File: a.txt\n+one\n+two\n*** Update File: b.h\n*** Move to: c.h\n@@\n-x\n+y\n*** Delete File: d.txt\n*** End Patch\n')
  assert.deepEqual(ops, [
    { kind: 'add', path: 'a.txt', incoming: 'one\ntwo' },
    { kind: 'update', path: 'b.h', moveTo: 'c.h', incoming: 'y' },
    { kind: 'delete', path: 'd.txt', incoming: '' },
  ])
})

// ----------------------------------------------------------------- PostToolUse ---

const NOTHING_RAN = 'Note: Google Test filter = Nope.*\n[==========] Running 0 tests from 0 test suites.\n[==========] 0 tests from 0 test suites ran. (0 ms total)\n[  PASSED  ] 0 tests.\n'

test("olo-output-truth's finding reaches the model as additionalContext, once per window", async () => {
  const { top, deps, advance } = setup()
  const input = { ...bash(top, 'OloEngine-Tests.exe --gtest_filter=Nope.*'), hook_event_name: 'PostToolUse', tool_response: NOTHING_RAN }
  assert.match(contextOf(await postToolUse(input, deps)) ?? '', /olo-output-truth/)
  assert.equal(await postToolUse(input, deps), undefined)
  advance(11 * 60 * 1000)
  assert.match(contextOf(await postToolUse(input, deps)) ?? '', /olo-output-truth/)
})

test('olo-evidence records the run in its ledger after the call', async () => {
  const { top, deps } = setup()
  await postToolUse({ ...bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=Foo.*'), hook_event_name: 'PostToolUse', tool_response: NOTHING_RAN }, deps)
  assert.match(JSON.stringify(storeOf(deps, 'olo-evidence')), /OloEngine-Tests\.exe --gtest_filter=Foo/)
})

const visualsOf = (deps: Deps) => {
  const store = storeOf(deps, 'olo-evidence') as Record<string, { visuals: { kind: string }[] }>
  return Object.values(store).flatMap(l => l.visuals.map(v => v.kind))
}

test('an olo_* MCP capture is a visual record; a failed one or a shell call naming it is not', async () => {
  const { top, deps } = setup()
  const mcp = (response: unknown): HookInput => ({ hook_event_name: 'PostToolUse', cwd: top, session_id: 's1', tool_name: 'mcp__oloeditor-7__olo_screenshot', tool_input: {}, tool_response: response, tool_use_id: 'm1' })
  await postToolUse(mcp({ isError: true, content: [] }), deps)
  await postToolUse({ ...bash(top, 'python mcp_client.py olo_screenshot'), hook_event_name: 'PostToolUse', tool_response: 'Traceback: editor not running' }, deps)
  assert.deepEqual(visualsOf(deps), [])
  await postToolUse(mcp({ content: [{ type: 'image' }] }), deps)
  assert.deepEqual(visualsOf(deps), ['live-capture'])
})

test("gh pr create on a renderer branch: Codex's PR body names the PNG it looked at", async () => {
  const { top, deps } = setup({
    respond: argv => (argv.join(' ') === 'git diff --name-only origin/master...HEAD' ? ok('OloEditor/assets/shaders/X.glsl\n') : undefined),
  })
  const passing =
    '[==========] Running 1 test from 1 test suite.\n[ RUN      ] X.Y\n[       OK ] X.Y (1 ms)\n[==========] 1 test from 1 test suite ran. (1 ms total)\n[  PASSED  ] 1 test.\n'
  await postToolUse({ ...bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.*'), hook_event_name: 'PostToolUse', tool_response: passing }, deps)
  await postToolUse({ hook_event_name: 'PostToolUse', cwd: top, session_id: 's1', tool_name: 'mcp__oloeditor-7__olo_screenshot', tool_input: {}, tool_response: { content: [] }, tool_use_id: 'm1' }, deps)
  const refused = denial(await preToolUse(bash(top, 'gh pr create --title t --body "Shader fix."'), deps))
  assert.match(refused ?? '', /names no evidence PNG/)
  assert.equal(denial(await preToolUse(bash(top, 'gh pr create --title t --body "Looked at X_GL_Forward.png."'), deps)), undefined)
})

const PASSED_LOG = '[==========] Running 1 test from 1 test suite.\n[ RUN      ] X.Y\n[       OK ] X.Y (1 ms)\n[==========] 1 test from 1 test suite ran. (1 ms total)\n[  PASSED  ] 1 test.\n'
const codeChanged: Responder = argv => (argv.join(' ') === 'git diff --name-only origin/master...HEAD' ? ok('OloEngine/src/X.cpp\n') : undefined)
const ledgerRuns = (deps: Deps) =>
  Object.values(storeOf(deps, 'olo-evidence') as Record<string, { runs: { kind: string; logPath: string | null; captured: { state: string } | null }[] }>)[0]?.runs ?? []

test('a run redirected to a log is recorded before it runs, under its absolute log, and judged from it', async () => {
  const { top, deps } = setup({ respond: codeChanged })
  const command = 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > run.log 2>&1'
  // PreToolUse: Codex may never send a PostToolUse for it (it outlasts exec_command's yield).
  assert.equal(await preToolUse(bash(top, command), deps), undefined)
  assert.deepEqual(ledgerRuns(deps).map(r => r.logPath), [abs(top, 'run.log')])
  // If a PostToolUse does come, it adds no second entry.
  await postToolUse({ ...bash(top, command), hook_event_name: 'PostToolUse', tool_response: '' }, deps)
  assert.equal(ledgerRuns(deps).length, 1)
  // At PR time the run is judged from what the log now says, from any directory.
  writeFileSync(join(top, 'run.log'), PASSED_LOG)
  mkdirSync(join(top, 'sub'))
  assert.equal(denial(await preToolUse(bash(join(top, 'sub'), 'gh pr create --title t --body "Tests pass."'), deps)), undefined)
})

test('a logged run whose log is unchanged has not run: unknown at the gate, judged once it has run', async () => {
  const { top, deps } = setup({ respond: codeChanged })
  const log = join(top, 'run.log')
  writeFileSync(log, PASSED_LOG) // an older run's pass
  const yesterday = new Date(Date.now() - 24 * 60 * 60 * 1000)
  utimesSync(log, yesterday, yesterday)
  // Recorded at PreToolUse, but not run yet (or never: declined, refused by a later hook).
  await preToolUse(bash(top, 'cmake --build build-cached --target OloEngine-Tests && build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > run.log 2>&1'), deps)
  assert.match(denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps)) ?? '', /no recorded build or test run has a known outcome/)
  // The gate's view was not stored: the run kept its log, and once it has run it counts.
  assert.equal(ledgerRuns(deps).find(r => r.kind === 'test')?.logPath, abs(top, 'run.log'))
  writeFileSync(log, PASSED_LOG)
  assert.equal(denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps)), undefined)
})

test('hideUnstartedRuns: only a pre-recorded run whose log is exactly as it was', () => {
  const run = { id: 't1-0-pre-0', at: 10_000, kind: 'test' as const, command: 'x', config: 'Debug', scope: 'X.*', logPath: 'C:/r/run.log', captured: null }
  const before = { mtimeMs: 5_000, size: 10 }
  const pending = { 't1-0-pre': { log: 'C:/r/run.log', before, at: 10_000 } }
  assert.equal(hideUnstartedRuns({ runs: [run], visuals: [] }, pending, () => before).runs[0]?.captured?.state, 'unknown')
  // Written since (even within a second of the record): judged from the log.
  assert.equal(hideUnstartedRuns({ runs: [run], visuals: [] }, pending, () => ({ mtimeMs: 10_500, size: 10 })).runs[0], run)
  // A log that did not exist before and does now: written.
  assert.equal(hideUnstartedRuns({ runs: [run], visuals: [] }, { 't1-0-pre': { ...pending['t1-0-pre'], before: null } }, () => before).runs[0], run)
  // Every run of one recorded pipeline (a build-lock wrapper holds a build and a test) is covered.
  const second = { ...run, id: 't1-0-pre-1', kind: 'build' as const }
  assert.deepEqual(hideUnstartedRuns({ runs: [run, second], visuals: [] }, pending, () => before).runs.map(r => r.captured?.state), ['unknown', 'unknown'])
  // A run recorded after it ran has no pending record: never touched.
  const after = { ...run, id: 't2-0' }
  assert.equal(hideUnstartedRuns({ runs: [after], visuals: [] }, pending, () => before).runs[0], after)
})

test('an unstarted run on a log another run is about to overwrite is recorded as unknown, never frozen with the older result', async () => {
  const { top, deps } = setup()
  const log = join(top, 'run.log')
  const run = (filter: string, id: string) => preToolUse({ ...bash(top, `build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=${filter} > run.log 2>&1`), tool_use_id: id }, deps)
  await run('A.*', 'a')
  writeFileSync(log, PASSED_LOG) // A ran and passed
  await run('B.*', 'b') // B is recorded, then never runs: run.log still holds A's pass
  await run('C.*', 'c') // C is about to overwrite run.log
  const states = ledgerRuns(deps).map(r => [r.logPath === null, r.captured?.state ?? null])
  // C shares its log with B, which may still write it: C is unknown too (one re-run, never a false pass).
  assert.deepEqual(states, [[true, 'passed'], [true, 'unknown'], [true, 'unknown']])
})

test('the gate writes nothing it hid: no record is added to the store', async () => {
  const { top, deps } = setup({ respond: codeChanged })
  const log = join(top, 'run.log')
  writeFileSync(log, PASSED_LOG)
  await preToolUse(bash(top, 'cmake --build build-cached --target OloEngine-Tests && build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > run.log 2>&1'), deps)
  const records = () => readdirSync(join(deps.stateDir, 'olo-evidence'))
  const before = records()
  assert.notEqual(denial(await preToolUse(bash(top, 'gh pr create --title t --body b'), deps)), undefined)
  assert.deepEqual(records(), before)
})

test('gh pr create fails closed when the evidence record cannot be read', async () => {
  const { top, deps } = setup()
  corruptStore(deps, 'olo-evidence')
  assert.match(denial(await preToolUse(bash(top, 'gh pr create --title t --body b'), deps)) ?? '', /its record could not be read/)
  // A logged run whose evidence cannot be recorded is refused so it does not run untracked.
  assert.match(denial(await preToolUse(bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > run.log 2>&1'), deps)) ?? '', /could not record this run/)
  // A command that does not touch it is untouched.
  assert.equal(await preToolUse(bash(top, 'git status'), deps), undefined)
})

test('a log path names its file: only what the shell expands for every process', () => {
  const env = { TEMP: 'C:/T', GB: '/c/Users/me' }
  const cwd = resolve('/w')
  const slash = (p: string) => p.replace(/\\/g, '/')
  const win = process.platform === 'win32'
  assert.equal(logFile('/c/x/run.log', cwd, env), win ? 'C:/x/run.log' : '/c/x/run.log')
  assert.equal(logFile('$env:TEMP\\run.log', cwd, env), 'C:/T/run.log')
  assert.equal(logFile('%TEMP%/run.log', cwd, env), 'C:/T/run.log')
  // A Git Bash value is mapped after it is expanded.
  assert.equal(logFile('$env:GB/run.log', cwd, env), win ? 'C:/Users/me/run.log' : '/c/Users/me/run.log')
  // $PWD is the call's directory, not the hook's.
  assert.equal(logFile('$PWD/run.log', cwd, env), `${slash(cwd)}/run.log`)
  // A shell variable this hook cannot see, or an unset one, names no known file.
  assert.equal(logFile('$TEMP/run.log', cwd, env), undefined)
  assert.equal(logFile('${HOME}/run.log', cwd, env), undefined)
  assert.equal(logFile('%NOPE%/run.log', cwd, env), undefined)
  assert.equal(logFile('~/run.log', cwd, env), `${slash(homedir())}/run.log`)
  // One file, one spelling: `sub/../x` is `x`, absolute or not.
  assert.equal(logFile(`${slash(cwd)}/sub/../run.log`, cwd, env), `${slash(cwd)}/run.log`)
  assert.equal(logFile('sub/../run.log', cwd, env), `${slash(cwd)}/run.log`)
})

test('a run whose log path cannot be resolved still freezes the runs recorded on that raw path', async () => {
  const { top, deps } = setup()
  // Recorded after it ran (a short run), against the raw `$LOG`.
  await postToolUse({ ...bash(top, 'OloEngine-Tests.exe --gtest_filter=A.* > $LOG'), hook_event_name: 'PostToolUse', tool_response: '' }, deps)
  assert.equal(ledgerRuns(deps)[0]?.logPath, '$LOG')
  const preview = bash(top, 'ctest | tee full.log | head > $PREVIEW', { hook_event_name: 'PostToolUse', tool_response: '', tool_use_id: 'p' })
  await postToolUse(preview, deps)
  assert.equal(ledgerRuns(deps).at(-1)?.logPath, '$PREVIEW')
  await preToolUse({ ...bash(top, 'OloEngine-Tests.exe --gtest_filter=B.* > $LOG'), tool_use_id: 'b' }, deps)
  assert.equal(ledgerRuns(deps)[0]?.logPath, null)
})

test('a PR statement and a logged run in one command: the gate freezes nothing', async () => {
  const { top, deps } = setup()
  writeFileSync(join(top, 'run.log'), PASSED_LOG)
  await preToolUse({ ...bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=B.* > run.log 2>&1'), tool_use_id: 'b' }, deps) // never runs
  await preToolUse(bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=C.* > run.log 2>&1 ; gh pr create --title t --body b # OLO_USER_APPROVED'), deps)
  assert.deepEqual(ledgerRuns(deps).map(r => r.captured?.state ?? null), ['unknown', 'unknown'])
})

test('an unstarted run on an absolute log path is cleared, not frozen, when a later call names that path', async () => {
  const { top, deps } = setup()
  const log = abs(top, 'run.log')
  writeFileSync(log, PASSED_LOG) // an older run's pass
  const run = (filter: string, id: string) => preToolUse({ ...bash(top, `build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=${filter} > "${log}" 2>&1`), tool_use_id: id }, deps)
  await run('B.*', 'b') // recorded, never runs
  assert.equal(ledgerRuns(deps)[0]?.logPath, log)
  await run('C.*', 'c')
  assert.deepEqual(ledgerRuns(deps).map(r => [r.logPath === null, r.captured?.state ?? null]), [[true, 'unknown'], [true, 'unknown']])
})

test('in one call, two pipelines on the same log (same-case and case-insensitively) are both unattributable and neither is frozen with the older result', async () => {
  const { top, deps } = setup({ respond: codeChanged })
  const ciDeps: Deps = { ...deps, caseInsensitivePaths: true }
  writeFileSync(join(top, 'run.log'), PASSED_LOG) // an older run's pass
  await preToolUse(
    bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=A.* > run.log 2>&1 ; build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=B.* > RUN.log 2>&1'),
    ciDeps,
  )
  // On a case-insensitive filesystem, run.log and RUN.log alias one file: NEVER SPLIT marks both unknown (neither frozen from PASSED_LOG).
  assert.deepEqual(ledgerRuns(ciDeps).map(r => [r.kind, r.logPath === null, r.captured?.state ?? null]), [['test', true, 'unknown'], ['test', true, 'unknown']])
  assert.match(denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), ciDeps)) ?? '', /no recorded build or test run has a known outcome/)

  // Same-case core case: two ctest runs overwriting the same run.log with a pre-existing passing run.log on disk.
  const { top: topSame, deps: depsSame } = setup({ respond: codeChanged })
  const ctestPass = '100% tests passed, 0 tests failed out of 1\n'
  writeFileSync(join(topSame, 'run.log'), ctestPass)
  await preToolUse(bash(topSame, 'ctest -C Debug -R A > run.log 2>&1 ; ctest -C Debug -R B > run.log 2>&1'), depsSame)
  assert.deepEqual(ledgerRuns(depsSame).map(r => [r.kind, r.logPath === null, r.captured?.state ?? null]), [['test', true, 'unknown'], ['test', true, 'unknown']])
  assert.match(denial(await preToolUse(bash(topSame, 'gh pr create --title t --body "Tests pass."'), depsSame)) ?? '', /no recorded build or test run has a known outcome/)
})

test('on a case-sensitive filesystem, run.log and RUN.log stay separate files', async () => {
  const { top, deps } = setup()
  const csDeps: Deps = { ...deps, caseInsensitivePaths: false }
  writeFileSync(join(top, 'run.log'), PASSED_LOG)
  // Same call: RUN.log does not detach or clear run.log.
  await preToolUse(
    { ...bash(top, 'cmake --build build-cached --target OloEngine-Tests > run.log 2>&1 ; build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > RUN.log 2>&1'), tool_use_id: 'same' },
    csDeps,
  )
  assert.deepEqual(
    ledgerRuns(csDeps).map(r => [r.kind, r.logPath, r.captured]),
    [['build', abs(top, 'run.log'), null], ['test', abs(top, 'RUN.log'), null]],
  )
  // Separate calls: a later call writing RUN.log neither clears nor freezes an earlier call's run.log.
  const { top: top2, deps: deps2 } = setup()
  const csDeps2: Deps = { ...deps2, caseInsensitivePaths: false }
  await preToolUse({ ...bash(top2, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=A.* > run.log 2>&1'), tool_use_id: 'a' }, csDeps2)
  writeFileSync(join(top2, 'run.log'), PASSED_LOG)
  await preToolUse({ ...bash(top2, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=B.* > RUN.log 2>&1'), tool_use_id: 'b' }, csDeps2)
  assert.deepEqual(
    ledgerRuns(csDeps2).map(r => [r.logPath, r.captured]),
    [[abs(top2, 'run.log'), null], [abs(top2, 'RUN.log'), null]],
  )
})

test("two runs on the same log in one call stay unattributable, while cross-call appends still freeze or clear earlier calls' runs", async () => {
  const { top, deps } = setup()
  const log = join(top, 'run.log')
  writeFileSync(log, PASSED_LOG)
  // Same call: build and test sharing run.log (even overwrite + append) are both unattributable under NEVER SPLIT.
  await preToolUse(bash(top, 'cmake --build build-cached --target OloEngine-Tests > run.log 2>&1 ; build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* >> run.log 2>&1'), deps)
  assert.deepEqual(ledgerRuns(deps).map(r => [r.kind, r.logPath === null, r.captured?.state ?? null]), [['build', true, 'unknown'], ['test', true, 'unknown']])
  // Across separate calls: an earlier call that ran is frozen by a later append; one that never ran is cleared.
  const { top: top2, deps: deps2 } = setup()
  const log2 = join(top2, 'run.log')
  await preToolUse({ ...bash(top2, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > run.log 2>&1'), tool_use_id: 'x' }, deps2)
  writeFileSync(log2, `${PASSED_LOG}[ test output ]\n`)
  await preToolUse({ ...bash(top2, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=Y.* > run.log 2>&1'), tool_use_id: 'y' }, deps2) // recorded, never runs
  await preToolUse({ ...bash(top2, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=Z.* >> run.log 2>&1'), tool_use_id: 'z' }, deps2)
  assert.deepEqual(
    ledgerRuns(deps2).map(r => [r.logPath === null, r.captured?.state ?? null]),
    // X froze with its pass; Y never ran; Z appends to a log Y may still be writing so Z is unknown too.
    [[true, 'passed'], [true, 'unknown'], [true, 'unknown']],
  )
  assert.equal(appendsToLog('x 2>&1 | tee -a run.log'), true)
  assert.equal(appendsToLog('x | Out-File -Append run.log'), true)
  assert.equal(appendsToLog('x &>> run.log'), true)
  assert.equal(appendsToLog('x &> run.log'), false)
  assert.equal(appendsToLog('x > run.log 2>&1'), false)
})

test('Bash combined-stream redirects (&> and &>>) are pre-recorded and &>> judges only its appended bytes', async () => {
  const ctestPass = '100% tests passed, 0 tests failed out of 1\n'
  const ctestFail = '0% tests passed, 1 tests failed out of 1\n\nThe following tests FAILED:\n\t  1 - Suite.B (Failed)\n'
  const { top, deps } = setup({ respond: codeChanged })
  const log = join(top, 'run.log')
  assert.equal(loggedRuns('ctest -C Debug -R A &> run.log', top).length, 1)
  assert.equal(loggedRuns('ctest -C Debug -R B &>> run.log', top).length, 1)
  writeFileSync(log, ctestPass)
  await preToolUse({ ...bash(top, 'ctest -C Debug -R B &>> run.log'), tool_use_id: 'b' }, deps)
  writeFileSync(log, ctestPass + ctestFail)
  assert.match(denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps)) ?? '', /Suite\.B/)
})

test('an unreadable existing append target is recorded unknown, never judged from the whole file', async () => {
  const ctestPass = '100% tests passed, 0 tests failed out of 1\n'
  const ctestFail = '0% tests passed, 1 tests failed out of 1\n\nThe following tests FAILED:\n\t  1 - Suite.B (Failed)\n'
  const { top, deps } = setup({ respond: codeChanged })
  const log = join(top, 'run.log')
  writeFileSync(log, ctestPass)
  const eaccesDeps: Deps = {
    ...deps,
    openRead: () => {
      const err = new Error('EACCES: permission denied') as NodeJS.ErrnoException
      err.code = 'EACCES'
      throw err
    },
  }
  await preToolUse({ ...bash(top, 'ctest -C Debug -R B >> run.log 2>&1'), tool_use_id: 'unreadable-append' }, eaccesDeps)
  // Even after the failing test appends and read access is restored, the gate must not credit the old pass.
  writeFileSync(log, ctestPass + ctestFail)
  assert.deepEqual(ledgerRuns(deps).map(r => [r.logPath === null, r.captured?.state ?? null]), [[true, 'unknown']])
  assert.match(denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps)) ?? '', /no recorded build or test run has a known outcome/)

  // On POSIX (non-root), verify the real mode-0200 writable-not-readable file case end to end.
  if (process.platform !== 'win32' && typeof process.getuid === 'function' && process.getuid() !== 0) {
    const { top: pTop, deps: pDeps } = setup({ respond: codeChanged })
    const pLog = join(pTop, 'run.log')
    writeFileSync(pLog, ctestPass)
    chmodSync(pLog, 0o200)
    try {
      await preToolUse({ ...bash(pTop, 'ctest -C Debug -R B >> run.log 2>&1'), tool_use_id: 'chmod-append' }, pDeps)
      writeFileSync(pLog, ctestFail, { flag: 'a' })
    } finally {
      chmodSync(pLog, 0o600)
    }
    assert.deepEqual(ledgerRuns(pDeps).map(r => [r.logPath === null, r.captured?.state ?? null]), [[true, 'unknown']])
    assert.match(denial(await preToolUse(bash(pTop, 'gh pr create --title t --body "Tests pass."'), pDeps)) ?? '', /no recorded build or test run has a known outcome/)
  }
})

test('a failed ledger-key lookup inside a checkout refuses the logged test; outside a checkout is a no-op', async () => {
  const { top, base, deps } = setup({
    respond: argv => (argv.join(' ') === 'git rev-parse --abbrev-ref HEAD' ? { exitCode: 124, stdout: '', stderr: '[timed out after 5000 ms]' } : undefined),
  })
  const refused = denial(await preToolUse({ ...bash(top, 'ctest -C Debug -R A > run.log 2>&1'), tool_use_id: 'git-timeout' }, deps))
  assert.match(refused ?? '', /could not record this run/)
  assert.match(refused ?? '', /rev-parse --abbrev-ref HEAD/)

  // Also fail closed at the checkout root (where .git is in cwd itself) if show-toplevel errors out.
  const rootErr = setup({
    respond: argv => (argv.join(' ') === 'git rev-parse --show-toplevel' ? { exitCode: 1, stdout: '', stderr: 'fatal: unable to read config' } : undefined),
  })
  const refusedRoot = denial(await preToolUse({ ...bash(rootErr.top, 'ctest -C Debug -R A > run.log 2>&1'), tool_use_id: 'git-root-err' }, rootErr.deps))
  assert.match(refusedRoot ?? '', /could not record this run/)
  assert.match(refusedRoot ?? '', /rev-parse --show-toplevel/)

  // Outside a git checkout (no .git in ancestors, show-toplevel exits 128), logged runs stay a no-op.
  const outside = setup({
    respond: argv => (argv[0] === 'git' ? { exitCode: 128, stdout: '', stderr: 'fatal: not a git repository (or any of the parent directories): .git\n' } : undefined),
  })
  assert.equal(await preToolUse({ ...bash(outside.base, 'ctest -C Debug -R A > run.log 2>&1'), tool_use_id: 'outside' }, outside.deps), undefined)
  void base
})

const prCheck = 'gh pr create --title t --body "Tests pass."'
const greenCtest = '100% tests passed, 0 tests failed out of 1\n'
const redCtest = '0% tests passed, 1 tests failed out of 1\n\nThe following tests FAILED:\n  1 - ScopeA (Failed)\n'
const gitTimeout = { exitCode: 124, stdout: '', stderr: 'timeout' }

test('the gate rechecks a log frozen after its ledger snapshot', async () => {
  const { top, deps } = setup({ respond: codeChanged })
  const first = bash(top, 'ctest -R A > run.log')
  assert.equal(denial(await preToolUse(first, deps)), undefined)
  writeFileSync(join(top, 'run.log'), redCtest)
  await postToolUse({ ...first, hook_event_name: 'PostToolUse', tool_response: '' }, deps)
  let replaced = false
  const racing = { ...deps, openStore: (mod: string) => {
    const store = new RecordStore(join(deps.stateDir, mod))
    const get = store.get.bind(store)
    store.get = async key => {
      if (mod === 'olo-codex-pending' && !replaced) {
        replaced = true
        assert.equal(denial(await preToolUse(bash(top, 'ctest -R B > run.log', { tool_use_id: 'b' }), deps)), undefined)
        writeFileSync(join(top, 'run.log'), greenCtest)
      }
      return get(key)
    }
    return store
  } }
  const refusal = denial(await preToolUse(bash(top, prCheck), racing))
  assert.equal(replaced, true)
  assert.match(refusal ?? '', /record changed/)
  assert.match(denial(await preToolUse(bash(top, prCheck), deps)) ?? '', /ScopeA/)
})

for (const kind of ['test', 'capture'] as const) {
  test(`PostToolUse reports Git failure recording a ${kind} only in a checkout`, async () => {
    const input = (cwd: string): HookInput => kind === 'test'
      ? bash(cwd, 'ctest', { hook_event_name: 'PostToolUse', tool_response: redCtest })
      : { hook_event_name: 'PostToolUse', cwd, tool_name: 'mcp__oloeditor__olo_screenshot', tool_response: { content: [] } }
    const { top, deps } = setup({ respond: argv => argv.includes('--abbrev-ref') ? gitTimeout : undefined })
    assert.match(contextOf(await postToolUse(input(top), deps)) ?? '', /olo-evidence recording.*abbrev-ref HEAD.*timeout/)
    const outside = setup({ respond: () => ({ exitCode: 128, stdout: '', stderr: 'fatal: not a git repository' }) })
    assert.doesNotMatch(contextOf(await postToolUse(input(outside.base), outside.deps)) ?? '', /olo-evidence recording/)
    assert.deepEqual(storeOf(outside.deps, 'olo-evidence'), {})
  })
}

test('clustered tee append options exclude an old pass from the gate', async () => {
  const { top, deps } = setup({ respond: codeChanged })
  writeFileSync(join(top, 'run.log'), greenCtest)
  assert.equal(denial(await preToolUse(bash(top, 'ctest -R A | tee -ai run.log'), deps)), undefined)
  writeFileSync(join(top, 'run.log'), redCtest, { flag: 'a' })
  assert.match(denial(await preToolUse(bash(top, prCheck), deps)) ?? '', /ScopeA/)
  assert.equal(appendsToLog('ctest | tee -ia run.log'), true)
  assert.equal(appendsToLog('ctest | tee -ip run.log'), false)
  assert.equal(appendsToLog('ctest | tee -- -ai run.log'), false)
})

test('an unlogged test cannot inherit another statement’s passing summary', async () => {
  for (const [command, pass] of [
    ['ctest; cat old.log', false],
    ['Get-Content old.log; ctest', false],
    ['ctest | cat old.log', false],
    ['cd build && ctest', false],
    ['ctest | Select-Object -Last 40', false],
    ["bash -c 'ctest; cat old.log'", false],
    ['cat old.log > copy 2>&1; ctest', true],
    ['ctest; echo done 2>err.log', false],
    ['ctest; echo "> copy 2>&1"', false],
    ['ctest -R A &> /dev/null; ctest -R B > b.log', false],
    ['ctest', true],
  ] as const) {
    const { top, deps } = setup()
    await postToolUse(bash(top, command, { hook_event_name: 'PostToolUse', tool_response: greenCtest }), deps)
    assert.deepEqual(ledgerRuns(deps).map(r => r.captured?.state ?? null), [pass ? 'passed' : null], command)
  }
})

test('a logged call uses one branch lookup even if subsequent lookups would time out', async () => {
  let lookups = 0
  const { top, deps } = setup({ respond: argv => argv.includes('--abbrev-ref') && ++lookups > 1 ? gitTimeout : undefined })
  assert.equal(denial(await preToolUse(bash(top, 'ctest -C Debug -R A > run.log 2>&1'), deps)), undefined)
  assert.equal(ledgerRuns(deps)[0]?.logPath, abs(top, 'run.log'))
  assert.equal(lookups, 1)
})

test('a transient branch failure at the PR gate cannot expose an unstarted run to an old pass', async () => {
  let failNext = false
  const { top, deps } = setup({ respond: argv => {
    if (argv.includes('--abbrev-ref') && failNext) {
      failNext = false
      return gitTimeout
    }
    return codeChanged(argv)
  } })
  writeFileSync(join(top, 'run.log'), greenCtest)
  assert.equal(denial(await preToolUse(bash(top, 'ctest -R A > run.log'), deps)), undefined)
  failNext = true
  assert.match(denial(await preToolUse(bash(top, prCheck), deps)) ?? '', /rev-parse --abbrev-ref HEAD/)
  assert.match(denial(await preToolUse(bash(top, prCheck), deps)) ?? '', /no recorded build or test run has a known outcome/)
})

for (const [redirect, selected] of [
  ['> run.log 2> err.log', 'err.log'],
  ['| Out-File -LiteralPath run.log', 'run.log'],
  ['| Tee-Object -LiteralPath run.log', 'run.log'],
  ['| Out-File -LiteralPath:run.log', 'run.log'],
  ['| Out-File -Encoding:utf8 run.log', 'run.log'],
  ['| Out-File -Width:200 run.log', 'run.log'],
  ['| tee --append run.log', 'run.log'],
  ['| tee err.log run.log', 'run.log'],
] as const) {
  test(`cross-branch reuse freezes every output of ${redirect}`, async () => {
    let branch = 'a'
    const { top, deps } = setup({ respond: argv => argv.includes('--abbrev-ref') ? ok(branch) : codeChanged(argv) })
    assert.equal(denial(await preToolUse(bash(top, 'ctest -R A > run.log 2>&1'), deps)), undefined)
    writeFileSync(join(top, 'run.log'), redCtest)
    branch = 'b'
    assert.equal(denial(await preToolUse(bash(top, `ctest -R B ${redirect}`, { tool_use_id: 'b' }), deps)), undefined)
    writeFileSync(join(top, 'run.log'), greenCtest)
    branch = 'a'
    assert.match(denial(await preToolUse(bash(top, prCheck), deps)) ?? '', /ScopeA/)
    const ledgers = storeOf(deps, 'olo-evidence') as Record<string, EvidenceLedger>
    assert.equal(ledgers[`ledger:${top.toLowerCase()}|b`]?.runs[0]?.logPath, abs(top, selected))
  })
}

test('a failed pending reread refuses the call without poisoning the retry', async () => {
  const { top, deps } = setup()
  let reads = 0
  deps.openStore = mod => {
    const store = new RecordStore(join(deps.stateDir, mod))
    const get = store.get.bind(store)
    store.get = async key => {
      if (mod === 'olo-codex-pending' && ++reads === 2) {
        throw new Error('EIO')
      }
      return get(key)
    }
    return store
  }
  const cmd = 'ctest -R A > run.log'
  assert.match(denial(await preToolUse(bash(top, cmd), deps)) ?? '', /could not record this run.*EIO/)
  assert.equal(denial(await preToolUse(bash(top, cmd, { tool_use_id: 'retry' }), deps)), undefined)
  assert.equal(ledgerRuns(deps)[0]?.logPath, abs(top, 'run.log'))
})

test('a refused cross-branch reuse preserves the queued original until it completes', async () => {
  let branch = 'a'
  const { top, deps } = setup({ respond: argv => argv.includes('--abbrev-ref') ? ok(branch) : codeChanged(argv) })
  assert.equal(denial(await preToolUse(bash(top, 'ctest -R A > run.log'), deps)), undefined)
  const before = storeOf(deps, 'olo-evidence')
  branch = 'b'
  deps.openStore = mod => {
    const store = new RecordStore(join(deps.stateDir, mod))
    const setMany = store.setMany.bind(store)
    store.setMany = async values => {
      if ([...values.keys()].some(key => key.endsWith('|b'))) {
        throw new Error('ENOSPC')
      }
      return setMany(values)
    }
    return store
  }
  assert.match(denial(await preToolUse(bash(top, 'ctest -R B > run.log', { tool_use_id: 'b' }), deps)) ?? '', /ENOSPC/)
  assert.deepEqual(storeOf(deps, 'olo-evidence'), before)
  branch = 'a'
  writeFileSync(join(top, 'run.log'), greenCtest)
  assert.equal(denial(await preToolUse(bash(top, prCheck), deps)), undefined)
})

test('adjacent Bash combined redirects keep the same scope and append mode after digits', async () => {
  const { top, deps } = setup({ respond: codeChanged })
  await preToolUse(bash(top, 'ctest -R A > run.log'), deps)
  writeFileSync(join(top, 'run.log'), redCtest)
  assert.equal(denial(await preToolUse(bash(top, 'ctest -R A&>run.log', { tool_use_id: 'retry' }), deps)), undefined)
  writeFileSync(join(top, 'run.log'), greenCtest)
  assert.equal(denial(await preToolUse(bash(top, prCheck), deps)), undefined)
  assert.equal(loggedRuns('ctest -j4&>>run.log', top)[0]?.log, abs(top, 'run.log'))
  assert.equal(appendsToLog('ctest -j4&>>run.log'), true)
})

test('a queued secondary redirect shares its log until the call completes', async () => {
  const { top, deps } = setup({ respond: codeChanged })
  const first = bash(top, 'ctest -R B > run.log 2> err.log')
  assert.equal(denial(await preToolUse(first, deps)), undefined)
  assert.equal(denial(await preToolUse(bash(top, 'ctest -R A > run.log 2>&1', { tool_use_id: 'a' }), deps)), undefined)
  assert.equal(ledgerRuns(deps)[1]?.logPath, null)
  writeFileSync(join(top, 'run.log'), greenCtest)
  assert.match(denial(await preToolUse(bash(top, prCheck), deps)) ?? '', /no recorded build or test run has a known outcome/)
})

test('secondary redirects in the same call cannot take another run’s log even through an alias', async () => {
  const { top, deps } = setup()
  const saved = process.env.OLO_SECONDARY_LOG
  try {
    process.env.OLO_SECONDARY_LOG = 'run.log'
    const cmd = 'ctest -R A > run.log; ctest -R B > $env:OLO_SECONDARY_LOG 2> err.log'
    assert.equal(denial(await preToolUse(bash(top, cmd), deps)), undefined)
    assert.equal(ledgerRuns(deps)[0]?.logPath, null)
  } finally {
    if (saved === undefined) {
      delete process.env.OLO_SECONDARY_LOG
    } else {
      process.env.OLO_SECONDARY_LOG = saved
    }
  }
})

test('sink flags and adjacent Bash redirects select only real files', () => {
  assert.equal(isLoggedRun('ctest | Tee-Object -Variable out'), false)
  assert.equal(appendsToLog('ctest | tee --append run.log'), true)
  assert.equal(appendsToLog('ctest | Out-File run.log 2>&1 -Append'), true)
  assert.equal(appendsToLog('ctest -j4>>run.log'), true)
  assert.equal(isLoggedRun('ctest -j4>run.log'), true)
})

test('only the selected log determines append mode', async () => {
  const { top, deps } = setup({ respond: codeChanged })
  writeFileSync(join(top, 'run.log'), redCtest)
  assert.equal(denial(await preToolUse(bash(top, 'ctest -R A 2>>errors.log > run.log'), deps)), undefined)
  writeFileSync(join(top, 'run.log'), greenCtest)
  assert.equal(denial(await preToolUse(bash(top, prCheck), deps)), undefined)
  assert.equal(appendsToLog('ctest &>run.log # used to be &>>'), false)
  assert.equal(appendsToLog('ctest 2>errors.log >>run.log'), true)
  assert.equal(appendsToLog('ctest | Out-File run.log -Append'), true)
  assert.equal(appendsToLog('pwsh -Command "ctest | Out-File run.log -Append"'), true)
  assert.equal(appendsToLog('ctest | tee -a first.log > second.log'), false)
})

test('reusing a log path on branch B freezes branch A evidence on branch A (failed, unstarted, and appended)', async () => {
  const ctestPass = '100% tests passed, 0 tests failed out of 1\n'
  const ctestFail = '0% tests passed, 1 tests failed out of 1\n\nThe following tests FAILED:\n\t  1 - ScopeA (Failed)\n'
  let branch = 'feature/a'
  const { top, deps } = setup({
    respond: argv => {
      if (argv.join(' ') === 'git rev-parse --abbrev-ref HEAD') {
        return ok(`${branch}\n`)
      }
      return codeChanged(argv)
    },
  })
  const log = join(top, 'run.log')

  // 1. Branch A runs and fails in run.log; PostToolUse marks its pending record done.
  await preToolUse({ ...bash(top, 'ctest -C Debug -R A > run.log 2>&1'), tool_use_id: 'a1' }, deps)
  writeFileSync(log, ctestFail)
  await postToolUse({ ...bash(top, 'ctest -C Debug -R A > run.log 2>&1'), hook_event_name: 'PostToolUse', tool_use_id: 'a1', tool_response: '' }, deps)

  // 2. Switch to branch B, reuse run.log, and overwrite it with a pass.
  branch = 'feature/b'
  await preToolUse({ ...bash(top, 'ctest -C Debug -R B > run.log 2>&1'), tool_use_id: 'b1' }, deps)
  writeFileSync(log, ctestPass)
  await postToolUse({ ...bash(top, 'ctest -C Debug -R B > run.log 2>&1'), hook_event_name: 'PostToolUse', tool_use_id: 'b1', tool_response: '' }, deps)

  // 3. Switch back to branch A: A's failure must still block its PR, and B's ledger stays separate.
  branch = 'feature/a'
  const refusedA = denial(await preToolUse(bash(top, 'gh pr create --title t --body "All green."'), deps))
  assert.match(refusedA ?? '', /ScopeA/)
  const allLedgers = storeOf(deps, 'olo-evidence') as Record<string, EvidenceLedger>
  const ledgerA = Object.entries(allLedgers).find(([k]) => k.endsWith('|feature/a'))?.[1]
  const ledgerB = Object.entries(allLedgers).find(([k]) => k.endsWith('|feature/b'))?.[1]
  assert.equal(ledgerA?.runs.length, 1)
  assert.equal(ledgerA?.runs[0]?.logPath, null)
  assert.equal(ledgerA?.runs[0]?.captured?.state, 'failed')
  assert.equal(ledgerB?.runs.length, 1)

  // 4. Unstarted run on branch A must be marked unknown (not frozen with an older pass) when branch B reuses run.log.
  let branch2 = 'feature/a2'
  const s2 = setup({
    respond: argv => (argv.join(' ') === 'git rev-parse --abbrev-ref HEAD' ? ok(`${branch2}\n`) : codeChanged(argv)),
  })
  const log2 = join(s2.top, 'run.log')
  writeFileSync(log2, ctestPass)
  await preToolUse({ ...bash(s2.top, 'ctest -C Debug -R A > run.log 2>&1'), tool_use_id: 'a2' }, s2.deps) // never runs
  branch2 = 'feature/b2'
  await preToolUse({ ...bash(s2.top, 'ctest -C Debug -R B > run.log 2>&1'), tool_use_id: 'b2' }, s2.deps)
  const ledgers2 = storeOf(s2.deps, 'olo-evidence') as Record<string, EvidenceLedger>
  const ledgerA2 = Object.entries(ledgers2).find(([k]) => k.endsWith('|feature/a2'))?.[1]
  assert.equal(ledgerA2?.runs[0]?.logPath, null)
  assert.equal(ledgerA2?.runs[0]?.captured?.state, 'unknown')

  // 5. Appended run on branch A must be frozen from only its appended slice when branch B reuses run.log.
  let branch3 = 'feature/a3'
  const s3 = setup({
    respond: argv => (argv.join(' ') === 'git rev-parse --abbrev-ref HEAD' ? ok(`${branch3}\n`) : codeChanged(argv)),
  })
  const log3 = join(s3.top, 'run.log')
  writeFileSync(log3, ctestPass)
  await preToolUse({ ...bash(s3.top, 'ctest -C Debug -R A >> run.log 2>&1'), tool_use_id: 'a3' }, s3.deps)
  writeFileSync(log3, ctestPass + ctestFail)
  await postToolUse({ ...bash(s3.top, 'ctest -C Debug -R A >> run.log 2>&1'), hook_event_name: 'PostToolUse', tool_use_id: 'a3', tool_response: '' }, s3.deps)
  branch3 = 'feature/b3'
  await preToolUse({ ...bash(s3.top, 'ctest -C Debug -R B > run.log 2>&1'), tool_use_id: 'b3' }, s3.deps)
  writeFileSync(log3, ctestPass)
  branch3 = 'feature/a3'
  assert.match(denial(await preToolUse(bash(s3.top, 'gh pr create --title t --body "All green."'), s3.deps)) ?? '', /ScopeA/)
})

test('gh pr create fails closed on an unreadable record, unless the user approved it', async () => {
  const { top, deps } = setup()
  corruptStore(deps, 'olo-evidence')
  assert.equal(denial(await preToolUse(bash(top, 'gh pr create --title t --body b # OLO_USER_APPROVED'), deps)), undefined)
})

test('gh pr create fails closed when the record of unstarted runs cannot be read', async () => {
  const { top, deps } = setup()
  await preToolUse(bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > run.log 2>&1'), deps)
  corruptStore(deps, 'olo-codex-pending')
  assert.match(denial(await preToolUse(bash(top, 'gh pr create --title t --body b'), deps)) ?? '', /which logged runs have started could not be read/)
  assert.equal(denial(await preToolUse(bash(top, 'gh pr create --title t --body b # OLO_USER_APPROVED'), deps)), undefined)
})

test("the gate reads only this checkout's and branch's ledger and stores nothing in another", async () => {
  const { top, deps } = setup()
  const other = { runs: [{ id: 'x-0-pre-0', at: 1, kind: 'test', command: 'x', config: 'Debug', scope: 'X.*', logPath: 'run.log', captured: null }], visuals: [] }
  await new RecordStore(join(deps.stateDir, 'olo-evidence')).set('ledger:c:/elsewhere|feature/other', other)
  await preToolUse(bash(top, 'gh pr create --title t --body b'), deps)
  const store = storeOf(deps, 'olo-evidence')
  assert.deepEqual(store['ledger:c:/elsewhere|feature/other'], other)
})

test('each logged pipeline is recorded with its own log, and the unlogged run at PostToolUse', async () => {
  const { top, deps } = setup()
  const command = 'cmake --build build-cached --target OloEngine-Tests > b.log 2>&1 ; git log -1 > head.txt ; build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=Z.*'
  await preToolUse(bash(top, command), deps)
  await postToolUse({ ...bash(top, command), hook_event_name: 'PostToolUse', tool_response: 'output' }, deps)
  assert.deepEqual(ledgerRuns(deps).map(r => [r.kind, r.logPath]), [['build', abs(top, 'b.log')], ['test', null]])
})

test('every logged pipeline freezes the runs its log already backs', async () => {
  const { top, deps } = setup()
  const command = 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=A.* > a.log 2>&1 ; build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=B.* > b.log 2>&1'
  await preToolUse(bash(top, command), deps)
  writeFileSync(join(top, 'a.log'), PASSED_LOG)
  writeFileSync(join(top, 'b.log'), PASSED_LOG)
  await preToolUse({ ...bash(top, command), tool_use_id: 't2' }, deps)
  // The first call's two runs now keep the outcome their logs held, not what the rerun writes.
  assert.deepEqual(ledgerRuns(deps).map(r => [r.logPath === null, r.captured?.state ?? null]), [[true, 'passed'], [true, 'passed'], [false, null], [false, null]])
})

test('several runs in one unlogged pipeline (a build-lock wrapper) do not share its output', async () => {
  const { top, deps } = setup()
  const command = "pwsh -NoProfile -File .claude/skills/run-oloengine/build-lock.ps1 -Command 'cmake --build build-cached --target OloEngine-Tests; build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=A.*'"
  await postToolUse({ ...bash(top, command), hook_event_name: 'PostToolUse', tool_response: PASSED_LOG }, deps)
  const runs = ledgerRuns(deps)
  assert.ok(runs.length >= 2, JSON.stringify(runs))
  assert.deepEqual([...new Set(runs.map(r => r.captured))], [null])
})

test('an unlogged run beside a logged one does not take the logged run\'s output', async () => {
  const { top, deps } = setup()
  // A's output also reaches the call's response through tee; B ran only if A failed.
  const command = 'OloEngine-Tests.exe --gtest_filter=A.* | tee a.log || OloEngine-Tests.exe --gtest_filter=B.*'
  await postToolUse({ ...bash(top, command), hook_event_name: 'PostToolUse', tool_response: PASSED_LOG }, deps)
  assert.deepEqual(ledgerRuns(deps).map(r => r.captured), [null])
  // A stderr-only redirect still sends A's stdout to the response: B must not take A's passing summary.
  const { top: topErr, deps: depsErr } = setup()
  const ctestPass = '100% tests passed, 0 tests failed out of 1\n'
  await postToolUse(
    { ...bash(topErr, 'ctest -C Debug -R A 2>err.log || ctest -C Debug -R B'), hook_event_name: 'PostToolUse', tool_response: ctestPass },
    depsErr,
  )
  assert.deepEqual(ledgerRuns(depsErr).map(r => r.captured), [null])
  // A build redirected only to a file sends nothing here: the test keeps the whole output.
  const { top: top2, deps: deps2 } = setup()
  await postToolUse({ ...bash(top2, 'cmake --build build-cached --target OloEngine-Tests > build.log 2>&1 ; OloEngine-Tests.exe --gtest_filter=X.*'), hook_event_name: 'PostToolUse', tool_response: PASSED_LOG }, deps2)
  assert.equal(ledgerRuns(deps2).at(-1)?.captured?.state, 'passed')
})

test('a quoted redirect target with spaces gets its absolute path; repeating its basename elsewhere fails closed', async () => {
  const { top, deps } = setup({ respond: codeChanged })
  // loggedRuns replaces only the redirect target span, never the trailing comment text.
  const repeated = 'ctest -C Debug > "run results.log" # keep run results.log'
  const parsed = loggedRuns(repeated, top)
  assert.equal(parsed[0]?.log, abs(top, 'run results.log'))
  assert.match(parsed[0]?.pipeline ?? '', /# keep run results\.log$/)
  // With a non-repeating comment, the run stays attributable and passes at PR time from any directory.
  await preToolUse(bash(top, 'ctest -C Debug > "run results.log" # keep output'), deps)
  assert.deepEqual(ledgerRuns(deps).map(r => r.logPath), [abs(top, 'run results.log')])
  writeFileSync(join(top, 'run results.log'), '100% tests passed, 0 tests failed out of 1\n')
  mkdirSync(join(top, 'sub'))
  assert.equal(denial(await preToolUse(bash(join(top, 'sub'), 'gh pr create --title t --body "Tests pass."'), deps)), undefined)
  // Repeating the basename anywhere in the call's command text fails closed (in cmd.exe `#` is not a comment).
  const { top: top2, deps: deps2 } = setup({ respond: codeChanged })
  await preToolUse(bash(top2, repeated), deps2)
  assert.deepEqual(ledgerRuns(deps2).map(r => [r.logPath, r.captured?.state]), [[null, 'unknown']])
})

test('pending-record cleanup keeps a snapshot while a ledger run still depends on it', async () => {
  const { top, deps, advance } = setup({ respond: codeChanged })
  const log = join(top, 'run.log')
  writeFileSync(log, PASSED_LOG)
  const yesterday = new Date(Date.now() - 24 * 60 * 60 * 1000)
  utimesSync(log, yesterday, yesterday)
  // Declined rerun on an existing passing log: log stays unchanged.
  await preToolUse({ ...bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > run.log 2>&1'), tool_use_id: 'declined' }, deps)
  // Over 7 days later, an unrelated logged run triggers pending cleanup.
  advance(8 * 24 * 60 * 60 * 1000)
  await preToolUse({ ...bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=Other.* > other.log 2>&1'), tool_use_id: 'other' }, deps)
  writeFileSync(join(top, 'other.log'), PASSED_LOG)
  // The declined rerun must still be unknown at the PR gate, never credited with the old pass.
  const out = denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps))
  assert.match(out ?? '', /X\.\*.*no known outcome/)
})

test('an appended log is judged only from the current run\'s appended output', async () => {
  const { top, deps } = setup({ respond: codeChanged })
  const log = join(top, 'run.log')
  const ctestPass = '100% tests passed, 0 tests failed out of 1\n'
  const ctestFail = '0% tests passed, 1 tests failed out of 1\n\nThe following tests FAILED:\n\t  1 - Suite.B (Failed)\n'
  // Call 1 passes and writes run.log.
  await preToolUse({ ...bash(top, 'ctest -C Debug -R A > run.log 2>&1'), tool_use_id: 'a' }, deps)
  writeFileSync(log, ctestPass)
  await postToolUse({ ...bash(top, 'ctest -C Debug -R A > run.log 2>&1'), hook_event_name: 'PostToolUse', tool_response: '', tool_use_id: 'a' }, deps)
  // Call 2 appends a failing summary to the same log.
  await preToolUse({ ...bash(top, 'ctest -C Debug -R B >> run.log 2>&1'), tool_use_id: 'b' }, deps)
  writeFileSync(log, ctestPass + ctestFail)
  // The PR gate must see B as failed, not passed from A's summary at the top of run.log.
  const refused = denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps))
  assert.match(refused ?? '', /Suite\.B/)
  // Freezing B when Call 3 writes to run.log must also freeze B as failed, not passed.
  await preToolUse({ ...bash(top, 'ctest -C Debug -R C > run.log 2>&1'), tool_use_id: 'c' }, deps)
  assert.deepEqual(ledgerRuns(deps).map(r => [r.logPath === null, r.captured?.state ?? null]), [[true, 'passed'], [true, 'failed'], [false, null]])
})

test('same-call same-kind appends or rewritten appended prefixes stay unknown and ask for a separate log', async () => {
  const { top, deps } = setup({ respond: codeChanged })
  // Two test runs in one call appending to one log: neither output range can be attributed.
  await preToolUse({ ...bash(top, 'ctest -C Debug -R A > combo.log 2>&1 ; ctest -C Debug -R B >> combo.log 2>&1'), tool_use_id: 'combo' }, deps)
  assert.deepEqual(ledgerRuns(deps).map(r => [r.logPath === null, r.captured?.state ?? null]), [[true, 'unknown'], [true, 'unknown']])
  // Rewriting/truncating an appended log's prefix leaves the appended run unknown.
  const { top: top2, deps: deps2 } = setup({ respond: codeChanged })
  const log2 = join(top2, 'append.log')
  const ctestPass = '100% tests passed, 0 tests failed out of 1\n'
  writeFileSync(log2, `${ctestPass}extra padding so prefix is longer than replacement\n`)
  await preToolUse({ ...bash(top2, 'ctest -C Debug -R B >> append.log 2>&1'), tool_use_id: 'b' }, deps2)
  writeFileSync(log2, ctestPass) // shrank / replaced instead of appended
  const refused = denial(await preToolUse(bash(top2, 'gh pr create --title t --body "Tests pass."'), deps2))
  assert.match(refused ?? '', /no recorded build or test run has a known outcome/)
})

test('any multi-run combination sharing one log in one call is unattributable (NEVER SPLIT)', async () => {
  const { top, deps } = setup({ respond: codeChanged })
  const log = join(top, 'run.log')
  const ctestPass = '100% tests passed, 0 tests failed out of 1\n'
  const ctestFail = '0% tests passed, 1 tests failed out of 1\n\nThe following tests FAILED:\n\t  1 - Suite.B (Failed)\n'
  // Build writes run.log, CTest A overwrites it, CTest B appends to it: all three share run.log.
  const cmd =
    'cmake --build build-cached --target OloEngine-Tests > run.log 2>&1 ; ' +
    'ctest -C Debug -R A > run.log 2>&1 ; ' +
    'ctest -C Debug -R B >> run.log 2>&1'
  await preToolUse({ ...bash(top, cmd), tool_use_id: 'overwrite-append' }, deps)
  writeFileSync(log, ctestPass + ctestFail)
  assert.deepEqual(
    ledgerRuns(deps).map(r => [r.kind, r.logPath === null, r.captured?.state ?? null]),
    [['build', true, 'unknown'], ['test', true, 'unknown'], ['test', true, 'unknown']],
  )
  assert.match(ledgerRuns(deps)[0]?.captured?.detail ?? '', /own log/)
  assert.match(ledgerRuns(deps)[1]?.captured?.detail ?? '', /own log/)
  assert.match(ledgerRuns(deps)[2]?.captured?.detail ?? '', /own log/)
  // Neither CTest run may inherit A's passing summary from run.log.
  const refused = denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps))
  assert.match(refused ?? '', /no recorded build or test run has a known outcome/)

  // Wrapped single pipeline with two same-kind runs redirected to one log also stays unknown.
  const { top: top2, deps: deps2 } = setup({ respond: codeChanged })
  await preToolUse({ ...bash(top2, 'pwsh -Command "ctest -C Debug -R A; ctest -C Debug -R B" > wrapped.log 2>&1'), tool_use_id: 'wrap' }, deps2)
  writeFileSync(join(top2, 'wrapped.log'), ctestPass + ctestFail)
  assert.deepEqual(
    ledgerRuns(deps2).map(r => [r.logPath === null, r.captured?.state ?? null]),
    [[true, 'unknown'], [true, 'unknown']],
  )
  assert.match(ledgerRuns(deps2)[0]?.captured?.detail ?? '', /own log/)
  assert.match(ledgerRuns(deps2)[1]?.captured?.detail ?? '', /own log/)

  // Even when a build overwrites a test and a second test appends, NEVER SPLIT marks all three unknown.
  const { top: top3, deps: deps3 } = setup()
  const mixedKinds =
    'ctest -C Debug -R A > run.log 2>&1 ; ' +
    'cmake --build build-cached --target OloEngine-Tests > run.log 2>&1 ; ' +
    'ctest -C Debug -R B >> run.log 2>&1'
  await preToolUse({ ...bash(top3, mixedKinds), tool_use_id: 'diff-kinds' }, deps3)
  assert.deepEqual(
    ledgerRuns(deps3).map(r => [r.kind, r.logPath === null, r.captured?.state ?? null]),
    [['test', true, 'unknown'], ['build', true, 'unknown'], ['test', true, 'unknown']],
  )
})

test('conditional overwrites behind || or && do not split same-call log groups', async () => {
  const ctestPass = '100% tests passed, 0 tests failed out of 1\n'
  const ctestFail = '0% tests passed, 1 tests failed out of 1\n\nThe following tests FAILED:\n\t  1 - Suite.B (Failed)\n'

  // || branch: if A passes, the build overwrite is skipped and B appends to A's output.
  const { top, deps } = setup({ respond: codeChanged })
  const cmdOr =
    'ctest -C Debug -R A > run.log 2>&1 || ' +
    "pwsh -File .claude/skills/run-oloengine/build-lock.ps1 -Command 'cmake --build build-cached --parallel 2' > run.log 2>&1 ; " +
    'ctest -C Debug -R B >> run.log 2>&1'
  await preToolUse({ ...bash(top, cmdOr), tool_use_id: 'cond-or' }, deps)
  writeFileSync(join(top, 'run.log'), ctestPass + ctestFail)
  assert.deepEqual(
    ledgerRuns(deps).map(r => [r.kind, r.logPath === null, r.captured?.state ?? null]),
    [['test', true, 'unknown'], ['build', true, 'unknown'], ['test', true, 'unknown']],
  )
  assert.match(ledgerRuns(deps)[0]?.captured?.detail ?? '', /own log/)
  assert.match(ledgerRuns(deps)[2]?.captured?.detail ?? '', /own log/)
  const refusedOr = denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps))
  assert.match(refusedOr ?? '', /no recorded build or test run has a known outcome/)

  // && branch: if the guard before && fails, the build overwrite is skipped and B appends to A's output.
  const { top: topAnd, deps: depsAnd } = setup({ respond: codeChanged })
  const cmdAnd =
    'ctest -C Debug -R A > run.log 2>&1 ; ' +
    "false && pwsh -File .claude/skills/run-oloengine/build-lock.ps1 -Command 'cmake --build build-cached --parallel 2' > run.log 2>&1 ; " +
    'ctest -C Debug -R B >> run.log 2>&1'
  await preToolUse({ ...bash(topAnd, cmdAnd), tool_use_id: 'cond-and' }, depsAnd)
  writeFileSync(join(topAnd, 'run.log'), ctestPass + ctestFail)
  assert.deepEqual(
    ledgerRuns(depsAnd).map(r => [r.kind, r.logPath === null, r.captured?.state ?? null]),
    [['test', true, 'unknown'], ['build', true, 'unknown'], ['test', true, 'unknown']],
  )
  const refusedAnd = denial(await preToolUse(bash(topAnd, 'gh pr create --title t --body "Tests pass."'), depsAnd))
  assert.match(refusedAnd ?? '', /no recorded build or test run has a known outcome/)

  // Same-kind conditional overwrite: if A passes and B is skipped, B must not inherit A's pass.
  const { top: topSame, deps: depsSame } = setup({ respond: codeChanged })
  await preToolUse({ ...bash(topSame, 'ctest -C Debug -R A > run.log 2>&1 || ctest -C Debug -R B > run.log 2>&1'), tool_use_id: 'cond-same' }, depsSame)
  writeFileSync(join(topSame, 'run.log'), ctestPass)
  assert.deepEqual(
    ledgerRuns(depsSame).map(r => [r.logPath === null, r.captured?.state ?? null]),
    [[true, 'unknown'], [true, 'unknown']],
  )
  const refusedSame = denial(await preToolUse(bash(topSame, 'gh pr create --title t --body "Tests pass."'), depsSame))
  assert.match(refusedSame ?? '', /no recorded build or test run has a known outcome/)

  // Pre-existing log + conditional overwrite + append of another kind (after or before): if the
  // conditional run is skipped, the append changes mtime/size without wiping the older log, so the
  // conditional run must stay unknown rather than inheriting the earlier call's pass.
  const { top: topPre, deps: depsPre } = setup({ respond: codeChanged })
  writeFileSync(join(topPre, 'run.log'), ctestPass)
  const cmdPre = 'false && ctest -C Debug -R B > run.log 2>&1 ; cmake --build build-cached --target OloEngine-Tests >> run.log 2>&1'
  await preToolUse({ ...bash(topPre, cmdPre), tool_use_id: 'cond-pre' }, depsPre)
  writeFileSync(join(topPre, 'run.log'), `${ctestPass}[build-lock] released\n`)
  assert.deepEqual(
    ledgerRuns(depsPre).map(r => [r.kind, r.logPath === null, r.captured?.state ?? null]),
    [['test', true, 'unknown'], ['build', true, 'unknown']],
  )

  const { top: topPreBefore, deps: depsPreBefore } = setup({ respond: codeChanged })
  writeFileSync(join(topPreBefore, 'run.log'), ctestPass)
  const cmdPreBefore = 'cmake --build build-cached --target OloEngine-Tests >> run.log 2>&1 ; false && ctest -C Debug -R B > run.log 2>&1'
  await preToolUse({ ...bash(topPreBefore, cmdPreBefore), tool_use_id: 'cond-pre-before' }, depsPreBefore)
  writeFileSync(join(topPreBefore, 'run.log'), `${ctestPass}[build-lock] released\n`)
  assert.deepEqual(
    ledgerRuns(depsPreBefore).map(r => [r.kind, r.logPath === null, r.captured?.state ?? null]),
    [['build', true, 'unknown'], ['test', true, 'unknown']],
  )

  // Conditional subshell group behind ||: an overwrite inside `(echo ...; build > run.log)` stays
  // conditional and fails closed for every shared-log run in the call.
  const { top: topGrp, deps: depsGrp } = setup({ respond: codeChanged })
  const cmdGrp =
    'ctest -C Debug -R A > run.log 2>&1 || ' +
    '(echo fallback ; cmake --build build-cached --target OloEngine-Tests > run.log 2>&1) ; ' +
    'ctest -C Debug -R B >> run.log 2>&1'
  await preToolUse({ ...bash(topGrp, cmdGrp), tool_use_id: 'cond-grp' }, depsGrp)
  writeFileSync(join(topGrp, 'run.log'), ctestPass + ctestFail)
  assert.deepEqual(
    ledgerRuns(depsGrp).map(r => [r.kind, r.logPath === null, r.captured?.state ?? null]),
    [['test', true, 'unknown'], ['build', true, 'unknown'], ['test', true, 'unknown']],
  )
})

test('shared-log attribution fails closed on non-plain control flow and non-invocation writes across bash, pwsh, and cmd', async () => {
  const ctestPass = '100% tests passed, 0 tests failed out of 1\n'

  const assertFailsClosed = async (id: string, command: string, seedPreExistingLog = false, postLog = ctestPass) => {
    const { top, deps } = setup({ respond: codeChanged })
    if (seedPreExistingLog) {
      writeFileSync(join(top, 'run.log'), ctestPass)
    }
    await preToolUse({ ...bash(top, command), tool_use_id: id }, deps)
    writeFileSync(join(top, 'run.log'), postLog)
    const runs = ledgerRuns(deps)
    assert.ok(runs.length >= 1, `${id}: expected at least one recorded run`)
    for (const r of runs) {
      assert.equal(r.logPath, null, `${id}: expected logPath=null for ${r.kind}`)
      assert.equal(r.captured?.state, 'unknown', `${id}: expected unknown state for ${r.kind}`)
      assert.match(r.captured?.detail ?? '', /own log/, `${id}: expected UNATTRIBUTABLE_SAME_LOG detail`)
    }
    const refused = denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps))
    assert.match(refused ?? '', /no recorded build or test run has a known outcome/, `${id}: PR gate must refuse`)
  }

  // (1) PowerShell try/catch, } else {, elseif, and Allman-style blocks
  await assertFailsClosed('pwsh-try-catch-inline', 'ctest -R A > run.log 2>&1 ; try { echo ok } catch { ctest -R B > run.log 2>&1 }')
  await assertFailsClosed(
    'pwsh-try-catch-multi',
    'ctest -C Debug -R A > run.log 2>&1 ; try { echo ok } catch { echo err ; ctest -C Debug -R B > run.log 2>&1 ; echo done }',
  )
  await assertFailsClosed(
    'pwsh-if-else',
    'ctest -C Debug -R A > run.log 2>&1\nif ($true) {\n  echo ok\n} else {\n  ctest -C Debug -R B > run.log 2>&1\n}',
  )
  await assertFailsClosed(
    'pwsh-elseif',
    'ctest -C Debug -R A > run.log 2>&1 ; if ($true) { echo ok } elseif ($false) { echo skip ; ctest -C Debug -R B > run.log 2>&1 }',
  )
  await assertFailsClosed(
    'pwsh-allman',
    'ctest -C Debug -R A > run.log 2>&1\nif ($false)\n{\n  ctest -C Debug -R B > run.log 2>&1\n}',
  )
  await assertFailsClosed(
    'pwsh-wrapped',
    'pwsh -Command "ctest -C Debug -R A > run.log 2>&1 ; if ($false) { echo skip ; ctest -C Debug -R B > run.log 2>&1 }"',
  )

  // (2) Bash keyword blocks without braces (if/then/fi, while/do/done), multiline &&/||/&, and errexit shell flags
  await assertFailsClosed('bash-if-inline', 'ctest -R A > run.log 2>&1 ; if false; then ctest -R B > run.log 2>&1; fi')
  await assertFailsClosed('bash-if-multi', 'ctest -C Debug -R A > run.log 2>&1 ; if false; then echo skip; ctest -C Debug -R B > run.log 2>&1; fi')
  await assertFailsClosed('bash-while', 'ctest -C Debug -R A > run.log 2>&1 ; while false; do echo skip; ctest -C Debug -R B > run.log 2>&1; done')
  await assertFailsClosed(
    'bash-wrapped',
    "bash -c 'ctest -C Debug -R A > run.log 2>&1 ; if false; then ctest -C Debug -R B > run.log 2>&1; fi'",
  )
  await assertFailsClosed(
    'multiline-and',
    'false &&\ncmake --build build-cached --target OloEngine-Tests > run.log 2>&1\nctest -C Debug -R A >> run.log 2>&1',
    true,
    `[build-lock] released\n${ctestPass}`,
  )
  await assertFailsClosed(
    'multiline-bg',
    'ctest -C Debug -R A > run.log 2>&1 &\nctest -C Debug -R B > run.log 2>&1',
  )
  await assertFailsClosed(
    'bash-errexit',
    "bash -ec 'cmake --build build-cached --target OloEngine-Tests > run.log 2>&1 ; ctest -C Debug -R A >> run.log 2>&1'",
    true,
    `[build-lock] released\n${ctestPass}`,
  )
  await assertFailsClosed(
    'bash-o-errexit',
    "bash -o errexit -c 'cmake --build build-cached --target OloEngine-Tests > run.log 2>&1 ; ctest -C Debug -R A >> run.log 2>&1'",
    true,
    `[build-lock] released\n${ctestPass}`,
  )

  // (3) Non-invocation writes/appends/touches and secondary redirects to the same log (pre-existing passing log)
  await assertFailsClosed('non-inv-append', 'false && ctest -R B > run.log 2>&1 ; echo done >> run.log', true, `${ctestPass}done\n`)
  await assertFailsClosed('non-inv-clobber', 'false && ctest -R B > run.log 2>&1 ; echo done >| run.log', true, `${ctestPass}done\n`)
  await assertFailsClosed('non-inv-tee', 'false && ctest -R B > run.log 2>&1 ; echo done | tee -a run.log', true, `${ctestPass}done\n`)
  await assertFailsClosed('non-inv-add-content', 'false && ctest -R B > run.log 2>&1 ; Add-Content run.log done', true, `${ctestPass}done\n`)
  await assertFailsClosed('non-inv-touch', 'false && ctest -R B > run.log 2>&1 ; touch run.log', true, `${ctestPass}touched\n`)

  // Secondary redirect from another invocation pipeline writing to the first run's log fails closed for that log.
  const { top: topSec, deps: depsSec } = setup({ respond: codeChanged })
  writeFileSync(join(topSec, 'run.log'), ctestPass)
  await preToolUse(
    { ...bash(topSec, 'false && ctest -C Debug -R B > run.log 2>&1 ; ctest -C Debug -R C 2>> run.log > other.log'), tool_use_id: 'sec-redir' },
    depsSec,
  )
  writeFileSync(join(topSec, 'run.log'), `${ctestPass}stderr\n`)
  assert.deepEqual(
    ledgerRuns(depsSec).map(r => [r.logPath === null, r.captured?.state ?? null]),
    [[true, 'unknown'], [false, null]],
  )
  assert.match(ledgerRuns(depsSec)[0]?.captured?.detail ?? '', /own log/)

  // (4) Windows cmd control flow (&, if, cmd /c)
  await assertFailsClosed('cmd-if-inline', 'ctest -C Debug -R A > run.log 2>&1 & if 1==0 ctest -C Debug -R B > run.log 2>&1')
  await assertFailsClosed('cmd-wrapped-if', 'cmd /c "ctest -C Debug -R A > run.log 2>&1 & if 1==0 ctest -C Debug -R B > run.log 2>&1"')
  await assertFailsClosed(
    'cmd-wrapped-multi',
    'cmd /c "ctest -C Debug -R A > run.log 2>&1 & if 1==0 (echo skip & ctest -C Debug -R B > run.log 2>&1)"',
  )

  // Under NEVER SPLIT:
  // (a) Plain top-level newline sequence sharing run.log also fails closed for every run.
  const { top: topNl, deps: depsNl } = setup({ respond: codeChanged })
  const nlCmd =
    'ctest -C Debug -R A > run.log 2>&1\n' +
    'cmake --build build-cached --target OloEngine-Tests > run.log 2>&1\n' +
    'ctest -C Debug -R B >> run.log 2>&1'
  await preToolUse({ ...bash(topNl, nlCmd), tool_use_id: 'plain-nl' }, depsNl)
  assert.deepEqual(
    ledgerRuns(depsNl).map(r => [r.kind, r.logPath === null, r.captured?.state ?? null]),
    [['test', true, 'unknown'], ['build', true, 'unknown'], ['test', true, 'unknown']],
  )

  // (b) Conditional call where each run uses its own distinct log stays attributable.
  const { top: topSep, deps: depsSep } = setup({ respond: codeChanged })
  await preToolUse(
    { ...bash(topSep, 'cmake --build build-cached --target OloEngine-Tests > build.log 2>&1 && ctest -C Debug -R A > test.log 2>&1'), tool_use_id: 'cond-sep' },
    depsSep,
  )
  assert.deepEqual(
    ledgerRuns(depsSep).map(r => [r.kind, r.logPath, r.captured]),
    [['build', abs(topSep, 'build.log'), null], ['test', abs(topSep, 'test.log'), null]],
  )

  // (c) Mentioning the log basename anywhere else in the call (even tail) fails closed.
  const { top: topRead, deps: depsRead } = setup({ respond: codeChanged })
  await preToolUse({ ...bash(topRead, 'ctest -C Debug -R A > run.log 2>&1 ; tail -n 20 run.log'), tool_use_id: 'plain-read' }, depsRead)
  assert.deepEqual(
    ledgerRuns(depsRead).map(r => [r.kind, r.logPath === null, r.captured?.state ?? null]),
    [['test', true, 'unknown']],
  )
})

test('NEVER SPLIT: review-2045c bypasses fail closed and distinct single-use logs stay attributable', async () => {
  const ctestPass = '100% tests passed, 0 tests failed out of 1\n'

  const assertUnattributable = async (id: string, command: string, seedPreExistingLog = true) => {
    const { top, deps } = setup({ respond: codeChanged })
    if (seedPreExistingLog) {
      writeFileSync(join(top, 'run.log'), ctestPass)
    }
    await preToolUse({ ...bash(top, command), tool_use_id: id }, deps)
    writeFileSync(join(top, 'run.log'), ctestPass)
    const runs = ledgerRuns(deps)
    assert.ok(runs.length >= 1, `${id}: expected at least one recorded run`)
    for (const r of runs) {
      assert.equal(r.logPath, null, `${id}: expected logPath=null for ${r.kind}`)
      assert.equal(r.captured?.state, 'unknown', `${id}: expected unknown state for ${r.kind}`)
      assert.match(r.captured?.detail ?? '', /own log/, `${id}: expected UNATTRIBUTABLE_SAME_LOG detail`)
    }
    const refused = denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps))
    assert.match(refused ?? '', /no recorded build or test run has a known outcome/, `${id}: PR gate must refuse`)
  }

  // Finding 1: PowerShell terminating errors and scoped / Set-Variable ErrorActionPreference
  await assertUnattributable('r2045c-1a-ea-stop', 'ctest --test-dir a > run.log; Write-Error stop -ErrorAction Stop; ctest --test-dir b > run.log')
  await assertUnattributable('r2045c-1b-global-eap', "$global:ErrorActionPreference = 'Stop'; ctest --test-dir a > run.log; Get-Item nonexistent; ctest --test-dir b > run.log")
  await assertUnattributable('r2045c-1c-set-var-eap', 'Set-Variable ErrorActionPreference Stop; ctest --test-dir a > run.log; Write-Error stop; ctest --test-dir b > run.log')

  // Finding 2: Double-quoted ${var:?msg} parameter expansion
  await assertUnattributable('r2045c-2-param-abort', 'ctest --test-dir a > run.log; echo "${UNSET:?abort}"; ctest --test-dir b > run.log')

  // Finding 3: bash builtin prefix and PowerShell module-qualified cmdlets
  await assertUnattributable('r2045c-3a-builtin-set-e', 'builtin set -e; ctest --test-dir a > run.log; false; ctest --test-dir b > run.log')
  await assertUnattributable('r2045c-3b-pwsh-module-iex', 'ctest --test-dir a > run.log; Microsoft.PowerShell.Utility\\Invoke-Expression "exit 0"; ctest --test-dir b > run.log')

  // Finding 4: combined -xo errexit, -u/nounset, SHELLOPTS=errexit, and multi-invocation wrapped pipelines
  await assertUnattributable('r2045c-4a-bash-xo-errexit', "bash -xo errexit -c 'ctest --test-dir build; false; cmake --build build' > run.log")
  await assertUnattributable('r2045c-4b-bash-u', "bash -u -c 'ctest --test-dir build; echo $UNSET; cmake --build build' > run.log")
  await assertUnattributable('r2045c-4c-shellopts', "SHELLOPTS=errexit bash -c 'ctest --test-dir build; false; cmake --build build' > run.log")

  // Finding 5: cd / pushd / Set-Location in the same call
  await assertUnattributable('r2045c-5a-cd-two-runs', 'cd sub; ctest --test-dir ../a > ../run.log; cd ..; false && ctest --test-dir b > run.log')
  await assertUnattributable('r2045c-5b-cd-other-write', 'ctest --test-dir a > run.log; cd sub; echo fake > ../run.log')
  await assertUnattributable('r2045c-5c-cd-single-run', 'cd sub; ctest --test-dir ../a > run.log')
  await assertUnattributable('r2045c-5d-pushd', 'pushd sub && ctest --test-dir ../a > run.log')
  await assertUnattributable('r2045c-5e-set-location', 'Set-Location sub; ctest --test-dir ../a > run.log')

  // Finding 6: another write to the same log in the same | pipeline
  await assertUnattributable('r2045c-6a-pipe-redir', 'ctest --test-dir a > run.log | echo "[  PASSED  ] 1 test." > run.log')
  await assertUnattributable('r2045c-6b-pipe-cp', 'ctest --test-dir a > run.log | cp fake.log run.log')

  // Finding 7: partially-quoted redirect targets and backslash-escaped basenames
  await assertUnattributable('r2045c-7a-partial-quote', 'ctest --test-dir a > run.log; echo "[  PASSED  ] 1 test." > "run".log', true)
  await assertUnattributable('r2045c-7b-dir-quote', 'echo "[  PASSED  ] 1 test." > ./"run.log"; false && ctest --test-dir a > run.log', true)
  await assertUnattributable('r2045c-7c-backslash-escape', 'ctest --test-dir a > run.log; echo "[  PASSED  ] 1 test." > run\\.log', true)

  // Finding 8: PowerShell colon-form path flags and positional paths after unrecognised flags
  await assertUnattributable('r2045c-8a-tee-colon', 'ctest --test-dir a > run.log; echo fake | tee -FilePath:run.log', true)
  await assertUnattributable('r2045c-8b-outfile-ea', 'ctest --test-dir a > run.log; echo fake | Out-File -ErrorAction SilentlyContinue run.log', true)
  await assertUnattributable('r2045c-8c-copy-item-colon', 'ctest --test-dir a > run.log; Copy-Item fake.log -Destination:run.log', true)

  // Extra edge cases: env -C / env -S / pwsh -enc / pwsh -ExecutionPolicy Bypass -wd / nested try {cd} / env-var log alias across shells
  await assertUnattributable('extra-env-chdir', 'env -u FOO -C sub ctest --test-dir a > run.log')
  await assertUnattributable('extra-env-split-chdir', "env -S'-C sub ctest --test-dir a > run.log'")
  await assertUnattributable('extra-pwsh-enc', 'ctest --test-dir a > run.log; pwsh -enc ZQBjAGgAbwAgAGgAaQA=')
  await assertUnattributable('extra-pwsh-ep-wd', 'pwsh -ExecutionPolicy Bypass -wd sub -Command "ctest --test-dir a > run.log"')
  await assertUnattributable('extra-pwsh-try-cd', 'pwsh -Command "try {cd sub} catch {}; ctest --test-dir a > run.log"')
  const savedLogVar = process.env.OLO_TEST_LOG_VAR
  try {
    const { top: topEnv, deps: depsEnv } = setup({ respond: codeChanged })
    process.env.OLO_TEST_LOG_VAR = join(topEnv, 'run.log')
    await preToolUse({ ...bash(topEnv, 'ctest --test-dir a > $env:OLO_TEST_LOG_VAR; cmd /c "echo fake > %OLO_TEST_LOG_VAR%"'), tool_use_id: 'extra-env-alias' }, depsEnv)
    assert.deepEqual(ledgerRuns(depsEnv).map(r => [r.logPath, r.captured?.state]), [[null, 'unknown']])
  } finally {
    if (savedLogVar === undefined) {
      delete process.env.OLO_TEST_LOG_VAR
    } else {
      process.env.OLO_TEST_LOG_VAR = savedLogVar
    }
  }

  // Negative controls:
  // (a) Single test run to a.log stays attributable.
  const { top: topSingle, deps: depsSingle } = setup({ respond: codeChanged })
  await preToolUse({ ...bash(topSingle, 'ctest -C Debug -R A > a.log 2>&1'), tool_use_id: 'single-a' }, depsSingle)
  assert.deepEqual(
    ledgerRuns(depsSingle).map(r => [r.kind, r.logPath, r.captured]),
    [['test', abs(topSingle, 'a.log'), null]],
  )
  writeFileSync(join(topSingle, 'a.log'), ctestPass)
  assert.equal(denial(await preToolUse(bash(topSingle, 'gh pr create --title t --body "Tests pass."'), depsSingle)), undefined)

  // (b) Test run to a.log followed by a build run to b.log stay attributable.
  const { top: topPair, deps: depsPair } = setup({ respond: codeChanged })
  await preToolUse(
    { ...bash(topPair, 'ctest -C Debug -R A > a.log 2>&1 ; cmake --build build-cached --target OloEngine-Tests > b.log 2>&1'), tool_use_id: 'pair-ab' },
    depsPair,
  )
  assert.deepEqual(
    ledgerRuns(depsPair).map(r => [r.kind, r.logPath, r.captured]),
    [['test', abs(topPair, 'a.log'), null], ['build', abs(topPair, 'b.log'), null]],
  )

  // (c) Distinct basenames where one is a suffix of another (a.log vs extra.log) stay attributable.
  const { top: topSuffix, deps: depsSuffix } = setup({ respond: codeChanged })
  await preToolUse(
    { ...bash(topSuffix, 'ctest -C Debug -R A > a.log 2>&1 ; cmake --build build-cached --target OloEngine-Tests > extra.log 2>&1'), tool_use_id: 'pair-suffix' },
    depsSuffix,
  )
  assert.deepEqual(
    ledgerRuns(depsSuffix).map(r => [r.kind, r.logPath, r.captured]),
    [['test', abs(topSuffix, 'a.log'), null], ['build', abs(topSuffix, 'extra.log'), null]],
  )

  // (d) Inner `-E` flag after `pwsh -Command` belongs to ctest, not `pwsh -EncodedCommand`, so it stays attributable.
  const { top: topPwshE, deps: depsPwshE } = setup({ respond: codeChanged })
  await preToolUse({ ...bash(topPwshE, 'pwsh -NoProfile -Command ctest -C Debug -E Flaky > a.log 2>&1'), tool_use_id: 'pwsh-ctest-e' }, depsPwshE)
  assert.deepEqual(
    ledgerRuns(depsPwshE).map(r => [r.kind, r.logPath, r.captured]),
    [['test', abs(topPwshE, 'a.log'), null]],
  )
})

test('NEVER SPLIT: review-2045d findings fail closed and legitimate single runs stay attributable', async () => {
  const ctestPass = '100% tests passed, 0 tests failed out of 1\n'

  const assertUnattributable = async (id: string, command: string, logName = 'run.log', seedLog = true) => {
    const { top, deps } = setup({ respond: codeChanged })
    if (seedLog) {
      writeFileSync(join(top, logName), ctestPass)
    }
    await preToolUse({ ...bash(top, command), tool_use_id: id }, deps)
    writeFileSync(join(top, logName), ctestPass)
    const runs = ledgerRuns(deps)
    assert.ok(runs.length >= 1, `${id}: expected at least one recorded run`)
    for (const r of runs) {
      assert.equal(r.logPath, null, `${id}: expected logPath=null for ${r.kind}`)
      assert.equal(r.captured?.state, 'unknown', `${id}: expected unknown state for ${r.kind}`)
      assert.match(r.captured?.detail ?? '', /own log/, `${id}: expected UNATTRIBUTABLE_SAME_LOG detail`)
    }
    const refused = denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps))
    assert.match(refused ?? '', /no recorded build or test run has a known outcome/, `${id}: PR gate must refuse`)
  }

  const assertAttributable = async (id: string, command: string, expectedLogs: Array<['build' | 'test', string]>) => {
    const { top, deps } = setup({ respond: codeChanged })
    await preToolUse({ ...bash(top, command), tool_use_id: id }, deps)
    assert.deepEqual(
      ledgerRuns(deps).map(r => [r.kind, r.logPath, r.captured]),
      expectedLogs.map(([kind, rel]) => [kind, abs(top, rel), null]),
      `${id}: expected attributable run(s)`,
    )
    for (const [kind, rel] of expectedLogs) {
      writeFileSync(join(top, rel), kind === 'build' ? '[build-lock] released (pid=1)\n' : ctestPass)
    }
    assert.equal(denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps)), undefined, `${id}: PR gate must allow`)
  }

  // Finding 2: Multi-statement wrapped shells (and non-sink piped writers) sharing one outer redirect.
  await assertUnattributable('r2045d-2a-bash-multi', 'bash -c \'false && ctest -C Debug -R A; echo "100% tests passed, 0 tests failed out of 1"\' > run.log 2>&1')
  await assertUnattributable('r2045d-2b-pwsh-multi', 'pwsh -Command "ctest -C Debug -R A; Write-Output \'100% tests passed, 0 tests failed out of 1\'" > run.log 2>&1')
  await assertUnattributable('r2045d-2c-cmd-multi', 'cmd /c "ctest -C Debug -R A & echo 100% tests passed, 0 tests failed out of 1" > run.log 2>&1')
  await assertUnattributable('r2045d-2d-pipe-echo', 'ctest -C Debug -R A | echo "100% tests passed, 0 tests failed out of 1" > run.log 2>&1')
  // PowerShell `if ($false) { ctest ... }; Write-Output ...`: PR gate must refuse (no passing run recorded).
  {
    const { top, deps } = setup({ respond: codeChanged })
    await preToolUse(
      { ...bash(top, 'pwsh -Command "if (`$false) { ctest -C Debug -R A }; Write-Output \'100% tests passed, 0 tests failed out of 1\'" > run.log 2>&1'), tool_use_id: 'r2045d-2e-pwsh-if' },
      deps,
    )
    writeFileSync(join(top, 'run.log'), ctestPass)
    assert.notEqual(denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps)), undefined)
  }

  // Finding 3: cmd.exe `^` escape and unresolved non-invocation redirects.
  await assertUnattributable(
    'r2045d-3a-cmd-caret',
    'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > run.log 2>&1 ; cmd /c "echo [  PASSED  ] 1 test. > r^un.log"',
  )
  await assertUnattributable(
    'r2045d-3b-unresolved-non-inv',
    'p=run; ctest -C Debug -R A > run.log 2>&1 ; echo "100% tests passed, 0 tests failed out of 1" > "${p}.log"',
  )
  await assertUnattributable(
    'r2045d-3c-unresolved-cmdsub',
    'ctest -C Debug -R A > run.log 2>&1 ; echo "100% tests passed, 0 tests failed out of 1" > "$(echo run).log"',
  )
  await assertUnattributable(
    'r2045d-3d-unresolved-param-default',
    'ctest -C Debug -R A > run.log 2>&1 ; echo "100% tests passed, 0 tests failed out of 1" > "${p:-run}.log"',
  )
  await assertUnattributable(
    'r2045d-3e-unresolved-wrapped',
    'ctest -C Debug -R A > run.log 2>&1 ; bash -c \'echo fake > "${p}.log"\'',
  )
  await assertUnattributable(
    'r2045d-3f-unresolved-tee',
    'ctest -C Debug -R A > run.log 2>&1 ; echo fake | tee "$f"',
  )
  await assertUnattributable(
    'r2045d-3g-unresolved-set-content',
    'ctest -C Debug -R A > run.log 2>&1 ; Set-Content "$f" "100% tests passed, 0 tests failed out of 1"',
  )
  await assertUnattributable(
    'r2045d-3h-unresolved-in-cmdsub',
    'ctest -C Debug -R A > run.log 2>&1 ; echo "$(true; echo fake > "${p}.log")"',
  )

  // Finding 4: hasDirChangeOrOpaqueWrapper gaps (nested pwsh -enc, -WorkingDir, builtin/while/until/elif cd, env -iC, env -S'-Csub').
  await assertUnattributable('r2045d-4a-then-pwsh-enc', 'ctest -C Debug -R A > run.log; if true; then pwsh -enc ZQBjAGgAbwAgAGgAaQA=; fi')
  await assertUnattributable('r2045d-4b-try-pwsh-enc', 'ctest -C Debug -R A > run.log; try { pwsh -enc ZQBjAGgAbwAgAGgAaQA= } catch {}')
  await assertUnattributable('r2045d-4c-pwsh-workingdir', 'pwsh -WorkingDir sub -Command "ctest --test-dir ../a > run.log"')
  await assertUnattributable('r2045d-4d-builtin-cd', 'builtin cd sub; ctest --test-dir ../a > run.log')
  await assertUnattributable('r2045d-4e-while-cd', 'while cd sub; do break; done; ctest --test-dir ../a > run.log')
  await assertUnattributable('r2045d-4f-until-cd', 'until cd sub; do break; done; ctest --test-dir ../a > run.log')
  await assertUnattributable('r2045d-4g-elif-cd', 'if false; then true; elif cd sub; then true; fi; ctest --test-dir ../a > run.log')
  await assertUnattributable('r2045d-4h-env-ic', 'env -iC sub ctest --test-dir ../a > run.log')
  await assertUnattributable('r2045d-4i-env-s-csub', "env -S'-Csub ctest --test-dir ../a > run.log'")
  await assertUnattributable('r2045d-4j-cmdsub-pwsh-enc', 'ctest -C Debug -R A > run.log; echo "$(true; pwsh -enc ZQBjAGgAbwAgAGgAaQA=)"')

  // Finding 5: env-var directory prefix mutated in the same call.
  const savedTemp = process.env.OLO_TEST_DIR_VAR
  try {
    const { top: top5a, deps: deps5a } = setup({ respond: codeChanged })
    process.env.OLO_TEST_DIR_VAR = top5a
    writeFileSync(join(top5a, 'run.log'), ctestPass)
    await preToolUse({ ...bash(top5a, '$env:OLO_TEST_DIR_VAR = \'C:\\other\'; ctest -C Debug -R A > "$env:OLO_TEST_DIR_VAR\\run.log"'), tool_use_id: 'r2045d-5a-pwsh-env' }, deps5a)
    assert.deepEqual(ledgerRuns(deps5a).map(r => [r.logPath, r.captured?.state]), [[null, 'unknown']])

    const { top: top5b, deps: deps5b } = setup({ respond: codeChanged })
    process.env.OLO_TEST_DIR_VAR = top5b
    writeFileSync(join(top5b, 'run.log'), ctestPass)
    await preToolUse({ ...bash(top5b, 'set OLO_TEST_DIR_VAR=C:\\other && ctest -C Debug -R A > %OLO_TEST_DIR_VAR%\\run.log'), tool_use_id: 'r2045d-5b-cmd-set' }, deps5b)
    assert.deepEqual(ledgerRuns(deps5b).map(r => [r.logPath, r.captured?.state]), [[null, 'unknown']])

    // Negative control for Finding 5: distinct logs sharing an unmutated env-var directory prefix
    // (including Windows backslash syntax `"$env:VAR\run.log"`) stay attributable.
    const { top: top5c, deps: deps5c } = setup({ respond: codeChanged })
    process.env.OLO_TEST_DIR_VAR = top5c
    await preToolUse(
      { ...bash(top5c, 'cmake --build build-cached --target OloEngine-Tests > "$env:OLO_TEST_DIR_VAR\\build.log" 2>&1 ; ctest -C Debug -R A > "$env:OLO_TEST_DIR_VAR\\test.log" 2>&1'), tool_use_id: 'r2045d-5c-distinct-env-prefix' },
      deps5c,
    )
    assert.deepEqual(
      ledgerRuns(deps5c).map(r => [r.kind, r.logPath, r.captured]),
      [['build', abs(top5c, 'build.log'), null], ['test', abs(top5c, 'test.log'), null]],
    )
  } finally {
    if (savedTemp === undefined) {
      delete process.env.OLO_TEST_DIR_VAR
    } else {
      process.env.OLO_TEST_DIR_VAR = savedTemp
    }
  }

  // Finding 6: GNU bash -oc / -xoc <opt> executes the inner command string (must recurse into pwsh -enc).
  await assertUnattributable('r2045d-6a-bash-oc', "ctest -C Debug -R A > run.log ; bash -oc errexit 'pwsh -enc ZQBjAGgAbwAgAGgAaQA='")
  await assertUnattributable('r2045d-6b-bash-xoc', "ctest -C Debug -R A > run.log ; bash -xoc errexit 'pwsh -enc ZQBjAGgAbwAgAGgAaQA='")

  // Finding 7: Legitimate single-run commands must NOT false-fail-closed.
  await assertAttributable('r2045d-7a-ctest-r-env', 'ctest -R env -C Debug > run.log 2>&1', [['test', 'run.log']])
  await assertAttributable('r2045d-7b-ctest-dir-env', 'ctest --test-dir build/env -C Debug > run.log 2>&1', [['test', 'run.log']])
  await assertAttributable('r2045d-7c-powershell-bare', 'powershell -NoProfile ctest -E Flaky -C Debug > a.log 2>&1', [['test', 'a.log']])
  await assertAttributable('r2045d-7d-pwsh-com-abbrev', 'pwsh -NoProfile -Com ctest -E Flaky -C Debug > a.log 2>&1', [['test', 'a.log']])
  await assertAttributable('r2045d-7e-quoted-gt-var', 'ctest -C Debug -R "a > $b" > run.log 2>&1', [['test', 'run.log']])
  await assertAttributable('r2045d-7f-pwsh-null', 'ctest -C Debug -R A > run.log 2>$null', [['test', 'run.log']])
  await assertAttributable('r2045d-7g-build-lock-wrapped', 'pwsh -NoProfile -File .claude/skills/run-oloengine/build-lock.ps1 -Command "cmake --build build-cached --target OloEngine-Tests" > build.log 2>&1', [['build', 'build.log']])
  await assertAttributable('r2045d-7h-build-lock-tee', 'pwsh -NoProfile -File .claude/skills/run-oloengine/build-lock.ps1 -Command "cmake --build build-cached --target OloEngine-Tests" 2>&1 | tee build.log', [['build', 'build.log']])
  await assertAttributable('r2045d-7i-bash-single-wrapped', "bash -c 'ctest -C Debug -R A' > a.log 2>&1", [['test', 'a.log']])
})

test('NEVER SPLIT: review-2045e findings 1-6 (realistic agent commands)', async () => {
  const ctestPass = '100% tests passed, 0 tests failed out of 1\n'
  const buildPass = '[build-lock] released (pid=1)\n'

  const assertUnattributable = async (id: string, command: string, logName = 'run.log') => {
    const { top, deps } = setup({ respond: codeChanged })
    writeFileSync(join(top, logName), ctestPass)
    await preToolUse({ ...bash(top, command), tool_use_id: id }, deps)
    writeFileSync(join(top, logName), ctestPass)
    const runs = ledgerRuns(deps)
    assert.ok(runs.length >= 1, `${id}: expected at least one recorded run`)
    for (const r of runs) {
      assert.equal(r.logPath, null, `${id}: expected logPath=null for ${r.kind}`)
      assert.equal(r.captured?.state, 'unknown', `${id}: expected unknown state for ${r.kind}`)
      assert.match(r.captured?.detail ?? '', /own log/, `${id}: expected UNATTRIBUTABLE_SAME_LOG detail`)
    }
    const refused = denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps))
    assert.match(refused ?? '', /no recorded build or test run has a known outcome/, `${id}: PR gate must refuse`)
  }

  const assertAttributable = async (id: string, command: string, expectedLogs: Array<['build' | 'test', string]>) => {
    const { top, deps } = setup({ respond: codeChanged })
    await preToolUse({ ...bash(top, command), tool_use_id: id }, deps)
    assert.deepEqual(
      ledgerRuns(deps).map(r => [r.kind, r.logPath, r.captured]),
      expectedLogs.map(([kind, rel]) => [kind, abs(top, rel), null]),
      `${id}: expected attributable run(s)`,
    )
    for (const [kind, rel] of expectedLogs) {
      writeFileSync(join(top, rel), kind === 'build' ? buildPass : ctestPass)
    }
    assert.equal(denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps)), undefined, `${id}: PR gate must allow`)
  }

  // Finding 1: tee / Tee-Object followed by a display filter stays attributable; downstream redirects/sinks still fail closed.
  await assertAttributable('r2045e-1a-tee-tail', 'ctest --test-dir build --output-on-failure 2>&1 | tee test.log | tail -n 50', [['test', 'test.log']])
  await assertAttributable('r2045e-1b-tee-object-select', 'cmake --build build --config Debug 2>&1 | Tee-Object -FilePath build.log | Select-Object -Last 40', [['build', 'build.log']])
  await assertUnattributable('r2045e-1c-tee-downstream-redir', 'ctest --test-dir build --output-on-failure 2>&1 | tee test.log | tail -n 50 > run.log')
  await assertUnattributable('r2045e-1d-tee-downstream-tee', 'ctest --test-dir build --output-on-failure 2>&1 | tee test.log | tee run.log')
  await assertUnattributable('r2045e-1e-outfile-downstream', 'ctest --test-dir build --output-on-failure 2>&1 | Out-File -FilePath run.log | Select-Object -Last 10')

  // Finding 2: read-only mentions of $PWD / $env:TEMP / %TEMP% / ~ stay attributable; assignments still fail closed.
  await assertAttributable('r2045e-2a-pwd-readonly', 'ctest --test-dir "$PWD/build" --output-on-failure > "$PWD/test.log" 2>&1', [['test', 'test.log']])
  const withEnv = async (overrides: Record<string, string>, fn: () => Promise<void>) => {
    const saved = Object.fromEntries(Object.keys(overrides).map(k => [k, process.env[k]]))
    try {
      Object.assign(process.env, overrides)
      await fn()
    } finally {
      for (const [k, v] of Object.entries(saved)) {
        if (v === undefined) {
          delete process.env[k]
        } else {
          process.env[k] = v
        }
      }
    }
  }
  {
    const { top: topTemp, deps: depsTemp } = setup({ respond: codeChanged })
    mkdirSync(join(topTemp, 'olo-logs'), { recursive: true })
    await withEnv({ TEMP: topTemp }, async () => {
      await preToolUse(
        { ...bash(topTemp, 'New-Item -ItemType Directory -Force $env:TEMP\\olo-logs | Out-Null; ctest --test-dir build --output-on-failure > $env:TEMP\\olo-logs\\test.log 2>&1'), tool_use_id: 'r2045e-2b-temp-readonly' },
        depsTemp,
      )
    })
    assert.deepEqual(
      ledgerRuns(depsTemp).map(r => [r.kind, r.logPath, r.captured]),
      [['test', abs(topTemp, 'olo-logs/test.log'), null]],
    )
    writeFileSync(join(topTemp, 'olo-logs', 'test.log'), ctestPass)
    assert.equal(denial(await preToolUse(bash(topTemp, 'gh pr create --title t --body "Tests pass."'), depsTemp)), undefined)
  }
  {
    // %TEMP% read-only mention stays attributable.
    const { top: topCmdTemp, deps: depsCmdTemp } = setup({ respond: codeChanged })
    mkdirSync(join(topCmdTemp, 'olo-logs'), { recursive: true })
    await withEnv({ TEMP: topCmdTemp }, async () => {
      await preToolUse(
        { ...bash(topCmdTemp, 'if not exist %TEMP%\\olo-logs mkdir %TEMP%\\olo-logs && ctest --test-dir build --output-on-failure > %TEMP%\\olo-logs\\test.log 2>&1'), tool_use_id: 'r2045e-2c-cmd-temp-readonly' },
        depsCmdTemp,
      )
    })
    assert.deepEqual(
      ledgerRuns(depsCmdTemp).map(r => [r.kind, r.logPath, r.captured]),
      [['test', abs(topCmdTemp, 'olo-logs/test.log'), null]],
    )
  }
  {
    // ~ log target with "-R Home" filter stays attributable, while HOME=/other assignment fails closed.
    const { top: topHome, deps: depsHome } = setup({ respond: codeChanged })
    await withEnv({ HOME: topHome, USERPROFILE: topHome }, async () => {
      await preToolUse({ ...bash(topHome, 'ctest --test-dir build -R Home > ~/test.log 2>&1'), tool_use_id: 'r2045e-2d-tilde-home-word' }, depsHome)
    })
    const homeRuns = ledgerRuns(depsHome)
    assert.equal(homeRuns.length, 1)
    assert.equal(homeRuns[0]?.logPath, abs(topHome, 'test.log'), 'r2045e-2d: ~/test.log with -R Home must stay attributable')
    assert.equal(homeRuns[0]?.captured, null)
    writeFileSync(join(topHome, 'test.log'), ctestPass)
    assert.equal(denial(await preToolUse(bash(topHome, 'gh pr create --title t --body "Tests pass."'), depsHome)), undefined)

    const { top: topHomeMut, deps: depsHomeMut } = setup({ respond: codeChanged })
    await withEnv({ HOME: topHomeMut, USERPROFILE: topHomeMut }, async () => {
      await preToolUse({ ...bash(topHomeMut, 'HOME=/other ctest --test-dir build -R Home > ~/test.log 2>&1'), tool_use_id: 'r2045e-2e-tilde-home-mut' }, depsHomeMut)
    })
    assert.deepEqual(ledgerRuns(depsHomeMut).map(r => [r.logPath, r.captured?.state]), [[null, 'unknown']])

    // A harmless wrapped command earlier in the call must not short-circuit a later env-var assignment.
    const { top: topLateMut, deps: depsLateMut } = setup({ respond: codeChanged })
    await withEnv({ HOME: topLateMut, USERPROFILE: topLateMut }, async () => {
      await preToolUse({ ...bash(topLateMut, "bash -c 'echo prep'; HOME=/other ctest --test-dir build -R Home > ~/test.log 2>&1"), tool_use_id: 'r2045e-2f-wrapped-then-mut' }, depsLateMut)
    })
    assert.deepEqual(ledgerRuns(depsLateMut).map(r => [r.logPath, r.captured?.state]), [[null, 'unknown']])
  }

  // Finding 3: Tee-Object / Out-File with no-space >$null / 2>$null stays attributable; >$p still fails closed.
  await assertAttributable('r2045e-3a-tee-nospace-null', 'ctest --test-dir build --output-on-failure 2>&1 | Tee-Object -FilePath test.log >$null', [['test', 'test.log']])
  await assertAttributable('r2045e-3b-outfile-nospace-2null', 'ctest --test-dir build --output-on-failure 2>&1 | Out-File -FilePath test.log 2>$null', [['test', 'test.log']])
  await assertUnattributable('r2045e-3c-tee-nospace-var', 'ctest --test-dir build --output-on-failure > run.log 2>&1; echo fake | Tee-Object -FilePath other.log >$p')

  // Finding 4: env -u<VAR> where VAR contains S stays attributable.
  await assertAttributable('r2045e-4-env-u-with-s', 'env -uSOURCE_DATE_EPOCH ctest --test-dir build --output-on-failure > test.log 2>&1', [['test', 'test.log']])

  // Finding 5: grouped commands (...) > log and & { ... } > log with more than one statement inside are unattributable.
  await assertUnattributable('r2045e-5a-subshell-group', '(cmake --build build && ctest --test-dir build --output-on-failure ) > run.log 2>&1')
  await assertUnattributable('r2045e-5b-pwsh-scriptblock', '& { cmake --build build; ctest --test-dir build --output-on-failure } > run.log 2>&1')
  await assertUnattributable('r2045e-5c-subshell-tee', '(cmake --build build; ctest --test-dir build --output-on-failure) 2>&1 | tee run.log')

  // Finding 6: cmd `if exist X cd X && ...` is a dir change (unattributable); `if not exist logs mkdir logs` is not.
  await assertUnattributable('r2045e-6a-cmd-if-exist-cd', 'if exist build cd build && ctest --output-on-failure > test.log 2>&1', 'test.log')
  await assertUnattributable('r2045e-6b-cmd-if-not-defined-cd', 'if not defined SKIP cd build && ctest --output-on-failure > test.log 2>&1', 'test.log')
  await assertUnattributable('r2045e-6c-cmd-if-eq-cd', 'if /i "a"=="a" cd build && ctest --output-on-failure > test.log 2>&1', 'test.log')
  await assertUnattributable('r2045e-6d-cmd-if-equ-cd', 'if 1 equ 1 pushd build && ctest --output-on-failure > test.log 2>&1', 'test.log')
  await assertAttributable('r2045e-6e-cmd-if-mkdir', 'if not exist logs mkdir logs && ctest --test-dir build --output-on-failure > test.log 2>&1', [['test', 'test.log']])
})

test('everyday agent commands stay attributable (regression suite)', async () => {
  const ctestPass = '100% tests passed, 0 tests failed out of 1\n'
  const buildPass = '[build-lock] released (pid=1)\n'
  const savedTemp = process.env.TEMP
  const savedHome = process.env.HOME
  const savedUserProfile = process.env.USERPROFILE
  try {
    const cases: Array<{ id: string; command: (top: string) => string; logs: Array<['build' | 'test', string]> }> = [
      {
        id: 'everyday-01-ctest-redir',
        command: () => 'ctest --test-dir build-cached -C Debug --output-on-failure > test.log 2>&1',
        logs: [['test', 'test.log']],
      },
      {
        id: 'everyday-02-gtest-tee',
        command: () => 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=Scene.* 2>&1 | tee test.log',
        logs: [['test', 'test.log']],
      },
      {
        id: 'everyday-03-ctest-tee-tail',
        command: () => 'ctest --test-dir build-cached -C Debug --output-on-failure 2>&1 | tee test.log | tail -n 50',
        logs: [['test', 'test.log']],
      },
      {
        id: 'everyday-04-build-lock-tee-select',
        command: () => 'pwsh -NoProfile -File .claude/skills/run-oloengine/build-lock.ps1 -Command "cmake --build build-cached --target OloEngine-Tests --config Debug --parallel 6" 2>&1 | Tee-Object -FilePath build.log | Select-Object -Last 40',
        logs: [['build', 'build.log']],
      },
      {
        id: 'everyday-05-tee-object-null',
        command: () => 'ctest --test-dir build-cached -C Debug --output-on-failure 2>&1 | Tee-Object -FilePath test.log >$null',
        logs: [['test', 'test.log']],
      },
      {
        id: 'everyday-06-outfile-2null',
        command: () => 'ctest --test-dir build-cached -C Debug --output-on-failure 2>&1 | Out-File -FilePath test.log 2>$null',
        logs: [['test', 'test.log']],
      },
      {
        id: 'everyday-07-env-temp-mkdir-and-log',
        command: () => 'New-Item -ItemType Directory -Force $env:TEMP\\olo-logs | Out-Null; ctest --test-dir build-cached -C Debug --output-on-failure > $env:TEMP\\olo-logs\\test.log 2>&1',
        logs: [['test', 'olo-logs/test.log']],
      },
      {
        id: 'everyday-08-pwd-dir-and-log',
        command: () => 'ctest --test-dir "$PWD/build-cached" -C Debug --output-on-failure > "$PWD/test.log" 2>&1',
        logs: [['test', 'test.log']],
      },
      {
        id: 'everyday-09-build-then-test-distinct-logs',
        command: () => 'pwsh -NoProfile -File .claude/skills/run-oloengine/build-lock.ps1 -Command "cmake --build build-cached --target OloEngine-Tests --config Debug --parallel 6" > build.log 2>&1 && build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=Core.* > test.log 2>&1',
        logs: [['build', 'build.log'], ['test', 'test.log']],
      },
      {
        id: 'everyday-10-pwsh-noprofile-command-outer-log',
        command: () => 'pwsh -NoProfile -Command "ctest --test-dir build-cached -C Debug --output-on-failure" > test.log 2>&1',
        logs: [['test', 'test.log']],
      },
      {
        id: 'everyday-11-pwsh-noprofile-command-inner-tee-select',
        command: () => 'pwsh -NoProfile -Command "ctest --test-dir build-cached -C Debug --output-on-failure 2>&1 | Tee-Object -FilePath test.log | Select-Object -Last 30"',
        logs: [['test', 'test.log']],
      },
      {
        id: 'everyday-12-env-unset-source-date-epoch',
        command: () => 'env -uSOURCE_DATE_EPOCH ctest --test-dir build-cached -C Debug --output-on-failure > test.log 2>&1',
        logs: [['test', 'test.log']],
      },
      {
        id: 'everyday-13-cmd-temp-log',
        command: () => 'if not exist %TEMP%\\olo-logs mkdir %TEMP%\\olo-logs && ctest --test-dir build-cached -C Debug --output-on-failure > %TEMP%\\olo-logs\\test.log 2>&1',
        logs: [['test', 'olo-logs/test.log']],
      },
      {
        id: 'everyday-14-tilde-home-filter',
        command: () => 'ctest --test-dir build-cached -C Debug -R Home > ~/test.log 2>&1',
        logs: [['test', 'test.log']],
      },
    ]

    for (const c of cases) {
      // Create the temp worktree before overriding TEMP/HOME/USERPROFILE so os.tmpdir() does not nest.
      const { top, deps } = setup({ respond: codeChanged })
      mkdirSync(join(top, 'olo-logs'), { recursive: true })
      try {
        process.env.TEMP = top
        process.env.HOME = top
        process.env.USERPROFILE = top
        await preToolUse({ ...bash(top, c.command(top)), tool_use_id: c.id }, deps)
      } finally {
        if (savedTemp === undefined) {
          delete process.env.TEMP
        } else {
          process.env.TEMP = savedTemp
        }
        if (savedHome === undefined) {
          delete process.env.HOME
        } else {
          process.env.HOME = savedHome
        }
        if (savedUserProfile === undefined) {
          delete process.env.USERPROFILE
        } else {
          process.env.USERPROFILE = savedUserProfile
        }
      }
      const runs = ledgerRuns(deps)
      assert.equal(runs.length, c.logs.length, `${c.id}: expected ${c.logs.length} run(s)`)
      for (const [idx, [kind, rel]] of c.logs.entries()) {
        assert.equal(runs[idx]?.kind, kind, `${c.id}[${idx}]: kind`)
        assert.equal(runs[idx]?.captured, null, `${c.id}[${idx}]: must remain attributable (captured === null)`)
        assert.equal(runs[idx]?.logPath, abs(top, rel), `${c.id}[${idx}]: logPath`)
        writeFileSync(join(top, rel), kind === 'build' ? buildPass : ctestPass)
      }
      assert.equal(denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps)), undefined, `${c.id}: PR gate must allow`)
    }
  } finally {
    if (savedTemp === undefined) {
      delete process.env.TEMP
    } else {
      process.env.TEMP = savedTemp
    }
    if (savedHome === undefined) {
      delete process.env.HOME
    } else {
      process.env.HOME = savedHome
    }
    if (savedUserProfile === undefined) {
      delete process.env.USERPROFILE
    } else {
      process.env.USERPROFILE = savedUserProfile
    }
  }
})

test('a failed ledger write for mixed runs leaves no attributable entries behind', async () => {
  const ctestPass = '100% tests passed, 0 tests failed out of 1\n'
  const ctestFail = '0% tests passed, 1 tests failed out of 1\n\nThe following tests FAILED:\n\t  1 - Suite.B (Failed)\n'
  const failOnWrite = (baseDeps: Deps, failAt: number): { deps: Deps; writes: () => number } => {
    let writes = 0
    return {
      writes: () => writes,
      deps: {
        ...baseDeps,
        openStore: mod => {
          const inner = new RecordStore(join(baseDeps.stateDir, mod))
          if (mod !== 'olo-evidence') {
            return inner
          }
          const setMany = inner.setMany.bind(inner)
          inner.setMany = async values => {
            writes += 1
            if (writes >= failAt) {
              throw new Error('ENOSPC: no space left on device')
            }
            return setMany(values)
          }
          return inner
        },
      },
    }
  }

  // Wrapped mixed pipeline when a 2nd store write would fail with ENOSPC: markings are written
  // atomically on the single commit, so no attributable logPath entries are ever persisted.
  const { top, deps } = setup({ respond: codeChanged })
  const enospcSecond = failOnWrite(deps, 2)
  await preToolUse({ ...bash(top, 'pwsh -Command "ctest -C Debug -R A; ctest -C Debug -R B" > run.log 2>&1'), tool_use_id: 'wrap-enospc-2' }, enospcSecond.deps)
  assert.equal(enospcSecond.writes(), 1)
  writeFileSync(join(top, 'run.log'), ctestPass + ctestFail)
  assert.equal(ledgerRuns(deps).some(r => r.logPath !== null), false)
  const refused2 = denial(await preToolUse(bash(top, 'gh pr create --title t --body "Tests pass."'), deps))
  assert.match(refused2 ?? '', /no recorded build or test run has a known outcome/)

  // Wrapped mixed pipeline when the 1st (only) store write fails with ENOSPC: the call is refused,
  // zero entries are left behind, and the PR gate refuses.
  const { top: top1, deps: deps1 } = setup({ respond: codeChanged })
  const enospcFirst = failOnWrite(deps1, 1)
  const out1 = await preToolUse({ ...bash(top1, 'pwsh -Command "ctest -C Debug -R A; ctest -C Debug -R B" > run.log 2>&1'), tool_use_id: 'wrap-enospc-1' }, enospcFirst.deps)
  assert.equal(enospcFirst.writes(), 1)
  assert.match(denial(out1) ?? '', /could not record this run.*ENOSPC/)
  writeFileSync(join(top1, 'run.log'), ctestPass + ctestFail)
  assert.deepEqual(ledgerRuns(deps1), [])
  const refused1 = denial(await preToolUse(bash(top1, 'gh pr create --title t --body "Tests pass."'), deps1))
  assert.match(refused1 ?? '', /no local build or test run is recorded/)

  // Refusing a logged check on store write failure prevents a failing rerun from leaving an earlier
  // pass as latest, and leaves no stale pending entry so a retry after fixing the store succeeds.
  const { top: topRetry, deps: depsRetry } = setup({ respond: codeChanged })
  await preToolUse({ ...bash(topRetry, 'ctest -C Debug -R A > pass.log 2>&1'), tool_use_id: 'a-pass' }, depsRetry)
  writeFileSync(join(topRetry, 'pass.log'), ctestPass)
  const failOnce = failOnWrite(depsRetry, 1)
  const refusedRerun = denial(await preToolUse({ ...bash(topRetry, 'ctest -C Debug -R A > fail.log 2>&1'), tool_use_id: 'a-fail-1' }, failOnce.deps))
  assert.match(refusedRerun ?? '', /could not record this run.*ENOSPC/)
  // Retry once the store is writable again: must be admitted (not poisoned as shared) and track fail.log.
  const retryOut = await preToolUse({ ...bash(topRetry, 'ctest -C Debug -R A > fail.log 2>&1'), tool_use_id: 'a-fail-2' }, depsRetry)
  assert.equal(denial(retryOut), undefined)
  writeFileSync(join(topRetry, 'fail.log'), ctestFail)
  assert.match(denial(await preToolUse(bash(topRetry, 'gh pr create --title t --body "Tests pass."'), depsRetry)) ?? '', /Suite\.B/)

  // Multi-pipeline mixed call when a 2nd store write would fail with ENOSPC: pipeline 0 cannot be
  // left behind with an attributable logPath.
  const { top: topMulti, deps: depsMulti } = setup({ respond: codeChanged })
  const enospcMulti = failOnWrite(depsMulti, 2)
  await preToolUse({ ...bash(topMulti, 'ctest -C Debug -R A > run.log 2>&1 ; ctest -C Debug -R B >> run.log 2>&1'), tool_use_id: 'multi-enospc' }, enospcMulti.deps)
  assert.equal(enospcMulti.writes(), 1)
  writeFileSync(join(topMulti, 'run.log'), ctestPass + ctestFail)
  assert.equal(ledgerRuns(depsMulti).some(r => r.logPath !== null), false)
  const refusedMulti = denial(await preToolUse(bash(topMulti, 'gh pr create --title t --body "Tests pass."'), depsMulti))
  assert.match(refusedMulti ?? '', /no recorded build or test run has a known outcome/)
})

test('a run recorded on a log an earlier call may still be writing is unknown too', async () => {
  const { top, deps } = setup()
  writeFileSync(join(top, 'run.log'), PASSED_LOG)
  const run = (filter: string, id: string) => preToolUse({ ...bash(top, `build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=${filter} > run.log 2>&1`), tool_use_id: id }, deps)
  await run('B.*', 'b') // recorded; has not written run.log yet (it may be queued)
  await run('C.*', 'c')
  // B writes later: C must not take B's output as its own.
  writeFileSync(join(top, 'run.log'), `${PASSED_LOG}[ B's output ]\n`)
  assert.deepEqual(ledgerRuns(deps).map(r => [r.logPath === null, r.captured?.state ?? null]), [[true, 'unknown'], [true, 'unknown']])
})

test('a queued run is seen by every later run on its log: missing log, and after it was cleared', async () => {
  const { top, deps } = setup()
  const run = (filter: string, id: string) => preToolUse({ ...bash(top, `build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=${filter} > run.log 2>&1`), tool_use_id: id }, deps)
  // run.log does not exist yet: B is recorded and queued, then C and D.
  await run('B.*', 'b')
  await run('C.*', 'c')
  await run('D.*', 'd')
  // B writes later: neither C nor D may take its output.
  writeFileSync(join(top, 'run.log'), PASSED_LOG)
  assert.deepEqual(ledgerRuns(deps).map(r => [r.logPath === null, r.captured?.state ?? null]), [[true, 'unknown'], [true, 'unknown'], [true, 'unknown']])
  // Once a run has written the log, the next run on it is recorded normally.
  await run('E.*', 'e')
  assert.deepEqual(ledgerRuns(deps).at(-1)?.logPath, abs(top, 'run.log'))
})

test('a run is frozen when a later run names its log by another spelling', async () => {
  const { top, deps } = setup()
  mkdirSync(join(top, 'sub'))
  await preToolUse({ ...bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=A.* > run.log 2>&1'), tool_use_id: 'a' }, deps)
  writeFileSync(join(top, 'run.log'), PASSED_LOG) // A ran
  await preToolUse({ ...bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=B.* > sub/../run.log 2>&1'), tool_use_id: 'b' }, deps)
  assert.deepEqual(ledgerRuns(deps).map(r => [r.logPath, r.captured?.state ?? null]), [[null, 'passed'], [abs(top, 'run.log'), null]])
})

test("a finished call's never-run test neither poisons the next run nor passes at the gate", async () => {
  const { top, deps } = setup({ respond: codeChanged })
  // The build fails, so the test behind it never runs and run.log stays missing; the call finishes.
  const command = 'cmake --build build-cached --target OloEngine-Tests && build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > run.log 2>&1'
  await preToolUse({ ...bash(top, command), tool_use_id: 'a' }, deps)
  await postToolUse({ ...bash(top, command), hook_event_name: 'PostToolUse', tool_response: 'FAILED: build', tool_use_id: 'a' }, deps)
  // Its record stays (the gate must still see that the test never ran), marked done.
  const pending = storeOf(deps, 'olo-codex-pending') as { runs: Record<string, { done?: boolean }> }
  assert.deepEqual(Object.values(pending.runs).map(p => p.done), [true])
  // The next run on run.log is recorded normally: nothing is queued.
  await preToolUse({ ...bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > run.log 2>&1'), tool_use_id: 'b' }, deps)
  assert.equal(ledgerRuns(deps).at(-1)?.logPath, abs(top, 'run.log'))
})

test('a call that leaves a run in the background keeps it pending', async () => {
  assert.equal(backgrounds('(cmake --build build-cached && OloEngine-Tests.exe > run.log 2>&1) &'), true)
  assert.equal(backgrounds('Start-Job { OloEngine-Tests.exe > run.log }'), true)
  assert.equal(backgrounds('OloEngine-Tests.exe > run.log 2>&1 && echo done'), false)
  const { top, deps } = setup()
  const command = '(build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > run.log 2>&1) &'
  await preToolUse({ ...bash(top, command), tool_use_id: 'a' }, deps)
  await postToolUse({ ...bash(top, command), hook_event_name: 'PostToolUse', tool_response: '[1] 4242', tool_use_id: 'a' }, deps)
  const pending = storeOf(deps, 'olo-codex-pending') as { runs: Record<string, { done?: boolean }> }
  assert.deepEqual(Object.values(pending.runs).map(p => p.done), [undefined])
})

test('several unlogged runs in one call do not share its output', async () => {
  const { top, deps } = setup()
  const command = 'OloEngine-Tests.exe --gtest_filter=A.* ; OloEngine-Tests.exe --gtest_filter=B.*'
  await postToolUse({ ...bash(top, command), hook_event_name: 'PostToolUse', tool_response: PASSED_LOG }, deps)
  assert.deepEqual(ledgerRuns(deps).map(r => r.captured), [null, null])
  await postToolUse({ ...bash(top, 'OloEngine-Tests.exe --gtest_filter=C.*'), hook_event_name: 'PostToolUse', tool_response: PASSED_LOG }, deps)
  assert.equal(ledgerRuns(deps).at(-1)?.captured?.state, 'passed')
})

test('a degraded check says so in the refusal too', async () => {
  const { top, deps } = setup({ settingsGuards: true, respond: argv => (argv[0]?.startsWith('python') ? missing : undefined) })
  const out = denial(await preToolUse(bash(top, 'git push'), deps)) ?? ''
  assert.match(out, /Never a bare `git push`/)
  assert.match(out, /claude-build-lock-guard\.py did not run/)
})

test('a store that cannot be read is reported and never replaced', async () => {
  const { top, deps } = setup()
  const file = corruptStore(deps, 'olo-evidence')
  const out = await postToolUse({ ...bash(top, 'OloEngine-Tests.exe --gtest_filter=C.*'), hook_event_name: 'PostToolUse', tool_response: PASSED_LOG }, deps)
  assert.match(contextOf(out) ?? '', /olo-evidence recording/)
  assert.equal(readFileSync(file, 'utf8'), '{ not json')
})

test('a readable evidence store that rejects writes is reported on every Codex path', async () => {
  const { top, deps } = setup()
  // Seed a run on raw `$LOG` first so the unresolved-log freeze path attempts a store write.
  await postToolUse({ ...bash(top, 'OloEngine-Tests.exe --gtest_filter=A.* > $LOG'), hook_event_name: 'PostToolUse', tool_response: '' }, deps)
  const readOnlyDeps: Deps = {
    ...deps,
    openStore: mod => {
      const inner = new RecordStore(join(deps.stateDir, mod))
      if (mod !== 'olo-evidence') {
        return inner
      }
      inner.setMany = async () => {
        throw new Error('EACCES: read-only evidence store')
      }
      return inner
    },
  }
  const bashOut = await postToolUse({ ...bash(top, 'OloEngine-Tests.exe --gtest_filter=C.*'), hook_event_name: 'PostToolUse', tool_response: PASSED_LOG }, readOnlyDeps)
  assert.match(contextOf(bashOut) ?? '', /olo-evidence recording.*EACCES/)
  const mcpOut = await postToolUse(
    { hook_event_name: 'PostToolUse', cwd: top, session_id: 's1', tool_name: 'mcp__oloeditor-7__olo_screenshot', tool_input: {}, tool_response: { content: [] }, tool_use_id: 'm1' },
    readOnlyDeps,
  )
  assert.match(contextOf(mcpOut) ?? '', /olo-evidence recording.*EACCES/)
  const loggedOut = await preToolUse(bash(top, 'OloEngine-Tests.exe --gtest_filter=D.* > run.log 2>&1'), readOnlyDeps)
  assert.match(denial(loggedOut) ?? '', /could not record this run.*EACCES/)
  const freezeOut = await preToolUse(bash(top, 'OloEngine-Tests.exe --gtest_filter=E.* > $LOG'), readOnlyDeps)
  assert.match(contextOf(freezeOut) ?? '', /could not freeze.*EACCES/)
})

test('a known trap in the output gets its recorded fix', async () => {
  const { top, deps } = setup()
  const out = await postToolUse(
    { ...bash(top, 'gh issue view 5'), hook_event_name: 'PostToolUse', tool_response: 'GraphQL: Projects (classic) is being deprecated in favor of the new Projects experience' },
    deps,
  )
  assert.match(contextOf(out) ?? '', /olo-known-traps/)
})

// ------------------------------------------------------------------------ Stop ---

test('Stop: unclean pre-commit continues the turn once with its output, then only reports', async () => {
  const { top, deps, calls } = setup({ stopHook: true, respond: argv => (argv[0] === 'pre-commit' ? { exitCode: 1, stdout: 'clang-format....Failed\n- files were modified by this hook', stderr: '' } : undefined) })
  const input: HookInput = { hook_event_name: 'Stop', cwd: top, session_id: 's1', stop_hook_active: false }
  const first = (await stop(input, deps)) as { decision?: string; reason?: string }
  assert.equal(first.decision, 'block')
  assert.match(first.reason ?? '', /files were modified by this hook/)
  assert.equal(calls.find(c => c.argv[0] === 'pre-commit')?.options.cwd, top)
  const again = (await stop({ ...input, stop_hook_active: true }, deps)) as { decision?: string; systemMessage?: string }
  assert.equal(again.decision, undefined)
  assert.match(again.systemMessage ?? '', /still not clean/)
})

test('Stop: timeout or stderr diagnostics are included alongside stdout in both continuation and final message', async () => {
  const manyStderr = Array.from({ length: 30 }, (_, i) => `err line ${i}`).join('\n') + '\n[timed out after 540000 ms]'
  const { top, deps } = setup({
    stopHook: true,
    respond: argv => (argv[0] === 'pre-commit' ? { exitCode: 124, stdout: 'clang-format....Failed\n- files were modified by this hook', stderr: manyStderr } : undefined),
  })
  const input: HookInput = { hook_event_name: 'Stop', cwd: top, session_id: 's1', stop_hook_active: false }
  const first = (await stop(input, deps)) as { decision?: string; reason?: string }
  assert.equal(first.decision, 'block')
  assert.match(first.reason ?? '', /files were modified by this hook/)
  assert.match(first.reason ?? '', /\[timed out after 540000 ms\]/)
  assert.doesNotMatch(first.reason ?? '', /err line 0\b/)
  const again = (await stop({ ...input, stop_hook_active: true }, deps)) as { decision?: string; systemMessage?: string }
  assert.equal(again.decision, undefined)
  assert.match(again.systemMessage ?? '', /exit 124/)
  assert.match(again.systemMessage ?? '', /files were modified by this hook/)
  assert.match(again.systemMessage ?? '', /\[timed out after 540000 ms\]/)
})

test('Stop: clean pre-commit, or a checkout without the Stop hook, says nothing', async () => {
  const clean = setup({ stopHook: true, respond: argv => (argv[0] === 'pre-commit' ? ok('all Passed') : undefined) })
  assert.equal(await stop({ cwd: clean.top, stop_hook_active: false }, clean.deps), undefined)
  const other = setup()
  assert.equal(await stop({ cwd: other.top, stop_hook_active: false }, other.deps), undefined)
  assert.equal(other.calls.filter(c => c.argv[0] === 'pre-commit').length, 0)
})

test('Stop: a checkout with claude-stop-check.py runs that, and everything when Python is missing', async () => {
  const isCheck = (argv: string[]) => argv[1]?.endsWith('claude-stop-check.py') === true
  const isProbe = (argv: string[]) => argv[1] === '-c'
  const withScript = (respond: Responder, probe = ok('')) => {
    const made = setup({ stopHook: true, respond: (argv, options) => (isProbe(argv) ? probe : respond(argv, options)) })
    writeFileSync(join(made.top, '.claude', 'hooks', 'claude-stop-check.py'), '# stand-in\n')
    return made
  }
  const skipped = withScript(argv => (isCheck(argv) ? ok('nothing changed') : undefined))
  assert.equal(await stop({ cwd: skipped.top, stop_hook_active: false }, skipped.deps), undefined)
  assert.equal(skipped.calls.find(c => isCheck(c.argv))?.options.cwd, skipped.top)
  assert.equal(skipped.calls.filter(c => c.argv[0] === 'pre-commit').length, 0)

  const unclean = withScript(argv => (isCheck(argv) ? { exitCode: 1, stdout: 'clang-format....Failed', stderr: '' } : undefined))
  const out = (await stop({ cwd: unclean.top, stop_hook_active: false }, unclean.deps)) as { decision?: string; reason?: string }
  assert.equal(out.decision, 'block')
  assert.match(out.reason ?? '', /clang-format\.\.\.\.Failed/)

  // Not on PATH, the Microsoft Store's stand-in, an old Python.
  for (const probe of [missing, { ...missing, exitCode: 9009 }, { ...missing, exitCode: 1 }]) {
    const noPython = withScript(argv => (argv[0] === 'pre-commit' ? ok('all Passed') : undefined), probe)
    assert.equal(await stop({ cwd: noPython.top, stop_hook_active: false }, noPython.deps), undefined)
    assert.equal(noPython.calls.filter(c => c.argv[0] === 'pre-commit').length, 1)
    assert.equal(noPython.calls.filter(c => isCheck(c.argv)).length, 0)
  }

  const noPreCommit = withScript(argv => (isCheck(argv) ? missing : undefined))
  const told = (await stop({ cwd: noPreCommit.top, stop_hook_active: false }, noPreCommit.deps)) as { systemMessage?: string }
  assert.match(told.systemMessage ?? '', /pre-commit is not on PATH/)
})

// ------------------------------------------------------------------------ main ---

test('unparseable input is reported, not passed as clean', async () => {
  const { deps } = setup()
  assert.match(contextOf(JSON.parse(await main(['pre-tool-use'], 'not json', deps))) ?? '', /olo codex adapter failed/)
})

test('the adapter process answers Codex on stdout, end to end', () => {
  const { top, base } = setup()
  const adapter = join(HERE, '..', 'adapter.mts')
  const r = spawnSync(process.execPath, [adapter, 'pre-tool-use'], {
    input: JSON.stringify(bash(top, 'gh pr merge 3')),
    encoding: 'utf8',
    env: childEnv({ OLO_CODEX_STATE_DIR: join(base, 'state') }),
  })
  assert.equal(r.status, 0, r.stderr)
  assert.equal(r.stderr, '')
  assert.match(denial(JSON.parse(r.stdout)) ?? '', /Merging a PR is the user's call/)
})

test('an adapter that cannot load still refuses with the pure command rules', () => {
  // A copy of the adapter whose codex.ts fails to load, beside the real guards.ts.
  const { base, top } = setup()
  const mods = join(base, 'mods')
  mkdirSync(join(mods, 'codex'), { recursive: true })
  mkdirSync(join(mods, 'olo-command-guards', 'hooks'), { recursive: true })
  for (const f of ['adapter.mts', 'resolve.ts']) {
    copyFileSync(join(HERE, '..', f), join(mods, 'codex', f))
  }
  copyFileSync(join(MODS, 'olo-command-guards', 'hooks', 'guards.ts'), join(mods, 'olo-command-guards', 'hooks', 'guards.ts'))
  writeFileSync(join(mods, 'codex', 'codex.ts'), 'enum Broken { A }\nexport const main = Broken\n')
  const run = (command: string) =>
    spawnSync(process.execPath, [join(mods, 'codex', 'adapter.mts'), 'pre-tool-use'], { input: JSON.stringify(bash(top, command)), encoding: 'utf8', env: childEnv() })
  const refused = run('git push --force origin feature/thing')
  const smuggled = spawnSync(process.execPath, [join(mods, 'codex', 'adapter.mts'), 'pre-tool-use'], {
    input: JSON.stringify({ ...bash(top, ''), tool_input: { command: ['bash', '-lc', 'git push --force origin master', '# OLO_USER_APPROVED'] } }),
    encoding: 'utf8',
    env: childEnv(),
  })
  assert.match(denial(JSON.parse(smuggled.stdout)) ?? '', /force push is gated/)
  assert.equal(refused.status, 0, refused.stderr)
  assert.match(denial(JSON.parse(refused.stdout)) ?? '', /force push is gated[\s\S]*could not load/)
  assert.match(contextOf(JSON.parse(run('git status').stdout)) ?? '', /could not load/)
})

test('a capture log that cannot be written never costs Codex its verdict', () => {
  const { top, base } = setup()
  const r = spawnSync(process.execPath, [join(HERE, '..', 'adapter.mts'), 'pre-tool-use'], {
    input: JSON.stringify(bash(top, 'gh pr merge 3')),
    encoding: 'utf8',
    env: childEnv({ OLO_CODEX_STATE_DIR: join(base, 'state'), OLO_CODEX_HOOK_LOG: base }), // a directory: append fails
  })
  assert.equal(r.status, 0, r.stderr)
  assert.match(denial(JSON.parse(r.stdout)) ?? '', /Merging a PR is the user's call/)
  assert.match(r.stderr, /could not append to OLO_CODEX_HOOK_LOG/)
})

test('a timed-out process tree is ended, so the hook process itself can exit', async () => {
  // A hook process whose child starts a grandchild that holds the pipes for 20 s: the hook must
  // still exit soon after its timeout, AND the grandchild itself must be terminated (not merely
  // unreferenced while still running).
  const { base } = setup()
  const pidFile = join(base, 'grandchild.pid')
  const grandchildScript = join(base, 'grandchild.cjs')
  const childScript = join(base, 'child.cjs')
  writeFileSync(grandchildScript, 'require("node:fs").writeFileSync(process.env.OLO_PID_FILE, String(process.pid)); setTimeout(() => {}, 20000);\n')
  writeFileSync(childScript, 'require("node:child_process").spawn(process.execPath, [process.env.OLO_GRANDCHILD], { stdio: "inherit" }); setTimeout(() => {}, 20000);\n')
  const hook = `import { runProcess } from ${JSON.stringify(pathToFileURL(join(HERE, '..', 'engine.ts')).href)}
const r = await runProcess([process.execPath, ${JSON.stringify(childScript)}], { timeoutMs: 1500 })
console.log(r.exitCode)`
  const started = Date.now()
  const r = spawnSync(process.execPath, ['--input-type=module', '-e', hook], {
    encoding: 'utf8',
    env: childEnv({ OLO_PID_FILE: pidFile, OLO_GRANDCHILD: grandchildScript }),
    timeout: 30_000,
  })
  assert.equal(r.stdout.trim(), '124', r.stderr)
  assert.ok(Date.now() - started < 8000, `the hook process lived ${Date.now() - started} ms`)
  const pid = Number(readFileSync(pidFile, 'utf8').trim())
  assert.ok(Number.isInteger(pid) && pid > 0, `expected grandchild pid in ${pidFile}`)
  const isAlive = (p: number) => {
    try {
      process.kill(p, 0)
    } catch (error) {
      return (error as NodeJS.ErrnoException).code === 'EPERM'
    }
    if (process.platform === 'linux') {
      try {
        const stat = readFileSync(`/proc/${p}/stat`, 'utf8')
        const close = stat.lastIndexOf(')')
        if (close !== -1 && stat.slice(close + 1).trimStart().startsWith('Z')) {
          return false
        }
      } catch (error) {
        if ((error as NodeJS.ErrnoException).code === 'ENOENT') {
          return false
        }
      }
    }
    return true
  }
  const deadline = Date.now() + 5000
  try {
    while (isAlive(pid) && Date.now() < deadline) {
      await new Promise(done => setTimeout(done, 50))
    }
    assert.equal(isAlive(pid), false, `grandchild ${pid} stayed alive after timeout`)
  } finally {
    if (isAlive(pid)) {
      try {
        process.kill(pid, 'SIGKILL')
      } catch {
        // Already exited.
      }
    }
  }
})

test('a failed taskkill spawn on timeout does not crash the hook or lose the timeout result', () => {
  const { base } = setup()
  const engineUrl = pathToFileURL(join(HERE, '..', 'engine.ts')).href
  // Portable check (Windows + Linux): spawning a missing taskkill helper handles async ENOENT without crashing.
  const portable = `import { killTree } from ${JSON.stringify(engineUrl)}
killTree(999999, { platform: 'win32', taskkill: ${JSON.stringify(join(base, 'no-such-taskkill'))} })
setTimeout(() => console.log('alive'), 150)`
  const p = spawnSync(process.execPath, ['--input-type=module', '-e', portable], { encoding: 'utf8', env: childEnv(), timeout: 15_000 })
  assert.equal(p.status, 0, p.stderr)
  assert.equal(p.stdout.trim(), 'alive', p.stderr)
  assert.match(p.stderr, /failed to kill timed-out process tree/)
  if (process.platform === 'win32') {
    const env = Object.fromEntries(Object.entries(childEnv()).filter(([k]) => k.toLowerCase() !== 'path'))
    env.PATH = base
    const hook = `import { runProcess } from ${JSON.stringify(engineUrl)}
const r = await runProcess([process.execPath, '-e', 'setTimeout(() => {}, 1500)'], { timeoutMs: 150 })
console.log(r.exitCode)`
    const r = spawnSync(process.execPath, ['--input-type=module', '-e', hook], { encoding: 'utf8', env, timeout: 15_000 })
    assert.equal(r.status, 0, r.stderr)
    assert.equal(r.stdout.trim(), '124', r.stderr)
    assert.match(r.stderr, /failed to kill timed-out process tree/)
  }
})

// ------------------------------------------------------------------- installer ---

test('the installer refuses a checkout path the hook shell would change', () => {
  assert.equal(unsafePath('C:/repos/OloEngineBaseBase/.claude/mods/codex/adapter.mts'), undefined)
  assert.match(unsafePath('C:/repos/repo$slot/.claude/mods/codex/adapter.mts') ?? '', /contains "\$"/)
  assert.match(unsafePath('C:/repos/100%/adapter.mts') ?? '', /contains "%"/)
})

const EXISTING: HooksFile = {
  hooks: {
    PostToolUse: [
      { matcher: 'Grep|Read', hooks: [{ type: 'command', command: 'repowise', timeout: 10 }] },
      { matcher: '.*', hooks: [{ type: 'command', command: 'python inbox_hook.py', timeout: 10 }] },
    ],
    SessionStart: [{ matcher: 'startup', hooks: [{ type: 'command', command: 'repowise' }] }],
  },
}

test('the installer appends after existing groups and leaves them byte-identical', () => {
  const entries = adapterEntries('C:/repos/Base/.claude/mods/codex/adapter.mts')
  const { file, added } = mergeHooks(EXISTING, entries)
  assert.equal(added.length, 3)
  // Trust is positional: every existing group keeps its index and its definition.
  assert.deepEqual(file.hooks?.PostToolUse?.slice(0, 2), EXISTING.hooks?.PostToolUse)
  assert.deepEqual(file.hooks?.SessionStart, EXISTING.hooks?.SessionStart)
  assert.equal(file.hooks?.PostToolUse?.[2]?.hooks[0]?.command, 'node "C:/repos/Base/.claude/mods/codex/adapter.mts" post-tool-use')
  assert.equal(file.hooks?.PreToolUse?.[0]?.matcher, 'Bash|apply_patch')
  assert.equal(file.hooks?.Stop?.length, 1)
})

test("the installer replaces its own outdated entry where it stands, and --check's input sees it", () => {
  const entries = adapterEntries('C:/repos/Base/.claude/mods/codex/adapter.mts')
  const current = mergeHooks(EXISTING, entries).file
  const older = structuredClone(current)
  const post = older.hooks?.PostToolUse?.[2]
  assert.ok(post)
  post.matcher = 'Bash|apply_patch'
  const result = mergeHooks(older, entries)
  assert.deepEqual(result.outdated.map(e => e.event), ['PostToolUse'])
  assert.equal(result.added.length, 0)
  assert.deepEqual(result.file, current)
})

test("the installer never removes someone else's hook from a group it shares, and ignores key order", () => {
  const entries = adapterEntries('C:/repos/Base/.claude/mods/codex/adapter.mts')
  const ours = entries[1]?.group.hooks[0]
  assert.ok(ours)
  const userHook = { type: 'command' as const, command: 'python mine.py' }
  const sharedFile: HooksFile = { hooks: { PostToolUse: [{ matcher: 'Bash', hooks: [ours, userHook] }] } }
  const shared = mergeHooks(sharedFile, entries.slice(1, 2))
  assert.deepEqual(shared.shared.map(e => e.event), ['PostToolUse'])
  assert.deepEqual(shared.file.hooks?.PostToolUse?.[0]?.hooks[1], userHook)
  // The same definition with its keys in another order is present, not outdated.
  const reordered: HooksFile = { hooks: { PostToolUse: [{ hooks: [{ timeout: ours.timeout, command: ours.command, type: 'command' }], matcher: entries[1]?.group.matcher }] } }
  assert.deepEqual(mergeHooks(reordered, entries.slice(1, 2)).present.length, 1)
})

test('a group of ours with a matcher our entry lacks loses it, and is present after', () => {
  const entries = adapterEntries('C:/repos/Base/.claude/mods/codex/adapter.mts')
  const stopEntry = entries[2]
  assert.ok(stopEntry)
  const withStar: HooksFile = { hooks: { Stop: [{ matcher: '*', hooks: structuredClone(stopEntry.group.hooks) }] } }
  const once = mergeHooks(withStar, [stopEntry])
  assert.equal(once.outdated.length, 1)
  assert.equal(mergeHooks(once.file, [stopEntry]).present.length, 1)
})

test('the installer is idempotent and reports an older adapter path instead of touching it', () => {
  const entries = adapterEntries('C:/repos/Base/.claude/mods/codex/adapter.mts')
  const once = mergeHooks(EXISTING, entries).file
  const twice = mergeHooks(once, entries)
  assert.equal(twice.added.length, 0)
  assert.deepEqual(twice.file, once)
  const moved = mergeHooks(once, adapterEntries('D:/elsewhere/.claude/mods/codex/adapter.mts'))
  assert.equal(moved.stale.length, 3)
  assert.equal(moved.added.length, 3)
})
