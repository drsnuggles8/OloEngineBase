// The Codex side of the olo mods: maps one Codex command-hook call (JSON on stdin, Claude Code's
// hook schema) to the functions the mods and the repo's settings hooks already run in Claude
// Code, and maps their verdicts back to Codex's output JSON. No rule lives here: each check is
// the mod's own exported function or the repo's own `.claude/hooks/*.py` script, so the two
// agents refuse the same commands with the same text.
//
// Codex 0.177.3, read from its source (codex-rs/hooks, codex-rs/core/src/tools):
// - a shell call arrives as tool_name `Bash` with `tool_input.command` the command string;
//   an edit arrives as `apply_patch` with `tool_input.command` the patch text;
// - PostToolUse's `tool_response` for a shell call is the output text only (no exit code), and
//   only what the command printed before exec_command yielded;
// - PreToolUse may answer `permissionDecision: "deny"` with a reason, or `additionalContext`;
//   PostToolUse `additionalContext`; Stop `decision: "block"` with a reason, which continues the
//   turn with that reason as the prompt.

import { createHash } from 'node:crypto'
import { closeSync, existsSync, fstatSync, openSync, readFileSync, readSync, statSync } from 'node:fs'
import { homedir } from 'node:os'
import { dirname, isAbsolute, join, resolve, win32 } from 'node:path'
import { fileURLToPath } from 'node:url'

import { fallbackVerdict, guardCommand } from '../olo-command-guards/hooks/register.ts'
import type { EvidenceLedger } from '../olo-evidence/types'
import {
  APPROVAL_MARKER,
  type EvidenceScope,
  markersOf,
  outcomeOf,
  parseInvocations,
  prStatement,
  type RedirectSpan,
  redirectTarget,
  redirectTargetSpan,
  sameLogPath,
} from '../olo-evidence/hooks/ledger.ts'
import { splitStatements, stripComment } from '../olo-evidence/hooks/shell.ts'
import { afterCall, beforeCall, forgetIdentity, ledgerKey } from '../olo-evidence/hooks/register.ts'
import { formatTraps, matchTraps, type Trap } from '../olo-known-traps/hooks/traps.ts'
import { REPEAT_WINDOW_MS as TRAP_WINDOW_MS } from '../olo-known-traps/hooks/register.ts'
import { analyze, type Finding, formatFindings, normalize } from '../olo-output-truth/hooks/analyze.ts'
import { REPEAT_WINDOW_MS as FINDING_WINDOW_MS } from '../olo-output-truth/hooks/register.ts'
import { ancestors, DOCS, gateFor, guessRoot, newTestFileNotes, normPath, readGateMessage, relativeTo, resolvePath } from '../olo-read-gates/hooks/gates.ts'
import { type Engine, makeEngine, RecordStore, type RunOptions, type RunResult, runProcess, stateDir, type Store } from './engine.ts'
import { parsePatch } from './patch.ts'

export type HookEvent = 'pre-tool-use' | 'post-tool-use' | 'stop'

/** The fields of Codex's hook input this adapter reads (codex-rs/hooks/schema/generated/*.input.schema.json). */
export type HookInput = {
  hook_event_name?: string
  cwd?: string
  session_id?: string
  agent_id?: string
  tool_name?: string
  tool_input?: unknown
  tool_response?: unknown
  tool_use_id?: string
  stop_hook_active?: boolean
}

export type HookOutput = Record<string, unknown>

export type Deps = {
  run: (argv: readonly string[], options: RunOptions) => Promise<RunResult>
  now: () => number
  /** Where the per-mod stores live. */
  stateDir: string
  /** `.claude/mods`: the mods this adapter loads. */
  modsRoot: string
  /** Override filesystem case sensitivity for log-path comparison (defaults to platform/path rules). */
  caseInsensitivePaths?: boolean
  /** Override store creation (defaults to a RecordStore under `stateDir`). */
  openStore?: (mod: string) => Store
}

export function defaultDeps(): Deps {
  return {
    run: runProcess,
    now: Date.now,
    stateDir: stateDir(),
    modsRoot: resolve(dirname(fileURLToPath(import.meta.url)), '..'),
  }
}

// ------------------------------------------------------------------ helpers ---

/** The shell command of a `Bash` call (a string; an argv array is joined), or the patch text of `apply_patch`. */
export function commandOf(input: HookInput): string {
  const toolInput = input.tool_input
  if (typeof toolInput !== 'object' || toolInput === null) {
    return ''
  }
  const command = (toolInput as { command?: unknown }).command
  if (typeof command === 'string') {
    return command
  }
  // Each argv element is one word: quote it, so text inside an element (a `#`, a `;`, a marker)
  // never reads as shell syntax. `['bash', '-lc', 'git push -f', '# OLO_USER_APPROVED']` runs
  // the push with the last element as $0, and must not read as an approved push.
  return Array.isArray(command) ? command.map(arg => quoteWord(String(arg))).join(' ') : ''
}

export function quoteWord(word: string): string {
  return /^[\w@%+=:,./\\-]+$/.test(word) ? word : `'${word.replace(/'/g, `'\\''`)}'`
}

/** The text a tool printed: Codex sends a shell call's output as a string. */
export function responseText(response: unknown): string {
  if (typeof response === 'string') {
    return response
  }
  if (typeof response === 'object' && response !== null) {
    const r = response as { output?: unknown; stdout?: unknown; stderr?: unknown }
    if (typeof r.output === 'string') {
      return r.output
    }
    if (typeof r.stdout === 'string' || typeof r.stderr === 'string') {
      return [r.stdout, r.stderr].filter(s => typeof s === 'string').join('\n')
    }
    return JSON.stringify(response)
  }
  return ''
}

function cwdOf(input: HookInput): string {
  return typeof input.cwd === 'string' && input.cwd.length > 0 ? input.cwd : process.cwd()
}

function engineFor(deps: Deps, mod: string, cwd: string, store: Store): Engine {
  return makeEngine({ cwd, pluginRoot: join(deps.modsRoot, mod), store, now: deps.now, run: deps.run })
}

function storeFor(deps: Deps, mod: string): Store {
  return deps.openStore?.(mod) ?? new RecordStore(join(deps.stateDir, mod))
}

/**
 * Runs `work` with a `$` for `mod`. The store is read on its first use, so a step that never
 * touches it never fails on it. `eager` reads it before the mod runs instead: for olo-evidence,
 * whose best-effort recording swallows its own store errors, so a record it could not read would
 * lose an entry silently. Read here, the failure throws to the caller, which reports it.
 */
async function withMod<T>(deps: Deps, mod: string, cwd: string, work: ($: Engine) => Promise<T>, options: { eager?: boolean } = {}): Promise<T> {
  const store = storeFor(deps, mod)
  if (mod === 'olo-evidence') {
    forgetIdentity() // its cached checkout belongs to whichever call came before
  }
  if (options.eager === true) {
    store.read()
  }
  return work(engineFor(deps, mod, cwd, store))
}

async function gitTop(deps: Deps, cwd: string): Promise<string | undefined> {
  const r = await deps.run(['git', 'rev-parse', '--show-toplevel'], { cwd, timeoutMs: 5000 })
  return r.exitCode === 0 && r.stdout.trim().length > 0 ? r.stdout.trim() : undefined
}

/** A short session key, so throttles and read records stay per conversation and per subagent. */
function loopKey(input: HookInput): string {
  const agent = typeof input.agent_id === 'string' && input.agent_id.length > 0 ? input.agent_id : 'main'
  return `${input.session_id ?? 'session'}|${agent}`
}

function preDeny(reason: string): HookOutput {
  return { hookSpecificOutput: { hookEventName: 'PreToolUse', permissionDecision: 'deny', permissionDecisionReason: reason } }
}

function context(event: 'PreToolUse' | 'PostToolUse', text: string): HookOutput {
  return { hookSpecificOutput: { hookEventName: event, additionalContext: text } }
}

// ---------------------------------------------------- the repo's settings hooks ---

/**
 * The PreToolUse guards `.claude/settings.json` runs in Claude Code, by script. They are the
 * project's hooks, so like Claude Code this runs the copy in the checkout the command runs in,
 * and only in a checkout that has them. `when` skips a script whose own trigger cannot match.
 */
export const SETTINGS_GUARDS = [
  { script: 'claude-build-lock-guard.py', timeoutMs: 15_000, when: (_: string) => true, failClosed: true },
  { script: 'claude-issue-create-guard.py', timeoutMs: 15_000, when: (c: string) => /\bissue\b/i.test(c) && /\bcreate\b/i.test(c), failClosed: false },
  // Runs pre-commit (minutes, and it rewrites files): last, and only when nothing refused the push.
  { script: 'claude-push-format-guard.py', timeoutMs: 660_000, when: (c: string) => /\bpush\b/i.test(c), failClosed: false },
] as const

const PYTHONS = ['python', 'python3'] as const

type GuardResult = { kind: 'allow' } | { kind: 'deny'; reason: string } | { kind: 'unavailable'; why: string }

/** Runs one settings guard with Codex's hook input on stdin, as Claude Code runs it. */
export async function runSettingsGuard(deps: Deps, script: string, input: HookInput, top: string, cwd: string, timeoutMs: number): Promise<GuardResult> {
  const path = join(top, '.claude', 'hooks', script)
  let why = 'neither python nor python3 is on PATH'
  for (const python of PYTHONS) {
    const r = await deps.run([python, path], { cwd, stdin: JSON.stringify(input), timeoutMs, env: { CLAUDE_PROJECT_DIR: top } })
    if (r.exitCode === 127) {
      continue
    }
    const out = r.stdout.trim()
    if (out.length === 0) {
      if (r.exitCode === 0) {
        return { kind: 'allow' }
      }
      why = `${python} ${script} exited ${r.exitCode} with no verdict: ${r.stderr.trim().split('\n').slice(-3).join(' ')}`
      continue
    }
    try {
      const parsed = JSON.parse(out) as { hookSpecificOutput?: { permissionDecision?: string; permissionDecisionReason?: string } }
      const spec = parsed.hookSpecificOutput
      return spec?.permissionDecision === 'deny' ? { kind: 'deny', reason: spec.permissionDecisionReason ?? `${script} refused this command.` } : { kind: 'allow' }
    } catch {
      why = `${python} ${script} printed no JSON verdict (exit ${r.exitCode})`
    }
  }
  return { kind: 'unavailable', why }
}

const BUILD_LOCK_MARKERS = ['build-lock.ps1', 'OLO_NOT_A_BUILD', 'OLO_BUILD_LOCK_OVERRIDE', 'OLO_BUILD_LOCK_BYPASS']
const BUILD_TOOLS = ['cmake --build', 'ninja', 'msbuild', 'MSBuild']

/** `.claude/settings.json`'s own fallback when Python cannot run the build-lock guard: fail CLOSED on anything that looks like a build. */
export function buildLockFallback(command: string): string | undefined {
  if (BUILD_LOCK_MARKERS.some(m => command.includes(m)) || !BUILD_TOOLS.some(t => command.includes(t))) {
    return undefined
  }
  return (
    'Blocked: Python is unavailable, so the build-lock guard cannot classify this command and fails CLOSED rather than letting an unlocked build through. ' +
    'Route the build through .claude/skills/run-oloengine/build-lock.ps1, install Python, or add the literal marker OLO_NOT_A_BUILD in a trailing comment if this only mentions a build tool.'
  )
}

// ----------------------------------------------------------------- PreToolUse ---

/** A logged pipeline: its text with the log path made absolute, that path, and whether it runs conditionally. */
export type LoggedRun = { pipeline: string; log: string; conditional?: boolean }

/**
 * A redirect target as the file it names, expanding only what the hook shell (PowerShell, or cmd)
 * expands the same way for every process: `$env:NAME`, `%NAME%`, `$PWD` (the call's directory)
 * and a leading `~`. Any other `$name` is a shell variable this hook cannot see, so the file is
 * unknown (undefined), as it is when a variable is not set. A Git Bash drive path (`/c/x`) is
 * mapped after expansion, and a relative path resolves against the call's directory.
 */
export function logFile(target: string, cwd: string, env: NodeJS.ProcessEnv = process.env): string | undefined {
  let unknown = false
  let t = target.replace(/^~(?=[\\/]|$)/, homedir())
  t = t.replace(/\$env:(\w+)|%(\w+)%|\$\{?PWD\}?(?!\w)|\$\{?\w+\}?/gi, (whole, a?: string, b?: string) => {
    if (/^\$\{?PWD\}?$/i.test(whole)) {
      return cwd
    }
    const value = a !== undefined || b !== undefined ? env[a ?? b ?? ''] : undefined
    if (value === undefined) {
      unknown = true
      return whole
    }
    return value
  })
  if (unknown) {
    return undefined
  }
  if (process.platform === 'win32') {
    // Git Bash exists only on Windows; elsewhere `/c/...` is an ordinary path.
    t = t.replace(/^\/([A-Za-z])\//, (_, drive: string) => `${drive.toUpperCase()}:/`)
  }
  // resolve() also normalises an absolute path (`sub/../x` is `x`), so one file has one spelling.
  // A drive path is absolute on any platform (the tests run on Linux too).
  return (/^[A-Za-z]:[\\/]/.test(t) ? win32.resolve(t) : resolve(cwd, t)).replace(/\\/g, '/')
}

/** The command leaves something running after it returns (`&`, `nohup`, `Start-Job`, `Start-Process`, `Start-ThreadJob`). */
export function backgrounds(command: string): boolean {
  return /(?:^|[^&>])&\s*(?:$|[;\n)])/m.test(command) || /\b(?:nohup|Start-Job|Start-ThreadJob|Start-Process)\b/i.test(command)
}

/** The pipeline appends to its log (`>>`, `tee -a`, `-Append`) instead of overwriting it. */
export function appendsToLog(pipeline: string): boolean {
  return /(?:^|[^0-9&>])(?:\*|[12])?>>/.test(pipeline) || /\|\s*tee\s+-a\b/i.test(pipeline) || /\s-Append\b/i.test(pipeline)
}

/** The command's PR statement carries the user's approval in its own trailing comment, as olo-evidence reads it. */
function prApproved(command: string): boolean {
  const statement = prStatement(command)
  return statement !== undefined && markersOf(statement).includes(APPROVAL_MARKER)
}

/** True when the pipeline diverts both stdout and stderr away from the shell response (not stderr-only or tee). */
export function divertsOutput(pipeline: string): boolean {
  const code = stripComment(pipeline)
  if (/\|\s*(?:tee|Tee-Object)\b/i.test(code)) {
    return false
  }
  if (/(?:^|[^0-9&>])[*&]>>?\s*(?:"[^"]+"|'[^']+'|[^\s"'|;&<>]+)/.test(code)) {
    return true
  }
  let stdoutAt: number | undefined
  for (const m of code.matchAll(/(?:^|[^0-9&>*])1?>>?\s*(?:"[^"]+"|'[^']+'|(?!&)[^\s"'|;&<>]+)/g)) {
    stdoutAt = m.index
  }
  const outFileAt = /\|\s*Out-File\b/i.exec(code)?.index
  if (stdoutAt !== undefined && /1?>&2/.test(code.slice(stdoutAt))) {
    stdoutAt = undefined
  }
  if (stdoutAt === undefined && outFileAt === undefined) {
    return false
  }
  if (/(?:^|[^0-9&>])2>>?\s*(?:"[^"]+"|'[^']+'|(?!&)[^\s"'|;&<>]+)/.test(code)) {
    return true
  }
  for (const m of code.matchAll(/2>&1/g)) {
    const at = m.index ?? -1
    if ((stdoutAt !== undefined && at > stdoutAt) || (outFileAt !== undefined && at < outFileAt)) {
      return true
    }
  }
  return false
}

/**
 * The command's pipelines that start a build or test run and send its output to a log file. The
 * log is resolved here, once, and the recorded text names it absolutely: a later call from another
 * directory must find the same file.
 */
export function loggedRuns(command: string, cwd: string): LoggedRun[] {
  return pipelineEntries(command).flatMap(p => {
    const span = parseInvocations(p.text).length > 0 ? redirectTargetSpan(p.text) : null
    const log = span === null ? undefined : logFile(span.target, cwd)
    return span === null || log === undefined ? [] : [{ pipeline: withTarget(p.text, span, log), log, conditional: p.conditional }]
  })
}

/** `pipeline` with its parsed redirect target `span` replaced by `log` (quoted if it needs to be). */
function withTarget(pipeline: string, span: RedirectSpan, log: string): string {
  const text = span.quoted || !/\s/.test(log) ? log : `"${log}"`
  return `${pipeline.slice(0, span.start)}${text}${pipeline.slice(span.end)}`
}

/** Build or test pipelines with a redirect whose file this hook cannot resolve (an unseen shell variable). */
export function unresolvedLoggedPipelines(command: string, cwd: string): string[] {
  return pipelines(command).filter(p => {
    const target = parseInvocations(p).length > 0 ? redirectTarget(p) : null
    return target !== null && logFile(target, cwd) === undefined
  })
}

export function isLoggedRun(command: string): boolean {
  return loggedRuns(command, '/').length > 0
}

/** The build and test pipelines that are not logged: PostToolUse records them from the call's output. */
export function unloggedRuns(command: string, cwd: string): string[] {
  const logged = new Set(loggedRuns(command, cwd).map(r => r.pipeline))
  return pipelines(command).filter(p => parseInvocations(p).length > 0 && !loggedRuns(p, cwd).some(r => logged.has(r.pipeline)))
}

type PipelineEntry = { text: string; conditional: boolean }

const CONDITIONAL_HEAD = /^(?:if|elif|else|catch|while|until)\b/i

/** Tracks unclosed `(` / `{` blocks opened by conditional statements (`&&`, `||`, `if`/`else`/`catch`). */
function scanGroupDelimiters(text: string, stack: boolean[], startsConditional: boolean): void {
  const code = stripComment(text)
  let quote: '"' | "'" | undefined
  for (let i = 0; i < code.length; i += 1) {
    const c = code[i] ?? ''
    if (quote !== undefined) {
      if (c === '\\' && quote === '"' && i + 1 < code.length) {
        i += 1
        continue
      }
      if (c === quote) {
        quote = undefined
      }
      continue
    }
    if (c === '"' || c === "'") {
      quote = c
      continue
    }
    if (c === '(' || c === '{') {
      stack.push(startsConditional || stack.some(Boolean))
    } else if ((c === ')' || c === '}') && stack.length > 0) {
      stack.pop()
    }
  }
}

/** The command's pipelines, with whether each runs conditionally (behind `&&`, `||`, or inside a conditional group). */
function pipelineEntries(command: string): PipelineEntry[] {
  const out: PipelineEntry[] = []
  const condStack: boolean[] = []
  for (const s of splitStatements(command)) {
    if (s.separator === '|' && out.length > 0) {
      const last = out[out.length - 1]!
      last.text += ` | ${s.text}`
      scanGroupDelimiters(s.text, condStack, last.conditional)
    } else {
      const startsConditional = s.separator === '&&' || s.separator === '||' || CONDITIONAL_HEAD.test(s.text)
      const conditional = startsConditional || condStack.some(Boolean)
      out.push({ text: s.text, conditional })
      scanGroupDelimiters(s.text, condStack, startsConditional)
    }
  }
  return out
}

/** The command's pipelines: statements joined by `|` stay together (`x 2>&1 | tee run.log`). */
function pipelines(command: string): string[] {
  return pipelineEntries(command).map(p => p.text)
}

/** The id suffix of a pipeline recorded at PreToolUse; its runs are `<base>-0`, `<base>-1`, ... */
const PRE_ID = '-pre'
const PRE_RUN = /^(.*-pre)-\d+$/
const PENDING_MOD = 'olo-codex-pending'
const PENDING_KEEP_MS = 7 * 24 * 60 * 60 * 1000
// How long an earlier call's recorded run may still be queued behind its own command: longer than
// a full build and test run takes, shorter than a day of leftovers.
const QUEUED_WINDOW_MS = 3 * 60 * 60 * 1000

const APPEND_SAMPLE = 64 * 1024
const APPEND_TAIL_BYTES = 3_000_000

/** What a log file looked like when its run was recorded, before the run started: null when it did not exist. */
export type LogState = { mtimeMs: number; size: number } | null
/** Prefix fingerprint of an existing log before an appending run, to isolate its output range. */
export type LogPrefix = { offset: number; hash: string }
/** One pipeline recorded at PreToolUse, by its id base. */
export type PendingRun = { log: string; before: LogState; at: number; done?: boolean; append?: LogPrefix }

function logState(path: string): LogState {
  try {
    const st = statSync(path)
    return { mtimeMs: st.mtimeMs, size: st.size }
  } catch {
    return null
  }
}

function readChunk(fd: number, offset: number, length: number): Buffer {
  const buf = Buffer.alloc(length)
  let total = 0
  while (total < length) {
    const n = readSync(fd, buf, total, length - total, offset + total)
    if (n === 0) {
      break
    }
    total += n
  }
  return total === length ? buf : buf.subarray(0, total)
}

function hashPrefixFromFd(fd: number, size: number): string {
  if (size <= 0) {
    return ''
  }
  const hash = createHash('sha1')
  if (size <= FS_READ_LIMIT) {
    hash.update(readChunk(fd, 0, size))
  } else {
    hash.update(readChunk(fd, 0, APPEND_SAMPLE))
    hash.update(readChunk(fd, size - APPEND_SAMPLE, APPEND_SAMPLE))
    hash.update(`:${size}`)
  }
  return hash.digest('hex')
}

function snapshotLog(path: string, recordAppend: boolean): { before: LogState; append?: LogPrefix } {
  let fd: number | undefined
  try {
    fd = openSync(path, 'r')
    const st = fstatSync(fd)
    const before = { mtimeMs: st.mtimeMs, size: st.size }
    if (!recordAppend || st.size <= 0) {
      return { before }
    }
    return { before, append: { offset: st.size, hash: hashPrefixFromFd(fd, st.size) } }
  } catch {
    return { before: null }
  } finally {
    if (fd !== undefined) {
      try {
        closeSync(fd)
      } catch {
        // Ignore close errors.
      }
    }
  }
}

type AppendedSlice = { kind: 'missing' } | { kind: 'unattributable' } | { kind: 'slice'; text: string }

function readAppendedSlice(path: string, append: LogPrefix): AppendedSlice {
  let fd: number | undefined
  try {
    fd = openSync(path, 'r')
    const st = fstatSync(fd)
    if (!st.isFile()) {
      return { kind: 'missing' }
    }
    if (st.size < append.offset || hashPrefixFromFd(fd, append.offset) !== append.hash) {
      return { kind: 'unattributable' }
    }
    const start = Math.max(append.offset, st.size - APPEND_TAIL_BYTES)
    const len = st.size - start
    return { kind: 'slice', text: len === 0 ? '' : readChunk(fd, start, len).toString('utf8') }
  } catch (error) {
    return (error as NodeJS.ErrnoException).code === 'ENOENT' ? { kind: 'missing' } : { kind: 'unattributable' }
  } finally {
    if (fd !== undefined) {
      try {
        closeSync(fd)
      } catch {
        // Ignore close errors.
      }
    }
  }
}

/** A run recorded at PreToolUse whose log is exactly as it was then (same mtime and size): it has not run. */
/** The pending pipeline's log is exactly as it was when it was recorded: still missing, or the same mtime and size. */
function unchanged(p: PendingRun, stateOf: (path: string) => LogState): boolean {
  const now = stateOf(p.log)
  return p.before === null ? now === null : now !== null && now.mtimeMs === p.before.mtimeMs && now.size === p.before.size
}

function notStarted(runId: string, pending: Readonly<Record<string, PendingRun>>, stateOf: (path: string) => LogState): boolean {
  const base = PRE_RUN.exec(runId)?.[1]
  const p = base === undefined ? undefined : pending[base]
  return p !== undefined && unchanged(p, stateOf)
}

const SHARED_LOG = {
  state: 'unknown' as const,
  detail: 'its log was shared with an earlier run that may still have been writing it: give each run its own log and run it again',
  failed: [],
  ran: 0,
  skipped: 0,
}
const UNATTRIBUTABLE_APPEND = {
  state: 'unknown' as const,
  detail: 'its appended output could not be separated from the rest of the log: give each run its own log and run it again',
  failed: [],
  ran: 0,
  skipped: 0,
}
const UNATTRIBUTABLE_SAME_LOG = {
  state: 'unknown' as const,
  detail: 'its output could not be separated from another run of the same kind in this log: give each run its own log and run it again',
  failed: [],
  ran: 0,
  skipped: 0,
}
const NOT_STARTED = { state: 'unknown' as const, detail: 'its log is unchanged since the run was recorded: it has not run yet, or never ran', failed: [], ran: 0, skipped: 0 }

/**
 * The ledger with every pre-recorded run that has not started shown as unknown: a later guard, the
 * sandbox or an approval prompt stopped it, or it waits behind an earlier statement of its command.
 * Such a run must not be judged from the older run its log still holds. A log that is gone is left
 * to the gate, which finds that run unknown anyway; a run recorded after it ran is never touched.
 */
export function hideUnstartedRuns(ledger: EvidenceLedger, pending: Readonly<Record<string, PendingRun>>, stateOf: (path: string) => LogState): EvidenceLedger {
  return {
    ...ledger,
    runs: ledger.runs.map(run => (run.logPath !== null && notStarted(run.id, pending, stateOf) ? { ...run, logPath: null, captured: NOT_STARTED } : run)),
  }
}

function evaluateAppendedRun(run: EvidenceLedger['runs'][number], append: LogPrefix, freeze: boolean): EvidenceLedger['runs'][number] {
  const slice = readAppendedSlice(run.logPath!, append)
  if (slice.kind === 'missing') {
    return freeze ? { ...run, logPath: null } : run
  }
  if (slice.kind === 'unattributable') {
    return { ...run, logPath: null, captured: UNATTRIBUTABLE_APPEND }
  }
  const outcome = outcomeOf(run.kind, slice.text)
  if (outcome.state !== 'unknown') {
    return { ...run, logPath: null, captured: outcome }
  }
  return freeze
    ? { ...run, logPath: null }
    : { ...run, logPath: null, captured: { state: 'unknown', detail: 'no result in its output', failed: [], ran: 0, skipped: 0 } }
}

/** Evaluates any active appended run from only its appended byte range, without mutating the stored ledger. */
function evaluateAppendedRuns(ledger: EvidenceLedger, pending: Readonly<Record<string, PendingRun>>): EvidenceLedger {
  return {
    ...ledger,
    runs: ledger.runs.map(run => {
      if (run.logPath === null) {
        return run
      }
      const base = PRE_RUN.exec(run.id)?.[1]
      const append = base === undefined ? undefined : pending[base]?.append
      return append === undefined ? run : evaluateAppendedRun(run, append, false)
    }),
  }
}

async function readPending(deps: Deps): Promise<Record<string, PendingRun>> {
  return ((await storeFor(deps, PENDING_MOD).get('runs')) as Record<string, PendingRun> | undefined) ?? {}
}

async function currentLedgerKey(deps: Deps, cwd: string): Promise<string | undefined> {
  const [top, branch] = await Promise.all([
    gitTop(deps, cwd),
    deps.run(['git', 'rev-parse', '--abbrev-ref', 'HEAD'], { cwd, timeoutMs: 5000 }).then(r => (r.exitCode === 0 ? r.stdout.trim() : undefined)),
  ])
  return top !== undefined && branch !== undefined && branch.length > 0 ? ledgerKey(top, branch) : undefined
}

/**
 * Runs the PR gate on a view of this branch's ledger in which unstarted runs show as unknown. The
 * view lives only in the `$` handed to the gate: nothing hidden is ever written, so a run still in
 * progress keeps its log even if this hook is killed, and a later gate judges it from what the log
 * then says.
 */
async function gateWithUnstartedHidden($: Engine, deps: Deps, cwd: string, fullCommand: string): Promise<{ refusal?: string; note?: string }> {
  // The gate sees only the PR statement: a build or test run elsewhere in the command must not be
  // frozen here, before recordLoggedRuns has cleared the runs that never started.
  const command = prStatement(fullCommand)?.text ?? fullCommand
  const key = await currentLedgerKey(deps, cwd)
  const original = key === undefined ? undefined : ((await $.store.get(key)) as EvidenceLedger | undefined)
  const scope = evidenceScope(deps)
  if (key === undefined || original === undefined || !Array.isArray(original.runs)) {
    return { refusal: await beforeCall($ as never, command, scope) }
  }
  let pending: Record<string, PendingRun>
  try {
    pending = await readPending(deps)
  } catch (error) {
    if (prApproved(command)) {
      return { note: `olo codex adapter: the record of which logged runs have started could not be read (${String(error)}); the user approved this PR.` }
    }
    // Without it a run that never started would be judged from the older run its log holds.
    return {
      refusal:
        `olo-evidence refused this: the record of which logged runs have started could not be read (${String(error)}). ` +
        `Fix or move the file named above (under ${join(deps.stateDir, PENDING_MOD)}), then retry.`,
    }
  }
  const shown = evaluateAppendedRuns(hideUnstartedRuns(original, pending, logState), pending)
  const hidden = new Map(original.runs.filter((run, i) => shown.runs[i] !== run).map(run => [run.id, run]))
  const view: Engine = {
    ...$,
    store: {
      get: async k => (k === key ? shown : $.store.get(k)),
      // A write the gate makes goes to the real ledger, with the hidden runs as they really are.
      set: async (k, v) => $.store.set(k, k === key ? { ...(v as EvidenceLedger), runs: (v as EvidenceLedger).runs.map(run => hidden.get(run.id) ?? run) } : v),
    },
  }
  return { refusal: await beforeCall(view as never, command, scope) }
}

/** Pending bases still referenced by any ledger run that reads from a log file. */
function referencedPendingBases(deps: Deps): Set<string> {
  const referenced = new Set<string>()
  const all = storeFor(deps, 'olo-evidence').read()
  for (const value of Object.values(all)) {
    const runs = (value as Partial<EvidenceLedger> | undefined)?.runs
    if (!Array.isArray(runs)) {
      continue
    }
    for (const r of runs) {
      if (r.logPath !== null) {
        const base = PRE_RUN.exec(r.id)?.[1]
        if (base !== undefined) {
          referenced.add(base)
        }
      }
    }
  }
  return referenced
}

/** True only when `run` unconditionally truncates its log (not an append, and not behind `&&`/`||`). */
function certainlyTruncates(run: LoggedRun): boolean {
  return !appendsToLog(run.pipeline) && run.conditional !== true
}

/**
 * Runs in one call that share a log without a guaranteed truncation between them and have the same
 * invocation kind (across pipelines or within one wrapped pipeline): their output ranges cannot be
 * separated. A conditional overwrite behind `&&` or `||` may be skipped, so it does not start a
 * new group; when the log already existed and a later pipeline appends to it, a skipped conditional
 * overwrite would otherwise inherit the pre-existing log once the append changes mtime/size.
 */
function sameCallMixedKinds(runs: readonly LoggedRun[], caseInsensitive?: boolean, existingBefore?: readonly boolean[]): Set<string> {
  const mixed = new Set<string>()
  const groups: { log: string; indices: number[] }[] = []
  for (const [i, run] of runs.entries()) {
    const truncates = certainlyTruncates(run)
    let group: { log: string; indices: number[] } | undefined
    if (!truncates) {
      for (let j = groups.length - 1; j >= 0; j -= 1) {
        if (sameLogPath(groups[j]!.log, run.log, caseInsensitive)) {
          group = groups[j]
          break
        }
      }
    }
    if (group === undefined) {
      group = { log: run.log, indices: [] }
      groups.push(group)
    }
    group.indices.push(i)
  }
  for (const group of groups) {
    const byKind = new Map<string, number[]>()
    for (const idx of group.indices) {
      for (const inv of parseInvocations(runs[idx]!.pipeline)) {
        const list = byKind.get(inv.kind) ?? []
        list.push(idx)
        byKind.set(inv.kind, list)
      }
    }
    for (const [kind, indices] of byKind) {
      if (indices.length > 1) {
        for (const idx of indices) {
          mixed.add(`${idx}|${kind}`)
        }
      }
    }
    if (existingBefore !== undefined && !certainlyTruncates(runs[group.indices[0]!]!)) {
      for (let pos = 0; pos < group.indices.length; pos += 1) {
        const idx = group.indices[pos]!
        const run = runs[idx]!
        if (
          run.conditional === true &&
          !appendsToLog(run.pipeline) &&
          existingBefore[idx] === true &&
          group.indices.some(other => other !== idx && appendsToLog(runs[other]!.pipeline))
        ) {
          for (const inv of parseInvocations(run.pipeline)) {
            mixed.add(`${idx}|${inv.kind}`)
          }
        }
      }
    }
  }
  return mixed
}

/**
 * Records each logged pipeline before it runs. Its log's state goes to the pending store first, so
 * no run is ever recorded without it. Before a new run is about to overwrite a log, an earlier run
 * still waiting on that same unchanged log never ran: it is recorded as unknown, so freezing the
 * log cannot hand it the older run's result. Then the log is frozen for the runs it does back.
 */
async function recordLoggedRuns(deps: Deps, cwd: string, runs: readonly LoggedRun[], toolUseId: string): Promise<void> {
  const same = (a: string, b: string) => sameLogPath(a, b, deps.caseInsensitivePaths)
  const scope = evidenceScope(deps)
  const key = await currentLedgerKey(deps, cwd)
  if (key === undefined) {
    return
  }
  const referenced = referencedPendingBases(deps)
  const bases = runs.map((_, i) => `${toolUseId}-${i}${PRE_ID}`)
  const snapshots = runs.map((run, i) => {
    const truncates = !appendsToLog(run.pipeline)
    const truncatedEarlier = runs.slice(0, i).some(earlier => same(earlier.log, run.log) && certainlyTruncates(earlier))
    return snapshotLog(run.log, !truncates && !truncatedEarlier)
  })
  await withMod(deps, PENDING_MOD, cwd, async $ => {
    const now = deps.now()
    const stored = ((await $.store.get('runs')) as Record<string, PendingRun> | undefined) ?? {}
    const kept = Object.fromEntries(Object.entries(stored).filter(([base, p]) => now - p.at < PENDING_KEEP_MS || referenced.has(base)))
    const added = Object.fromEntries(
      runs.map((run, i) => {
        const snap = snapshots[i]!
        return [bases[i], { log: run.log, before: snap.before, at: now, ...(snap.append === undefined ? {} : { append: snap.append }) }]
      }),
    )
    await $.store.set('runs', { ...kept, ...added })
  })
  const pending = await readPending(deps)
  const mixed = sameCallMixedKinds(
    runs,
    deps.caseInsensitivePaths,
    snapshots.map(s => s.before !== null),
  )
  await withMod(
    deps,
    'olo-evidence',
    cwd,
    async $ => {
      // Stage every ledger update for this call in memory and commit once at the end, so a failed
      // write (e.g. ENOSPC) can never leave partial or un-marked mixed/shared entries behind.
      const staged = new Map<string, unknown>()
      const tx: Engine = {
        ...$,
        store: {
          get: async k => (staged.has(k) ? staged.get(k) : $.store.get(k)),
          set: async (k, v) => {
            staged.set(k, v)
          },
        },
      }
      const mine = (id: string) => bases.some(base => id.startsWith(`${base}-`))
      for (const [i, run] of runs.entries()) {
        const truncates = certainlyTruncates(run)
        // An earlier call's run on this log that has not written it yet may still be running: if it
        // writes later, this run's log would change and this run would take that output. Such a
        // shared log can back neither run, so this one is recorded unknown too.
        // From the pending record, not the ledger: an earlier run already cleared (no log path)
        // or whose ledger write failed may be queued all the same. Any other call's pipeline on
        // this log whose log is still exactly as it was then has not written it yet.
        const now = deps.now()
        const shared = Object.entries(pending).some(
          ([base, p]) => !bases.includes(base) && p.done !== true && now - p.at < QUEUED_WINDOW_MS && same(p.log, run.log) && unchanged(p, logState),
        )
        const ledger = (await tx.store.get(key)) as EvidenceLedger | undefined
        if (ledger !== undefined && Array.isArray(ledger.runs)) {
          // A run waiting on this log that has not started is unknown: from an earlier call, if
          // its log is unchanged since it was recorded (an approval prompt or a guard stopped
          // it); from this call, if this run unconditionally overwrites the log its output would
          // go to. An earlier pipeline of this call that this run only appends after (or only
          // conditionally overwrites) keeps its log unless sameCallMixedKinds marks both unknown.
          const stale = (r: EvidenceLedger['runs'][number]) =>
            r.logPath !== null && same(r.logPath, run.log) && (mine(r.id) ? truncates : notStarted(r.id, pending, logState))
          const appendedEarlier = (r: EvidenceLedger['runs'][number]) => {
            if (r.logPath === null || !same(r.logPath, run.log) || mine(r.id) || stale(r)) {
              return undefined
            }
            const base = PRE_RUN.exec(r.id)?.[1]
            return base === undefined ? undefined : pending[base]?.append
          }
          if (ledger.runs.some(r => stale(r) || appendedEarlier(r) !== undefined)) {
            await tx.store.set(key, {
              ...ledger,
              runs: ledger.runs.map(r => {
                if (stale(r)) {
                  return { ...r, logPath: null, captured: NOT_STARTED }
                }
                const append = appendedEarlier(r)
                return append !== undefined ? evaluateAppendedRun(r, append, true) : r
              }),
            })
          }
        }
        // The log this run will write (or append to): earlier runs judged from it keep what it says
        // now, as olo-evidence freezes on any redirect in Claude Code. Not this call's own runs:
        // they have not run, so the freeze sees a ledger without them.
        await beforeCall(withoutRuns(tx, key, mine) as never, run.pipeline, scope, { propagateErrors: true })
        const id = bases[i] ?? toolUseId
        await afterCall(tx as never, { tool: 'Bash', command: run.pipeline, toolUseId: id }, { text: '', isError: true }, { propagateErrors: true })
        if (shared) {
          const next = (await tx.store.get(key)) as EvidenceLedger | undefined
          if (next !== undefined && Array.isArray(next.runs)) {
            await tx.store.set(key, {
              ...next,
              runs: next.runs.map(r => (r.id.startsWith(`${id}-`) ? { ...r, logPath: null, captured: SHARED_LOG } : r)),
            })
          }
        }
      }
      if (mixed.size > 0) {
        const ledger = (await tx.store.get(key)) as EvidenceLedger | undefined
        if (ledger !== undefined && Array.isArray(ledger.runs)) {
          const isMixed = (r: EvidenceLedger['runs'][number]) => {
            const idx = bases.findIndex(base => r.id.startsWith(`${base}-`))
            return idx >= 0 && r.logPath !== null && mixed.has(`${idx}|${r.kind}`)
          }
          if (ledger.runs.some(isMixed)) {
            await tx.store.set(key, {
              ...ledger,
              runs: ledger.runs.map(r => (isMixed(r) ? { ...r, logPath: null, captured: UNATTRIBUTABLE_SAME_LOG } : r)),
            })
          }
        }
      }
      for (const [k, v] of staged) {
        await $.store.set(k, v)
      }
    },
    { eager: true },
  )
}

/**
 * A `$` whose ledger `key` hides the runs `hide` selects. A write puts them back where they were,
 * after the others: this call's runs are the newest, so their order is kept.
 */
function withoutRuns($: Engine, key: string | undefined, hide: (id: string) => boolean): Engine {
  if (key === undefined) {
    return $
  }
  let hidden: EvidenceLedger['runs'] = []
  return {
    ...$,
    store: {
      get: async k => {
        const value = await $.store.get(k)
        if (k !== key || value === undefined || !Array.isArray((value as EvidenceLedger).runs)) {
          return value
        }
        const ledger = value as EvidenceLedger
        hidden = ledger.runs.filter(r => hide(r.id))
        return { ...ledger, runs: ledger.runs.filter(r => !hide(r.id)) }
      },
      set: async (k, v) => $.store.set(k, k === key ? { ...(v as EvidenceLedger), runs: [...(v as EvidenceLedger).runs, ...hidden] } : v),
    },
  }
}

/** Codex fires no hook for its image viewer (`view_image`), so olo-evidence cannot see a PNG it looked at. */
function evidenceScope(deps: Deps): EvidenceScope {
  return deps.caseInsensitivePaths === undefined ? { imageViewsRecorded: false } : { imageViewsRecorded: false, caseInsensitivePaths: deps.caseInsensitivePaths }
}

export async function preToolUse(input: HookInput, deps: Deps): Promise<HookOutput | undefined> {
  if (input.tool_name === 'apply_patch') {
    return readGatesBeforePatch(input, deps)
  }
  if (input.tool_name !== 'Bash') {
    return undefined
  }
  const command = commandOf(input)
  if (command.trim().length === 0) {
    return undefined
  }
  const cwd = cwdOf(input)
  const denials: string[] = []
  const notes: string[] = []

  // olo-command-guards: its whole pre-run decision, with its own fallback when that fails.
  let verdict
  try {
    verdict = await withMod(deps, 'olo-command-guards', cwd, $ => guardCommand($ as never, command))
  } catch (error) {
    verdict = fallbackVerdict(command)
    notes.push(`olo codex adapter: olo-command-guards could not finish (${String(error)}); only its pure text rules ran.`)
  }
  if (verdict.deny !== undefined) {
    denials.push(verdict.deny)
  }
  if (verdict.note !== undefined) {
    notes.push(verdict.note)
  }

  // The guards read `tool_input.command` as a string: hand them the command as the mods saw it.
  const toolInput = typeof input.tool_input === 'object' && input.tool_input !== null ? input.tool_input : {}
  const guardInput: HookInput = { ...input, tool_input: { ...toolInput, command } }
  const top = await gitTop(deps, cwd)
  const hasSettingsGuards = top !== undefined && existsSync(join(top, '.claude', 'hooks'))
  const runGuard = async (guard: (typeof SETTINGS_GUARDS)[number]) => {
    if (top === undefined || !hasSettingsGuards || !guard.when(command) || !existsSync(join(top, '.claude', 'hooks', guard.script))) {
      return
    }
    const r = await runSettingsGuard(deps, guard.script, guardInput, top, cwd, guard.timeoutMs)
    if (r.kind === 'deny') {
      denials.push(r.reason)
    } else if (r.kind === 'unavailable') {
      const closed = guard.failClosed ? buildLockFallback(command) : undefined
      if (closed !== undefined) {
        denials.push(closed)
      } else {
        notes.push(`olo codex adapter: the settings guard ${guard.script} did not run (${r.why}); nothing checked what it checks.`)
      }
    }
  }

  const [buildLock, issueCreate, pushFormat] = SETTINGS_GUARDS
  await runGuard(buildLock)
  await runGuard(issueCreate)

  // olo-evidence's PR gate. As in Claude Code, a command another guard refused never reaches it.
  // Only for a PR statement: freezing the logs a command will write is recordLoggedRuns' job, per
  // pipeline and after it has cleared the runs that never started; a freeze here first would hand
  // such a run the older result its log still holds.
  if (denials.length === 0 && prStatement(command) !== undefined) {
    try {
      const refusal = await withMod(deps, 'olo-evidence', cwd, $ => gateWithUnstartedHidden($, deps, cwd, command), { eager: true })
      if (refusal.refusal !== undefined) {
        denials.push(refusal.refusal)
      }
      if (refusal.note !== undefined) {
        notes.push(refusal.note)
      }
    } catch (error) {
      if (prStatement(command) !== undefined && !prApproved(command)) {
        // No PR without a record that can be read: the gate fails closed here.
        denials.push(
          `olo-evidence refused this: its record could not be read (${String(error)}). A PR is opened only against a readable record: ` +
            `fix or move the file named above (under ${join(deps.stateDir, 'olo-evidence')}), then retry.`,
        )
      } else {
        // Anything else fails open, as in Claude Code, but says so.
        notes.push(`olo codex adapter: olo-evidence's PR gate could not run (${String(error)}).`)
      }
    }
  }

  if (denials.length === 0) {
    await runGuard(pushFormat)
  }

  // A build or test run redirected to a log outlasts exec_command's yield, and Codex sends no
  // PostToolUse for a call still running then. Record it now: olo-evidence judges it from its
  // log, as it does a Claude Code background run. PostToolUse skips it (no second entry).
  const logged = denials.length === 0 ? loggedRuns(command, cwd) : []
  if (logged.length > 0) {
    try {
      await recordLoggedRuns(deps, cwd, logged, input.tool_use_id ?? `codex-${deps.now()}`)
    } catch (error) {
      notes.push(`olo codex adapter: olo-evidence could not record this run (${String(error)}).`)
    }
  }
  // A run whose log path this hook cannot resolve (`> $LOG`) is not recorded here, but it still
  // overwrites that log: freeze the runs recorded against the same raw path, as Claude Code does.
  const unresolved = denials.length === 0 ? unresolvedLoggedPipelines(command, cwd) : []
  if (unresolved.length > 0) {
    try {
      await withMod(deps, 'olo-evidence', cwd, async $ => {
        for (const pipeline of unresolved) {
          await beforeCall($ as never, pipeline, evidenceScope(deps), { propagateErrors: true })
        }
      }, { eager: true })
    } catch (error) {
      notes.push(`olo codex adapter: olo-evidence could not freeze the runs this command's log replaces (${String(error)}).`)
    }
  }

  if (denials.length > 0) {
    // The notes go with a refusal too: a refusal from a degraded check must say it was degraded.
    return preDeny([...denials, ...notes].join('\n\n'))
  }
  return notes.length > 0 ? context('PreToolUse', notes.join('\n\n')) : undefined
}

// ------------------------------------------------------------- olo-read-gates ---

const READS_KEY = 'reads'
const READS_KEEP_MS = 3 * 24 * 60 * 60 * 1000
const FS_READ_LIMIT = 4 * 1024 * 1024

function readSmall(path: string): string | undefined {
  try {
    const s = statSync(path)
    return s.isFile() && s.size <= FS_READ_LIMIT ? readFileSync(path, 'utf8') : undefined
  } catch {
    return undefined
  }
}

/** The checkout a file belongs to: the nearest directory holding `.git`, else the read-gates guess. */
export function checkoutRoot(path: string): string | undefined {
  for (const dir of ancestors(path)) {
    if (existsSync(`${dir}/.git`)) {
      return dir
    }
  }
  return guessRoot(path)
}

type Reads = Record<string, Record<string, number>>

/**
 * The guides a shell command read. Codex reads files through the shell (`Get-Content`, `cat`,
 * `sed -n`, `rg`), so any successful command that names a guide's path counts, as any Read of
 * any part counts in Claude Code. A relative path resolves against the command's directory.
 */
export function guidesNamed(command: string, cwd: string): string[] {
  const out: string[] = []
  const slashed = command.replace(/\\/g, '/')
  for (const doc of Object.values(DOCS)) {
    const d = doc.replace(/[.*+?^${}()|[\]\\]/g, '\\$&')
    // A quoted path may hold spaces; an unquoted one runs to the next space or quote.
    const token = new RegExp(`"([^"]*${d})"|'([^']*${d})'|([^\\s"'\`]*${d})`, 'gi')
    for (const match of slashed.matchAll(token)) {
      // A Git Bash path (`/c/repos/...`) names the same file as `C:/repos/...`.
      const raw = (match[1] ?? match[2] ?? match[3] ?? '').replace(/^\/([A-Za-z])\//, '$1:/')
      const full = /^(?:[A-Za-z]:)?\//.test(raw) ? raw : resolve(cwd, raw)
      out.push(normPath(full))
    }
  }
  return [...new Set(out)]
}

async function recordGuideReads(input: HookInput, deps: Deps, command: string): Promise<void> {
  const guides = guidesNamed(command, cwdOf(input))
  if (guides.length === 0) {
    return
  }
  await withMod(deps, 'olo-read-gates', cwdOf(input), async $ => {
    const now = deps.now()
    const stored = (await $.store.get(READS_KEY)) as Reads | undefined
    const reads: Reads = {}
    for (const [loop, files] of Object.entries(stored ?? {})) {
      const kept = Object.fromEntries(Object.entries(files).filter(([, at]) => now - at < READS_KEEP_MS))
      if (Object.keys(kept).length > 0) {
        reads[loop] = kept
      }
    }
    const loop = loopKey(input)
    reads[loop] = { ...reads[loop], ...Object.fromEntries(guides.map(g => [g, now])) }
    await $.store.set(READS_KEY, reads)
  })
}

async function readGatesBeforePatch(input: HookInput, deps: Deps): Promise<HookOutput | undefined> {
  const cwd = cwdOf(input)
  const ops = parsePatch(commandOf(input)).filter(op => op.kind !== 'delete')
  if (ops.length === 0) {
    return undefined
  }
  // Every file's gate first: they are pure, so a refusal never depends on the store below.
  const refusals: string[] = []
  const needsRead: { gate: { doc: string; why: string }; path: string; root: string; guide: string }[] = []
  for (const op of ops) {
    for (const target of [op.path, op.moveTo].filter((p): p is string => p !== undefined)) {
      const path = resolvePath(isAbsolute(target) ? target : resolve(cwd, target))
      const root = checkoutRoot(path)
      if (root === undefined) {
        continue
      }
      const exists = existsSync(path)
      const text = /\.(?:h|hpp)$/i.test(path) && exists ? readSmall(path) : undefined
      const gate = gateFor(path, root, { isNew: op.kind === 'add' || !exists, text, incoming: op.incoming })
      if (gate.kind === 'deny') {
        refusals.push(`olo-read-gates refused this edit: ${gate.reason}`)
      } else if (gate.kind === 'requires-read' && existsSync(`${root}/${gate.doc}`)) {
        needsRead.push({ gate, path, root, guide: `${root}/${gate.doc}` })
      }
    }
  }
  // Then the guide reads, which need the store. If it cannot be read, those checks fail OPEN, as
  // in Claude Code, and the note says so; the refusals above stand.
  let note: string | undefined
  if (needsRead.length > 0) {
    try {
      const reads = ((await withMod(deps, 'olo-read-gates', cwd, $ => $.store.get(READS_KEY))) as Reads | undefined) ?? {}
      for (const need of needsRead) {
        if (reads[loopKey(input)]?.[normPath(need.guide)] === undefined) {
          refusals.push(readGateMessage(need.gate, need.path, need.root))
        }
      }
    } catch (error) {
      note = `olo codex adapter: olo-read-gates could not check which guides this session read (${String(error)}).`
    }
  }
  if (refusals.length > 0) {
    return preDeny([...new Set(refusals), ...(note === undefined ? [] : [note])].join('\n\n'))
  }
  return note === undefined ? undefined : context('PreToolUse', note)
}

/** After a patch: a new test source must be built and classified (olo-read-gates' note after a Write). */
function newTestNotes(input: HookInput): string[] {
  const cwd = cwdOf(input)
  const notes: string[] = []
  for (const op of parsePatch(commandOf(input))) {
    if (op.kind !== 'add') {
      continue
    }
    const path = resolvePath(isAbsolute(op.path) ? op.path : resolve(cwd, op.path))
    const root = checkoutRoot(path)
    const rel = root === undefined ? '' : (relativeTo(path, root) ?? '')
    if (root === undefined || !rel.startsWith('oloengine/tests/') || !rel.endsWith('.cpp')) {
      continue
    }
    notes.push(
      ...newTestFileNotes(path, root, op.incoming, readSmall(`${root}/OloEngine/tests/CMakeLists.txt`), readSmall(`${root}/OloEngine/tests/scripts/test_catalogue.json`)),
    )
  }
  return notes
}

// ---------------------------------------------------------------- PostToolUse ---

/** Keeps the items not shown to this session within `windowMs`, and records them as shown. */
async function throttled<T extends { id: string }>(deps: Deps, mod: string, input: HookInput, items: T[], windowMs: number): Promise<T[]> {
  if (items.length === 0) {
    return items
  }
  return withMod(deps, mod, cwdOf(input), async $ => {
    const now = deps.now()
    const stored = ((await $.store.get('shown')) as Record<string, number> | undefined) ?? {}
    const shown = Object.fromEntries(Object.entries(stored).filter(([, at]) => now - at < windowMs))
    const loop = loopKey(input)
    const fresh = items.filter(item => shown[`${loop}|${item.id}`] === undefined)
    for (const item of fresh) {
      shown[`${loop}|${item.id}`] = now
    }
    await $.store.set('shown', shown)
    return fresh
  })
}

/**
 * An MCP call failed. Codex sends an MCP call's `tool_response` as the serialised `CallToolResult`
 * (codex-rs/core/src/tools/context.rs `McpToolOutput`, codex-rs/protocol/src/mcp.rs): camelCase,
 * `{ content: [...], isError?: bool }`. Anything else is not a result, so not a success.
 */
export function mcpFailed(response: unknown): boolean {
  let r = response
  if (typeof r === 'string') {
    // Tolerate a result sent as JSON text, as Codex sends a shell call's output.
    try {
      r = JSON.parse(r) as unknown
    } catch {
      return true
    }
  }
  if (typeof r === 'object' && r !== null && 'Ok' in r) {
    r = (r as { Ok: unknown }).Ok // a serialised Rust Result; `Err` falls through as a failure
  }
  if (typeof r !== 'object' || r === null || !Array.isArray((r as { content?: unknown }).content)) {
    return true
  }
  const flags = r as { isError?: unknown; is_error?: unknown }
  return flags.isError === true || flags.is_error === true
}

export async function postToolUse(input: HookInput, deps: Deps): Promise<HookOutput | undefined> {
  const tool = input.tool_name ?? ''
  const isMcp = tool.startsWith('mcp__')
  if (tool !== 'Bash' && tool !== 'apply_patch' && !isMcp) {
    return undefined
  }
  const command = commandOf(input)
  const text = responseText(input.tool_response)
  const notes: string[] = []
  const failures: string[] = []
  const attempt = async (what: string, work: () => Promise<void>) => {
    try {
      await work()
    } catch (error) {
      failures.push(`${what} (${String(error)})`)
    }
  }

  const toolUseId = input.tool_use_id ?? `codex-${deps.now()}`
  if (tool === 'Bash' && input.tool_use_id !== undefined && isLoggedRun(command) && !backgrounds(command)) {
    // The call is over (Codex sends PostToolUse only for a call that finished before yielding), so
    // none of its logged runs is still queued: marked done, a later run on their logs shares them
    // with nothing. The records stay: a run whose log is still unchanged never ran (the build
    // before it failed), and the PR gate must go on seeing that.
    await attempt('olo-evidence pending record', () =>
      withMod(deps, PENDING_MOD, cwdOf(input), async $ => {
        const stored = ((await $.store.get('runs')) as Record<string, PendingRun> | undefined) ?? {}
        const prefix = `${input.tool_use_id}-`
        if (Object.entries(stored).some(([k, p]) => k.startsWith(prefix) && p.done !== true)) {
          await $.store.set('runs', Object.fromEntries(Object.entries(stored).map(([k, p]) => [k, k.startsWith(prefix) ? { ...p, done: true } : p])))
        }
      }),
    )
  }
  if (isMcp) {
    // An olo_* MCP capture or check is a visual record when its result is not an error.
    await attempt('olo-evidence recording', () =>
      withMod(
        deps,
        'olo-evidence',
        cwdOf(input),
        $ => afterCall($ as never, { tool, command: '', toolUseId }, { text, isError: mcpFailed(input.tool_response) }, { propagateErrors: true }),
        { eager: true },
      ),
    )
  } else if (tool === 'Bash') {
    // Codex reports no exit status for a shell call, so its outcome is unknown: `isError: true`
    // keeps a failed capture script from counting as a visual check (it gates nothing else).
    // Builds and test runs are judged from their output and logs, as in Claude Code. A logged run
    // was recorded at PreToolUse already.
    const runs = unloggedRuns(command, cwdOf(input))
    if (runs.length > 0) {
      await attempt('olo-evidence recording', () =>
        withMod(
          deps,
          'olo-evidence',
          cwdOf(input),
          async $ => {
            // One output cannot be split between several runs (separate pipelines, or several in one,
            // such as a build-lock wrapper's build and test): a failure in one would mark them all,
            // and a run the shell skipped would take the other's pass. Each then stays unknown and
            // the PR gate asks for it to be re-run (or logged); a lone run keeps the whole output.
            // Count every run whose output reaches the response: unlogged runs, tee pipelines, and
            // redirects that leave stdout or stderr on the console (such as `2>err.log`).
            const reaching = pipelines(command)
              .filter(p => parseInvocations(p).length > 0 && (runs.includes(p) || !divertsOutput(p)))
              .reduce((n, p) => n + parseInvocations(p).length, 0)
            const own = reaching === 1 ? text : ''
            for (const [i, pipeline] of runs.entries()) {
              await afterCall($ as never, { tool: 'Bash', command: pipeline, toolUseId: `${toolUseId}-${i}` }, { text: own, isError: true }, { propagateErrors: true })
            }
          },
          { eager: true },
        ),
      )
    }
    await attempt('olo-read-gates read record', () => recordGuideReads(input, deps, command))
    if (text.length > 0) {
      await attempt('olo-output-truth', async () => {
        const findings = await throttled<Finding>(deps, 'olo-output-truth', input, analyze(normalize(text)), FINDING_WINDOW_MS)
        if (findings.length > 0) {
          notes.push(formatFindings(findings))
        }
      })
    }
  } else if (tool === 'apply_patch') {
    await attempt('olo-read-gates', async () => {
      notes.push(...newTestNotes(input))
    })
  }

  if (text.length > 0) {
    await attempt('olo-known-traps', async () => {
      const trapContext = { tool, command: tool === 'Bash' ? command : '', text, isError: false }
      const traps = await throttled<Trap>(deps, 'olo-known-traps', input, matchTraps(trapContext), TRAP_WINDOW_MS)
      if (traps.length > 0) {
        notes.push(formatTraps(trapContext, traps))
      }
    })
  }

  if (failures.length > 0) {
    notes.push(`olo codex adapter: these checks failed to run on this call: ${failures.join('; ')}.`)
  }
  return notes.length > 0 ? context('PostToolUse', notes.join('\n\n')) : undefined
}

// ----------------------------------------------------------------------- Stop ---

const STOP_TAIL_LINES = 25

/**
 * Claude Code's Stop hook (`.claude/hooks/claude-stop-hook.ps1`) runs `pre-commit run
 * --all-files` at the end of every turn (CLAUDE.md, Definition of done 1). Here the same run
 * hands an unclean result back to the agent once, as a continuation, so an unattended `codex
 * exec` worker commits the fixes instead of leaving them in the tree; `stop_hook_active` (the
 * turn is already that continuation) stops it from looping.
 */
export async function stop(input: HookInput, deps: Deps): Promise<HookOutput | undefined> {
  const top = await gitTop(deps, cwdOf(input))
  if (top === undefined || !existsSync(join(top, '.pre-commit-config.yaml')) || !existsSync(join(top, '.claude', 'hooks', 'claude-stop-hook.ps1'))) {
    return undefined
  }
  const r = await deps.run(['pre-commit', 'run', '--all-files'], { cwd: top, timeoutMs: 540_000 })
  if (r.exitCode === 0) {
    return undefined
  }
  if (r.exitCode === 127) {
    return { systemMessage: 'olo Stop hook: pre-commit is not on PATH, so it did not run at the end of this turn (install it with: pip install pre-commit).' }
  }
  const tail = r.stdout.trim().split(/\r?\n/).slice(-STOP_TAIL_LINES).join('\n')
  if (input.stop_hook_active === true) {
    return { systemMessage: `olo Stop hook: pre-commit run --all-files is still not clean after the follow-up turn (exit ${r.exitCode}).\n${tail}` }
  }
  return {
    decision: 'block',
    reason:
      `pre-commit run --all-files (the end-of-turn check, CLAUDE.md Definition of done 1) is not clean (exit ${r.exitCode}). ` +
      'Any fixes it made are now in the working tree: re-stage them and commit (a new commit if the last one is pushed). ' +
      `Fix what it reports that it could not fix itself.\n\npre-commit output:\n${tail}`,
  }
}

// ----------------------------------------------------------------------- main ---

export async function handle(event: HookEvent, input: HookInput, deps: Deps): Promise<HookOutput | undefined> {
  switch (event) {
    case 'pre-tool-use':
      return preToolUse(input, deps)
    case 'post-tool-use':
      return postToolUse(input, deps)
    case 'stop':
      return stop(input, deps)
  }
}

/**
 * What to print when the adapter itself failed: the pure command rules still refuse what they
 * refuse, and the failure is said out loud rather than passing as "no findings".
 */
export function crashOutput(event: HookEvent, input: HookInput, error: unknown): HookOutput {
  const what = `olo codex adapter failed (${event}): ${error instanceof Error ? (error.stack ?? error.message) : String(error)}`
  if (event === 'pre-tool-use') {
    const fallback = input.tool_name === 'Bash' ? fallbackVerdict(commandOf(input)) : {}
    return fallback.deny !== undefined ? preDeny(`${fallback.deny}\n\n(${what}; only the pure command rules ran.)`) : context('PreToolUse', `${what}. Only the pure command rules ran.`)
  }
  if (event === 'post-tool-use') {
    return context('PostToolUse', what)
  }
  return { systemMessage: what }
}

export async function main(argv: readonly string[], stdin: string, deps: Deps = defaultDeps()): Promise<string> {
  const event = argv[0]
  if (event !== 'pre-tool-use' && event !== 'post-tool-use' && event !== 'stop') {
    throw new Error(`usage: adapter.mts pre-tool-use|post-tool-use|stop (got ${String(event)})`)
  }
  let input: HookInput = {}
  try {
    const parsed: unknown = JSON.parse(stdin)
    input = typeof parsed === 'object' && parsed !== null ? (parsed as HookInput) : {}
    const output = await handle(event, input, deps)
    return output === undefined ? '' : JSON.stringify(output)
  } catch (error) {
    return JSON.stringify(crashOutput(event, input, error))
  }
}
