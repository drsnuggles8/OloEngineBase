// The part of Claude Code's mod engine (`$`) that the mods' wiring uses, backed by Node, so the
// Codex adapter can call the same exported functions a mod's register.ts calls.
//
// One hook invocation is one short-lived process, so module state in a mod does not survive
// between calls here; what must survive (the evidence ledger, the audit log, the throttles)
// lives in `$.store`, which this shim keeps as a directory of record files per mod (RecordStore).

import { spawn } from 'node:child_process'
import { createHash, randomBytes } from 'node:crypto'
import { existsSync, mkdirSync, readdirSync, readFileSync, renameSync, statSync, unlinkSync, writeFileSync } from 'node:fs'
import { homedir } from 'node:os'
import { isAbsolute, join, resolve } from 'node:path'

export type RunResult = { exitCode: number; stdout: string; stderr: string }

export type RunOptions = { timeoutMs?: number; cwd?: string; stdin?: string; env?: Record<string, string> }

export type Store = Pick<RecordStore, 'read' | 'get' | 'set' | 'setMany'>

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
export function killTree(
  pid: number | undefined,
  options: { platform?: NodeJS.Platform; taskkill?: string; onError?: (error: Error) => void } = {},
): void {
  if (pid === undefined) {
    return
  }
  const platform = options.platform ?? process.platform
  const report = (error: unknown) => {
    const err = error instanceof Error ? error : new Error(String(error))
    if (options.onError !== undefined) {
      options.onError(err)
      return
    }
    try {
      process.stderr.write(`olo codex adapter: failed to kill timed-out process tree ${pid}: ${err.message}\n`)
    } catch {
      // Ignore stderr write errors during cleanup.
    }
  }
  try {
    if (platform === 'win32') {
      const killer = spawn(options.taskkill ?? 'taskkill', ['/PID', String(pid), '/T', '/F'], { windowsHide: true, stdio: 'ignore' })
      killer.on('error', report)
      killer.unref()
    } else {
      process.kill(-pid, 'SIGKILL')
    }
  } catch (error) {
    if (platform === 'win32') {
      report(error)
    }
    // On POSIX, ESRCH means already gone.
  }
}

// ------------------------------------------------------------------- the store ---
//
// Codex runs the hooks of parallel tool calls in parallel processes, and a mod's step reads its
// store, changes a value and writes it back. No shared file is ever rewritten for that: each `set`
// writes what it changed as a record file of its own (a uniquely named temp file, renamed into
// place, so a record is whole or absent), and a read merges every record in the mod's directory.
// Nothing is locked, so nothing waits and a killed hook leaves nothing behind that blocks another.
//
// A value is kept as entries: each leaf of its plain objects, and each element of its arrays (by
// its `id` when it has a string one, else by its content). A `set` records only the entries that
// differ from what it read, as puts and deletes. Writers that add different runs to one ledger
// write different entries, so neither is lost. For one entry, the record with the later stamp
// wins. A stamp's time is past every stamp its writer read, so a write that saw another (a failing
// run recorded after an earlier pass) always comes after it, whatever the clocks say. Arrays and
// objects keep their members in the order each was first written. A member one writer adds stays
// even if another writer deleted its whole parent meanwhile: an add is never lost.

/** (time, writer, count): ordered by time, then writer, then the writer's count. */
type Stamp = [number, string, number]

/** One leaf, element or container of a stored value, or the tombstone of one. */
type Entry = {
  /** The store key, then a `p:<property>` or `e:<element id>` step per level. */
  path: string[]
  kind: 'leaf' | 'object' | 'array' | 'deleted'
  value?: unknown
  stamp: Stamp
  /** When the entry was first written: its place among its siblings. */
  created: Stamp
}

type Shape = { path: string[]; kind: 'leaf' | 'object' | 'array'; value?: unknown }

type Node = { entry?: Entry; children: Map<string, Node> }

// A record's file name is `<time>-<writer>-<count>.json`; a temp file starts with a dot.
const RECORD_FILE = /^\d+-[\w.]+-\d+\.json$/
const TEMP_FILE = /^\..*\.tmp$/
// Past this many records, a write folds them into one (see compact), so a read stays cheap.
const COMPACT_AT = 32
// A tombstone, and a temp file a killed writer left, are kept a day: far longer than any hook
// lives (Codex kills one at its timeout, 12 min at most), so no record written before a tombstone
// can still arrive and revive what it deleted.
const KEEP_DELETED_MS = 24 * 60 * 60_000
// A record listed but gone before it was read was folded into a newer one: list again, for this long.
// A time, not a number of tries: with 36 writers on a busy box a try fails more often than not, and
// 8 of them were not enough for 1 reader in 30.
const READ_PATIENCE_MS = 10_000
// Windows refuses a record for a moment while it is being deleted. One refused for longer is not
// readable at all, and a hook that reads the store several times must say so soon.
const REFUSED_PATIENCE_MS = 1_000

const WRITER = `${process.pid}.${randomBytes(4).toString('hex')}`
let count = 0
let lastTime = 0

function compare(a: Stamp, b: Stamp): number {
  return a[0] - b[0] || (a[1] < b[1] ? -1 : a[1] > b[1] ? 1 : 0) || a[2] - b[2]
}

function isPlainObject(value: unknown): value is Record<string, unknown> {
  if (typeof value !== 'object' || value === null || Array.isArray(value)) {
    return false
  }
  const proto: unknown = Object.getPrototypeOf(value)
  return proto === Object.prototype || proto === null
}

/** Repeated string IDs have their own namespace. Fixed-length hashes cannot contain a suffix. */
function elementIds(array: readonly unknown[]): string[] {
  const seen = new Map<string, number>()
  return array.map(element => {
    const own = isPlainObject(element) && typeof element.id === 'string' ? element.id : undefined
    const id = own !== undefined ? `i:${own}` : `h:${createHash('sha1').update(JSON.stringify(element ?? null)).digest('hex')}`
    const n = seen.get(id) ?? 0
    seen.set(id, n + 1)
    if (n === 0) {
      return id
    }
    return own === undefined ? `${id}#${n}` : `r:${n}:${id}`
  })
}

/** A previous writer stored repeats under i:<id>#<n>. Keep their creation stamps only
 * for the matching repeat, never for a new literal ID that happens to use that key. */
function creationStamp(shape: Shape, current: Entry | undefined, entries: ReadonlyMap<string, Entry>, at: Stamp): Stamp {
  const step = shape.path.at(-1)!
  if (shape.path.length > 1 && step.startsWith('e:') && isPlainObject(shape.value) && typeof shape.value.id === 'string') {
    const repeat = /^e:r:(\d+):i:/.exec(step)
    if (repeat && current === undefined) {
      const old = entries.get(JSON.stringify([...shape.path.slice(0, -1), `e:i:${shape.value.id}#${repeat[1]}`]))
      if (old?.kind === 'leaf' && isPlainObject(old.value) && old.value.id === shape.value.id) {
        return old.created
      }
    }
    if (isPlainObject(current?.value) && current.value.id !== shape.value.id) {
      return at
    }
  }
  return current?.kind === shape.kind ? current.created : at
}

/** The entries `value` is made of, by path. */
function shapes(value: unknown, path: string[], out: Map<string, Shape>): void {
  if (value === undefined) {
    return
  }
  if (Array.isArray(value)) {
    out.set(JSON.stringify(path), { path, kind: 'array' })
    const ids = elementIds(value)
    value.forEach((element, i) => {
      const at = [...path, `e:${ids[i]}`]
      out.set(JSON.stringify(at), { path: at, kind: 'leaf', value: element ?? null })
    })
  } else if (isPlainObject(value)) {
    out.set(JSON.stringify(path), { path, kind: 'object' })
    for (const [property, member] of Object.entries(value)) {
      shapes(member, [...path, `p:${property}`], out)
    }
  } else {
    out.set(JSON.stringify(path), { path, kind: 'leaf', value })
  }
}

function merge(into: Map<string, Entry>, entry: Entry): void {
  const id = JSON.stringify(entry.path)
  const current = into.get(id)
  if (current === undefined || compare(entry.stamp, current.stamp) > 0) {
    into.set(id, entry)
  }
}

function newest(node: Node): Stamp | undefined {
  let best = node.entry?.stamp
  for (const child of node.children.values()) {
    const s = newest(child)
    if (s !== undefined && (best === undefined || compare(s, best) > 0)) {
      best = s
    }
  }
  return best
}

function createdOf(node: Node): Stamp {
  if (node.entry !== undefined) {
    return node.entry.created
  }
  return [...node.children.values()].map(createdOf).reduce((a, b) => (compare(a, b) <= 0 ? a : b))
}

function build(node: Node): unknown {
  const entry = node.entry
  const children = [...node.children]
  // A leaf newer than everything below it (the value was replaced by a scalar) is the value.
  if (entry?.kind === 'leaf' && children.every(([, child]) => compare(newest(child) ?? entry.stamp, entry.stamp) <= 0)) {
    return JSON.parse(JSON.stringify(entry.value ?? null)) as unknown
  }
  const array = entry?.kind === 'array' || (entry?.kind !== 'object' && children[0]?.[0].startsWith('e:') === true)
  const members = children.filter(([step]) => step.startsWith(array ? 'e:' : 'p:')).sort(([, a], [, b]) => compare(createdOf(a), createdOf(b)))
  return array ? members.map(([, child]) => build(child)) : Object.fromEntries(members.map(([step, child]) => [step.slice(2), build(child)]))
}

/** The value built from a key's entries: each container present while it or a member of it is. */
function valueFromEntries(entries: Iterable<Entry>): unknown {
  const root: Node = { children: new Map() }
  let found = false
  for (const entry of entries) {
    if (entry.kind === 'deleted') {
      continue
    }
    found = true
    let node = root
    for (const step of entry.path.slice(1)) {
      let child = node.children.get(step)
      if (child === undefined) {
        child = { children: new Map() }
        node.children.set(step, child)
      }
      node = child
    }
    node.entry = entry
  }
  return found ? build(root) : undefined
}

/** The value of `key`: its live entries, each container present while it or a member of it is. */
function valueOf(key: string, entries: ReadonlyMap<string, Entry>): unknown {
  const matching: Entry[] = []
  for (const entry of entries.values()) {
    if (entry.path[0] === key && entry.kind !== 'deleted') {
      matching.push(entry)
    }
  }
  return valueFromEntries(matching)
}

function isStamp(value: unknown): value is Stamp {
  return Array.isArray(value) && value.length === 3 && typeof value[0] === 'number' && typeof value[1] === 'string' && typeof value[2] === 'number'
}

function isEntry(value: unknown): value is Entry {
  const e = value as Partial<Entry>
  return (
    isPlainObject(value) &&
    Array.isArray(e.path) &&
    e.path.length > 0 &&
    e.path.every(step => typeof step === 'string') &&
    ['leaf', 'object', 'array', 'deleted'].includes(e.kind ?? '') &&
    isStamp(e.stamp) &&
    isStamp(e.created)
  )
}

function parseRecord(file: string): Entry[] {
  const text = readFileSync(file, 'utf8')
  let parsed: unknown
  try {
    parsed = JSON.parse(text)
  } catch (error) {
    throw new Error(`${file} is not JSON (${String(error)}); it was left as it is`)
  }
  const entries = isPlainObject(parsed) ? parsed.entries : undefined
  if (!Array.isArray(entries) || !entries.every(isEntry)) {
    throw new Error(`${file} holds no store record; it was left as it is`)
  }
  return entries
}

/** Gone between the listing and the read: deleted, or (Windows) still being deleted. */
function vanished(error: unknown): boolean {
  const code = (error as NodeJS.ErrnoException).code
  return code === 'ENOENT' || (process.platform === 'win32' && (code === 'EPERM' || code === 'EACCES'))
}

/**
 * Every record in `dir`, merged. A record deleted after it was listed was folded into a record
 * that was in place before it went (see compact), so listing again finds what it held.
 */
function readRecords(dir: string): { files: string[]; entries: Map<string, Entry>; liveInFiles: Set<string> } {
  const started = performance.now() // the wall clock can be set back
  const refusedSince = new Map<string, number>()
  for (let attempt = 1; ; attempt++) {
    let names: string[]
    try {
      names = readdirSync(dir).filter(name => RECORD_FILE.test(name))
    } catch (error) {
      if ((error as NodeJS.ErrnoException).code === 'ENOENT') {
        return { files: [], entries: new Map(), liveInFiles: new Set() }
      }
      throw error
    }
    try {
      const entries = new Map<string, Entry>()
      const liveInFiles = new Set<string>()
      for (const name of names) {
        const file = join(dir, name)
        const record = parseRecord(file)
        refusedSince.delete(file)
        for (const entry of record) {
          if (entry.kind !== 'deleted') {
            liveInFiles.add(JSON.stringify(entry.path))
          }
          merge(entries, entry)
        }
      }
      return { files: names, entries, liveInFiles }
    } catch (error) {
      const now = performance.now()
      const { code, path = '' } = error as NodeJS.ErrnoException
      let isRefusedTooLong = false // never for ENOENT: gone after a refusal, it was being deleted
      if (code !== 'ENOENT') {
        const since = refusedSince.get(path) ?? now
        refusedSince.set(path, since)
        isRefusedTooLong = now - since >= REFUSED_PATIENCE_MS
      }
      if (!vanished(error) || now - started >= READ_PATIENCE_MS || isRefusedTooLong) {
        throw error // An unreadable record is reported, never written over or deleted.
      }
      Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, Math.min(5 * attempt, 40))
    }
  }
}

/**
 * One mod's store: a directory of record files (see above). It reads the records once, on first
 * use; a `set` writes one new record and never changes or deletes another writer's, except when
 * compacting, which deletes only records it folded into a new one first.
 */
export class RecordStore {
  private entries: Map<string, Entry> | undefined
  private files = 0
  private seen = 0
  private readonly dir: string

  // A plain field, not a parameter property: Node's type stripping rejects those.
  constructor(dir: string) {
    this.dir = dir
  }

  /** Every key and its value. Throws when a record cannot be read. */
  read(): Record<string, unknown> {
    const entries = this.load()
    const byKey = new Map<string, Entry[]>()
    for (const entry of entries.values()) {
      if (entry.kind === 'deleted') {
        continue
      }
      const key = entry.path[0] as string
      let group = byKey.get(key)
      if (group === undefined) {
        group = []
        byKey.set(key, group)
      }
      group.push(entry)
    }
    // Object.fromEntries defines own properties: `out[key] = value` would turn a `__proto__` key into the prototype.
    const out: [string, unknown][] = []
    for (const [key, group] of byKey) {
      const value = valueFromEntries(group)
      if (value !== undefined) {
        out.push([key, value])
      }
    }
    return Object.fromEntries(out)
  }

  async keys(): Promise<string[]> {
    return Object.keys(this.read())
  }

  async get(key: string): Promise<unknown> {
    return valueOf(key, this.load())
  }

  async set(key: string, value: unknown): Promise<void> {
    await this.setMany(new Map([[key, value]]))
  }

  /** Publish all changed keys in one record. A failed rename leaves every branch untouched. */
  async setMany(values: ReadonlyMap<string, unknown>): Promise<void> {
    const entries = this.load()
    const stamp = this.stamper()
    const wanted = new Map<string, Shape>()
    for (const [key, value] of values) {
      shapes(value, [key], wanted)
    }
    const changes: Entry[] = []
    for (const [id, shape] of wanted) {
      const current = entries.get(id)
      const same = current !== undefined && current.kind === shape.kind
      if (same && JSON.stringify(current.value) === JSON.stringify(shape.value)) {
        continue
      }
      const at = stamp()
      const leaf = shape.kind === 'leaf' ? { value: JSON.parse(JSON.stringify(shape.value ?? null)) as unknown } : {}
      changes.push({ path: shape.path, kind: shape.kind, ...leaf, stamp: at, created: creationStamp(shape, current, entries, at) })
    }
    for (const [id, current] of entries) {
      if (values.has(current.path[0]!) && current.kind !== 'deleted' && !wanted.has(id)) {
        changes.push({ path: current.path, kind: 'deleted', stamp: stamp(), created: current.created })
      }
    }
    if (changes.length === 0) {
      return
    }
    this.write(changes, stamp())
    for (const change of changes) {
      merge(entries, change)
    }
    this.files++
    if (this.files >= COMPACT_AT) {
      this.compact()
    }
  }

  private load(): Map<string, Entry> {
    if (this.entries === undefined) {
      const { files, entries } = readRecords(this.dir)
      this.entries = entries
      this.files = files.length
      for (const entry of entries.values()) {
        this.seen = Math.max(this.seen, entry.stamp[0])
      }
    }
    return this.entries
  }

  /** Stamps for one write: its time is past every stamp this store read and every one this process wrote. */
  private stamper(): () => Stamp {
    const time = Math.max(Date.now(), this.seen + 1, lastTime)
    this.seen = time
    lastTime = time
    return () => [time, WRITER, count++]
  }

  /** Writes `entries` as a new record, named by `name` (a stamp no other record is named by). */
  private write(entries: Entry[], name: Stamp): string {
    mkdirSync(this.dir, { recursive: true })
    const file = `${name[0]}-${name[1]}-${name[2]}.json`
    const temp = join(this.dir, `.${file}.tmp`)
    try {
      writeFileSync(temp, JSON.stringify({ entries }), 'utf8')
      renameSync(temp, join(this.dir, file))
    } catch (error) {
      try {
        unlinkSync(temp)
      } catch {
        // Never written.
      }
      throw error
    }
    return file
  }

  /**
   * Folds every record now in the directory into one new record, then deletes the records it
   * read: what each held is in the new one, which is in place first. A record written meanwhile
   * was not read, so it stays. Two writers compacting at once each write their own fold, and a
   * read merges both. Tombstones and temp files older than a day go. Best effort: on any error the
   * records stay as they are, and the next write tries again.
   */
  private compact(): void {
    try {
      const { files, entries, liveInFiles } = readRecords(this.dir)
      const cutoff = Date.now() - KEEP_DELETED_MS
      // Keep a tombstone until both (1) it is older than KEEP_DELETED_MS and (2) no source record
      // being folded still carries a superseded live entry for that path. That way an interrupted
      // or partial unlink can never leave an older live record visible without its tombstone.
      const kept = [...entries.values()].filter(
        entry => entry.kind !== 'deleted' || entry.stamp[0] > cutoff || liveInFiles.has(JSON.stringify(entry.path)),
      )
      const fold = kept.length > 0 ? this.write(kept, this.stamper()()) : undefined
      let remaining = fold !== undefined ? 1 : 0
      for (const file of files.filter(f => f !== fold)) {
        try {
          unlinkSync(join(this.dir, file))
        } catch (error) {
          if ((error as NodeJS.ErrnoException).code !== 'ENOENT') {
            remaining += 1
          }
          // Another compaction deleted it first, or unlink failed (left for the next pass).
        }
      }
      this.files = remaining
      for (const temp of readdirSync(this.dir).filter(name => TEMP_FILE.test(name))) {
        try {
          if (statSync(join(this.dir, temp)).mtimeMs < cutoff) {
            unlinkSync(join(this.dir, temp))
          }
        } catch {
          // Gone already.
        }
      }
    } catch {
      // Left for the next write.
    }
  }
}

export type EngineOptions = {
  /** The tool call's working directory: relative paths and every process run resolve against it. */
  cwd: string
  /** The mod's directory, for `$.plugin.root`. */
  pluginRoot: string
  store: Store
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
