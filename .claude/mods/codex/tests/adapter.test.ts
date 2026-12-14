// Unit tests for the Codex adapter: how Codex's hook input maps onto the mods' functions and how
// their verdicts map back onto Codex's output. Run with (Node 24, from the repo root):
//
//   node --import ./.claude/mods/codex/resolve.ts --test .claude/mods/codex/tests/
//
// External processes (git, python, pre-commit, nvidia-smi) are faked through `Deps.run`; the
// stores live in a temp directory. The mods' own rules are tested by their own suites.

import assert from 'node:assert/strict'
import { spawnSync } from 'node:child_process'
import { copyFileSync, existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, utimesSync, writeFileSync } from 'node:fs'
import { homedir, tmpdir } from 'node:os'
import { dirname, join, resolve } from 'node:path'
import { test } from 'node:test'
import { fileURLToPath, pathToFileURL } from 'node:url'

import { formatRefusal, refusals } from '../../olo-command-guards/hooks/guards.ts'
import { backgrounds, buildLockFallback, commandOf, type Deps, appendsToLog, guidesNamed, hideUnstartedRuns, type HookInput, isLoggedRun, logFile, main, mcpFailed, postToolUse, preToolUse, quoteWord, responseText, stop } from '../codex.ts'
import { FileStore, isStale, newToken, ownerState, type RunOptions, type RunResult, takeOver } from '../engine.ts'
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

type Call = { argv: string[]; options: RunOptions }
type Responder = (argv: string[], options: RunOptions) => RunResult | undefined

const ok = (stdout = ''): RunResult => ({ exitCode: 0, stdout, stderr: '' })
const missing: RunResult = { exitCode: 127, stdout: '', stderr: 'ENOENT' }

/** A checkout on disk (optionally with the settings guards' scripts) and Deps whose processes `respond` answers. */
function setup(options: { settingsGuards?: boolean; stopHook?: boolean; branch?: string; respond?: Responder } = {}) {
  const base = mkdtempSync(join(tmpdir(), 'olo-codex-'))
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
  const store = JSON.parse(readFileSync(join(deps.stateDir, 'olo-command-guards.json'), 'utf8')) as Record<string, unknown>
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
  const store = JSON.parse(readFileSync(join(deps.stateDir, 'olo-evidence.json'), 'utf8')) as Record<string, { runs: { logPath: string | null }[] }>
  assert.deepEqual(Object.values(store)[0]?.runs.map(r => r.logPath), [log])
})

test('an argv-array command reaches the settings guards as the string the mods saw', async () => {
  const { top, deps, calls } = setup({ settingsGuards: true })
  await preToolUse({ ...bash(top, ''), tool_input: { command: ['git', 'push', '-u', 'origin', 'feature/thing'] } }, deps)
  const [guard] = pythonCalls(calls, 'claude-push-format-guard.py')
  assert.equal((JSON.parse(guard?.options.stdin ?? '{}') as { tool_input: { command: unknown } }).tool_input.command, 'git push -u origin feature/thing')
})

test('a store lock another hook process holds is reported, not swallowed', async () => {
  const { top, deps } = setup()
  deps.lockWaitMs = 200
  mkdirSync(join(deps.stateDir, 'olo-evidence.json.lock'), { recursive: true })
  const out = await postToolUse({ ...bash(top, 'OloEngine-Tests.exe --gtest_filter=Foo.*'), hook_event_name: 'PostToolUse', tool_response: 'x' }, deps)
  assert.match(contextOf(out) ?? '', /failed to run on this call: olo-evidence recording \(Error: the store lock .* stayed held/)
})

test("a lock whose owner process is gone is taken over at once", async () => {
  const { base } = setup()
  const file = join(base, 'state', 'm.json')
  const gone = spawnSync(process.execPath, ['-e', '']).pid
  mkdirSync(`${file}.lock`, { recursive: true })
  writeFileSync(join(`${file}.lock`, 'owner'), `${gone}-x`)
  const store = new FileStore(file, 200)
  await store.acquire()
  store.release()
  assert.equal(existsSync(`${file}.lock`), false)
})

test("olo-command-guards takes no lock unless it writes, so a stuck lock never degrades it", async () => {
  const { top, deps } = setup({ branch: 'feature/thing' })
  deps.lockWaitMs = 200
  mkdirSync(join(deps.stateDir, 'olo-command-guards.json.lock'), { recursive: true })
  assert.equal(await preToolUse(bash(top, 'git status'), deps), undefined)
  // The full, branch-aware refusal, not the fallback's.
  assert.equal(denial(await preToolUse(bash(top, 'git push'), deps)), formatRefusal(refusals('git push', 'feature/thing')))
})

test('taking over a stale lock removes only the stale one, and only one taker acts', () => {
  const { base } = setup()
  const lockDir = join(base, 'state', 'm.json.lock')
  mkdirSync(lockDir, { recursive: true })
  // The lock now names a live owner, not the stale one judged: it stays.
  writeFileSync(join(lockDir, 'owner'), `${process.pid}-fresh`)
  takeOver(lockDir, '999999-stale')
  assert.equal(readFileSync(join(lockDir, 'owner'), 'utf8'), `${process.pid}-fresh`)
  // Another taker holds the marker: this one does nothing.
  writeFileSync(join(lockDir, 'owner'), '999999-stale')
  mkdirSync(`${lockDir}.takeover`)
  takeOver(lockDir, '999999-stale')
  assert.equal(existsSync(lockDir), true)
  rmSync(`${lockDir}.takeover`, { recursive: true, force: true })
  // The stale lock itself is removed, and the marker with it.
  assert.equal(takeOver(lockDir, '999999-stale'), true)
  assert.equal(existsSync(lockDir), false)
  assert.equal(existsSync(`${lockDir}.takeover`), false)
  // A lock with no owner file yet is being taken right now unless it is old: left alone.
  mkdirSync(lockDir)
  assert.equal(takeOver(lockDir, undefined), false)
  assert.equal(existsSync(lockDir), true)
})

test('a takeover held by a killed taker makes acquire wait and give up, not spin', async () => {
  const { base } = setup()
  const file = join(base, 'state', 'm.json')
  mkdirSync(`${file}.lock`, { recursive: true })
  writeFileSync(join(`${file}.lock`, 'owner'), `${spawnSync(process.execPath, ['-e', '']).pid}-dead`)
  mkdirSync(`${file}.lock.takeover`)
  const started = Date.now()
  await assert.rejects(new FileStore(file, 300).acquire(), /stayed held/)
  assert.ok(Date.now() - started < 2000)
  // Once the marker is older than its stale age, the dead owner's lock is taken within the wait.
  const old = new Date(Date.now() - 10_000)
  utimesSync(`${file}.lock.takeover`, old, old)
  const store = new FileStore(file, 300)
  await store.acquire()
  store.release()
})

test('a takeover marker is stale when its taker is gone or its pid reused, never while it lives', () => {
  const { base } = setup()
  const lockDir = join(base, 'state', 'm.json.lock')
  mkdirSync(lockDir, { recursive: true })
  writeFileSync(join(lockDir, 'owner'), '999999-stale')
  const marker = `${lockDir}.takeover`
  // A live taker (this process, its real start time) keeps the marker past every short bound.
  mkdirSync(marker)
  writeFileSync(join(marker, 'owner'), newToken())
  const minute = new Date(Date.now() - 60_000)
  utimesSync(marker, minute, minute)
  // (Only past 15 min, longer than any hook lives, would it be stale regardless.)
  assert.equal(takeOver(lockDir, '999999-stale'), false)
  assert.equal(existsSync(marker), true)
  assert.equal(existsSync(lockDir), true)
  // The same pid with another start time is a reused pid: the taker is gone, the marker stale.
  writeFileSync(join(marker, 'owner'), `${process.pid}-${Math.round(Date.now() - process.uptime() * 1000) - 3_600_000}-reused`)
  assert.equal(takeOver(lockDir, '999999-stale'), false)
  assert.equal(existsSync(marker), false)
  // An empty owner file (killed between open and write) counts as none: stale after 5 s.
  mkdirSync(marker)
  writeFileSync(join(marker, 'owner'), '')
  const six = new Date(Date.now() - 6_000)
  utimesSync(marker, six, six)
  assert.equal(takeOver(lockDir, '999999-stale'), false)
  assert.equal(existsSync(marker), false)
  mkdirSync(marker)
  // A gone taker's marker is cleared at once, and the next attempt removes the stale lock.
  writeFileSync(join(marker, 'owner'), `${spawnSync(process.execPath, ['-e', '']).pid}-gone`)
  assert.equal(takeOver(lockDir, '999999-stale'), false)
  assert.equal(existsSync(marker), false)
  assert.equal(takeOver(lockDir, '999999-stale'), true)
  assert.equal(existsSync(lockDir), false)
})

test('isStale: cheapest test first, bounded by how long a hook can live', () => {
  const dead = `${spawnSync(process.execPath, ['-e', '']).pid}-1700000000000-x`
  assert.equal(isStale(newToken(), 1_000, 'lock'), false)
  assert.equal(isStale(newToken(), 16 * 60_000, 'lock'), true) // outlived any hook
  assert.equal(isStale(dead, 100, 'lock'), true)
  assert.equal(isStale(undefined, 6_000, 'marker'), true)
  assert.equal(isStale(undefined, 6_000, 'lock'), false)
  // A live owner within the bounds is never stale, whatever its age below them.
  assert.equal(isStale(newToken(), 59_000, 'lock'), false)
  assert.equal(isStale(newToken(), 5 * 60_000, 'lock'), false)
  // A reused pid is caught once a lock is over 2 s old, well inside the 20 s wait.
  const reused = `${process.pid}-${Math.round(Date.now() - process.uptime() * 1000) - 3_600_000}-r`
  assert.equal(isStale(reused, 1_000, 'lock'), false)
  assert.equal(isStale(reused, 3_000, 'lock'), true)
})

test("a token names its process: this one is alive, a reused pid is gone", () => {
  assert.equal(ownerState(newToken()), 'alive')
  assert.equal(ownerState(`${process.pid}-${Math.round(Date.now() - process.uptime() * 1000) - 3_600_000}-x`), 'gone')
  assert.equal(ownerState(`${spawnSync(process.execPath, ['-e', '']).pid}-1700000000000-x`), 'gone')
  assert.equal(ownerState(''), 'unknown')
})

test('a lock is released only by its owner', async () => {
  const { base } = setup()
  const file = join(base, 'state', 'm.json')
  const first = new FileStore(file)
  await first.acquire()
  // Another process declared it stale and took it over.
  rmSync(`${file}.lock`, { recursive: true, force: true })
  const second = new FileStore(file)
  await second.acquire()
  first.release()
  assert.equal(existsSync(`${file}.lock`), true)
  second.release()
  assert.equal(existsSync(`${file}.lock`), false)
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
  deps.lockWaitMs = 200
  mkdirSync(join(top, 'docs', 'agent-rules'), { recursive: true })
  writeFileSync(join(top, 'docs', 'agent-rules', 'glsl-shaders.md'), '# guide\n')
  mkdirSync(join(deps.stateDir, 'olo-read-gates.json.lock'), { recursive: true })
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
  assert.deepEqual(guidesNamed('cat /c/r/base/docs/agent-rules/testing-architecture.md', cwd), ['c:/r/base/docs/agent-rules/testing-architecture.md'])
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
  const store = readFileSync(join(deps.stateDir, 'olo-evidence.json'), 'utf8')
  assert.match(store, /OloEngine-Tests\.exe --gtest_filter=Foo/)
})

const visualsOf = (deps: Deps) => {
  const store = JSON.parse(readFileSync(join(deps.stateDir, 'olo-evidence.json'), 'utf8')) as Record<string, { visuals: { kind: string }[] }>
  return Object.values(store).flatMap(l => l.visuals.map(v => v.kind))
}

test('an olo_* MCP capture is a visual record; a failed one or a shell call naming it is not', async () => {
  const { top, deps } = setup()
  const mcp = (response: unknown): HookInput => ({ hook_event_name: 'PostToolUse', cwd: top, session_id: 's1', tool_name: 'mcp__oloeditor-7__olo_screenshot', tool_input: {}, tool_response: response, tool_use_id: 'm1' })
  await postToolUse(mcp({ isError: true, content: [] }), deps)
  await postToolUse({ ...bash(top, 'python mcp_client.py olo_screenshot'), hook_event_name: 'PostToolUse', tool_response: 'Traceback: editor not running' }, deps)
  assert.deepEqual(existsSync(join(deps.stateDir, 'olo-evidence.json')) ? visualsOf(deps) : [], [])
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
  Object.values(JSON.parse(readFileSync(join(deps.stateDir, 'olo-evidence.json'), 'utf8')) as Record<string, { runs: { kind: string; logPath: string | null; captured: { state: string } | null }[] }>)[0]?.runs ?? []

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

test('the gate writes nothing it hid: the stored ledger is byte-identical after it', async () => {
  const { top, deps } = setup({ respond: codeChanged })
  const log = join(top, 'run.log')
  writeFileSync(log, PASSED_LOG)
  await preToolUse(bash(top, 'cmake --build build-cached --target OloEngine-Tests && build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > run.log 2>&1'), deps)
  const file = join(deps.stateDir, 'olo-evidence.json')
  const before = readFileSync(file, 'utf8')
  assert.notEqual(denial(await preToolUse(bash(top, 'gh pr create --title t --body b'), deps)), undefined)
  assert.equal(readFileSync(file, 'utf8'), before)
})

test('gh pr create fails closed when the evidence record cannot be read', async () => {
  const { top, deps } = setup()
  mkdirSync(deps.stateDir, { recursive: true })
  writeFileSync(join(deps.stateDir, 'olo-evidence.json'), '{ not json')
  assert.match(denial(await preToolUse(bash(top, 'gh pr create --title t --body b'), deps)) ?? '', /its record could not be read/)
  // A run that needs the record is not held up by it, but is told it went unrecorded.
  assert.match(contextOf(await preToolUse(bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > run.log 2>&1'), deps)) ?? '', /could not record this run/)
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
  const run = (filter: string, id: string) => preToolUse({ ...bash(top, `build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=${filter} > ${log} 2>&1`), tool_use_id: id }, deps)
  await run('B.*', 'b') // recorded, never runs
  await run('C.*', 'c')
  assert.deepEqual(ledgerRuns(deps).map(r => [r.logPath === null, r.captured?.state ?? null]), [[true, 'unknown'], [true, 'unknown']])
})

test('in one call, an earlier pipeline on the same log is not frozen with the older result', async () => {
  const { top, deps } = setup()
  writeFileSync(join(top, 'run.log'), PASSED_LOG) // an older run's pass
  await preToolUse(bash(top, 'cmake --build build-cached --target OloEngine-Tests > run.log 2>&1 ; build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > RUN.log 2>&1'), deps)
  // The build is recorded and has not run: the test (same file, other spelling) will overwrite the log.
  assert.deepEqual(ledgerRuns(deps).map(r => [r.kind, r.captured?.state ?? null]), [['build', 'unknown'], ['test', null]])
})

test("an appending pipeline leaves this call's earlier runs on the log alone, and still freezes or clears earlier calls' runs", async () => {
  const { top, deps } = setup()
  const log = join(top, 'run.log')
  writeFileSync(log, PASSED_LOG)
  // This call: the test appends after the build, so the build keeps its log and is not frozen.
  await preToolUse(bash(top, 'cmake --build build-cached --target OloEngine-Tests > run.log 2>&1 ; build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* >> run.log 2>&1'), deps)
  assert.deepEqual(ledgerRuns(deps).map(r => [r.kind, r.logPath === null, r.captured]), [['build', false, null], ['test', false, null]])
  // An earlier call that ran is frozen by a later append; one that never ran is cleared.
  // The first call ran. Its output differs from what the log held: mtime alone can stay the same
  // within one coarse file-system tick (Linux), and a real run is never that fast.
  writeFileSync(log, `${PASSED_LOG}[ build and test output ]\n`)
  await preToolUse({ ...bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=Y.* > run.log 2>&1'), tool_use_id: 'y' }, deps) // recorded, never runs
  await preToolUse({ ...bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=Z.* >> run.log 2>&1'), tool_use_id: 'z' }, deps)
  assert.deepEqual(
    ledgerRuns(deps).map(r => [r.logPath === null, r.captured?.state ?? null]),
    // The build froze with no outcome (the log held only gtest output), the test with its pass.
    // Z appends to a log B may still be writing: Z is unknown too.
    [[true, null], [true, 'passed'], [true, 'unknown'], [true, 'unknown']],
  )
  assert.equal(appendsToLog('x 2>&1 | tee -a run.log'), true)
  assert.equal(appendsToLog('x | Out-File -Append run.log'), true)
  assert.equal(appendsToLog('x > run.log 2>&1'), false)
})

test('gh pr create fails closed on an unreadable record, unless the user approved it', async () => {
  const { top, deps } = setup()
  mkdirSync(deps.stateDir, { recursive: true })
  writeFileSync(join(deps.stateDir, 'olo-evidence.json'), '{ not json')
  assert.equal(denial(await preToolUse(bash(top, 'gh pr create --title t --body b # OLO_USER_APPROVED'), deps)), undefined)
})

test('gh pr create fails closed when the record of unstarted runs cannot be read', async () => {
  const { top, deps } = setup()
  await preToolUse(bash(top, 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=X.* > run.log 2>&1'), deps)
  writeFileSync(join(deps.stateDir, 'olo-codex-pending.json'), '{ not json')
  assert.match(denial(await preToolUse(bash(top, 'gh pr create --title t --body b'), deps)) ?? '', /which logged runs have started could not be read/)
  assert.equal(denial(await preToolUse(bash(top, 'gh pr create --title t --body b # OLO_USER_APPROVED'), deps)), undefined)
})

test("the gate reads only this checkout's and branch's ledger and stores nothing in another", async () => {
  const { top, deps } = setup()
  const other = { runs: [{ id: 'x-0-pre-0', at: 1, kind: 'test', command: 'x', config: 'Debug', scope: 'X.*', logPath: 'run.log', captured: null }], visuals: [] }
  mkdirSync(deps.stateDir, { recursive: true })
  writeFileSync(join(deps.stateDir, 'olo-evidence.json'), JSON.stringify({ 'ledger:c:/elsewhere|feature/other': other }))
  await preToolUse(bash(top, 'gh pr create --title t --body b'), deps)
  const store = JSON.parse(readFileSync(join(deps.stateDir, 'olo-evidence.json'), 'utf8')) as Record<string, unknown>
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
  // A build redirected only to a file sends nothing here: the test keeps the whole output.
  const { top: top2, deps: deps2 } = setup()
  await postToolUse({ ...bash(top2, 'cmake --build build-cached --target OloEngine-Tests > build.log 2>&1 ; OloEngine-Tests.exe --gtest_filter=X.*'), hook_event_name: 'PostToolUse', tool_response: PASSED_LOG }, deps2)
  assert.equal(ledgerRuns(deps2).at(-1)?.captured?.state, 'passed')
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
  const pending = JSON.parse(readFileSync(join(deps.stateDir, 'olo-codex-pending.json'), 'utf8')) as { runs: Record<string, { done?: boolean }> }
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
  const pending = JSON.parse(readFileSync(join(deps.stateDir, 'olo-codex-pending.json'), 'utf8')) as { runs: Record<string, { done?: boolean }> }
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
  mkdirSync(deps.stateDir, { recursive: true })
  const file = join(deps.stateDir, 'olo-evidence.json')
  writeFileSync(file, '{ not json')
  const out = await postToolUse({ ...bash(top, 'OloEngine-Tests.exe --gtest_filter=C.*'), hook_event_name: 'PostToolUse', tool_response: PASSED_LOG }, deps)
  assert.match(contextOf(out) ?? '', /olo-evidence recording/)
  assert.equal(readFileSync(file, 'utf8'), '{ not json')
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

test('Stop: clean pre-commit, or a checkout without the Stop hook, says nothing', async () => {
  const clean = setup({ stopHook: true, respond: argv => (argv[0] === 'pre-commit' ? ok('all Passed') : undefined) })
  assert.equal(await stop({ cwd: clean.top, stop_hook_active: false }, clean.deps), undefined)
  const other = setup()
  assert.equal(await stop({ cwd: other.top, stop_hook_active: false }, other.deps), undefined)
  assert.equal(other.calls.filter(c => c.argv[0] === 'pre-commit').length, 0)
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

test('a timed-out process tree is ended, so the hook process itself can exit', () => {
  // A hook process whose child starts a grandchild that holds the pipes for 20 s: the hook must
  // still exit soon after its 500 ms timeout, not when the grandchild lets go.
  const grandchild = "require('child_process').spawn(process.execPath, ['-e', 'setTimeout(() => {}, 20000)'], { stdio: 'inherit' }); setTimeout(() => {}, 20000)"
  const hook = `import { runProcess } from ${JSON.stringify(pathToFileURL(join(HERE, '..', 'engine.ts')).href)}
const r = await runProcess([process.execPath, '-e', ${JSON.stringify(grandchild)}], { timeoutMs: 500 })
console.log(r.exitCode)`
  const started = Date.now()
  const r = spawnSync(process.execPath, ['--input-type=module', '-e', hook], { encoding: 'utf8', env: childEnv(), timeout: 30_000 })
  assert.equal(r.stdout.trim(), '124', r.stderr)
  assert.ok(Date.now() - started < 8000, `the hook process lived ${Date.now() - started} ms`)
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
