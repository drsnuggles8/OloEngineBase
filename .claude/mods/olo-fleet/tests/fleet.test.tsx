import { expect, mock, test } from 'claude-code/testing'

import type { FleetPr, FleetSnapshot } from '../types'
import { becameHolder, currentShape, describeHolder, gpuLine, holderNotice, parseFleetStatus, slugOf, statusLine, summaryMarkdown, transitions } from '../hooks/fleet'
import { FLEET_STATUS } from './fleet-status.fixture'

// The fixture was recorded at 12:50:13 local (+01:00): the holder claimed 10 min at 12:50.
const NOW = Date.parse('2026-11-29T12:55:00+01:00')
const RECORDED = JSON.stringify(FLEET_STATUS)

type Raw = {
  version: number
  gpu_next: { slug: string; kind: string; minutes: number; start: string }[]
  snapshot: {
    worktrees: Record<string, { session_state: string; session: { id: string } | null }>
    gpu: { holder: { slug: string; kind: string; minutes: number; since: string } | null }
    build_lock: unknown
  }
}

/** The recording, changed in one place: each variant says what it changed and why. */
function variant(change: (raw: Raw) => void): string {
  const raw = JSON.parse(RECORDED) as Raw
  change(raw)
  return JSON.stringify(raw)
}

test('the recorded fleet.py status --json: worktrees, sessions, holds, PRs, GPU', () => {
  const snap = parseFleetStatus(RECORDED, NOW)
  expect(snap.worktrees.map(w => [w.name, w.sessionState])).toEqual([
    ['fleet-gpu-window-session-state-1884', 'working'],
    ['foliage-cost-hybrid-tlas-gl-1870-1840', 'working'],
    ['groom-short-coat-ambient-depth-1815', 'held'],
    ['pso-pass-declarations-skip-draw-1669-1651', 'idle'],
    ['strand-cache-coat-budget-1660', 'idle'],
  ])
  expect(snap.worktrees.find(w => w.name === 'groom-short-coat-ambient-depth-1815')?.hold?.note).toContain('5-hour usage limit')
  const [p1882, p1883] = snap.prs
  expect(p1882).toEqual(expect.objectContaining({ number: 1882, checks: 'FAILURE', failing: ['build'], unresolved: 14 }))
  expect(p1883).toEqual(expect.objectContaining({ number: 1883, checks: 'PENDING', running: 2, unresolved: 2 }))
  expect(snap.gpu.holder).toEqual({ slug: 'fleet-gpu-window-session-state-1884', kind: 'correctness', minutes: 10, at: '2026-11-29T12:50:00+01:00' })
  expect(snap.gpu.next.map(c => [c.slug, c.at])).toEqual([['fleet-gpu-live-probe', '2026-11-29T13:00:00+01:00']])
  expect(snap.slots?.map(s => s.held)).toEqual([true, false])
})

test('status line: this PR, the build lock, the GPU holder with time left and the next claim', () => {
  const snap = parseFleetStatus(RECORDED, NOW)
  expect(statusLine(snap, 'feature/strand-cache-coat-budget-1660', NOW)).toBe(
    'fleet: PR #1882 RED, 14 open thread(s) · build lock 1/2 held · GPU: fleet-gpu-window-session-state-1884 (correctness, ~5 min left) · next: fleet-gpu-live-probe correctness 13:00 · 1 red PR(s)',
  )
  expect(statusLine(snap, 'master', Date.parse('2026-11-29T13:02:00+01:00'))).toBe(
    'fleet: build lock 1/2 held · GPU: fleet-gpu-window-session-state-1884 (correctness, OVERDUE 2 min) · next: fleet-gpu-live-probe correctness 13:00 · 1 red PR(s)',
  )
})

test("the issue's example shape: hours left, a timing claim queued for 23:00", () => {
  // Changed: a 70-minute correctness holder and a queued timing claim (fleet.py's gpu_schedule
  // puts a timing claim at 23:00, pinned in test_fleet.py).
  const json = variant(raw => {
    raw.snapshot.gpu.holder = { slug: 'pso', kind: 'correctness', minutes: 70, since: '2026-11-29T12:55:00+01:00' }
    raw.gpu_next = [{ slug: 'foliage', kind: 'timing', minutes: 45, start: '2026-11-29T23:00:00+01:00' }]
  })
  expect(gpuLine(parseFleetStatus(json, NOW).gpu, NOW)).toBe('GPU: pso (correctness, ~1h10 left) · next: foliage timing 23:00')
  const free = variant(raw => {
    raw.snapshot.gpu.holder = null
    raw.gpu_next = []
  })
  expect(gpuLine(parseFleetStatus(free, NOW).gpu, NOW)).toBe('GPU: free')
})

test("#1892 A: this PR's running CI shows its finish and what a push now throws away", () => {
  // Changed: PR #1883 running, with the `ci` section fleet.py adds (test_fleet_ci.py pins its values).
  const json = variant(raw => {
    ;(raw as unknown as { ci: unknown }).ci = { prs: { '1883': { finish: '2026-11-29T14:10:00+01:00', push_cost: 131 } } }
  })
  const snap = parseFleetStatus(json, NOW)
  const p1883 = snap.prs.find(p => p.number === 1883)!
  expect(statusLine(snap, p1883.branch, NOW)).toContain('PR #1883 running, 2 open thread(s), done ~14:10, a push now costs ~2h11')
  expect(summaryMarkdown(snap, NOW)).toContain('CI running, 2 check(s) left, done ~14:10, a push now costs ~2h11')
  // The recording predates the section: no finish, no cost, nothing invented.
  const old = parseFleetStatus(RECORDED, NOW).prs.find(p => p.number === 1883)!
  expect(statusLine({ ...snap, prs: [old] }, old.branch, NOW)).toContain('PR #1883 running, 2 open thread(s) ·')
})

test('#1890 item 4: the holder sees GPU: YOURS, and a promotion is detected once', () => {
  const snap = parseFleetStatus(RECORDED, NOW)
  expect(statusLine(snap, 'feature/fleet-gpu-window-session-state-1884', NOW)).toContain('GPU: YOURS (correctness, ~5 min left)')
  expect(becameHolder({ holder: null, next: [] }, snap.gpu, 'fleet-gpu-window-session-state-1884')).toBe(true)
  expect(becameHolder(snap.gpu, snap.gpu, 'fleet-gpu-window-session-state-1884')).toBe(false)
  expect(becameHolder({ holder: null, next: [] }, snap.gpu, 'someone-else')).toBe(false)
  // A fresh session has no previous snapshot: a long-standing holder gets no stale toast.
  expect(becameHolder(undefined, snap.gpu, 'fleet-gpu-window-session-state-1884')).toBe(false)
})

test("the worktree's slug follows fleet.py's slug_of, directory fallback included", () => {
  expect(slugOf('feature/pso', 'C:/repos/OloEngine-pso')).toBe('pso')
  expect(slugOf('fix/pso', 'C:/repos/OloEngine-pso')).toBe('OloEngine-pso')
  expect(slugOf('HEAD', 'C:\\repos\\OloEngine-1839-before')).toBe('OloEngine-1839-before')
  expect(slugOf(null, null)).toBeNull()
  // A holder on a non-feature branch still reads YOURS when the caller passes its slug.
  const json = variant(raw => {
    raw.snapshot.gpu.holder = { slug: 'OloEngine-pso', kind: 'correctness', minutes: 10, since: '2026-11-29T12:50:00+01:00' }
  })
  expect(statusLine(parseFleetStatus(json, NOW), 'fix/pso', NOW, 'OloEngine-pso')).toContain('GPU: YOURS (correctness')
})

test('a shareable co-holder sees GPU: YOURS too, and /fleet lists the sharer', () => {
  // Changed: a second --shareable correctness claim shares the box (fleet_gpu co_holder).
  const json = variant(raw => {
    ;(raw.snapshot.gpu as unknown as { co_holder: unknown }).co_holder = { slug: 'pso', kind: 'correctness', minutes: 20, since: '2026-11-29T12:52:00+01:00' }
  })
  const snap = parseFleetStatus(json, NOW)
  expect(statusLine(snap, 'feature/pso', NOW)).toContain('GPU: YOURS, shared with fleet-gpu-window-session-state-1884 (correctness, ~17 min left)')
  expect(statusLine(snap, 'master', NOW)).toContain('GPU: fleet-gpu-window-session-state-1884 + pso (correctness')
  expect(becameHolder(parseFleetStatus(RECORDED, NOW).gpu, snap.gpu, 'pso')).toBe(true)
  // Each one is told to acknowledge its own claim, not the one it shares the box with.
  expect(holderNotice(snap.gpu, 'pso')).toContain('`fleet.py gpu ack pso`')
  expect(holderNotice(snap.gpu, 'fleet-gpu-window-session-state-1884')).toContain('`fleet.py gpu ack fleet-gpu-window-session-state-1884`')
  expect(summaryMarkdown(snap, NOW)).toContain('- sharing: pso, correctness, 20 min from 12:52 (~17 min left)')
})

test('#1920 item 5: a side claim --for this worktree reads as YOURS there, and only there', () => {
  const json = variant(raw => {
    raw.snapshot.gpu.holder = { slug: 'pso-check', kind: 'correctness', minutes: 20, since: '2026-11-29T12:52:00+01:00', for: 'pso' } as typeof raw.snapshot.gpu.holder
  })
  const snap = parseFleetStatus(json, NOW)
  expect(statusLine(snap, 'feature/pso', NOW)).toContain('GPU: YOURS (correctness, ~17 min left)')
  expect(statusLine(snap, 'master', NOW)).toContain('GPU: pso-check (correctness')
  expect(becameHolder(parseFleetStatus(RECORDED, NOW).gpu, snap.gpu, 'pso')).toBe(true)
  // The control: without `for` the same claim is someone else's.
  const plain = parseFleetStatus(variant(raw => {
    raw.snapshot.gpu.holder = { slug: 'pso-check', kind: 'correctness', minutes: 20, since: '2026-11-29T12:52:00+01:00' }
  }), NOW)
  expect(statusLine(plain, 'feature/pso', NOW)).toContain('GPU: pso-check (correctness')
})

test('#2158: a timing claim whose clock waits for gpu start shows its minutes, not a countdown', () => {
  const claim = { slug: 'pso', kind: 'timing', minutes: 20, since: '2026-11-29T09:00:00+01:00', clock: 'quiet' }
  const read = (holder: object) => {
    const json = variant(raw => {
      raw.snapshot.gpu.holder = holder as typeof raw.snapshot.gpu.holder
    })
    return statusLine(parseFleetStatus(json, NOW), 'master', NOW)
  }
  expect(read(claim)).toContain('GPU: pso (timing, 20 min, not started)')
  expect(read({ ...claim, since: '2026-11-29T12:52:00+01:00', quiet_at: '2026-11-29T12:52:00+01:00' })).toContain('min left)')
})

test('#1920 item 2: a reservation between chained runs reads as reserved, not as a run', () => {
  const json = variant(raw => {
    raw.snapshot.gpu.holder = { slug: 'pso', kind: 'timing', minutes: 20, since: '2026-11-29T12:52:00+01:00', reserved_at: '2026-11-29T12:54:00+01:00' } as typeof raw.snapshot.gpu.holder
  })
  const snap = parseFleetStatus(json, NOW)
  expect(statusLine(snap, 'master', NOW)).toContain('GPU: pso (timing, reserved between runs, ~17 min left)')
  expect(summaryMarkdown(snap, NOW)).toContain('(reserved between runs, ~17 min left)')
})

test('#1891 item 11: the capacity line in /fleet', () => {
  const json = variant(raw => {
    ;(raw as unknown as { capacity: unknown }).capacity = { working: 7, idle: 0, blocked: 0, load: 9, cap: 6 }
  })
  const md = summaryMarkdown(parseFleetStatus(json, NOW), NOW)
  expect(md).toContain('**Sessions**: 7 working, 0 idle, 0 blocked; load 9 of 6 (OVER the cap)')
  expect(summaryMarkdown(parseFleetStatus(RECORDED, NOW), NOW)).not.toContain('**Sessions**')
})

test('a blocked session is counted in the status line and named with its attach id in /fleet', () => {
  // Changed: the session_state fleet.py writes for a blocked session (test_fleet.py pins it from
  // the recorded `claude agents --json`).
  const json = variant(raw => {
    const w = raw.snapshot.worktrees['foliage-cost-hybrid-tlas-gl-1870-1840']!
    w.session_state = 'blocked'
  })
  const snap = parseFleetStatus(json, NOW)
  expect(statusLine(snap, 'master', NOW)).toContain('· 1 blocked session(s) ·')
  expect(summaryMarkdown(snap, NOW)).toContain('- foliage-cost-hybrid-tlas-gl-1870-1840  [feature/foliage-cost-hybrid-tlas-gl-1870-1840]  clean  session BLOCKED: claude attach caec1407')
})

test('the /fleet markdown: session and hold rows, the GPU section, the build lock', () => {
  const md = summaryMarkdown(parseFleetStatus(RECORDED, NOW), NOW)
  // A hold recorded beside a live session stays visible (fleet.py also raises a stale-hold row).
  expect(md).toContain('- strand-cache-coat-budget-1660  [feature/strand-cache-coat-budget-1660]  clean  session idle; also held, waits for #1824, #1828: HANDOVER start condition: merge origin/master first  PR #1882: CI RED, failing: build, 14 open thread(s)')
  expect(md).toContain('session held: Stopped 2026-11-28 ~20:05 for the 5-hour usage limit')
  expect(md).toContain('**GPU**\n\n- holder: fleet-gpu-window-session-state-1884, correctness, 10 min from 12:50 (~5 min left)\n- 1. fleet-gpu-live-probe: correctness, 5 min, from ~13:00')
  expect(md).toContain('- olo-build.lock: held by OloEngine-render-scale-probe-followups-1822-1823-1834 Debug, 5 min')
})

test('an unknown build lock and an unknown thread count are said, not shown as zero', () => {
  const json = variant(raw => {
    raw.snapshot.build_lock = null
  })
  const snap = parseFleetStatus(json, NOW)
  expect(statusLine(snap, 'master', NOW)).toContain('fleet: build lock unknown ·')
  const pr: FleetPr = { ...snap.prs[0]!, unresolved: null }
  expect(statusLine({ ...snap, prs: [pr] }, pr.branch, NOW)).toContain(`PR #${pr.number} RED, threads ?`)
})

test('a different status --json version is refused, and an old stored snapshot reads as none', () => {
  expect(() => parseFleetStatus(variant(raw => (raw.version = 2)), NOW)).toThrow(/version 2; this mod reads version 1/)
  const old = { takenAt: NOW, base: 'b', worktrees: [], prs: [], slots: [], queue: [], errors: [] } as unknown as FleetSnapshot
  expect(currentShape(old)).toBeNull()
  expect(currentShape(parseFleetStatus(RECORDED, NOW))).not.toBeNull()
})

test('transitions: only settled changes of a PR already seen', () => {
  const pr = (checks: FleetPr['checks']): FleetPr => ({ number: 1, title: 't', branch: 'b', url: '', isDraft: false, mergeable: 'MERGEABLE', checks, failing: [], running: 0, unresolved: 0 })
  expect(transitions(undefined, [pr('SUCCESS')])).toEqual([])
  expect(transitions([pr('PENDING')], [pr('PENDING')])).toEqual([])
  expect(transitions([pr('PENDING')], [pr('SUCCESS')]).map(t => t.to)).toEqual(['SUCCESS'])
  expect(transitions([pr('SUCCESS')], [pr('PENDING')])).toEqual([])
})

test('build-lock holder names the tree a fanned-out build runs in', () => {
  const slot = {
    name: 'olo-build.lock',
    held: true,
    worktree: 'C:\\repos\\OloEngine-dogs',
    command: 'cmake --build C:/repos/OloEngine-dogs/build-cached --target OloEngine-Tests --config Release --parallel 6',
    acquired: '2026-11-29T11:25:00+00:00',
  }
  expect(describeHolder(slot, NOW)).toBe('OloEngine-dogs Release, 30 min')
  const fanned = { ...slot, command: 'cmake --build C:/repos/OloEngine-1259-head/build-cached --config Release' }
  expect(describeHolder(fanned, NOW)).toBe('OloEngine-dogs (OloEngine-1259-head) Release, 30 min')
})

const answer = (stdout: string, exitCode = 0) => ({ value: { exitCode, stdout, stderr: exitCode === 0 ? '' : 'boom', isStdoutTruncated: false, isStderrTruncated: false } })

test('the mod runs fleet.py status --json --no-save and draws its rows on every surface', async ($, on) => {
  const clock = mock.clock(on, { now: NOW })
  const calls: string[] = []
  const statusLines: (string | undefined)[] = []
  on('ui.status', ($, e) => {
    statusLines.push(e.text)
    return { value: undefined }
  })
  on('process.run', ($, e) => {
    const argv = e.argv.join(' ')
    calls.push(argv)
    if (argv.includes('fleet.py status --json --no-save --max-age')) return answer(RECORDED)
    if (argv.includes('--abbrev-ref')) return answer('feature/strand-cache-coat-budget-1660\n')
    return answer('', 1)
  })
  on('tool.call', () => ({ result: { stdout: '', stderr: '', interrupted: false }, text: '' }))

  await $.tool.call({ tool: 'Bash', command: 'python .claude/scripts/fleet.py gpu claim x --kind correctness --minutes 5' })
  await clock.advance(61_000)
  expect(calls.some(c => /^python .*[\\/]scripts[\\/]fleet\.py status --json --no-save --max-age 150$/.test(c))).toBe(true)
  expect(calls.some(c => /worktree list|graphql|lock-status/.test(c))).toBe(false)
  expect(statusLines.at(-1)).toBe(
    'fleet: PR #1882 RED, 14 open thread(s) · build lock 1/2 held · GPU: fleet-gpu-window-session-state-1884 (correctness, ~4 min left) · next: fleet-gpu-live-probe correctness 13:00 · 1 red PR(s)',
  )

  for (const surface of ['terminal', 'desktop', 'vscode'] as const) {
    const ui = await $.ui.mount({
      plugin: 'olo-fleet',
      surface,
      component: 'Pane',
      requestId: 'olo-fleet',
      props: { title: 'OloEngine fleet', isFocused: false, bodyColumns: 220, placement: 'dock', scroll: { offset: 0, bodyRows: 60 }, view: {} },
    })
    expect(await ui.find({ type: 'Text', text: /strand-cache-coat-budget-1660.*session idle.*PR #1882: CI RED/ })).toBeDefined()
    expect(await ui.find({ type: 'Text', text: /groom-short-coat-ambient-depth-1815.*session held/ })).toBeDefined()
    expect(await ui.find({ type: 'Text', text: /holder: fleet-gpu-window-session-state-1884, correctness/ })).toBeDefined()
    expect(await ui.find({ type: 'Text', text: /1\. fleet-gpu-live-probe: correctness, 5 min, from ~13:00/ })).toBeDefined()
    expect(await ui.find({ type: 'Text', text: /olo-build\.lock: held by OloEngine-render-scale-probe-followups/ })).toBeDefined()
    expect(await ui.find({ key: 'refresh' })).toBeDefined()
    await ui.unmount()
  }

  for (const surface of ['terminal', 'vscode'] as const) {
    const row = await $.ui.mount({
      plugin: 'olo-fleet',
      surface,
      component: 'CommandOutput',
      props: { command: 'fleet', args: '', text: '**Worktrees**', isErrored: false },
    })
    expect(await row.find({ type: 'Text', text: /holder: fleet-gpu-window-session-state-1884/ })).toBeDefined()
    await row.unmount()
  }
})

test('a fleet.py that never answered shows its reason, not a spinner', async ($, on) => {
  const clock = mock.clock(on, { now: NOW })
  const statusLines: (string | undefined)[] = []
  on('ui.status', ($, e) => {
    statusLines.push(e.text)
    return { value: undefined }
  })
  on('process.run', ($, e) => {
    const argv = e.argv.join(' ')
    if (argv.includes('fleet.py status')) return { value: { exitCode: 2, stdout: '', stderr: 'fleet.py: error: unrecognized arguments: --max-age 150', isStdoutTruncated: false, isStderrTruncated: false } }
    if (argv.includes('--abbrev-ref')) return answer('master\n')
    return answer('', 1)
  })
  on('tool.call', () => ({ result: { stdout: '', stderr: '', interrupted: false }, text: '' }))

  await $.tool.call({ tool: 'Bash', command: 'git push -u origin feature/x' })
  await clock.advance(61_000)
  expect(statusLines.at(-1)).toMatch(/^fleet: unavailable: fleet\.py status failed \(exit 2: fleet\.py: error: unrecognized arguments: --max-age 150\)/)
  const ui = await $.ui.mount({
    plugin: 'olo-fleet',
    surface: 'terminal',
    component: 'Pane',
    requestId: 'olo-fleet',
    props: { title: 'OloEngine fleet', isFocused: false, bodyColumns: 220, placement: 'dock', scroll: { offset: 0, bodyRows: 60 }, view: {} },
  })
  expect(await ui.find({ type: 'Text', text: /unrecognized arguments: --max-age 150/ })).toBeDefined()
  expect(await ui.find({ type: 'Text', text: /Running fleet\.py status/ })).toBeUndefined()
  expect(await ui.find({ type: 'Text', text: /unknown: fleet\.py has not answered/ })).toBeDefined()
  expect(await ui.find({ type: 'Text', text: /holder: none \(free\)/ })).toBeUndefined()
  await ui.unmount()
})

test('a failed or garbled fleet.py keeps the last good view, and says so', async ($, on) => {
  const clock = mock.clock(on, { now: NOW })
  let reply = answer(RECORDED)
  on('ui.status', () => ({ value: undefined }))
  on('process.run', ($, e) => {
    const argv = e.argv.join(' ')
    if (argv.includes('fleet.py status')) return reply
    if (argv.includes('--abbrev-ref')) return answer('master\n')
    return answer('', 1)
  })
  on('tool.call', () => ({ result: { stdout: '', stderr: '', interrupted: false }, text: '' }))

  await $.tool.call({ tool: 'Bash', command: 'git push -u origin feature/x' })
  await clock.advance(61_000)
  reply = answer('<html>Proxy authentication required</html>')
  await $.tool.call({ tool: 'Bash', command: 'git push -u origin feature/x' })
  await clock.advance(61_000)

  const ui = await $.ui.mount({
    plugin: 'olo-fleet',
    surface: 'vscode',
    component: 'Pane',
    requestId: 'olo-fleet',
    props: { title: 'OloEngine fleet', isFocused: false, bodyColumns: 220, placement: 'dock', scroll: { offset: 0, bodyRows: 60 }, view: {} },
  })
  expect(await ui.find({ type: 'Text', text: /PR #1882: CI RED/ })).toBeDefined()
  expect(await ui.find({ type: 'Text', text: /did not print JSON; showing the view from/ })).toBeDefined()
  await ui.unmount()
})
