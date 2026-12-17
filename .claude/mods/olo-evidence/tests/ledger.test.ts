import { expect, test } from 'claude-code/testing'

import type { EvidenceRun, EvidenceVisual } from '../types'
import {
  backgroundOutputPath,
  buildOutcome,
  claims,
  judge,
  latestPerKey,
  markersOf,
  outcomeOf,
  parseInvocations,
  prBodySource,
  prProblems,
  prStatement,
  redirectTarget,
  redirectTargetSpan,
  redirectTargetSpans,
  sameLogPath,
  shellOutputFiles,
  summaryMarkdown,
  testOutcome,
  unwaived,
  visualFrom,
} from '../hooks/ledger'

const LOCKED_BUILD =
  "pwsh -NoProfile -File .claude/skills/run-oloengine/build-lock.ps1 -Command 'cmake --build build-cached --target OloEngine-Tests OloEditor --config Debug --parallel 6' > C:/t/build.log 2>&1"

test('invocations: a locked build, a test run, both on one line, ctest', () => {
  expect(parseInvocations(LOCKED_BUILD)).toEqual([{ kind: 'build', config: 'Debug', scope: 'build-cached OloEngine-Tests OloEditor' }])
  expect(parseInvocations('build-cached\\OloEngine\\tests\\Release\\OloEngine-Tests.exe --gtest_filter=Foliage*.* 2>&1 | tee t.log')).toEqual([
    { kind: 'test', config: 'Release', scope: 'Foliage*.*' },
  ])
  expect(parseInvocations('cmake --build build-cached --config Debug && build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe').map(i => i.kind)).toEqual(['build', 'test'])
  expect(parseInvocations('ctest --test-dir build -C Debug -R Water')).toEqual([{ kind: 'test', config: 'Debug', scope: 'ctest -R Water' }])
  expect(parseInvocations('OloEngine-Tests.exe --gtest_list_tests --gtest_filter=X.*')).toEqual([])
  expect(parseInvocations('ctest -N')).toEqual([])
  expect(parseInvocations('git log --oneline')).toEqual([])
})

test('invocations: a statement must RUN the build or test, not mention it', () => {
  expect(parseInvocations('rg -n OloEngine-Tests docs')).toEqual([])
  expect(parseInvocations('git log --grep ctest')).toEqual([])
  expect(parseInvocations('gh pr create --body "ran build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe and ctest -C Debug"')).toEqual([])
  expect(parseInvocations('grep "cmake --build" notes.md')).toEqual([])
  expect(parseInvocations('timeout 600 build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=A.*')).toEqual([
    { kind: 'test', config: 'Debug', scope: 'A.*' },
  ])
  expect(parseInvocations('& "C:/r/build-cached/OloEngine/tests/Release/OloEngine-Tests.exe" "--gtest_filter=B.*"')).toEqual([
    { kind: 'test', config: 'Release', scope: 'B.*' },
  ])
})

test('ctest summaries are read, passing and failing', () => {
  const failing = [
    '80% tests passed, 1 tests failed out of 5',
    '',
    'The following tests FAILED:',
    '\t  3 - Water.Foam (Failed)',
    'Errors while running CTest',
  ].join('\n')
  expect(testOutcome(failing)).toEqual(expect.objectContaining({ state: 'failed', failed: ['Water.Foam'], ran: 5 }))
  expect(testOutcome('100% tests passed, 0 tests failed out of 12').state).toBe('passed')
  // CMake 4.x prints a clean run without the failed count.
  expect(testOutcome('100% tests passed out of 3')).toEqual(expect.objectContaining({ state: 'passed', detail: '3 passed (ctest)', ran: 3 }))
})

test('colour sequences, CRs and NULs do not hide a result', () => {
  const coloured = '\u001b[0;32m[==========] \u001b[mRunning 1 test from 1 test suite.\r\n[ RUN      ] A.B\r\n\u001b[0;31m[  FAILED  ] \u001b[mA.B (1 ms)\r\n[==========] 1 test from 1 test suite ran.\u0000'
  expect(outcomeOf('test', coloured)).toEqual(expect.objectContaining({ state: 'failed', failed: ['A.B'] }))
})

test('the PR statement, its body source and its markers come from the parsed command', () => {
  const s = prStatement('cd x && gh pr create --title "a; b" --body-file C:/t/body.md # OLO_LEDGER_INCOMPLETE')
  expect(s === undefined ? undefined : prBodySource(s)).toEqual({ file: 'C:/t/body.md' })
  expect(s === undefined ? '' : markersOf(s)).toContain('OLO_LEDGER_INCOMPLETE')
  const quoted = prStatement('gh pr create --body "this mentions OLO_USER_APPROVED"')
  expect(quoted === undefined ? 'missing' : markersOf(quoted)).toBe('')
  expect(prStatement('gh pr view 1585')).toBeUndefined()
  expect(prStatement('gh pr edit 1585 --add-label x')).toBeUndefined()
  expect(prStatement('gh pr edit 1585 --body-file b.md')).toBeDefined()
})

test('the PR statement is found through prefixes and shell wrappers', () => {
  for (const command of [
    'GH_TOKEN=x gh pr create --fill',
    'env gh pr create --fill',
    'pwsh -NoProfile -Command "gh pr create --body-file C:/t/b.md"',
    "bash -c 'gh pr create --fill'",
    'cmd /c gh pr create --fill',
    "bash -ec 'gh pr create --fill'",
    'env -i GH_TOKEN=x gh pr create --fill',
    "env -S 'gh pr create --fill'",
    "env -S '-i gh pr create --fill'",
    'timeout -s KILL 60 gh pr create --fill',
  ]) {
    expect({ command, found: prStatement(command) !== undefined }).toEqual({ command, found: true })
  }
  const wrapped = prStatement('pwsh -Command "gh pr create --body-file C:/t/b.md" # OLO_LEDGER_INCOMPLETE')
  expect(wrapped === undefined ? undefined : prBodySource(wrapped)).toEqual({ file: 'C:/t/b.md' })
  expect(wrapped === undefined ? '' : markersOf(wrapped)).toContain('OLO_LEDGER_INCOMPLETE')
  const quoted = prStatement('pwsh -Command "gh pr create --body OLO_USER_APPROVED"')
  expect(quoted === undefined ? 'missing' : markersOf(quoted)).not.toContain('OLO_USER_APPROVED')
  // Invocations look through the same wrappers (including combined -o flags and flags after -c).
  expect(parseInvocations("bash -c 'build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe --gtest_filter=A.*'")).toEqual([
    { kind: 'test', config: 'Debug', scope: 'A.*' },
  ])
  expect(parseInvocations("bash -xo errexit -c 'ctest -C Debug -R A'")).toEqual([{ kind: 'test', config: 'Debug', scope: 'ctest -R A' }])
  expect(parseInvocations("bash -c -e 'ctest -C Debug -R A'")).toEqual([{ kind: 'test', config: 'Debug', scope: 'ctest -R A' }])
  expect(parseInvocations("bash -c -- 'ctest -C Debug -R A'")).toEqual([{ kind: 'test', config: 'Debug', scope: 'ctest -R A' }])
  expect(parseInvocations("bash -co errexit 'ctest -C Debug -R A'")).toEqual([{ kind: 'test', config: 'Debug', scope: 'ctest -R A' }])
  expect(parseInvocations("bash -oc errexit 'ctest -C Debug -R A'")).toEqual([{ kind: 'test', config: 'Debug', scope: 'ctest -R A' }])
  expect(parseInvocations("bash -xoc errexit 'ctest -C Debug -R A'")).toEqual([{ kind: 'test', config: 'Debug', scope: 'ctest -R A' }])
  expect(parseInvocations("bash -ooc errexit nounset 'ctest -C Debug -R A'")).toEqual([{ kind: 'test', config: 'Debug', scope: 'ctest -R A' }])
  // Missing -o option-name operand: the quoted string is consumed as -o's argument, leaving no command_string.
  expect(parseInvocations("bash -xoc 'ctest -C Debug -R A'")).toEqual([])
  expect(parseInvocations('pwsh -NoProfile -Com "ctest -C Debug -R A"')).toEqual([{ kind: 'test', config: 'Debug', scope: 'ctest -R A' }])
  expect(parseInvocations('env -iC sub ctest -C Debug -R A')).toEqual([{ kind: 'test', config: 'Debug', scope: 'ctest -R A' }])
  expect(parseInvocations('env -uSOURCE_DATE_EPOCH ctest -C Debug -R A')).toEqual([{ kind: 'test', config: 'Debug', scope: 'ctest -R A' }])
  expect(parseInvocations('env -iuSHLVL ctest -C Debug -R A')).toEqual([{ kind: 'test', config: 'Debug', scope: 'ctest -R A' }])
  expect(parseInvocations('env -CSubDir ctest -C Debug -R A')).toEqual([{ kind: 'test', config: 'Debug', scope: 'ctest -R A' }])
})

test('words after a script operand are the script arguments, not a command', () => {
  expect(parseInvocations("bash script.sh -c 'ctest -C Release'")).toEqual([])
  expect(parseInvocations("pwsh -File tools/x.ps1 -Command 'cmake --build build-cached'")).toEqual([])
  expect(prStatement("bash script.sh -c 'gh pr create --fill'")).toBeUndefined()
  // build-lock.ps1 runs its -Command: still a build.
  expect(parseInvocations(LOCKED_BUILD).map(i => i.kind)).toEqual(['build'])
})

test('a downstream preview does not replace the complete tee log', () => {
  expect(redirectTarget('echo x | tee notes.txt; ctest > run.log')).toBe('run.log')
  expect(redirectTarget('cmake --build build | tee build.log && ctest | tee test.log')).toBe('test.log')
  expect(redirectTarget('ctest | tee test.log | head > preview.log; echo done | tee notes.log')).toBe('test.log')
  for (const cmd of ['ctest | tee full.log | head -n 5 > preview.log', 'ctest | Tee-Object full.log | Select-Object -First 5 | Out-File preview.log']) {
    expect(redirectTarget(cmd)).toBe('full.log')
    expect(redirectTargetSpans(cmd).map(s => s.target)).toEqual(['full.log', 'preview.log'])
  }
})

test('redirects: the file a run writes to, not 2>&1 or /dev/null', () => {
  expect(redirectTarget(LOCKED_BUILD)).toBe('C:/t/build.log')
  expect(redirectTarget('x 2>&1 | tee -a C:/t/run.log')).toBe('C:/t/run.log')
  expect(redirectTarget('x | Tee-Object -FilePath out.txt')).toBe('out.txt')
  expect(redirectTarget('x > /dev/null 2>&1')).toBeNull()
  // A single-quoted path is the path, not the quotes (a PowerShell or argv-quoted log).
  expect(redirectTarget("x > 'C:/t/run.log' 2>&1")).toBe('C:/t/run.log')
  expect(redirectTarget("bash -lc 'x > C:/t/run.log'")).toBe('C:/t/run.log')
  expect(redirectTarget("x | Tee-Object -FilePath 'out.txt'")).toBe('out.txt')
  // A quoted path may hold spaces.
  expect(redirectTarget("x > 'test results.log' 2>&1")).toBe('test results.log')
  expect(redirectTarget('x 2>&1 | tee "C:/t/my run.log"')).toBe('C:/t/my run.log')
  expect(redirectTarget('x')).toBeNull()
  // Span points to the redirect target itself, ignoring a duplicate filename in a trailing comment.
  const commented = 'ctest -C Debug > "run results.log" # keep run results.log'
  const span = redirectTargetSpan(commented)
  expect(span).not.toBeNull()
  expect(commented.slice(span!.start, span!.end)).toBe('run results.log')
  expect(span!.end).toBeLessThan(commented.indexOf('#'))
  // Leading comment line does not hide a redirect on a following line, and offsets stay exact.
  const multiline = '# run B > fake.log\nctest -C Debug -R B > run.log # keep run.log'
  const multiSpan = redirectTargetSpan(multiline)
  expect(multiSpan).not.toBeNull()
  expect(multiSpan!.target).toBe('run.log')
  expect(multiline.slice(multiSpan!.start, multiSpan!.end)).toBe('run.log')
  expect(multiSpan!.end).toBeLessThan(multiline.lastIndexOf('#'))
  // Bash combined-stream redirects (&> and &>>).
  expect(parseInvocations('cmake --build build --target Tests&>build.log')[0]?.scope).toBe('build Tests')
  expect(parseInvocations('ctest -R A>run.log')[0]?.scope).toBe('ctest -R A')
  expect(parseInvocations('cmake --build build --target Tests>build.log')[0]?.scope).toBe('build Tests')
  expect(redirectTarget('ctest -j4>run.log')).toBe('run.log')
  expect(redirectTarget('ctest | Tee-Object -Variable out')).toBeNull()
  expect(redirectTarget('ctest | Out-File -LiteralPath:"test log"')).toBe('test log')
  expect(redirectTarget('ctest -C Debug &> run.log')).toBe('run.log')
  expect(redirectTarget('ctest -C Debug &>> run.log')).toBe('run.log')
  expect(redirectTarget('ctest -C Debug &> /dev/null')).toBeNull()
  expect(redirectTarget('ctest -C Debug &&> run.log')).toBeNull()
  expect(sameLogPath('/tmp/run.log', '/tmp/RUN.log', false)).toBe(false)
  expect(sameLogPath('C:/tmp/run.log', 'C:/tmp/RUN.log', true)).toBe(true)
  expect(backgroundOutputPath('Command running in background with ID: b1. Output is being written to: C:\\T\\tasks\\b1.output')).toBe('C:\\T\\tasks\\b1.output')
  const task = (path: string) => '<task-notification><summary>Background command completed</summary>' +
    '<output-file>' + path + '</output-file></task-notification>'
  expect(shellOutputFiles(task('first.output') + task('second.output') + task('first.output')))
    .toEqual(['first.output', 'second.output'])
})

test('build outcomes: failed, built, still going', () => {
  expect(buildOutcome("FAILED: x.obj\nFoo.cpp(3,1): error: nope\nninja: build stopped: subcommand failed.\n[build-lock] released (pid=1)").state).toBe('failed')
  expect(buildOutcome('[2055/2055] Linking CXX executable OloEngine-Tests.exe\n[build-lock] released (pid=1)').state).toBe('passed')
  expect(buildOutcome('ninja: no work to do.').state).toBe('passed')
  expect(buildOutcome('[build-lock] acquired (pid=1)\n[12/2055] Building CXX object a.obj').state).toBe('running')
})

test('test outcomes: pass, fail, zero, died, all skipped', () => {
  const head = (n: number) => `[==========] Running ${n} tests from 1 test suite.`
  expect(testOutcome(`${head(1)}\n[ RUN      ] A.B\n[       OK ] A.B (1 ms)\n[==========] 1 test from 1 test suite ran. (1 ms total)`).state).toBe('passed')
  expect(testOutcome(`${head(1)}\n[ RUN      ] A.B\n[  FAILED  ] A.B (1 ms)\n[==========] 1 test from 1 test suite ran. (1 ms total)`)).toEqual(
    expect.objectContaining({ state: 'failed', failed: ['A.B'] }),
  )
  expect(testOutcome('[==========] Running 0 tests from 0 test suites.\n[==========] 0 tests from 0 test suites ran.').detail).toContain('selected no tests')
  expect(testOutcome(`${head(5)}\n[ RUN      ] A.B`).state).toBe('running')
  expect(testOutcome(`${head(1)}\n[ RUN      ] A.B\n[  SKIPPED ] A.B (0 ms)\n[==========] 1 test from 1 test suite ran.`).detail).toContain('skipped')
})

test('visuals: PNGs read, live captures and log checks', () => {
  expect(visualFrom('Read', { file_path: 'C:/r/OloEditor/assets/tests/visual/Water_GL.png' })).toBe('png-viewed')
  expect(visualFrom('Bash', { command: 'curl -s localhost:7391/mcp -d \'{"name":"olo_screenshot"}\'' })).toBe('live-capture')
  expect(visualFrom('mcp__olo__olo_render_capture_target', {})).toBe('live-capture')
  expect(visualFrom('Bash', { command: 'call olo_shader_errors' })).toBe('live-check')
  expect(visualFrom('Read', { file_path: 'a.cpp' })).toBeNull()
})

const run = (over: Partial<EvidenceRun>): EvidenceRun => ({
  id: 'r',
  at: 1,
  kind: 'test',
  command: '',
  config: 'Debug',
  scope: 'A.*',
  logPath: null,
  captured: null,
  ...over,
})
const passed = { state: 'passed' as const, detail: '3 passed', failed: [], ran: 3, skipped: 0 }
const failedAB = { state: 'failed' as const, detail: '1 failed of 3', failed: ['A.B'], ran: 3, skipped: 0 }

test('a later run supersedes an earlier one with the same key', () => {
  const judged = [judge(run({ at: 1, captured: failedAB }), undefined), judge(run({ at: 2, captured: passed }), undefined)]
  expect(latestPerKey(judged).map(j => j.outcome.state)).toEqual(['passed'])
})

test('PR problems: no runs, failing runs, unbacked claims, missing visual evidence', () => {
  const none = prProblems([], [], ['OloEngine/src/OloEngine/Scene/Scene.cpp'], '')
  expect(none.map(p => p.rule)).toEqual(['no-runs'])

  const failing = [judge(run({ captured: failedAB }), undefined)]
  expect(prProblems(failing, [], ['a.cpp'], '').map(p => p.rule)).toEqual(['failed-run'])
  // Naming the failing test in the body (as pre-existing) clears it.
  expect(prProblems(failing, [], ['a.cpp'], 'A.B fails on master too (#1234)').map(p => p.rule)).toEqual([])

  const green = [judge(run({ captured: passed }), undefined)]
  expect(prProblems(green, [], ['a.cpp'], 'Verified on Debug and Release.').map(p => p.rule)).toEqual(['claims-release'])

  const shader = ['OloEditor/assets/shaders/include/PBRCommon.glsl']
  const views: EvidenceVisual[] = [{ at: 1, kind: 'png-viewed', what: 'x.png' }]
  expect(prProblems(green, views, shader, '').map(p => p.rule)).toEqual(['visual-evidence'])
  expect(prProblems(green, [...views, { at: 1, kind: 'live-capture', what: 'olo_screenshot' }], shader, '')).toEqual([])
  expect(prProblems(green, [], shader, 'I could not inspect a frame: no GPU in this session.')).toEqual([])
})

test('an agent that cannot record image views names the PNG in the body instead', () => {
  const green = [judge(run({ captured: passed }), undefined)]
  const shader = ['OloEditor/assets/shaders/include/PBRCommon.glsl']
  const capture: EvidenceVisual[] = [{ at: 1, kind: 'live-capture', what: 'mcp__oloeditor-1__olo_screenshot' }]
  const codex = { imageViewsRecorded: false }
  // A recorded view does not count where views cannot be recorded; the body must name the file.
  expect(prProblems(green, capture, shader, '', codex).map(p => p.rule)).toEqual(['visual-evidence'])
  expect(prProblems(green, capture, shader, 'Looked at SkinDiffusion_GL_Forward.png: the seam is gone.', codex)).toEqual([])
  // The live capture is still required.
  expect(prProblems(green, [], shader, 'Looked at SkinDiffusion_GL_Forward.png.', codex).map(p => p.rule)).toEqual(['visual-evidence'])
  // The whole name must end in .png, and a full stop or a link bracket may follow it.
  expect(prProblems(green, capture, shader, 'See capture.png.md.', codex).map(p => p.rule)).toEqual(['visual-evidence'])
  expect(prProblems(green, capture, shader, 'See frame.png+notes', codex).map(p => p.rule)).toEqual(['visual-evidence'])
  expect(prProblems(green, capture, shader, 'See frame.png~', codex).map(p => p.rule)).toEqual(['visual-evidence'])
  expect(prProblems(green, capture, shader, 'Looked at [the frame](X_GL_Forward.png).', codex)).toEqual([])
  expect(prProblems(green, capture, shader, 'Looked at `docs/visual/X_GL_Forward.png`.', codex)).toEqual([])
  // Complete PNG filenames in Markdown code spans (spaces, parentheses, Unicode) and plain Unicode names.
  expect(prProblems(green, capture, shader, 'Looked at `Frame (left).png`.', codex)).toEqual([])
  expect(prProblems(green, capture, shader, 'Looked at `docs/visual/Frame (left).png`.', codex)).toEqual([])
  expect(prProblems(green, capture, shader, 'Looked at café.png.', codex)).toEqual([])
  expect(prProblems(green, capture, shader, 'Looked at `café (left).png`.', codex)).toEqual([])
  expect(prProblems(green, capture, shader, 'See `capture.png.md`.', codex).map(p => p.rule)).toEqual(['visual-evidence'])
  expect(prProblems(green, capture, shader, 'See `foo (bar.png).md`.', codex).map(p => p.rule)).toEqual(['visual-evidence'])
  expect(prProblems(green, capture, shader, 'See `.png`.', codex).map(p => p.rule)).toEqual(['visual-evidence'])
  for (const pattern of ['frame-*.png', 'Get-ChildItem *.png', 'frame-?.png', 'frame-[12].png', '*/frame.png']) {
    expect(prProblems(green, capture, shader, 'See `' + pattern + '`', codex).map(p => p.rule)).toEqual(['visual-evidence'])
  }
  expect(prProblems(green, [], shader, 'Looked at `Frame (left).png`.', codex).map(p => p.rule)).toEqual(['visual-evidence'])
  // Claude Code's default is unchanged: naming a PNG is not reading it.
  expect(prProblems(green, capture, shader, 'Looked at SkinDiffusion_GL_Forward.png.').map(p => p.rule)).toEqual(['visual-evidence'])
})

test('runs with no known outcome are not evidence', () => {
  const unknown = judge(run({ scope: 'Lost.*', logPath: 'C:/gone.log' }), undefined)
  expect(unknown.outcome.state).toBe('unknown')
  expect(unknown.outcome.detail).toBe('its log is gone')
  // A foreground run has no log file; its captured output simply carried no result.
  expect(judge(run({ logPath: null, captured: null }), undefined).outcome.detail).toBe('no result in its captured output')
  expect(judge(run({ logPath: 'C:/a.log' }), 'nothing here').outcome.detail).toBe('no result in its output')
  // Only unknown runs: the branch has no evidence at all.
  const alone = prProblems([unknown], [], ['a.cpp'], '')
  expect(alone.map(p => p.rule)).toEqual(['no-runs'])
  expect(alone[0]?.message).toContain('no recorded build or test run has a known outcome')
  // Beside a known run, the unknown one is reported as unproven.
  const mixed = prProblems([judge(run({ captured: passed }), undefined), unknown], [], ['a.cpp'], '')
  expect(mixed.map(p => p.rule)).toEqual(['unproven-run'])
})

test('markers waive only what they cover', () => {
  const problems = prProblems([], [], ['OloEditor/assets/shaders/a.glsl'], 'Debug')
  expect(unwaived(problems, 'gh pr create OLO_LEDGER_INCOMPLETE').map(p => p.rule)).toEqual(['visual-evidence'])
  expect(unwaived(problems, 'gh pr create OLO_USER_APPROVED')).toEqual([])
})

test('the summary lists runs newest first, marks superseded ones, and states readiness', () => {
  const judged = [judge(run({ at: 1, captured: failedAB }), undefined), judge(run({ at: 2, captured: passed }), undefined)]
  const md = summaryMarkdown(judged, [], [], 'feature/x', 3 * 60_000)
  expect(md.indexOf('PASS')).toBeLessThan(md.indexOf('FAIL'))
  expect(md).toContain('(superseded)')
  expect(md).toContain('Ready for a PR')
})

test('a claim is a configuration and a verdict on one line, not a mention', () => {
  expect(claims('Full Debug suite: 7,170 tests, 0 failures, green.', 'Debug')).toBe(true)
  expect(claims('| Release | GL Forward | passed |', 'Release')).toBe(true)
  expect(claims('A PR body that claimed a Debug run that never happened.', 'Debug')).toBe(false)
  expect(claims('Debug-only failures reach master because CI never builds Debug.', 'Debug')).toBe(false)
  expect(claims('Release notes.\nTests passed.', 'Release')).toBe(false)
})
