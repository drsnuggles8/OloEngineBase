// Quote-aware shell statement splitting, the same as olo-command-guards' (mods are
// independent plugins, so each carries its own copy; keep the two in step).

export type Separator = 'start' | '&&' | '||' | ';' | '|' | '\n' | '&'

export type Statement = { separator: Separator; text: string; words: string[] }

/**
 * Splits a shell command into statements, remembering which separator led into each,
 * and tokenises each one. Quote-aware (single, double, and PowerShell backtick escapes
 * are left as literal characters), so a `;` inside a commit message is not a split.
 */
export function splitStatements(command: string): Statement[] {
  const statements: Statement[] = []
  let current = ''
  let separator: Separator = 'start'
  let quote: '"' | "'" | undefined
  let i = 0

  const flush = (next: Separator) => {
    if (current.trim().length > 0) {
      statements.push({ separator, text: current.trim(), words: tokenize(current) })
    }
    current = ''
    separator = next
  }

  while (i < command.length) {
    const c = command[i] ?? ''
    const two = command.slice(i, i + 2)
    if (quote !== undefined) {
      if (c === '\\' && quote === '"' && i + 1 < command.length) {
        current += two
        i += 2
        continue
      }
      if (c === quote) {
        quote = undefined
      }
      current += c
      i += 1
      continue
    }
    if (c === '"' || c === "'") {
      quote = c
      current += c
      i += 1
      continue
    }
    if (c === '#' && (current.length === 0 || /\s$/.test(current))) {
      // A comment runs to the end of the line; keep it in the text (markers live there)
      // but out of the words.
      const end = command.indexOf('\n', i)
      const stop = end === -1 ? command.length : end
      current += command.slice(i, stop)
      i = stop
      continue
    }
    if (two === '&&' || two === '||') {
      flush(two)
      i += 2
      continue
    }
    if (c === ';' || c === '\n' || c === '|' || (c === '&' && command[i + 1] !== '>' && command[i - 1] !== '>')) {
      flush(c as Separator)
      i += 1
      continue
    }
    current += c
    i += 1
  }
  flush('start')
  return statements
}

/** Words of one statement, quotes removed, a trailing `#` comment dropped. */
export function tokenize(text: string): string[] {
  const words: string[] = []
  let word = ''
  let quote: '"' | "'" | undefined
  let started = false
  for (let i = 0; i < text.length; i += 1) {
    const c = text[i] ?? ''
    if (quote !== undefined) {
      if (c === quote) {
        quote = undefined
      } else {
        word += c
      }
      continue
    }
    if (c === '"' || c === "'") {
      quote = c
      started = true
      continue
    }
    if (c === '#' && !started) {
      break
    }
    // Bash redirects can abut the executable or a filter. Keep operators like 2>&1 intact.
    const redirect = (c === '&' && text[i + 1] === '>') ||
      (c === '>' && text[i - 1] !== '>' && !/^(?:[0-9]+|[&*])$/.test(word))
    if (/\s/.test(c) || redirect) {
      if (started) {
        words.push(word)
      }
      word = ''
      started = false
      if (!redirect) {
        continue
      }
    }
    word += c
    started = true
  }
  if (started) {
    words.push(word)
  }
  return words
}

function commentStart(text: string): number {
  let quote: '"' | "'" | undefined
  for (let i = 0; i < text.length; i += 1) {
    const c = text[i] ?? ''
    if (quote !== undefined) {
      if (c === quote) {
        quote = undefined
      }
      continue
    }
    if (c === '"' || c === "'") {
      quote = c
      continue
    }
    if (c === '#' && (i === 0 || /\s/.test(text[i - 1] ?? ''))) {
      return i
    }
  }
  return -1
}

export function commentOf(text: string): string {
  const at = commentStart(text)
  return at === -1 ? '' : text.slice(at + 1)
}

export function stripComment(text: string): string {
  let out = ''
  let quote: '"' | "'" | undefined
  let i = 0
  while (i < text.length) {
    const c = text[i] ?? ''
    if (quote !== undefined) {
      if (c === '\\' && quote === '"' && i + 1 < text.length) {
        out += text.slice(i, i + 2)
        i += 2
        continue
      }
      if (c === quote) {
        quote = undefined
      }
      out += c
      i += 1
      continue
    }
    if (c === '"' || c === "'") {
      quote = c
      out += c
      i += 1
      continue
    }
    if (c === '#' && (i === 0 || /\s/.test(text[i - 1] ?? ''))) {
      let end = i
      while (end < text.length && text[end] !== '\n' && text[end] !== '\r') {
        end += 1
      }
      // Blank the comment in place through the end of its line so offsets stay intact.
      out += ' '.repeat(end - i)
      i = end
      continue
    }
    out += c
    i += 1
  }
  return out
}

export function exeName(word: string | undefined): string {
  return (word ?? '').replace(/^.*[\\/]/, '').replace(/\.exe$/i, '').toLowerCase()
}

// Launchers that run the command after them, with the options of theirs that take a value.
// `env -S '<cmd>'` splits its value into the command it runs.
const LAUNCHERS: Record<string, { withValue: string[]; positional?: number }> = {
  env: { withValue: ['-u', '--unset', '-C', '--chdir', '-P', '-a', '--argv0'] },
  timeout: { withValue: ['-s', '--signal', '-k', '--kill-after'], positional: 1 },
  nice: { withValue: ['-n', '--adjustment'] },
  time: { withValue: ['-o', '--output', '-f', '--format'] },
  call: { withValue: [] },
  command: { withValue: [] },
  builtin: { withValue: [] },
  exec: { withValue: ['-a'] },
}

/**
 * A statement's words from the command it runs. Drops `&`, `VAR=value` assignments and the
 * launchers above with their own options (`env -i -u X`, `timeout -s KILL 60`, `nice -n 5`),
 * so `env -i GH_TOKEN=x gh pr merge` is still `gh pr merge`. Normalising only exposes the
 * command that runs: it never removes a word the rules would have refused.
 */
export function commandWords(words: readonly string[]): string[] {
  let rest = [...words]
  for (;;) {
    const w = rest[0] ?? ''
    if (w === '&' || /^\w+=/.test(w)) {
      rest = rest.slice(1)
      continue
    }
    const launcher = LAUNCHERS[exeName(w)]
    if (launcher === undefined) {
      return rest
    }
    let i = 1
    while (i < rest.length && (rest[i] ?? '').startsWith('-') && rest[i] !== '-') {
      const flag = rest[i] ?? ''
      if (flag === '--') {
        i += 1
        break
      }
      if (exeName(w) === 'env') {
        // env -S '<string>' [more]: the string is split into env's own arguments, and may
        // itself start with env options (`env -S '-i gh pr merge 1'` runs `gh pr merge 1`), so
        // the expanded words go back through env, not straight to the command.
        if (flag.startsWith('--')) {
          if (flag === '--split-string' || flag.startsWith('--split-string=')) {
            const value = flag === '--split-string' ? (rest[i + 1] ?? '') : flag.slice('--split-string='.length)
            const after = flag === '--split-string' ? i + 2 : i + 1
            rest = [w, ...rest.slice(1, i), ...tokenize(value), ...rest.slice(after)]
            i = -1
            break
          }
          i += launcher.withValue.includes(flag) ? 2 : 1
          continue
        }
        // Short-flag cluster (e.g. `-iC sub`, `-iu FOO`, `-uSOURCE_DATE_EPOCH`, `-iS'...'`):
        // scan left to right so an option-taking letter (`-u`/`-C`/`-P`/`-a`) consumes any
        // trailing characters as its value instead of matching a later `S` as `-S`.
        let takesNext = false
        for (let k = 1; k < flag.length; k += 1) {
          const ch = flag[k]!
          if (ch === 'S') {
            const attached = flag.slice(k + 1)
            const value = attached.length > 0 ? attached : (rest[i + 1] ?? '')
            const after = attached.length > 0 ? i + 1 : i + 2
            rest = [w, ...rest.slice(1, i), ...tokenize(value), ...rest.slice(after)]
            i = -1
            break
          }
          if (ch === 'u' || ch === 'C' || ch === 'P' || ch === 'a') {
            takesNext = k === flag.length - 1
            break
          }
        }
        if (i === -1) {
          break
        }
        i += takesNext ? 2 : 1
        continue
      }
      i += launcher.withValue.includes(flag) ? 2 : 1
    }
    if (i === -1) {
      continue
    }
    if (rest[i] === '-') {
      i += 1
    }
    rest = rest.slice(i + (launcher.positional ?? 0))
  }
}

// PowerShell CLI flag helpers: PowerShell accepts any unambiguous prefix of a parameter name,
// with optional `:value` attachment.
export function isPwshCommandFlag(flag: string): boolean {
  return (flag.length >= 2 && '-command'.startsWith(flag)) || flag === '-cwa' || (flag.length >= 9 && '-commandwithargs'.startsWith(flag))
}

export function isPwshFileFlag(flag: string): boolean {
  return flag.length >= 2 && '-file'.startsWith(flag)
}

export function isPwshEncodedFlag(flag: string): boolean {
  return flag === '-e' || flag === '-ec' || (flag.length >= 3 && '-encodedcommand'.startsWith(flag))
}

export function isPwshWorkingDirFlag(flag: string): boolean {
  return flag === '-wd' || (flag.length >= 3 && '-workingdirectory'.startsWith(flag))
}

export function isPwshValueFlag(flag: string): boolean {
  return (
    flag === '-ep' ||
    (flag.length >= 3 && '-executionpolicy'.startsWith(flag)) ||
    isPwshWorkingDirFlag(flag) ||
    flag === '-w' ||
    (flag.length >= 3 && '-windowstyle'.startsWith(flag)) ||
    flag === '-config' ||
    (flag.length >= 4 && '-configurationname'.startsWith(flag)) ||
    flag === '-cf' ||
    (flag.length >= 14 && '-configurationfile'.startsWith(flag)) ||
    flag === '-o' ||
    flag === '-of' ||
    (flag.length >= 3 && '-outputformat'.startsWith(flag)) ||
    flag === '-if' ||
    flag === '-in' ||
    (flag.length >= 3 && '-inputformat'.startsWith(flag)) ||
    flag === '-v' ||
    (flag.length >= 3 && '-version'.startsWith(flag)) ||
    (flag.length >= 3 && '-settingsfile'.startsWith(flag)) ||
    (flag.length >= 3 && '-custompipename'.startsWith(flag)) ||
    (flag.length >= 3 && '-psconsolefile'.startsWith(flag))
  )
}
// bash/sh options that take a value.
const SH_WITH_VALUE = new Set(['-o', '+o', '-O', '+O', '--rcfile', '--init-file'])
// A script that runs its own -Command parameter: build-lock.ps1 runs the build it is handed.
const RUNS_ITS_COMMAND = /^build-lock\.ps1$/i

/**
 * The command a shell wrapper runs, read from the wrapper's OWN options only (words after a
 * script operand are the script's arguments, not the shell's): `pwsh/powershell -Command|-c
 * <cmd>`; `bash/sh/zsh/dash` with a single-dash flag group containing `c` (`-c`, `-lc`, `-ec`,
 * `-oc <opt>`) then `<cmd>`; `cmd /c|/k <cmd...>`. The one script whose `-Command` IS what runs
 * is build-lock.ps1. Undefined when the statement is no such wrapper.
 */
export function innerCommand(words: readonly string[]): string | undefined {
  const name = exeName(words[0])
  if (name === 'pwsh' || name === 'powershell') {
    for (let i = 1; i < words.length; i += 1) {
      const w = words[i] ?? ''
      if (!w.startsWith('-')) {
        // A bare operand: pwsh runs it as a script file, Windows PowerShell as a command.
        return name === 'powershell' ? words.slice(i).join(' ') : undefined
      }
      const lower = w.toLowerCase()
      const colon = lower.indexOf(':')
      const flag = colon === -1 ? lower : lower.slice(0, colon)
      if (isPwshCommandFlag(flag)) {
        const inline = colon === -1 ? [] : [w.slice(colon + 1)]
        return [...inline, ...words.slice(i + 1)].join(' ').trim()
      }
      if (isPwshFileFlag(flag)) {
        const script = colon === -1 ? (words[i + 1] ?? '') : w.slice(colon + 1)
        const afterScript = colon === -1 ? i + 2 : i + 1
        if (!RUNS_ITS_COMMAND.test(script.replace(/^.*[\\/]/, ''))) {
          return undefined
        }
        const at = words.findIndex((x, j) => j >= afterScript && /^-command(?::|$)/i.test(x))
        if (at < 0) {
          return undefined
        }
        const cmdWord = words[at] ?? ''
        const cmdColon = cmdWord.indexOf(':')
        return cmdColon === -1 ? words[at + 1] : cmdWord.slice(cmdColon + 1)
      }
      if (isPwshEncodedFlag(flag)) {
        return undefined
      }
      if (colon === -1 && isPwshValueFlag(flag)) {
        i += 1
      }
    }
    return undefined
  }
  if (name === 'bash' || name === 'sh' || name === 'zsh' || name === 'dash') {
    let seenC = false
    for (let i = 1; i < words.length; i += 1) {
      const w = words[i] ?? ''
      if (w === '--' || w === '-') {
        return seenC ? words[i + 1] : undefined
      }
      if (!/^[-+]/.test(w)) {
        // The first operand: command_string when `-c` was seen, else a script file.
        return seenC ? w : undefined
      }
      if (SH_WITH_VALUE.has(w)) {
        i += 1
        continue
      }
      // In GNU bash / POSIX sh, each `o`/`O` in a short-flag cluster consumes one following argv
      // word while parsing continues through the remaining letters (`bash -oc errexit '<cmd>'`).
      if (/^-[A-Za-z]+$/.test(w)) {
        if (w.includes('c')) {
          seenC = true
        }
        i += (w.match(/[oO]/g) ?? []).length
        continue
      }
      if (/^\+[A-Za-z]+$/.test(w)) {
        i += (w.match(/[oO]/g) ?? []).length
      }
    }
    return undefined
  }
  if (name === 'cmd') {
    for (let i = 1; i < words.length; i += 1) {
      const w = words[i] ?? ''
      if (/^\/[ck]$/i.test(w)) {
        return words.slice(i + 1).join(' ')
      }
      if (!w.startsWith('/')) {
        return undefined
      }
    }
    return undefined
  }
  return undefined
}
