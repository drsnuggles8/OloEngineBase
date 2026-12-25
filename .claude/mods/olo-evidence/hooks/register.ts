import type { EngineInterface, Register } from 'claude-code'

import type { EvidenceLedger, EvidenceRun, EvidenceVisual, LostRun } from '../types'
import {
  APPROVAL_MARKER,
  backgroundOutputPath,
  carriesResult,
  checkoutOf,
  emptyLedger,
  fileNameOf,
  judge,
  type EvidenceScope,
  type Judged,
  LEDGER_MARKER,
  lostRunProblems,
  markersOf,
  outcomeOf,
  parseInvocations,
  shellOutputFiles,
  pipelines,
  prBodySource,
  prProblems,
  prStatement,
  redirectTarget,
  redirectTargetSpans,
  runKey,
  sameLogPath,
  summaryMarkdown,
  unwaived,
  visualFrom,
} from './ledger'

const KEEP_RUNS = 200
const KEEP_VISUALS = 200
// The store holds 4 MiB for every branch together, and refuses a write past it. The commands were
// almost half of it when it filled up (#2220). They are only for a reader: a run is matched by its
// kind, config and scope, so those stay whole.
const KEEP_TEXT = 120
const FS_READ_LIMIT = 4 * 1024 * 1024
const TAIL_BYTES = 3_000_000
const IDENTITY_TTL_MS = 60_000

// A command that can move HEAD or the checkout: the cached branch identity is dropped after it.
const MOVES_HEAD = /\bgit\b[^\n]*\b(?:switch|checkout|worktree|rebase|merge|reset|pull|branch)\b|(?:^|[;&|]\s*)(?:cd|pushd|Set-Location)\s/

// Writes to one branch's ledger are serialised: parallel tool calls must not lose entries.
let writes: Promise<unknown> = Promise.resolve()
let identityCache: { at: number; key: string; branch: string; top: string } | undefined
// Runs that could not be stored, by ledger, while the file that keeps them for later sessions
// (see writeLost) could not be written either.
const lostRuns = new Map<string, LostRun[]>()

export const register: Register = on => {
  on('session.start', async ($, e, next) => {
    await $.command.register({ name: 'evidence', description: "This branch's recorded builds, test runs and visual checks, and what still stands before a PR" })
    await settle($, async () => {
      await archiveGone($)
    })
    return next(e)
  })

  on('command.run', { command: 'evidence' }, async $ => {
    const id = await identity($)
    if (id === undefined) {
      return { text: 'Not in a git checkout: no evidence ledger.' }
    }
    const ledger = await load($, id.key)
    const judged = await judgeAll($, ledger)
    const changed = await changedFiles($)
    const problems = [...lostRunProblems(await readLost($, id.key)), ...prProblems(judged, ledger.visuals, changed, '')]
    return { text: summaryMarkdown(judged, ledger.visuals, problems, id.branch, await $.clock.now()) }
  })

  // The next stage may open the PR after this session's temporary output has gone.
  on('session.append', async ($, e, next) => {
    const text = e.message.content.filter(
      (b): b is { type: 'text'; text: string } => b.type === 'text' && typeof (b as { text?: unknown }).text === 'string',
    ).map(b => b.text).join('\n')
    for (const path of shellOutputFiles(text)) {
      await settle($, () => freezeRunsOn($, path, 'completion'))
    }
    return next(e)
  })

  // Record runs and visual checks; gate PR creation on the record.
  on('tool.call', async ($, e, next) => {
    const command = e.tool === 'Bash' || e.tool === 'PowerShell' ? e.command : ''
    const refusal = await beforeCall($, command)
    if (refusal !== undefined) {
      return { deny: refusal }
    }

    const ran = await next(e)
    if (ran.deny !== undefined) {
      return ran
    }
    const call: RecordedCall = { tool: e.tool, command, filePath: e.tool === 'Read' ? e.file_path : undefined, toolUseId: e.tool_use_id }
    const unrecorded = await afterCall($, call, { text: typeof ran.text === 'string' ? ran.text : '', isError: ran.isError === true })
    return unrecorded === undefined ? ran : { ...ran, context: [...(ran.context ?? []), unrecorded] }
  })
    // Only the gate runs before next(e); if it throws, the call goes ahead (fail open), and
    // where next was already called, next(e) replays its result without running anything twice.
    .catch(($, e, next) => next(e))
}

/** One tool call as the ledger records it. The Codex adapter (`../../codex/`) builds the same shape from Codex's hook input. */
export type RecordedCall = { tool: string; command: string; filePath?: string; toolUseId: string; logPath?: string }

// Codex has already looked up the branch to filter pending runs. Keep the gate and the
// recording on that exact ledger, even if a second Git lookup would fail or change branches.
type LedgerIdentity = { key: string; branch: string }
export type CallOptions = { propagateErrors?: boolean; identity?: LedgerIdentity }

/**
 * Before a tool call runs: the PR gate's refusal, if any; otherwise freezes earlier runs whose
 * log this command is about to overwrite. Claude Code's hook above and the Codex adapter's
 * PreToolUse both call it.
 */
export async function beforeCall($: EngineInterface, command: string, scope?: EvidenceScope, options?: CallOptions): Promise<string | undefined> {
  if (command.length > 0) {
    const refusal = await prGate($, command, scope, options?.identity)
    if (refusal !== undefined) {
      $.ui.toast('olo-evidence: the PR is not backed by the record yet', { timeoutMs: 8000 })
      return refusal
    }
  }

  if (command.length > 0 && parseInvocations(command).length > 0) {
    // Even a secondary output (e.g. a preview after tee) can overwrite a previous run.
    for (const path of new Set(redirectTargetSpans(command).map(span => span.target))) {
      await settle($, () => freezeRunsOn($, path, 'overwrite', scope?.caseInsensitivePaths, options), options?.propagateErrors)
    }
  }
  return undefined
}

/**
 * After a tool call ran (and was not refused): records its builds, test runs and visual checks.
 * `isError` is true when the call failed or its outcome is unknown (Codex reports no exit status
 * for a shell call); only the visual record reads it.
 * Claude Code's hook above and the Codex adapter's PostToolUse both call it. It never throws in
 * Claude Code, because the tool has already run: it answers what to tell the model when the record
 * could not be written, and the PR gate says so too. Codex passes `propagateErrors` and reports the
 * failure itself.
 */
export async function afterCall($: EngineInterface, call: RecordedCall, ran: { text: string; isError: boolean }, options?: CallOptions): Promise<string | undefined> {
  const { command } = call
  const invocations = pipelines(command).flatMap(pipeline => {
    const runs = parseInvocations(pipeline)
    const redirect = runs.length > 0 ? call.logPath ?? redirectTarget(pipeline) : null
    return runs.map(run => ({ ...run, redirect }))
  })
  const error = await settle(
    $,
    async () => {
      if (MOVES_HEAD.test(command)) {
        identityCache = undefined
      }
      const visual = visualFrom(call.tool, { file_path: call.filePath, command })
      if (visual !== null && !ran.isError) {
        await record($, ledger => ({
          ...ledger,
          visuals: [...ledger.visuals, { at: 0, kind: visual, what: call.tool === 'Read' ? (call.filePath ?? '').slice(-KEEP_TEXT) : command.slice(0, KEEP_TEXT) }].slice(-KEEP_VISUALS),
        }), options)
      }
      if (invocations.length > 0) {
        const background = backgroundOutputPath(ran.text)
        await record($, ledger => ({
          ...ledger,
          runs: [
            ...ledger.runs,
            ...invocations.map(
              (inv, i): EvidenceRun => ({
                id: `${call.toolUseId}-${i}`,
                at: 0,
                kind: inv.kind,
                command: command.slice(0, KEEP_TEXT),
                config: inv.config,
                scope: inv.scope,
                logPath: background ?? inv.redirect,
                captured: carriesResult(inv.kind, ran.text) ? outcomeOf(inv.kind, ran.text) : null,
              }),
            ),
          ].slice(-KEEP_RUNS),
        }), options)
      }
    },
    options?.propagateErrors,
  )
  if (error === undefined) {
    // Apart from the write above: the run is stored, whatever becomes of an old note about it.
    // Codex reports a failed write itself and keeps no such notes.
    if (invocations.length > 0 && !options?.propagateErrors) {
      await settle($, () => dropLost($, invocations.map(runKey)))
    }
    return undefined
  }
  if (invocations.length > 0) {
    await settle($, () => keepLost($, invocations.map(runKey), error))
  }
  return `olo-evidence: this call could not be recorded (${error}). ${invocations.length > 0 ? 'The PR gate will not count this run. ' : ''}Tell the user.`
}

/**
 * Runs best-effort work: a failure leaves the tool call it rides on unaffected and is shown as a
 * toast, and its reason is the answer. With `propagate` it is thrown instead.
 */
async function settle($: EngineInterface, work: () => Promise<void>, propagate = false): Promise<string | undefined> {
  try {
    await work()
    return undefined
  } catch (error) {
    if (propagate) {
      throw error
    }
    const reason = (error instanceof Error ? error.message : String(error)).slice(0, 200)
    $.ui.toast(`olo-evidence could not update its record: ${reason}`, { timeoutMs: 15_000 })
    return reason
  }
}

/** Where this mod keeps files: in the repository's own git folder, which outlives each worktree. */
async function keepDir($: EngineInterface): Promise<string | undefined> {
  const r = await $.process.run(['git', 'rev-parse', '--path-format=absolute', '--git-common-dir'], { timeoutMs: 5000 })
  const dir = r.stdout.trim()
  return r.exitCode === 0 && dir.length > 0 ? `${dir}/olo-evidence` : undefined
}

/**
 * Moves the record of every checkout that no longer exists out of the store and into a file of its
 * own under `archive/`. Answers how many moved. A checkout is gone when the folder it stood in can
 * be listed and does not hold it: an unplugged drive proves nothing. Records of checkouts that
 * exist are not read or written. A record leaves the store only after its file was written.
 */
async function archiveGone($: EngineInterface): Promise<number> {
  const listed = new Map<string, Set<string> | undefined>()
  let dir: string | undefined
  let moved = 0
  for (const key of await $.store.keys()) {
    const checkout = checkoutOf(key)
    if (checkout === undefined) {
      continue
    }
    if (!listed.has(checkout.parent)) {
      listed.set(checkout.parent, await namesIn($, checkout.parent))
    }
    const names = listed.get(checkout.parent)
    if (names === undefined || names.has(checkout.name)) {
      continue
    }
    const record = await $.store.get(key)
    if (record === undefined) {
      continue
    }
    dir ??= await keepDir($)
    if (dir === undefined) {
      return moved
    }
    const now = await $.clock.now()
    await $.fs.write(`${dir}/archive/${now}-${moved}-${fileNameOf(key)}.json`, JSON.stringify({ key, archivedAt: now, record }))
    await $.store.delete(key)
    moved += 1
  }
  return moved
}

/** The names in a folder, lower case as ledgerKey writes them; undefined when it cannot be listed. */
async function namesIn($: EngineInterface, folder: string): Promise<Set<string> | undefined> {
  try {
    return new Set((await $.fs.list(folder)).map(entry => entry.name.toLowerCase()))
  } catch {
    return undefined
  }
}

/** The runs of this ledger that ended and could not be stored, in this session or an earlier one. */
async function readLost($: EngineInterface, key: string): Promise<LostRun[]> {
  const here = lostRuns.get(key)
  if (here !== undefined) {
    return here
  }
  try {
    const dir = await keepDir($)
    const path = `${dir}/unrecorded/${fileNameOf(key)}.json`
    if (dir === undefined || !(await $.fs.exists(path))) {
      return []
    }
    const held = JSON.parse(await $.fs.read(path)) as { key?: unknown; lost?: unknown }
    return held.key === key && Array.isArray(held.lost) ? (held.lost as LostRun[]) : []
  } catch {
    return []
  }
}

async function writeLost($: EngineInterface, key: string, lost: LostRun[]): Promise<void> {
  lostRuns.set(key, lost)
  const dir = await keepDir($)
  if (dir !== undefined) {
    await $.fs.write(`${dir}/unrecorded/${fileNameOf(key)}.json`, JSON.stringify({ key, lost }))
    lostRuns.delete(key) // the file holds them now, for every session
  }
}

async function keepLost($: EngineInterface, runs: readonly string[], reason: string): Promise<void> {
  const id = await identity($)
  if (id === undefined) {
    return
  }
  const at = await $.clock.now()
  const others = (await readLost($, id.key)).filter(l => !runs.includes(l.run))
  await writeLost($, id.key, [...others, ...runs.map(run => ({ at, run, reason }))])
}

/** A later run of the same key was stored: the lost one is superseded. */
async function dropLost($: EngineInterface, runs: readonly string[]): Promise<void> {
  const id = await identity($)
  if (id === undefined) {
    return
  }
  const lost = await readLost($, id.key)
  if (lost.some(l => runs.includes(l.run))) {
    await writeLost($, id.key, lost.filter(l => !runs.includes(l.run)))
  }
}

async function prGate($: EngineInterface, command: string, scope?: EvidenceScope, known?: LedgerIdentity): Promise<string | undefined> {
  const statement = prStatement(command)
  if (statement === undefined) {
    return undefined
  }
  const markers = markersOf(statement)
  if (markers.includes(APPROVAL_MARKER)) {
    return undefined
  }
  const id = known ?? await identity($)
  if (id === undefined) {
    return undefined
  }
  const ledger = await load($, id.key)
  const judged = await judgeAll($, ledger)
  const changed = await changedFiles($)
  const source = prBodySource(statement)
  const body = source.file !== undefined ? await readSmall($, source.file) ?? '' : source.inline ?? ''
  // Codex passes the ledger it looked up, and keeps no list of lost runs.
  const lost = known === undefined ? lostRunProblems(await readLost($, id.key)) : []
  const problems = unwaived([...lost, ...prProblems(judged, ledger.visuals, changed, body, scope)], markers)
  if (problems.length === 0) {
    return undefined
  }
  const waivers = [...new Set(problems.flatMap(p => p.waivedBy))]
  return [
    `olo-evidence refused this: the record for ${id.branch} does not back the PR yet.`,
    ...problems.map(p => `- ${p.message}`),
    `Run /evidence to see the record.${waivers.includes(LEDGER_MARKER) ? ` If those runs happened outside this record (an earlier session), end the gh command with a comment carrying ${LEDGER_MARKER} and say so in the PR body.` : ''}`,
  ].join('\n')
}

// A notification can arrive before the log is readable. Only an overwrite invalidates it unconditionally.
async function freezeRunsOn($: EngineInterface, path: string, reason: 'completion' | 'overwrite',
                            caseInsensitive?: boolean, options?: CallOptions): Promise<void> {
  const id = await identity($)
  if (id === undefined) {
    return
  }
  const same = (p: string | null) => p !== null && sameLogPath(p, path, caseInsensitive)
  const ledger = await load($, id.key)
  if (!ledger.runs.some(r => same(r.logPath))) {
    return
  }
  const log = await readTail($, path)
  await record($, current => ({
    ...current,
    runs: current.runs.map(run => {
      if (!same(run.logPath)) {
        return run
      }
      const outcome = log === undefined ? undefined : outcomeOf(run.kind, log)
      if (reason === 'completion' && outcome?.state === 'running') {
        return run
      }
      if (outcome === undefined || outcome.state === 'unknown') {
        return reason === 'completion' ? run : { ...run, logPath: null }
      }
      return { ...run, logPath: null, captured: outcome }
    }),
  }), { propagateErrors: options?.propagateErrors })
}

async function judgeAll($: EngineInterface, ledger: EvidenceLedger): Promise<Judged[]> {
  return Promise.all(ledger.runs.map(async run => judge(run, run.logPath === null ? undefined : await readTail($, run.logPath))))
}

async function changedFiles($: EngineInterface): Promise<string[]> {
  try {
    const r = await $.process.run(['git', 'diff', '--name-only', 'origin/master...HEAD'], { timeoutMs: 20_000 })
    return r.exitCode === 0 ? r.stdout.split('\n').map(l => l.trim()).filter(Boolean) : []
  } catch {
    return []
  }
}

/**
 * Drops the cached checkout and branch. In Claude Code one session keeps one module instance, and
 * the cache follows it (a command that moves HEAD drops it). The Codex adapter calls this before
 * each step, so a process that serves calls from several checkouts never files one under another.
 */
export function forgetIdentity(): void {
  identityCache = undefined
}

/** The store key of one checkout's and branch's ledger. The Codex adapter reads it too. */
export function ledgerKey(top: string, branch: string): string {
  return `ledger:${top.toLowerCase()}|${branch}`
}

async function identity($: EngineInterface): Promise<{ key: string; branch: string; top: string } | undefined> {
  const now = await $.clock.now()
  if (identityCache !== undefined && now - identityCache.at < IDENTITY_TTL_MS) {
    return identityCache
  }
  try {
    const [top, branch] = await Promise.all([
      $.process.run(['git', 'rev-parse', '--show-toplevel'], { timeoutMs: 5000 }),
      $.process.run(['git', 'rev-parse', '--abbrev-ref', 'HEAD'], { timeoutMs: 5000 }),
    ])
    if (top.exitCode !== 0 || branch.exitCode !== 0) {
      return undefined
    }
    const t = top.stdout.trim()
    const b = branch.stdout.trim()
    identityCache = { at: now, key: ledgerKey(t, b), branch: b, top: t }
    return identityCache
  } catch {
    return undefined
  }
}

async function load($: EngineInterface, key: string): Promise<EvidenceLedger> {
  const stored = (await $.store.get(key)) as EvidenceLedger | undefined
  return stored !== undefined && Array.isArray(stored.runs) && Array.isArray(stored.visuals) ? stored : emptyLedger()
}

/**
 * Applies `change` to this branch's ledger, stamping new entries with the time. A store that
 * refuses the write is relieved of the records of deleted checkouts and asked once more.
 */
async function record($: EngineInterface, change: (ledger: EvidenceLedger) => EvidenceLedger, options?: CallOptions): Promise<void> {
  const id = options?.identity ?? await identity($)
  if (id === undefined) {
    return
  }
  const now = await $.clock.now()
  const step = writes.then(async () => {
    const before = await load($, id.key)
    const after = change(before)
    const stamp = <T extends { at: number }>(xs: T[]) => xs.map(x => (x.at === 0 ? { ...x, at: now } : x))
    const value = { runs: stamp(after.runs), visuals: stamp(after.visuals) as EvidenceVisual[] }
    try {
      await $.store.set(id.key, value)
    } catch (error) {
      // Codex's store is not the mod's: it has no limit, and nothing to archive.
      if (options?.propagateErrors || !(await madeRoom($))) {
        throw error
      }
      await $.store.set(id.key, value)
    }
  })
  writes = step.catch(() => undefined)
  await step
}

/** Whether archiving freed anything. A failure of its own must not hide why the write was refused. */
async function madeRoom($: EngineInterface): Promise<boolean> {
  try {
    return (await archiveGone($)) > 0
  } catch {
    return false
  }
}

async function readSmall($: EngineInterface, path: string): Promise<string | undefined> {
  try {
    const stat = await $.fs.stat(path)
    return stat.kind === 'file' && stat.size <= FS_READ_LIMIT ? await $.fs.read(path) : undefined
  } catch {
    return undefined
  }
}

/**
 * A log's text: whole when `$.fs.read` takes it (up to 4 MiB), else its last few MB through
 * this mod's scripts/tail.ps1 (pwsh is always present here), else `tail` where one exists.
 */
async function readTail($: EngineInterface, path: string): Promise<string | undefined> {
  try {
    const stat = await $.fs.stat(path)
    if (stat.kind !== 'file') {
      return undefined
    }
    if (stat.size <= FS_READ_LIMIT) {
      return await $.fs.read(path)
    }
  } catch {
    return undefined
  }
  const attempts: string[][] = [
    ['pwsh', '-NoProfile', '-NonInteractive', '-File', `${$.plugin.root}/scripts/tail.ps1`, '-Path', path, '-Bytes', String(TAIL_BYTES)],
    ['tail', '-c', String(TAIL_BYTES), path],
  ]
  for (const argv of attempts) {
    try {
      const r = await $.process.run(argv, { timeoutMs: 15_000 })
      if (r.exitCode === 0) {
        return r.stdout
      }
    } catch {
      // Try the next way.
    }
  }
  return undefined
}
