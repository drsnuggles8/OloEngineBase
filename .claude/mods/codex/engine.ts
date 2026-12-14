// The part of Claude Code's mod engine (`$`) that the mods' wiring uses, backed by Node, so the
// Codex adapter can call the same exported functions a mod's register.ts calls.
//
// One hook invocation is one short-lived process, so module state in a mod does not survive
// between calls here; what must survive (the evidence ledger, the audit log, the throttles)
// lives in `$.store`, which this shim keeps in a JSON file per mod.

import { spawn, spawnSync } from 'node:child_process'
import { existsSync, mkdirSync, readFileSync, renameSync, rmdirSync, rmSync, statSync, unlinkSync, writeFileSync } from 'node:fs'
import { homedir } from 'node:os'
import { dirname, isAbsolute, join, resolve } from 'node:path'

export type RunResult = { exitCode: number; stdout: string; stderr: string }

export type RunOptions = { timeoutMs?: number; cwd?: string; stdin?: string; env?: Record<string, string> }

export type Engine = {
  process: { run(argv: readonly string[], options?: RunOptions): Promise<RunResult> }
  fs: {
    read(path: string): Promise<string>
    stat(path: string): Promise<{ kind: 'file' | 'dir' | 'other'; size: number }>
    exists(path: string): Promise<boolean>
  }
  store: { get(key: string): Promise<unknown>; set(key: string, value: unknown): Promise<void> }
  clock: { now(): Promise<number> }
  ui: { toast(message: string, options?: unknown): void }
  plugin: { root: string }
}

/** Where the per-mod stores live: `OLO_CODEX_STATE_DIR`, else `%LOCALAPPDATA%/olo-mods/codex`, else `~/.local/state/olo-mods/codex`. */
export function stateDir(env: NodeJS.ProcessEnv = process.env): string {
  if (env.OLO_CODEX_STATE_DIR) {
    return env.OLO_CODEX_STATE_DIR
  }
  if (env.LOCALAPPDATA) {
    return join(env.LOCALAPPDATA, 'olo-mods', 'codex')
  }
  return join(homedir(), '.local', 'state', 'olo-mods', 'codex')
}

/** Runs argv with no shell, like `$.process.run`. A missing program resolves to exit code 127, never a throw. */
export function runProcess(argv: readonly string[], options: RunOptions = {}): Promise<RunResult> {
  return new Promise(done => {
    const [program, ...args] = argv
    if (program === undefined) {
      done({ exitCode: 127, stdout: '', stderr: 'no program' })
      return
    }
    let child
    try {
      child = spawn(program, args, {
        cwd: options.cwd,
        env: options.env === undefined ? process.env : { ...process.env, ...options.env },
        windowsHide: true,
        // Its own process group on POSIX, so a timeout can end the whole tree (see killTree).
        detached: process.platform !== 'win32',
        stdio: ['pipe', 'pipe', 'pipe'],
      })
    } catch (error) {
      done({ exitCode: 127, stdout: '', stderr: String(error) })
      return
    }
    let stdout = ''
    let stderr = ''
    let settled = false
    const finish = (result: RunResult) => {
      if (!settled) {
        settled = true
        clearTimeout(timer)
        done(result)
      }
    }
    const timer = setTimeout(() => {
      // End the whole tree and drop the pipes: a grandchild (pre-commit's hooks) holding them
      // would otherwise keep this hook process alive past the verdict.
      killTree(child.pid)
      child.stdout.destroy()
      child.stderr.destroy()
      child.stdin.destroy()
      child.unref()
      finish({ exitCode: 124, stdout, stderr: `${stderr}\n[timed out after ${options.timeoutMs} ms]` })
    }, options.timeoutMs ?? 60_000)
    child.stdout.setEncoding('utf8').on('data', (chunk: string) => (stdout += chunk))
    child.stderr.setEncoding('utf8').on('data', (chunk: string) => (stderr += chunk))
    child.on('error', error => finish({ exitCode: (error as NodeJS.ErrnoException).code === 'ENOENT' ? 127 : 1, stdout, stderr: String(error) }))
    child.on('close', code => finish({ exitCode: code ?? 1, stdout, stderr }))
    child.stdin.on('error', () => undefined)
    child.stdin.end(options.stdin ?? '')
  })
}

/** Ends a process and everything it started. */
function killTree(pid: number | undefined): void {
  if (pid === undefined) {
    return
  }
  try {
    if (process.platform === 'win32') {
      spawn('taskkill', ['/PID', String(pid), '/T', '/F'], { windowsHide: true, stdio: 'ignore' }).unref()
    } else {
      process.kill(-pid, 'SIGKILL')
    }
  } catch {
    // Already gone.
  }
}

// A hook process holds a mod's lock for that mod's step: a few ms usually, seconds when
// olo-evidence's PR gate reads logs and runs `git diff`. One PostToolUse may wait on four stores
// in turn, so 4 x 20 s stays inside its 120 s timeout. A lock whose owner process is gone is
// stale at once (a hook Codex killed). One older than 15 min is stale whoever it names: no hook
// lives that long (PreToolUse's timeout is 12 min), so its owner is gone or its pid was reused.
// See isStale for the rest.
const LOCK_WAIT_MS = 20_000
const LOCK_STALE_MS = 15 * 60_000
// A takeover marker with no readable owner yet (none, or an empty file), older than 5 s, belongs
// to a taker killed before its owner write finished. One held longer than 10 s gets its owner's
// start time checked (see isStale).
const TAKEOVER_STALE_MS = 5_000
const TAKEOVER_MAX_MS = 10_000

/** The lock's owner token, or undefined while the lock is being taken (no owner file yet). */
function ownerOf(lockDir: string): string | undefined {
  try {
    return readFileSync(join(lockDir, 'owner'), 'utf8')
  } catch {
    return undefined
  }
}

/**
 * Removes a stale lock, and never a live one. Only the process holding the takeover marker (a
 * second, exclusive directory) may remove the lock, and it re-reads the owner first. While the
 * lock exists nobody else can take it, and its stale owner cannot release it (it is gone), so the
 * lock that is removed is the stale one judged. The marker itself goes stale after 5 s (a taker
 * that was killed).
 */
export function takeOver(lockDir: string, staleOwner: string | undefined): boolean {
  const marker = `${lockDir}.takeover`
  const mine = newToken()
  try {
    mkdirSync(marker)
    writeFileSync(join(marker, 'owner'), mine, 'utf8')
  } catch {
    // Another process holds the marker; see below for when it is stale. A live taker still acts
    // only after re-checking that the marker is its own.
    try {
      if (isStale(ownerOf(marker), Date.now() - statSync(marker).mtimeMs, 'marker')) {
        rmSync(marker, { recursive: true, force: true })
      }
    } catch {
      // Gone meanwhile.
    }
    return false // The caller waits and looks again.
  }
  try {
    // Act only while the marker is still ours (a stalled taker cannot lose it to a live one).
    if (ownerOf(marker) !== mine || !existsSync(lockDir) || ownerOf(lockDir) !== staleOwner) {
      return false
    }
    // A lock with no owner file is either an orphan or one being taken right now (between its
    // mkdir and its owner write): remove it only while it is still older than the stale age.
    if (staleOwner === undefined && Date.now() - statSync(lockDir).mtimeMs <= LOCK_STALE_MS) {
      return false
    }
    rmSync(lockDir, { recursive: true, force: true })
    return true
  } catch {
    return false
  } finally {
    // Only our own marker: if this process stalled past the marker's stale age, another taker
    // may hold a fresh one by now.
    if (ownerOf(marker) === mine) {
      rmSync(marker, { recursive: true, force: true })
    }
  }
}

/**
 * A lock or marker owner token: `<pid>-<process start, ms since the epoch>-<random>`. The start
 * time tells a reused pid (Windows hands a killed process's pid out again at once) from the
 * owner itself.
 */
export function newToken(): string {
  return `${process.pid}-${Math.round(Date.now() - process.uptime() * 1000)}-${Math.random().toString(36).slice(2)}`
}

/** When process `pid` started (ms since the epoch), or undefined when it cannot be told. */
export function processStartMs(pid: number): number | undefined {
  try {
    if (process.platform === 'win32') {
      const r = spawnSync(
        'powershell.exe',
        ['-NoProfile', '-NonInteractive', '-Command', `(Get-Process -Id ${pid} -ErrorAction Stop).StartTime.ToUniversalTime().ToString('o')`],
        { encoding: 'utf8', timeout: 10_000, windowsHide: true },
      )
      const at = Date.parse(r.stdout.trim())
      return r.status === 0 && Number.isFinite(at) ? at : undefined
    }
    // Linux: field 22 of /proc/<pid>/stat is the start in clock ticks after boot (100 a second).
    const stat = readFileSync(`/proc/${pid}/stat`, 'utf8')
    const fields = stat.slice(stat.lastIndexOf(')') + 2).split(' ')
    const ticks = Number(fields[19])
    const boot = Number(/^btime (\d+)$/m.exec(readFileSync('/proc/stat', 'utf8'))?.[1])
    return Number.isFinite(ticks) && Number.isFinite(boot) ? boot * 1000 + ticks * 10 : undefined
  } catch {
    return undefined
  }
}

// The token's start and the OS's differ by the clock's rounding (and by a clock step inside the
// owner's first seconds, which is rarer than a hook's pid being reused a few seconds after it was
// killed), so the match is tight.
const START_TOLERANCE_MS = 3_000
// Whether a token's recorded start matches its pid's process. It cannot change while that process
// lives, and reading it can spawn PowerShell, so a definite answer is read once per token. A read
// that failed is not kept: the next poll tries again.
const startMatches = new Map<string, boolean>()
// A lock held this long gets the start-time check: ordinary contention is over in milliseconds,
// and well inside the 20 s wait leaves room for a reused pid to be caught on the first poll.
const LOCK_CHECK_MS = 2_000
// A marker whose live-looking owner's start cannot be read: stale after a minute. A takeover takes
// milliseconds, so this only bounds a reused pid's hold when the start time is unreadable.
const MARKER_UNKNOWN_MS = 60_000

function pidOf(owner: string | undefined): number | undefined {
  const pid = Number.parseInt((owner ?? '').split('-')[0] ?? '', 10)
  return Number.isInteger(pid) && pid > 0 ? pid : undefined
}

/** The token's pid runs no process (cheap: no spawn). */
function pidGone(owner: string | undefined): boolean {
  const pid = pidOf(owner)
  if (pid === undefined) {
    return false
  }
  try {
    process.kill(pid, 0)
    return false
  } catch (error) {
    return (error as NodeJS.ErrnoException).code === 'ESRCH'
  }
}

/** Whether the token's pid runs the process that wrote it, by start time; cached per token. */
function startState(owner: string): 'alive' | 'reused' | 'unknown' {
  const recorded = Number(owner.split('-')[1])
  const pid = pidOf(owner)
  if (pid === undefined || !Number.isFinite(recorded) || recorded <= 1e12) {
    return 'unknown'
  }
  let matches = startMatches.get(owner)
  if (matches === undefined) {
    const actual = processStartMs(pid)
    if (actual === undefined) {
      return 'unknown'
    }
    matches = Math.abs(actual - recorded) <= START_TOLERANCE_MS
    startMatches.set(owner, matches)
  }
  return matches ? 'alive' : 'reused'
}

/** Whether the owner a token names is gone: no process with its pid, or a reused pid. */
export function ownerState(owner: string | undefined): 'alive' | 'gone' | 'unknown' {
  if (pidOf(owner) === undefined) {
    return 'unknown'
  }
  if (pidGone(owner)) {
    return 'gone'
  }
  const state = startState(owner ?? '')
  return state === 'reused' ? 'gone' : state
}

/**
 * Whether a lock or a takeover marker of this age, held by this owner token, may be taken over.
 * Cheapest test first:
 * - older than any hook can live (Codex kills a hook at its timeout, 12 min at most): stale,
 *   whoever its pid names;
 * - no readable owner yet: a marker after 5 s (its taker was killed before writing it); a lock
 *   only by the rule above (it may be being taken right now);
 * - its pid runs no process: stale;
 * - held longer than a takeover (10 s) or a store step (2 s) takes: its start time is checked.
 *   A reused pid is stale. A live owner is never stale before the first rule, so a slow taker
 *   cannot lose its marker mid-takeover. A marker whose owner's start cannot be read at all is
 *   stale after a minute, which bounds how long a reused pid can hold it.
 */
export function isStale(owner: string | undefined, ageMs: number, kind: 'lock' | 'marker'): boolean {
  if (ageMs > LOCK_STALE_MS) {
    return true
  }
  if (pidOf(owner) === undefined) {
    return kind === 'marker' && ageMs > TAKEOVER_STALE_MS
  }
  if (pidGone(owner)) {
    return true
  }
  if (ageMs <= (kind === 'marker' ? TAKEOVER_MAX_MS : LOCK_CHECK_MS)) {
    return false
  }
  const state = startState(owner ?? '')
  return state === 'reused' || (state === 'unknown' && kind === 'marker' && ageMs > MARKER_UNKNOWN_MS)
}

/**
 * A JSON-file store for one mod, under a directory lock held from `acquire()` (or the first
 * access) until `release()`. Parallel tool calls run parallel hook processes, and the evidence
 * ledger is a read-modify-write: without the lock two of them would drop each other's entries.
 * The lock directory holds its owner's token, so `release()` never removes a lock another process
 * took over after declaring this one stale.
 */
export class FileStore {
  private data: Record<string, unknown> | undefined
  private token: string | undefined
  private readonly file: string
  private readonly waitMs: number

  // Plain fields, not parameter properties: Node's type stripping rejects those.
  constructor(file: string, waitMs = LOCK_WAIT_MS) {
    this.file = file
    this.waitMs = waitMs
  }

  async keys(): Promise<string[]> {
    await this.load()
    return Object.keys(this.data ?? {})
  }

  async get(key: string): Promise<unknown> {
    await this.load()
    return this.data?.[key]
  }

  async set(key: string, value: unknown): Promise<void> {
    await this.load()
    const data = { ...this.data, [key]: value }
    this.data = data
    const temp = `${this.file}.${process.pid}.tmp`
    writeFileSync(temp, JSON.stringify(data), 'utf8')
    renameSync(temp, this.file)
  }

  /** Takes the lock now; throws when another process holds it for longer than the wait. */
  async acquire(): Promise<void> {
    if (this.token !== undefined) {
      return
    }
    const lockDir = `${this.file}.lock`
    mkdirSync(dirname(this.file), { recursive: true })
    const token = newToken()
    const deadline = Date.now() + this.waitMs
    for (;;) {
      let created = false
      try {
        mkdirSync(lockDir)
        created = true
        writeFileSync(join(lockDir, 'owner'), token, 'utf8')
        this.token = token
        return
      } catch (error) {
        if (created) {
          // The lock is ours but its owner could not be written (EMFILE, a full disk): remove it,
          // or it would look like a lock being taken for 15 minutes, and report the cause. With
          // single unlink/rmdir calls: a recursive rm opens the directory, which fails under EMFILE.
          try {
            unlinkSync(join(lockDir, 'owner'))
          } catch {
            // Never written.
          }
          try {
            rmdirSync(lockDir)
          } catch {
            // Left behind: it reads as a lock being taken, and goes stale by age.
          }
          throw error
        }
        let tookOver = false
        try {
          const owner = ownerOf(lockDir)
          if (isStale(owner, Date.now() - statSync(lockDir).mtimeMs, 'lock')) {
            tookOver = takeOver(lockDir, owner)
          }
        } catch {
          // The lock went away while it was looked at: just try again after the pause below.
        }
        if (tookOver) {
          continue
        }
        if (Date.now() > deadline) {
          throw new Error(`the store lock ${lockDir} stayed held for ${Math.round(this.waitMs / 1000)} s`)
        }
        await new Promise(r => setTimeout(r, 50))
      }
    }
  }

  release(): void {
    if (this.token === undefined) {
      return
    }
    const lockDir = `${this.file}.lock`
    try {
      if (readFileSync(join(lockDir, 'owner'), 'utf8') === this.token) {
        rmSync(lockDir, { recursive: true, force: true })
      }
    } catch {
      // Gone already, or taken over after it went stale: either way not ours to remove.
    }
    this.token = undefined
  }

  private async load(): Promise<void> {
    if (this.data !== undefined) {
      return
    }
    await this.acquire()
    let text: string
    try {
      text = readFileSync(this.file, 'utf8')
    } catch (error) {
      if ((error as NodeJS.ErrnoException).code !== 'ENOENT') {
        throw error // Unreadable, not absent: never write a fresh store over the records in it.
      }
      this.data = {}
      return
    }
    const parsed: unknown = JSON.parse(text) // A corrupt store is reported, not replaced.
    if (typeof parsed !== 'object' || parsed === null || Array.isArray(parsed)) {
      throw new Error(`${this.file} holds no JSON object; it was left as it is`)
    }
    this.data = parsed as Record<string, unknown>
  }
}

export type EngineOptions = {
  /** The tool call's working directory: relative paths and every process run resolve against it. */
  cwd: string
  /** The mod's directory, for `$.plugin.root`. */
  pluginRoot: string
  store: FileStore
  now?: () => number
  run?: (argv: readonly string[], options: RunOptions) => Promise<RunResult>
}

/** A `$` for one mod and one tool call. */
export function makeEngine(options: EngineOptions): Engine {
  const run = options.run ?? runProcess
  const at = (path: string) => (isAbsolute(path) ? path : resolve(options.cwd, path))
  return {
    process: { run: (argv, opts = {}) => run(argv, { cwd: options.cwd, ...opts }) },
    fs: {
      read: async path => readFileSync(at(path), 'utf8'),
      stat: async path => {
        const s = statSync(at(path))
        return { kind: s.isFile() ? 'file' : s.isDirectory() ? 'dir' : 'other', size: s.size }
      },
      exists: async path => existsSync(at(path)),
    },
    store: { get: key => options.store.get(key), set: (key, value) => options.store.set(key, value) },
    clock: { now: async () => (options.now ?? Date.now)() },
    // Codex has no toast surface; the refusal or the context note carries the same text.
    ui: { toast: () => undefined },
    plugin: { root: options.pluginRoot },
  }
}
