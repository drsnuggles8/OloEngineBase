// Adds the olo adapter's hooks to a Codex hooks file, once per machine:
//
//   node .claude/mods/codex/install.mts            # from the base checkout (not a worktree)
//   node .claude/mods/codex/install.mts --check    # exit 0 when every entry is installed
//   node .claude/mods/codex/install.mts --dry-run  # print the merged file, write nothing
//
// The default target is the base checkout's own `.codex/hooks.json` (git-ignored). Codex reads a
// trusted project's `.codex/hooks.json`, and a linked worktree that has a `.codex/` folder of its
// own (every OloEngine worktree does: `.codex/skills/` is tracked) takes its hooks from its root
// repo, so this one file, trusted once, covers the base checkout and every task worktree, and no
// other folder. Verified live with Codex 0.177.4 (docs/agent-rules/codex-hook-adapter.md). `--user` targets
// `$CODEX_HOME/hooks.json` (every Codex session on the machine) instead; `--hooks-file <path>`
// names a file outright.
//
// It merges and never rewrites what is there. Codex keys a hook's trust on its position
// (`<file>:<event>:<group index>:<handler index>`) and a hash of its definition, so an
// existing entry that moved or changed would need the owner's approval again. New groups
// therefore go at the END of each event's list, entries already present are left exactly as
// they are, and a backup is written before any change.

import { copyFileSync, existsSync, mkdirSync, readFileSync, statSync, writeFileSync } from 'node:fs'
import { homedir } from 'node:os'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath } from 'node:url'

export type Handler = { type: 'command'; command: string; timeout?: number; statusMessage?: string }
export type Group = { matcher?: string; hooks: Handler[] }
export type HooksFile = { hooks?: Record<string, Group[]>; [key: string]: unknown }

export type Entry = { event: 'PreToolUse' | 'PostToolUse' | 'Stop'; group: Group }

// Characters a hook shell changes inside double quotes (PowerShell `$` and backtick, cmd `%` and
// `!`) or that end the quoting. The command format never changes (trust is keyed on it), so a
// checkout path holding one is refused instead of escaped.
const SHELL_SPECIAL = /[$`%!"^]/

/** Why `adapterPath` cannot go into a hook command, or undefined when it can. */
export function unsafePath(adapterPath: string): string | undefined {
  const bad = SHELL_SPECIAL.exec(adapterPath)
  return bad === null
    ? undefined
    : `the path ${adapterPath} contains ${JSON.stringify(bad[0])}, which the hook shell would expand or end the quoting on; move the checkout to a path without it`
}

/** The adapter's three hook groups for an adapter at `adapterPath` (forward slashes). */
export function adapterEntries(adapterPath: string): Entry[] {
  const command = (event: string) => `node "${adapterPath}" ${event}`
  return [
    {
      event: 'PreToolUse',
      group: { matcher: 'Bash|apply_patch', hooks: [{ type: 'command', command: command('pre-tool-use'), timeout: 720, statusMessage: 'olo guards' }] },
    },
    {
      event: 'PostToolUse',
      // The olo_* MCP tools (live captures) feed olo-evidence's visual record.
      group: { matcher: '^(Bash|apply_patch|mcp__.+__olo_.+)$', hooks: [{ type: 'command', command: command('post-tool-use'), timeout: 120 }] },
    },
    {
      event: 'Stop',
      group: { hooks: [{ type: 'command', command: command('stop'), timeout: 600, statusMessage: 'olo: pre-commit run --all-files' }] },
    },
  ]
}

export type MergeResult = {
  file: HooksFile
  added: Entry[]
  present: Entry[]
  /** Our own entries whose command matched but whose definition (matcher, timeout, ...) is older: replaced in place, and Codex asks for trust again. */
  outdated: Entry[]
  /** Other olo adapter commands already in the file (an older path): left alone, reported. */
  stale: { event: string; command: string }[]
  /** Our hook sits in a group with someone else's hooks and its matcher differs: left alone, reported. */
  shared: Entry[]
}

/** JSON with object keys sorted, so a file another tool rewrote in a different key order still compares equal. */
function canonical(value: unknown): string {
  if (Array.isArray(value)) {
    return `[${value.map(canonical).join(',')}]`
  }
  if (typeof value === 'object' && value !== null) {
    return `{${Object.keys(value)
      .sort()
      .map(k => `${JSON.stringify(k)}:${canonical((value as Record<string, unknown>)[k])}`)
      .join(',')}}`
  }
  return JSON.stringify(value)
}

const ADAPTER_COMMAND = /[\\/]\.claude[\\/]mods[\\/]codex[\\/]adapter\.mts"?\s/

/**
 * Appends each entry whose command is not in its event yet. An entry of ours whose command is
 * there but whose definition differs (an older matcher or timeout) is updated where it stands, so
 * no other entry moves: only our hook object, and the matcher only when the group holds nothing
 * else. Never touches anyone else's hooks.
 */
export function mergeHooks(existing: HooksFile, entries: readonly Entry[]): MergeResult {
  const file: HooksFile = structuredClone(existing)
  const hooks: Record<string, Group[]> = (file.hooks ??= {})
  const added: Entry[] = []
  const present: Entry[] = []
  const outdated: Entry[] = []
  const shared: Entry[] = []
  const stale: MergeResult['stale'] = []
  const ours = new Set(entries.flatMap(e => e.group.hooks.map(h => h.command)))
  for (const [event, groups] of Object.entries(hooks)) {
    for (const group of Array.isArray(groups) ? groups : []) {
      for (const handler of group.hooks ?? []) {
        if (typeof handler.command === 'string' && ADAPTER_COMMAND.test(`${handler.command} `) && !ours.has(handler.command)) {
          stale.push({ event, command: handler.command })
        }
      }
    }
  }
  for (const entry of entries) {
    const groups = (hooks[entry.event] ??= [])
    const commands = entry.group.hooks.map(h => h.command)
    const group = groups.find(g => (g.hooks ?? []).some(h => commands.includes(h.command)))
    if (group === undefined) {
      groups.push(structuredClone(entry.group))
      added.push(entry)
      continue
    }
    const ours = entry.group.hooks[0]
    const index = group.hooks.findIndex(h => commands.includes(h.command))
    const sameHook = canonical(group.hooks[index]) === canonical(ours)
    const sameMatcher = (group.matcher ?? '') === (entry.group.matcher ?? '')
    const alone = group.hooks.length === 1
    if (sameHook && sameMatcher) {
      present.push(entry)
    } else if (!sameMatcher && !alone) {
      shared.push(entry)
    } else {
      group.hooks[index] = structuredClone(ours as Handler)
      if (alone) {
        if (entry.group.matcher === undefined) {
          delete group.matcher
        } else {
          group.matcher = entry.group.matcher
        }
      }
      outdated.push(entry)
    }
  }
  return { file, added, present, outdated, stale, shared }
}

function codexHome(): string {
  return process.env.CODEX_HOME ?? join(homedir(), '.codex')
}

/** The checkout this script sits in: its root, and whether it is a linked worktree (its `.git` is a file). */
function checkoutOf(adapter: string): { root: string; isWorktree: boolean } | undefined {
  let dir = dirname(adapter)
  for (;;) {
    const git = join(dir, '.git')
    if (existsSync(git)) {
      return { root: dir, isWorktree: statSync(git).isFile() }
    }
    const up = dirname(dir)
    if (up === dir) {
      return undefined
    }
    dir = up
  }
}

function valueOf(args: readonly string[], flag: string): string | undefined {
  const at = args.indexOf(flag)
  return at >= 0 ? args[at + 1] : undefined
}

function run(args: readonly string[]): number {
  const check = args.includes('--check')
  const dryRun = args.includes('--dry-run')
  const allowWorktree = args.includes('--allow-worktree')
  const adapter = resolve(dirname(fileURLToPath(import.meta.url)), 'adapter.mts').replace(/\\/g, '/')
  const unsafe = unsafePath(adapter)
  if (unsafe !== undefined) {
    console.error(`Refusing: ${unsafe}.`)
    return 2
  }
  const checkout = checkoutOf(adapter)
  const explicit = valueOf(args, '--hooks-file')
  const hooksPath =
    explicit !== undefined
      ? resolve(explicit)
      : args.includes('--user')
        ? join(codexHome(), 'hooks.json')
        : join(checkout?.root ?? dirname(adapter), '.codex', 'hooks.json')

  if (!check && !dryRun && !allowWorktree && checkout?.isWorktree === true) {
    console.error(
      `Refusing: ${adapter} is in a linked worktree. The hook command is approved once and must outlive worktrees, ` +
        'so run this from the base checkout (or pass --allow-worktree for a throwaway test).',
    )
    return 2
  }

  const existing: HooksFile = existsSync(hooksPath) ? (JSON.parse(readFileSync(hooksPath, 'utf8')) as HooksFile) : {}
  const entries = adapterEntries(adapter)
  const result = mergeHooks(existing, entries)

  for (const e of result.shared) {
    console.log(`Note: the olo ${e.event} hook in ${hooksPath} shares a group with other hooks under a different matcher; it was left alone. Give it its own group with matcher ${e.group.matcher}.`)
  }
  for (const s of result.stale) {
    console.log(`Note: ${hooksPath} also has an older olo adapter hook (${s.event}): ${s.command}. It was left alone; remove it by hand if that path is gone.`)
  }
  if (check) {
    const missing = result.added.map(e => e.event)
    const old = [...result.outdated, ...result.shared].map(e => e.event)
    if (missing.length === 0 && old.length === 0) {
      console.log(`All ${entries.length} olo adapter hooks are in ${hooksPath}.`)
      return 0
    }
    console.log([missing.length > 0 ? `Missing from ${hooksPath}: ${missing.join(', ')}.` : '', old.length > 0 ? `Outdated in ${hooksPath}: ${old.join(', ')}.` : ''].filter(Boolean).join(' '))
    return 1
  }
  if (dryRun) {
    console.log(JSON.stringify(result.file, null, 2))
    return 0
  }
  if (result.added.length === 0 && result.outdated.length === 0) {
    console.log(`Nothing to do: all ${entries.length} olo adapter hooks are already in ${hooksPath}.`)
  } else {
    if (existsSync(hooksPath)) {
      const backup = `${hooksPath}.bak-${new Date().toISOString().replace(/[:.]/g, '-')}`
      copyFileSync(hooksPath, backup)
      console.log(`Backed up ${hooksPath} to ${backup}.`)
    }
    mkdirSync(dirname(hooksPath), { recursive: true })
    writeFileSync(hooksPath, `${JSON.stringify(result.file, null, 2)}\n`, 'utf8')
    for (const [verb, list] of [['Added to', result.added], ['Updated in place (Codex shows these as modified: trust them again)', result.outdated]] as const) {
      if (list.length > 0) {
        console.log(`${verb} ${hooksPath}:`)
        for (const e of list) {
          console.log(`  ${e.event}${e.group.matcher ? ` [${e.group.matcher}]` : ''}: ${e.group.hooks[0]?.command}`)
        }
      }
    }
  }
  const where =
    explicit === undefined && !args.includes('--user') && checkout !== undefined
      ? `start \`codex\` interactively in ${checkout.root} (trust the folder if it asks), and accept them in the startup hook review or under /hooks`
      : 'start `codex` interactively and accept them in the startup hook review or under /hooks'
  console.log(
    '\nCodex runs a hook only after the owner has trusted it, and `codex exec` cannot ask, so until then every one of these is skipped SILENTLY.\n' +
      `Trust them once: ${where}.\n` +
      'Trust is keyed on the exact command line, which is why it never changes: a pull updates what the adapter does without a new approval.',
  )
  // A hook left in a shared group under another matcher is not installed as it should be.
  return result.shared.length > 0 ? 1 : 0
}

if (process.argv[1] !== undefined && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  process.exitCode = run(process.argv.slice(2))
}
