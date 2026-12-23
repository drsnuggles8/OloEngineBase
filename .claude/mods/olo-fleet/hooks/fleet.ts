// Pure parsing and summarising for the fleet view. No engine calls: the tests drive it.
// The data comes from `fleet.py status --json` alone, so the mod and the orchestrator read
// one source of truth.

import type {
  FleetCapacity,
  FleetCheckState,
  FleetGpu,
  FleetGpuClaim,
  FleetPr,
  FleetSlot,
  FleetSnapshot,
  FleetWaiter,
  FleetWorktree,
} from '../types'

/** The `version` of `fleet.py status --json` this mod reads (fleet.py STATUS_JSON_VERSION). */
export const STATUS_JSON_VERSION = 1

export function baseName(path: string): string {
  return path.replace(/[\\/]+$/, '').split(/[\\/]/).pop() ?? path
}

type RawChecks = { success?: string[]; pending?: string[]; failed?: string[]; other?: string[] }
type RawPr = {
  branch: string
  title?: string | null
  url?: string | null
  is_draft?: boolean | null
  mergeable?: string | null
  checks?: RawChecks
  threads?: number | null
}
type RawSession = { name?: string | null; id?: string | null; kind?: string | null; status?: string | null }
type RawWorktree = {
  path: string
  branch?: string | null
  head?: string | null
  dirty?: number | null
  session?: RawSession | null
  session_state?: string | null
}
type RawClaim = { slug: string; kind: string; minutes: number; since?: string; start?: string; for?: string; reserved_at?: string
  clock?: string; quiet_at?: string }
type RawCi = { finish?: string | null; push_cost?: number }
type RawPayload = {
  version?: number
  standing?: string[]
  gpu_next?: RawClaim[]
  ci?: { prs?: Record<string, RawCi> }
  capacity?: FleetCapacity | null
  snapshot?: {
    base?: string
    worktrees?: Record<string, RawWorktree>
    prs?: Record<string, RawPr>
    holds?: Record<string, { after_prs?: number[]; note?: string }>
    gpu?: { holder?: RawClaim | null; co_holder?: RawClaim | null }
    build_lock?: { slots?: FleetSlot[]; queue?: FleetWaiter[] } | null
    errors?: string[]
  }
}

/** fleet.py's check lists -> one rollup word. NEUTRAL / SKIPPED count as passed, as on GitHub. */
export function checkState(checks: RawChecks | undefined): FleetCheckState {
  if ((checks?.failed ?? []).length > 0) {
    return 'FAILURE'
  }
  if ((checks?.pending ?? []).length > 0) {
    return 'PENDING'
  }
  return (checks?.success ?? []).length + (checks?.other ?? []).length > 0 ? 'SUCCESS' : 'NONE'
}

/** `fleet.py status --json --no-save` -> the snapshot the view draws. Throws on a shape it cannot read. */
export function parseFleetStatus(json: string, takenAt: number): FleetSnapshot {
  const raw = JSON.parse(json) as RawPayload
  if (raw.version !== STATUS_JSON_VERSION || raw.snapshot === undefined) {
    throw new Error(`fleet.py status --json version ${String(raw.version)}; this mod reads version ${STATUS_JSON_VERSION}`)
  }
  const snap = raw.snapshot
  const holds = snap.holds ?? {}
  const worktrees: FleetWorktree[] = Object.entries(snap.worktrees ?? {})
    .map(([slug, w]) => {
      const hold = holds[slug]
      return {
        path: w.path,
        name: slug,
        branch: w.branch ?? null,
        head: w.head ?? '',
        dirty: typeof w.dirty === 'number' ? w.dirty : null,
        session:
          w.session === null || w.session === undefined
            ? null
            : { name: w.session.name ?? null, id: w.session.id ?? '', kind: w.session.kind ?? null, status: w.session.status ?? '?' },
        sessionState: w.session_state ?? (w.session ? (w.session.status ?? '?') : 'none'),
        hold: hold === undefined ? null : { afterPrs: hold.after_prs ?? [], note: hold.note ?? '' },
      }
    })
    .sort((a, b) => a.name.localeCompare(b.name))
  const ciByPr = raw.ci?.prs ?? {}
  const prs: FleetPr[] = Object.entries(snap.prs ?? {})
    .map(([num, p]) => ({
      number: Number(num),
      title: p.title ?? '',
      branch: p.branch,
      url: p.url ?? '',
      isDraft: p.is_draft === true,
      mergeable: p.mergeable ?? 'UNKNOWN',
      checks: checkState(p.checks),
      failing: p.checks?.failed ?? [],
      running: (p.checks?.pending ?? []).length,
      unresolved: typeof p.threads === 'number' ? p.threads : null,
      finish: ciByPr[num]?.finish ?? null,
      pushCost: ciByPr[num]?.push_cost ?? 0,
    }))
    .sort((a, b) => a.number - b.number)
  // `for`: a side claim such as `<slug>-check` belongs to that worktree (#1920); absent from an older fleet.py.
  const claim = (c: RawClaim, at: string | undefined): FleetGpuClaim =>
    ({ slug: c.slug, ...(c.for !== undefined ? { owner: c.for } : {}), ...(c.reserved_at ? { reserved: true } : {}),
      // A timing claim whose minutes count from `gpu start` (#2158), and has not had it yet.
      ...(c.clock === 'quiet' && !c.quiet_at && !c.reserved_at ? { notStarted: true } : {}),
      kind: c.kind, minutes: c.minutes, at: at ?? '' })
  const holder = snap.gpu?.holder
  const coHolder = snap.gpu?.co_holder
  const gpu: FleetGpu = {
    holder: holder === null || holder === undefined ? null : claim(holder, holder.since),
    coHolder: coHolder === null || coHolder === undefined ? null : claim(coHolder, coHolder.since),
    next: (raw.gpu_next ?? []).map(c => claim(c, c.start)),
  }
  return {
    takenAt,
    base: snap.base ?? '',
    worktrees,
    prs,
    slots: snap.build_lock === null || snap.build_lock === undefined ? null : (snap.build_lock.slots ?? []),
    queue: snap.build_lock?.queue ?? [],
    gpu,
    standing: raw.standing ?? [],
    errors: snap.errors ?? [],
    capacity: raw.capacity ?? null,
  }
}

/** What the view shows when fleet.py has never answered: nothing known, and why. */
export function emptySnapshot(takenAt: number, error: string): FleetSnapshot {
  return { takenAt, base: '', worktrees: [], prs: [], slots: null, queue: [], gpu: { holder: null, next: [] }, standing: [], errors: [error] }
}

/** A snapshot stored by an older version of this mod lacks `gpu`: treat it as none. */
export function currentShape(snap: FleetSnapshot | null | undefined): FleetSnapshot | null {
  return snap !== null && snap !== undefined && typeof snap === 'object' && 'gpu' in snap && Array.isArray(snap.worktrees) ? snap : null
}

export type Transition = { number: number; title: string; from: FleetCheckState; to: FleetCheckState; failing: string[] }

/** CI results that settled since the last snapshot: worth a notification. */
export function transitions(previous: readonly FleetPr[] | undefined, next: readonly FleetPr[]): Transition[] {
  if (previous === undefined) {
    return []
  }
  const before = new Map(previous.map(p => [p.number, p.checks]))
  return next.flatMap(pr => {
    const from = before.get(pr.number)
    const settled = pr.checks === 'SUCCESS' || pr.checks === 'FAILURE'
    return from !== undefined && from !== pr.checks && settled ? [{ number: pr.number, title: pr.title, from, to: pr.checks, failing: pr.failing }] : []
  })
}

export function minutesSince(iso: string | null, now: number): number | undefined {
  if (iso === null) {
    return undefined
  }
  const t = Date.parse(iso)
  return Number.isNaN(t) ? undefined : Math.max(0, Math.round((now - t) / 60_000))
}

/** "C:/repos/OloEngine-x/build-cached" from a build command, for naming who builds. */
export function buildTree(command: string | null): string | null {
  const m = command === null ? null : /--build\s+("?)([^"\s]+)\1/.exec(command)
  return m?.[2] ?? null
}

export function describeHolder(slot: FleetSlot, now: number): string {
  const who = slot.worktree ? baseName(slot.worktree) : 'unknown'
  // A sub-worktree a session fanned out into builds under the parent session's name: say which tree.
  const tree = buildTree(slot.command)
  const treeOwner = tree !== null && /[\\/]/.test(tree) ? baseName(tree.replace(/[\\/]build[\w-]*$/, '')) : who
  const where = treeOwner !== who ? ` (${treeOwner})` : ''
  const config = /--config\s+(\w+)/.exec(slot.command ?? '')?.[1]
  const mins = minutesSince(slot.acquired, now)
  return `${who}${where}${config ? ` ${config}` : ''}${mins !== undefined ? `, ${mins} min` : ''}`
}

const CHECK_MARK: Record<FleetCheckState, string> = {
  SUCCESS: 'green',
  FAILURE: 'RED',
  PENDING: 'running',
  NONE: 'no checks',
}

export function checkWord(state: FleetCheckState): string {
  return CHECK_MARK[state]
}

/** "1h10" / "25 min". */
export function duration(minutes: number): string {
  const m = Math.max(0, Math.round(minutes))
  return m >= 60 ? `${Math.floor(m / 60)}h${String(m % 60).padStart(2, '0')}` : `${m} min`
}

/** The local wall-clock "HH:MM" fleet.py wrote into the ISO time (its offset is the box's). */
export function clockTime(iso: string): string {
  return /T(\d\d:\d\d)/.exec(iso)?.[1] ?? '?'
}

export function holderLeft(holder: FleetGpuClaim, now: number): string {
  if (holder.notStarted === true) {
    return `${holder.minutes} min, not started`
  }
  const since = Date.parse(holder.at)
  if (Number.isNaN(since)) {
    return `${holder.minutes} min claimed`
  }
  const left = (since + holder.minutes * 60_000 - now) / 60_000
  if (holder.reserved === true) {
    // `gpu release --hold-for`: the box sits idle for the holder's next run, and ends by itself.
    return `reserved between runs, ~${duration(Math.max(left, 0))} left`
  }
  return left >= 0 ? `~${duration(left)} left` : `OVERDUE ${duration(-left)}`
}

/** fleet.py's slug_of: a `feature/` branch without the prefix, otherwise the worktree's directory name. */
export function slugOf(branch: string | null, toplevel: string | null = null): string | null {
  if (branch !== null && branch.startsWith('feature/')) {
    return branch.slice('feature/'.length)
  }
  return toplevel === null || toplevel === '' ? null : baseName(toplevel)
}

/** The worktree a claim belongs to: its `owner` when it is a side claim, else its own slug. */
function ownerOf(c: FleetGpuClaim): string {
  return c.owner ?? c.slug
}

/** `GPU: pso (correctness, ~1h10 left) · next: foliage timing 23:00`; `GPU: YOURS (…)` in the holder's worktree. */
export function gpuLine(gpu: FleetGpu, now: number, mySlug: string | null = null): string {
  const sharer = gpu.coHolder ?? null
  if (sharer !== null && ownerOf(sharer) === mySlug) {
    // This worktree shares the box (two --shareable correctness claims): it is just as much its turn.
    const head = `GPU: YOURS, shared with ${gpu.holder?.slug ?? '?'} (${sharer.kind}, ${holderLeft(sharer, now)})`
    const next = gpu.next[0]
    return next === undefined ? head : `${head} · next: ${next.slug} ${next.kind} ${clockTime(next.at)}`
  }
  const who = gpu.holder !== null && ownerOf(gpu.holder) === mySlug ? 'YOURS' : gpu.holder?.slug
  const shared = sharer !== null ? ` + ${sharer.slug}` : ''
  const head = gpu.holder === null ? 'GPU: free' : `GPU: ${who}${shared} (${gpu.holder.kind}, ${holderLeft(gpu.holder, now)})`
  const next = gpu.next[0]
  return next === undefined ? head : `${head} · next: ${next.slug} ${next.kind} ${clockTime(next.at)}`
}

export function lockLine(snapshot: FleetSnapshot): string {
  if (snapshot.slots === null) {
    return 'build lock unknown'
  }
  const held = snapshot.slots.filter(s => s.held).length
  const waiting = snapshot.queue.filter(q => q.alive).length
  return `build lock ${held}/${snapshot.slots.length} held${waiting > 0 ? `, ${waiting} waiting` : ''}`
}

/** The one-line status: this worktree's PR, the build lock, the GPU, then what needs someone. */
export function statusLine(snapshot: FleetSnapshot, currentBranch: string | null, now: number,
  mySlug: string | null = slugOf(currentBranch)): string {
  if (snapshot.base === '') {
    // emptySnapshot: fleet.py never answered, so no lock, GPU or PR state is known.
    return `fleet: unavailable: ${(snapshot.errors[0] ?? 'fleet.py status failed').slice(0, 160)}`
  }
  const parts: string[] = []
  const mine = snapshot.prs.find(p => p.branch === currentBranch)
  if (mine !== undefined) {
    const threads = mine.unresolved === null ? ', threads ?' : mine.unresolved > 0 ? `, ${mine.unresolved} open thread(s)` : ''
    parts.push(`PR #${mine.number} ${checkWord(mine.checks)}${threads}${ciText(mine)}`)
  }
  parts.push(lockLine(snapshot))
  parts.push(gpuLine(snapshot.gpu, now, mySlug))
  const blocked = snapshot.worktrees.filter(w => w.sessionState === 'blocked').length
  if (blocked > 0) {
    parts.push(`${blocked} blocked session(s)`)
  }
  const red = snapshot.prs.filter(p => p.checks === 'FAILURE').length
  if (red > 0) {
    parts.push(`${red} red PR(s)`)
  }
  return `fleet: ${parts.join(' · ')}`
}

/** Worktrees whose branch has an open PR, keyed by branch. */
export function prByBranch(prs: readonly FleetPr[]): Map<string, FleetPr> {
  return new Map(prs.map(p => [p.branch, p]))
}

/** `, done ~10:40, a push now costs ~131 min` while CI runs (fleet.py's CI section); '' otherwise. */
export function ciText(pr: FleetPr): string {
  if (pr.checks !== 'PENDING') {
    return ''
  }
  const done = pr.finish ? `, done ~${clockTime(pr.finish)}` : ''
  const cost = (pr.pushCost ?? 0) > 0 ? `, a push now costs ~${duration(pr.pushCost ?? 0)}` : ''
  return `${done}${cost}`
}

/** `7 working, 0 idle, 0 blocked; load 9 of 6`. */
export function capacityLine(c: FleetCapacity): string {
  return `${c.working} working, ${c.idle} idle, ${c.blocked} blocked; load ${c.load} of ${c.cap}${c.load > c.cap ? ' (OVER the cap)' : ''}`
}

/** This worktree's own claim on the box, as the holder or as the one that shares it. */
function heldClaim(gpu: FleetGpu, mySlug: string | null): FleetGpuClaim | null {
  return [gpu.holder, gpu.coHolder].find(c => c != null && ownerOf(c) === mySlug) ?? null
}

/** What this worktree is told when it became the GPU holder: the command names its own claim, not the one it shares with. */
export function holderNotice(gpu: FleetGpu, mySlug: string | null): string {
  const mine = heldClaim(gpu, mySlug)
  return `This worktree now holds the GPU box (${mine?.kind ?? '?'}): \`fleet.py gpu ${mine?.notStarted === true ? 'start' : 'ack'} ${mine?.slug ?? mySlug ?? ''}\`, then measure`
}

/** True when this worktree just became the GPU holder: worth telling whoever watches it. */
export function becameHolder(previous: FleetGpu | undefined, next: FleetGpu, mySlug: string | null): boolean {
  // Without a previous snapshot (a fresh session) nothing is known to have changed: a holder of
  // hours must not get a "you now hold it" toast every time its session restarts.
  if (mySlug === null || previous === undefined) {
    return false
  }
  return heldClaim(next, mySlug) !== null && heldClaim(previous, mySlug) === null
}

export function prLine(pr: FleetPr): string {
  const parts = [pr.checks === 'PENDING' && pr.running > 0 ? `CI running, ${pr.running} check(s) left${ciText(pr)}` : `CI ${checkWord(pr.checks)}`]
  if (pr.failing.length > 0) {
    parts.push(`failing: ${pr.failing.slice(0, 3).join(', ')}${pr.failing.length > 3 ? ', …' : ''}`)
  }
  if (pr.unresolved === null) {
    parts.push('thread count unknown')
  } else if (pr.unresolved > 0) {
    parts.push(`${pr.unresolved} open thread(s)`)
  }
  if (pr.mergeable === 'CONFLICTING') {
    parts.push('CONFLICTS with master')
  }
  if (pr.isDraft) {
    parts.push('draft')
  }
  return parts.join(', ')
}

/** "working", "blocked: claude attach 6401246d", "held: waits for #1883", "none". */
export function sessionText(w: FleetWorktree): string {
  const hold = w.hold === null ? '' : holdText(w.hold.afterPrs, w.hold.note)
  if (w.sessionState === 'blocked') {
    return `BLOCKED: claude attach ${w.session?.id || w.session?.name || '?'}${hold ? `; also ${hold}` : ''}`
  }
  if (hold) {
    // A hold beside a live session is shown too: fleet.py flags it as a stale-hold row.
    return w.sessionState === 'held' ? hold : `${w.sessionState}; also ${hold}`
  }
  return w.sessionState
}

function holdText(afterPrs: number[], note: string): string {
  const prs = afterPrs.map(n => `#${n}`).join(', ')
  return `held${prs ? `, waits for ${prs}` : ''}${note ? `: ${note}` : ''}`
}

export function worktreeLine(w: FleetWorktree, pr: FleetPr | undefined): string {
  const dirty = w.dirty === null ? '?' : w.dirty === 0 ? 'clean' : `${w.dirty} changed`
  const branch = w.branch ?? `detached ${w.head}`
  const prText = pr === undefined ? 'no PR' : `PR #${pr.number}: ${prLine(pr)}`
  return `  ${w.name}  [${branch}]  ${dirty}  session ${sessionText(w)}  ${prText}`
}

export function worktreeColor(w: FleetWorktree, pr: FleetPr | undefined): 'error' | 'success' | 'warning' | 'text' {
  if (w.sessionState === 'blocked' || pr?.checks === 'FAILURE' || pr?.mergeable === 'CONFLICTING') {
    return 'error'
  }
  if ((pr?.unresolved ?? 0) > 0 || w.sessionState === 'held') {
    return 'warning'
  }
  return pr?.checks === 'SUCCESS' ? 'success' : 'text'
}

export function orphanPrs(snap: FleetSnapshot): FleetPr[] {
  return snap.prs.filter(p => !snap.worktrees.some(w => w.branch === p.branch))
}

export function liveQueue(snap: FleetSnapshot): FleetWaiter[] {
  return snap.queue.filter(q => q.alive)
}

export function slotLine(slot: FleetSlot, now: number): string {
  return `${slot.name}: ${slot.held ? `held by ${describeHolder(slot, now)}` : 'free'}`
}

export function waiterLine(waiter: FleetWaiter, index: number, now: number): string {
  const as: FleetSlot = { name: '', held: false, worktree: waiter.worktree, command: waiter.command, acquired: waiter.enqueued }
  return `${index + 1}. ${describeHolder(as, now)} waiting`
}

/** The GPU section: the holder, then each queued claim with its estimated start. */
export function gpuLines(gpu: FleetGpu, now: number, known = true): string[] {
  if (!known) {
    return ['unknown: fleet.py has not answered']
  }
  const lines = [
    gpu.holder === null
      ? 'holder: none (free)'
      : `holder: ${gpu.holder.slug}, ${gpu.holder.kind}, ${gpu.holder.minutes} min from ${clockTime(gpu.holder.at)} (${holderLeft(gpu.holder, now)})`,
  ]
  const sharer = gpu.coHolder ?? null
  if (sharer !== null) {
    lines.push(`sharing: ${sharer.slug}, ${sharer.kind}, ${sharer.minutes} min from ${clockTime(sharer.at)} (${holderLeft(sharer, now)})`)
  }
  gpu.next.forEach((c, i) => lines.push(`${i + 1}. ${c.slug}: ${c.kind}, ${c.minutes} min, from ~${clockTime(c.at)}`))
  return lines
}

/**
 * The fleet as markdown: what /fleet answers where no pane can be placed. It is also
 * the text the model reads for that command row, so it stays short.
 */
export function summaryMarkdown(snap: FleetSnapshot, now: number): string {
  const prs = prByBranch(snap.prs)
  const lines = ['**Worktrees**', '']
  for (const w of snap.worktrees) {
    lines.push(`- ${worktreeLine(w, prs.get(w.branch ?? '')).trim()}`)
  }
  for (const p of orphanPrs(snap)) {
    lines.push(`- (no worktree) PR #${p.number} \`${p.branch}\`: ${prLine(p)}`)
  }
  if (snap.capacity) {
    lines.push('', `**Sessions**: ${capacityLine(snap.capacity)}`)
  }
  if (snap.standing.length > 0) {
    lines.push('', '**Needs someone**', '')
    for (const s of snap.standing) {
      lines.push(`- ${s}`)
    }
  }
  lines.push('', '**GPU**', '')
  for (const g of gpuLines(snap.gpu, now, snap.base !== '')) {
    lines.push(`- ${g}`)
  }
  lines.push('', '**Build lock**', '')
  if (snap.slots === null) {
    lines.push('- unknown')
  }
  for (const s of snap.slots ?? []) {
    lines.push(`- ${slotLine(s, now)}`)
  }
  liveQueue(snap).forEach((q, i) => lines.push(`- ${waiterLine(q, i, now)}`))
  const stale = snap.queue.length - liveQueue(snap).length
  if (stale > 0) {
    lines.push(`- ${stale} stale ticket(s) from dead processes`)
  }
  for (const err of snap.errors) {
    lines.push(`- error: ${err}`)
  }
  return lines.join('\n')
}
