import { expect, test } from 'claude-code/testing'

import {
  checkCommand,
  commandWords,
  commentOf,
  contenders,
  isTimingRun,
  issueBodyFiles,
  loadNote,
  localChecksRunning,
  parseGpuSample,
  parseProcessRows,
  publishes,
  publishingApproved,
  refusals,
  splitStatements,
  tokenize,
} from '../hooks/guards'

const rules = (command: string, branch?: string) => checkCommand(command, branch).map(v => v.rule)

test('the statement splitter respects quotes and records separators', () => {
  const s = splitStatements('git commit -m "a; b && c" && git push -u origin feature/x; echo done')
  expect(s.map(x => x.separator)).toEqual(['start', '&&', ';'])
  expect(s[0]?.words).toEqual(['git', 'commit', '-m', 'a; b && c'])
  expect(tokenize("echo 'x y' # trailing")).toEqual(['echo', 'x y'])
})

test('commands this repo runs every day pass untouched', () => {
  const ordinary = [
    'git -C /c/repos/OloEngineBaseBase worktree remove /c/repos/OloEngine-foo',
    'git push -u origin feature/integrated-aaa-acceptance-scene-1259',
    'git -C "C:\\repos\\x" worktree add "C:\\repos\\OloEngine-y" -b feature/y --no-track origin/master',
    'git log --oneline origin/master..feature/x',
    'git commit --amend --no-edit',
    'git add -u && git commit --amend --no-edit',
    'gh issue edit 1359 --body-file body.md',
    'gh pr create --title t --body-file b.md',
    'cmake --build build-cached --target OloEngine-Tests 2>&1 | tail -5',
    'git show abc:path/File.glsl > path/File.glsl',
    'Get-Content x.txt | Select-String foo',
    'echo "git push" && grep -c "git reset --hard" notes.md',
  ]
  for (const command of ordinary) {
    expect({ command, rules: rules(command, 'feature/x') }).toEqual({ command, rules: [] })
  }
})

test('a chained --amend after ; || or a newline is refused, && is fine', () => {
  expect(rules('git revert -q abc ; git commit --amend -m x')).toEqual(['chained-amend'])
  expect(rules('git revert abc || git commit --amend')).toEqual(['chained-amend'])
  expect(rules('git revert abc\ngit commit --amend')).toEqual(['chained-amend'])
  expect(rules('git revert --no-edit abc && git commit --amend -m x')).toEqual([])
})

test('bare pushes are refused with the branch named; whole-repo forms are not bare', () => {
  const [bare] = checkCommand('git push', 'feature/foo')
  expect(bare?.rule).toBe('bare-push')
  expect(bare?.reason).toContain('git push -u origin feature/foo')
  expect(rules('git push origin')).toEqual(['bare-push'])
  expect(rules('git push -u')).toEqual(['bare-push'])
  expect(rules('git push origin --tags')).toEqual([])
  expect(rules('git push origin --delete feature/old')).toEqual([])
})

test('pushes to master and force pushes are gated', () => {
  expect(rules('git push origin master')).toEqual(['push-to-master'])
  expect(rules('git push origin HEAD:master')).toEqual(['push-to-master'])
  expect(rules('git push origin HEAD:refs/heads/main')).toEqual(['push-to-master'])
  expect(rules('git push origin HEAD', 'master')).toEqual(['push-to-master'])
  expect(rules('git push --force-with-lease origin feature/x')).toEqual(['force-push'])
  expect(rules('git push origin +feature/x')).toEqual(['force-push'])
  expect(checkCommand('git push -f origin master').every(v => v.isGated)).toBe(true)
})

test('other gated actions: reset --hard, --no-verify, gh pr merge, gh issue close', () => {
  expect(rules('git reset --hard origin/master')).toEqual(['reset-hard'])
  expect(rules('git commit --no-verify -m x')).toEqual(['no-verify'])
  expect(rules('gh pr merge 1577 --squash')).toEqual(['pr-merge'])
  expect(rules('gh issue close 1528 --reason completed')).toEqual(['issue-close'])
})

test('recording the user\'s Pull-override is gated: issue_scores.py pull and fun_by: user in an issue body', () => {
  expect(rules('python scripts/issue_scores.py pull 1558 1559')).toEqual(['pull-vote'])
  expect(rules('python "$BASE/scripts/issue_scores.py" pull 1558 --off')).toEqual(['pull-vote'])
  expect(rules('gh issue edit 1615 --body "fun: 8\nfun_by: user"')).toEqual(['pull-vote'])
  expect(rules("gh issue create --title t --body-file - <<'EOF'\nfun: 13\nfun_by: user\nEOF")).toEqual(['pull-vote'])
  expect(refusals('python scripts/issue_scores.py pull 1558 # OLO_USER_APPROVED')).toEqual([])
  // Re-scoring, reading and mentioning the field are not a vote.
  expect(rules('python scripts/issue_scores.py set 1584 effort=2')).toEqual([])
  expect(rules('python scripts/issue_scores.py rank')).toEqual([])
  expect(rules('python scripts/issue_scores.py pull 1558 --dry-run')).toEqual([])
  expect(rules('grep -n "fun_by: user" docs/process/issue-scoring.md')).toEqual([])
  expect(rules('gh issue comment 1615 --body "needs fun_by: user from Ole"')).toEqual([])
})

test('issue body files are found for create and edit, with their own approval', () => {
  expect(issueBodyFiles('gh issue edit 1 --body-file body.md && gh issue create -F "/tmp/x y.md"')).toEqual([
    { path: 'body.md', isApproved: false },
    { path: '/tmp/x y.md', isApproved: false },
  ])
  expect(issueBodyFiles('gh issue edit 1 --body-file=b.md # OLO_USER_APPROVED')).toEqual([{ path: 'b.md', isApproved: true }])
  expect(issueBodyFiles('gh issue edit 1 --body-file - <<EOF\nx\nEOF')).toEqual([])
  expect(issueBodyFiles('gh pr create --body-file b.md')).toEqual([])
  expect(issueBodyFiles('gh issue edit 1 --body-file /c/repos/x/b.md')[0]?.path).toBe('C:/repos/x/b.md')
})

test('an approved vote on one issue write does not taint another write in the same command', () => {
  expect(refusals('gh issue edit 1 --body x && gh issue edit 2 --body "fun_by: user" # OLO_USER_APPROVED')).toEqual([])
  expect(refusals('gh issue edit 1 --body "fun_by: user" && gh issue edit 2 --body x # OLO_USER_APPROVED').map(v => v.rule)).toEqual(['pull-vote'])
})

test('a body file changed earlier in the command, or behind a cd, cannot be checked', () => {
  const [copied] = issueBodyFiles('cp vote.md body.md && gh issue edit 1 --body-file body.md')
  expect(copied?.unverifiable).toContain('`cp`')
  const [moved] = issueBodyFiles('cd /tmp && gh issue edit 1 --body-file body.md')
  expect(moved?.unverifiable).toContain('`cd`')
  expect(issueBodyFiles('cd /tmp && gh issue edit 1 --body-file C:/t/body.md')[0]?.unverifiable).toBeUndefined()
  // Content written in the command itself is checked from the command text instead of the stale file.
  const [heredoc] = issueBodyFiles("cat > body.md <<'EOF'\nfun: 13\nfun_by: user\nEOF\ngh issue create --body-file body.md")
  expect(heredoc?.unverifiable).toBeUndefined()
  expect(heredoc?.written).toContain('fun_by: user')
})

test('the approval marker lets gated actions through, never ungated ones', () => {
  expect(refusals('gh issue close 1528 # OLO_USER_APPROVED')).toEqual([])
  expect(refusals('git push origin master # OLO_USER_APPROVED').map(v => v.rule)).toEqual([])
  expect(refusals('git push # OLO_USER_APPROVED').map(v => v.rule)).toEqual(['bare-push'])
  expect(refusals('git revert x ; git commit --amend # OLO_USER_APPROVED').map(v => v.rule)).toEqual(['chained-amend'])
})

test('prefixes and shell wrappers do not hide a command from the rules', () => {
  expect(rules('GH_TOKEN=x gh pr merge 1585')).toEqual(['pr-merge'])
  expect(rules('env gh issue close 1')).toEqual(['issue-close'])
  expect(rules('timeout 60 git push origin master')).toEqual(['push-to-master'])
  expect(rules('pwsh -NoProfile -Command "git push origin master"')).toEqual(['push-to-master'])
  expect(rules("bash -c 'git revert x ; git commit --amend'")).toEqual(['chained-amend'])
  expect(rules('cmd /c git reset --hard')).toEqual(['reset-hard'])
  // The wrapper's own trailing comment approves what it runs; a quoted mention does not.
  expect(refusals('pwsh -Command "gh pr merge 1" # OLO_USER_APPROVED')).toEqual([])
  expect(refusals('pwsh -Command "gh pr merge 1 --body OLO_USER_APPROVED"').map(v => v.rule)).toEqual(['pr-merge'])
  expect(publishes('GH_TOKEN=x gh pr create --fill')).toBe(true)
  expect(publishes('pwsh -Command "git push -u origin feature/x"')).toBe(true)
  expect(publishingApproved('pwsh -Command "git push -u origin feature/x" # OLO_USER_APPROVED')).toBe(true)
  // Launcher options and combined shell flags.
  expect(rules("bash -ec 'git reset --hard'")).toEqual(['reset-hard'])
  expect(rules("bash -o pipefail -euxc 'gh pr merge 1'")).toEqual(['pr-merge'])
  expect(rules('env -i gh pr merge 1')).toEqual(['pr-merge'])
  expect(rules('env -u HOME -i GH_TOKEN=x gh issue close 1')).toEqual(['issue-close'])
  expect(rules("env -S 'gh pr merge 1'")).toEqual(['pr-merge'])
  expect(rules('timeout -s KILL 60 git push origin master')).toEqual(['push-to-master'])
  expect(rules('nice -n 10 git reset --hard')).toEqual(['reset-hard'])
  expect(rules('env')).toEqual([])
  // Options inside env -S's split string are env's own (GNU env), not the command.
  expect(rules("env -S '-i gh pr merge 1'")).toEqual(['pr-merge'])
  expect(rules("env -S '-u HOME GH_TOKEN=x git push origin master'")).toEqual(['push-to-master'])
  expect(rules("env --split-string='-i git reset --hard'")).toEqual(['reset-hard'])
  expect(rules('env -iC sub git reset --hard')).toEqual(['reset-hard'])
  expect(rules('env -iu HOME git reset --hard')).toEqual(['reset-hard'])
  expect(rules('env -uSOURCE_DATE_EPOCH git reset --hard')).toEqual(['reset-hard'])
  expect(rules('env -iuSHLVL git reset --hard')).toEqual(['reset-hard'])
  expect(rules('env -CSubDir git reset --hard')).toEqual(['reset-hard'])
  expect(rules("env -iS'-i git reset --hard'")).toEqual(['reset-hard'])
  // Words after a script operand belong to the script, not to the shell.
  expect(rules("bash deploy.sh -c 'git reset --hard'")).toEqual([])
  expect(rules("pwsh -File tools/x.ps1 -Command 'git reset --hard'")).toEqual([])
  expect(rules("bash -o pipefail -c 'git reset --hard'")).toEqual(['reset-hard'])
  expect(rules("bash -xo errexit -c 'git reset --hard'")).toEqual(['reset-hard'])
  expect(rules("bash -c -e 'git reset --hard'")).toEqual(['reset-hard'])
  expect(rules("bash -c -- 'git reset --hard'")).toEqual(['reset-hard'])
  expect(rules("bash -co errexit 'git reset --hard'")).toEqual(['reset-hard'])
  expect(rules("bash -oc errexit 'git reset --hard'")).toEqual(['reset-hard'])
  expect(rules("bash -xoc errexit 'git reset --hard'")).toEqual(['reset-hard'])
  expect(rules("bash -ooc errexit nounset 'git reset --hard'")).toEqual(['reset-hard'])
  // Missing -o option-name operand: the quoted string is consumed as -o's argument, leaving no command_string.
  expect(rules("bash -xoc 'git reset --hard'")).toEqual([])
  expect(rules('pwsh -NoProfile -Com "git reset --hard"')).toEqual(['reset-hard'])
  // build-lock.ps1 is the one script that runs its -Command.
  expect(rules("pwsh -NoProfile -File .claude/skills/run-oloengine/build-lock.ps1 -Command 'git push origin master'")).toEqual(['push-to-master'])
  // Windows PowerShell runs a bare operand as a command; pwsh runs it as a script file.
  expect(rules("powershell 'git reset --hard'")).toEqual(['reset-hard'])
  expect(commandWords(['env', '-i', '-u', 'X', 'A=1', 'git', 'status'])).toEqual(['git', 'status'])
  // Ordinary wrapped commands stay quiet.
  expect(rules('pwsh -NoProfile -File .claude/skills/run-oloengine/build-lock.ps1 -Command "cmake --build build-cached"')).toEqual([])
})

test('the marker counts only in its own statement\'s trailing comment, never inside quotes', () => {
  expect(refusals('gh issue close 1 --comment "OLO_USER_APPROVED"').map(v => v.rule)).toEqual(['issue-close'])
  expect(refusals("gh issue close 1 --comment 'see # OLO_USER_APPROVED'").map(v => v.rule)).toEqual(['issue-close'])
  expect(refusals('git push origin master -o "OLO_USER_APPROVED"').map(v => v.rule)).toEqual(['push-to-master'])
  // One marker on a chain approves the statement it ends, not the ones before it.
  expect(refusals('gh issue close 1 && git reset --hard # OLO_USER_APPROVED').map(v => v.rule)).toEqual(['issue-close'])
  expect(commentOf('gh issue close 1 --comment "a # b" # OLO_USER_APPROVED')).toBe(' OLO_USER_APPROVED')
  expect(publishingApproved('gh pr create --body "OLO_USER_APPROVED"')).toBe(false)
  expect(publishingApproved('git push -u origin feature/x # OLO_USER_APPROVED')).toBe(true)
})

test('a pipe into Set-Content -NoNewline is refused; a plain Set-Content is not', () => {
  expect(rules('git show abc:a.glsl | Set-Content -NoNewline a.glsl')).toEqual(['set-content-nonewline'])
  expect(rules('Get-Content a | set-content -nonewline b')).toEqual(['set-content-nonewline'])
  expect(rules("Set-Content -Path a.txt -Value 'x' -NoNewline")).toEqual([])
  expect(rules('Get-Content a | Set-Content b')).toEqual([])
})

test('publishing commands are recognised; dry runs are not', () => {
  expect(publishes('git push -u origin feature/x')).toBe(true)
  expect(publishes('gh pr create --fill')).toBe(true)
  expect(publishes('git push --dry-run origin feature/x')).toBe(false)
  expect(publishes('gh pr view 12')).toBe(false)
})

test('timing runs are recognised by flag or filter', () => {
  expect(isTimingRun('build\\OloEngine\\tests\\Debug\\OloEngine-Tests.exe --gtest_filter=FoliageCostBaselineTest.*')).toBe(true)
  expect(isTimingRun('OloEngine-Tests.exe --olo-capture-manifest=m.json')).toBe(true)
  expect(isTimingRun('OloEngine-Tests.exe --gtest_filter=MotionVectorMath.*')).toBe(false)
  expect(isTimingRun('grep PerfRegression notes.md')).toBe(false)
})

test('GPU load: utilisation alone is not busy; clock or power is', () => {
  const idle = parseGpuSample('210, 16.4, 31\n')
  expect(idle).toEqual({ clockMHz: 210, powerW: 16.4, utilization: 31 })
  expect(loadNote(idle, [])).toBeUndefined()
  expect(loadNote(parseGpuSample('2520, 180.2, 97'), [])).toContain('2520 MHz')
  expect(loadNote(idle, ['ninja.exe'])).toContain('ninja.exe')
  expect(parseGpuSample('')).toBeUndefined()
})

test('contenders are counted from tasklist CSV', () => {
  const csv = ['"System","4","Services","0","1 K"', '"ninja.exe","10","Console","1","9 K"', '"ninja.exe","11","Console","1","9 K"', '"WowB.exe","12","Console","1","9 K"'].join('\r\n')
  expect(contenders(csv)).toEqual(['ninja.exe x2'])
})

test('local checks are attributed to this worktree only, not a sibling with a longer name', () => {
  const rows = parseProcessRows(
    JSON.stringify([
      { Name: 'ninja.exe', ProcessId: 1, CommandLine: 'ninja -C C:\\repos\\OloEngine-foo\\build-cached', ExecutablePath: 'C:\\tools\\ninja.exe' },
      { Name: 'ninja.exe', ProcessId: 2, CommandLine: 'ninja -C C:\\repos\\OloEngine-foo-bar\\build-cached', ExecutablePath: 'C:\\tools\\ninja.exe' },
      { Name: 'OloEngine-Tests.exe', ProcessId: 3, CommandLine: 'x', ExecutablePath: 'C:\\repos\\OloEngine-foo\\build\\OloEngine-Tests.exe' },
    ]),
  )
  expect(localChecksRunning(rows, 'C:/repos/OloEngine-foo').map(r => r.pid)).toEqual([1, 3])
  expect(parseProcessRows('')).toEqual([])
  expect(parseProcessRows(JSON.stringify({ Name: 'ctest.exe', ProcessId: 9, CommandLine: null, ExecutablePath: null }))[0]?.pid).toBe(9)
})
