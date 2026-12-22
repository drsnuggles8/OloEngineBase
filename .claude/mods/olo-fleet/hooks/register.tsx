import { atom, read, update } from 'claude-code'
import type { ElementTable, EngineInterface, Register } from 'claude-code'

import type { FleetSnapshot } from '../types'
import {
  becameHolder,
  currentShape,
  emptySnapshot,
  gpuLines,
  liveQueue,
  minutesSince,
  orphanPrs,
  parseFleetStatus,
  prByBranch,
  prLine,
  slotLine,
  slugOf,
  statusLine,
  summaryMarkdown,
  transitions,
  waiterLine,
  worktreeColor,
  worktreeLine,
} from './fleet'

const PANE = 'olo-fleet'
const REFRESH_MS = 3 * 60 * 1000
const AFTER_PUBLISH_MS = 60 * 1000
// Every session runs this mod: fleet.py reuses a view another session gathered this recently
// for its git and GitHub half (≈25 gh calls), and reads sessions, ledger and lock fresh.
const SHARED_VIEW_MAX_AGE_S = 150
const SNAPSHOT = { plugin: 'olo-fleet', key: 'snapshot' } as const
const snapshotAtom = atom(SNAPSHOT, null)

// One refresh at a time; a timer tick during a slow refresh is dropped, not queued.
let isRefreshing = false

export const register: Register = on => {
  on('session.start', async ($, e, next) => {
    await $.command.register({
      name: 'fleet',
      description: 'Show every OloEngine worktree with its session, hold, PR, CI and review threads, the GPU claim and queue, and the build lock',
    })
    $.clock.every(REFRESH_MS, () => {
      void refresh($)
    })
    void refresh($)
    return next(e)
  })

  // /fleet always answers in its own transcript row (drawn by the CommandOutput hook
  // below). The VS Code extension reports a mod's pane as placed but never draws it, so
  // the pane is only a bonus for surfaces that do show one (the fullscreen terminal).
  on('command.run', { command: 'fleet' }, async $ => {
    void $.ui.open({ id: PANE, title: 'OloEngine fleet' })
    await refresh($, { force: true })
    const snap = currentShape((await $.state.get(SNAPSHOT)).value)
    return { text: snap === null ? 'Could not read the fleet (fleet.py status failed).' : summaryMarkdown(snap, await $.clock.now()) }
  })

  // After a push, a new PR or a GPU claim, look again in a minute instead of waiting a full period.
  on('tool.call', { tool: ['Bash', 'PowerShell'] }, async ($, e, next) => {
    const ran = await next(e)
    const command = typeof e.command === 'string' ? e.command : ''
    if (ran.deny === undefined && /\bgit\b[^\n;&|]*\bpush\b|\bgh\s+pr\s+(?:create|ready|merge)\b|\bfleet\.py["']?\s+(?:gpu|hold|release)\b/.test(command)) {
      $.clock.after(AFTER_PUBLISH_MS, () => {
        void refresh($)
      })
    }
    return ran
  })

  on('ui.render', { component: 'Pane', requestId: PANE }, async ($, e) =>
    drawFleet($, $.ui.resolve(e), currentShape(await read($, snapshotAtom)), Math.max(40, e.props.bodyColumns)),
  )

  // Draws /fleet's own transcript row as the full view; the markdown text stays what the
  // model reads and what a surface that cannot draw the tree shows.
  on('ui.render', { component: 'CommandOutput', props: { command: 'fleet' } }, async ($, e, next) => {
    const snap = currentShape(await read($, snapshotAtom))
    if (snap === null || e.props.isErrored) {
      return next(e)
    }
    return drawFleet($, $.ui.resolve(e), snap, Math.max(40, e.viewport?.columns ?? 120))
  })
}

async function run($: EngineInterface, argv: string[], timeoutMs = 20_000): Promise<{ ok: boolean; out: string }> {
  try {
    const r = await $.process.run(argv, { timeoutMs })
    return { ok: r.exitCode === 0, out: r.exitCode === 0 ? r.stdout : `exit ${r.exitCode}: ${r.stderr.trim().slice(0, 300)}` }
  } catch (err) {
    return { ok: false, out: String(err) }
  }
}

async function refresh($: EngineInterface, opts: { force?: boolean } = {}): Promise<void> {
  if (isRefreshing) {
    if (!opts.force) {
      return
    }
    // A user asked: wait for the refresh already under way (bounded), then show its result.
    for (let i = 0; i < 240 && isRefreshing; i += 1) {
      await $.clock.sleep(500)
    }
    return
  }
  isRefreshing = true
  try {
    // fleet.py from the checkout this mod was loaded from, so the two always match.
    const script = `${$.plugin.root}/../../scripts/fleet.py`
    const [status, branchOut, topOut] = await Promise.all([
      run($, ['python', script, 'status', '--json', '--no-save', '--max-age', String(SHARED_VIEW_MAX_AGE_S)], 120_000),
      run($, ['git', 'rev-parse', '--abbrev-ref', 'HEAD'], 5000),
      run($, ['git', 'rev-parse', '--show-toplevel'], 5000),
    ])
    const previous = currentShape((await $.state.get(SNAPSHOT)).value)
    const now = await $.clock.now()

    let snapshot: FleetSnapshot
    try {
      if (!status.ok) {
        throw new Error(`fleet.py status failed (${status.out})`)
      }
      snapshot = parseFleetStatus(status.out, now)
    } catch (err) {
      // Keep the last good picture, marked, so the next good reply still compares against real CI
      // states. With none yet, publish an empty view that carries the reason: never a silent "Running…".
      const reason = err instanceof SyntaxError ? 'fleet.py status --json did not print JSON' : String(err instanceof Error ? err.message : err)
      snapshot =
        previous === null
          ? emptySnapshot(now, `${reason} (${script})`)
          : { ...previous, errors: [`${reason}; showing the view from ${minutesSince(new Date(previous.takenAt).toISOString(), now) ?? '?'} min ago`] }
    }
    await update($, snapshotAtom, () => snapshot)

    const branch = branchOut.ok ? branchOut.out.trim() : null
    const mySlug = slugOf(branch, topOut.ok ? topOut.out.trim() : null)
    $.ui.status(statusLine(snapshot, branch, now, mySlug))

    // #1890 item 4: a promoted worker may not poll, so its own window says it holds the box.
    // An unavailable previous view (fleet.py never answered) is no history: no stale toast from it.
    const before = previous === null || previous.base === '' ? undefined : previous.gpu
    if (becameHolder(before, snapshot.gpu, mySlug)) {
      const text = `This worktree now holds the GPU box (${snapshot.gpu.holder?.kind ?? '?'}): \`fleet.py gpu ${snapshot.gpu.holder?.notStarted === true ? 'start' : 'ack'} ${snapshot.gpu.holder?.slug ?? mySlug ?? ''}\`, then measure`
      $.ui.toast(text, { timeoutMs: 30_000 })
      void $.ui.notify(text, { title: 'OloEngine GPU' }).catch(() => undefined)
    }

    for (const t of transitions(previous?.prs, snapshot.prs)) {
      const text =
        t.to === 'SUCCESS'
          ? `PR #${t.number} CI is green: ${t.title}`
          : `PR #${t.number} CI failed${t.failing.length > 0 ? ` (${t.failing.slice(0, 3).join(', ')})` : ''}: ${t.title}`
      $.ui.toast(text, { timeoutMs: 10_000 })
      void $.ui.notify(text, { title: 'OloEngine CI' }).catch(() => undefined)
    }
  } catch {
    // Every caller fires refresh and forgets it (`void refresh($)`): a rejection here would be
    // unhandled. The next tick tries again.
  } finally {
    isRefreshing = false
  }
}

async function drawFleet($: EngineInterface, el: ElementTable, snap: FleetSnapshot | null, width: number) {
  const { Box, Text, Button } = el
  if (snap === null) {
    return (
      <Box flexDirection="column">
        <Text dimColor>Running fleet.py status…</Text>
      </Box>
    )
  }
  const now = await $.clock.now()
  const prs = prByBranch(snap.prs)
  const clip = (s: string) => (s.length > width ? `${s.slice(0, width - 1)}…` : s)

  return (
    <Box flexDirection="column">
      <Text bold>Worktrees</Text>
      {snap.worktrees.map(w => (
        <Text key={`wt-${w.path}`} wrap="truncate" color={worktreeColor(w, prs.get(w.branch ?? ''))}>
          {clip(worktreeLine(w, prs.get(w.branch ?? '')))}
        </Text>
      ))}
      {orphanPrs(snap).map(p => (
        <Text key={`pr-${p.number}`} wrap="truncate" dimColor>
          {clip(`  (no worktree) #${p.number} ${p.branch}: ${prLine(p)}`)}
        </Text>
      ))}
      {snap.standing.length > 0 && <Text> </Text>}
      {snap.standing.length > 0 && <Text bold>Needs someone</Text>}
      {snap.standing.map((s, i) => (
        <Text key={`st-${i}`} wrap="truncate" color={/^(blocked|gpu-overdue|conflict)\b/.test(s) ? 'error' : 'warning'}>
          {clip(`  ${s}`)}
        </Text>
      ))}
      <Text> </Text>
      <Text bold>GPU</Text>
      {gpuLines(snap.gpu, now, snap.base !== '').map((g, i) =>
        i === 0 ? (
          <Text key="gpu-holder" wrap="truncate" color={snap.base === '' ? 'error' : snap.gpu.holder === null ? 'success' : 'warning'}>
            {clip(`  ${g}`)}
          </Text>
        ) : (
          <Text key={`gpu-${i}`} wrap="truncate" dimColor>
            {clip(`  ${g}`)}
          </Text>
        ),
      )}
      <Text> </Text>
      <Text bold>Build lock</Text>
      {snap.slots === null && <Text color="error">{'  unknown'}</Text>}
      {(snap.slots ?? []).map(s => (
        <Text key={`slot-${s.name}`} wrap="truncate" color={s.held ? 'warning' : 'success'}>
          {clip(`  ${slotLine(s, now)}`)}
        </Text>
      ))}
      {liveQueue(snap).map((q, i) => (
        <Text key={`q-${q.enqueued}-${i}`} wrap="truncate" dimColor>
          {clip(`  ${waiterLine(q, i, now)}`)}
        </Text>
      ))}
      {snap.queue.some(q => !q.alive) && (
        <Text dimColor>{`  ${snap.queue.filter(q => !q.alive).length} stale ticket(s) from dead processes (build-lock skips them)`}</Text>
      )}
      {snap.errors.map((err, i) => (
        <Text key={`err-${i}`} color="error" wrap="truncate">
          {clip(`  ${err}`)}
        </Text>
      ))}
      <Box>
        <Text dimColor>{`Updated ${minutesSince(new Date(snap.takenAt).toISOString(), now) ?? 0} min ago  `}</Text>
        <Button key="refresh" label="Refresh" onPress={() => refresh($, { force: true })} />
      </Box>
    </Box>
  )
}
