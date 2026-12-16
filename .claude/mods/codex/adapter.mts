// Codex command-hook entry point for the olo mods:
//
//   node "<base checkout>/.claude/mods/codex/adapter.mts" pre-tool-use|post-tool-use|stop
//
// Codex pipes its hook input (JSON) to stdin and reads the verdict (JSON) from stdout. The
// command line is what the owner approves in Codex's hook review, and the approval is keyed on
// it, so it stays fixed: change what this file loads, never the command. install.mts writes it.
//
// Node 24 runs the TypeScript directly. The resolver is registered before the mods are linked.

import './resolve.ts'

const chunks: Buffer[] = []
for await (const chunk of process.stdin) {
  chunks.push(chunk as Buffer)
}
const event = process.argv[2] ?? ''
const capture = process.env.OLO_CODEX_HOOK_LOG
let out: string
try {
  const { main } = await import('./codex.ts')
  out = await main(process.argv.slice(2), Buffer.concat(chunks).toString('utf8'))
} catch (error) {
  // The adapter or a mod failed to load. Say so where the agent and the user see it, instead of
  // passing the call as if every check had come back clean. Before a shell call, the pure command
  // rules (guards.ts imports nothing) still refuse a bare push, a force push or a merge.
  const what = `olo codex adapter could not load, so the olo checks did not run on this call: ${error instanceof Error ? (error.stack ?? error.message) : String(error)}`
  out = JSON.stringify(event === 'post-tool-use' ? { hookSpecificOutput: { hookEventName: 'PostToolUse', additionalContext: what } } : { systemMessage: what })
  if (event === 'pre-tool-use') {
    out = JSON.stringify({ hookSpecificOutput: { hookEventName: 'PreToolUse', additionalContext: `${what}. Only the pure command rules ran.` } })
    try {
      const input = JSON.parse(Buffer.concat(chunks).toString('utf8')) as { tool_name?: string; tool_input?: { command?: unknown } }
      const command = input.tool_input?.command
      // Quoted per word as codex.ts's commandOf does (a copy: codex.ts is what failed to load), so an
      // argv element can never read as a trailing approval comment.
      const quote = (w: string) => (/^[\w@%+=:,./\\-]+$/.test(w) ? w : `'${w.replace(/'/g, `'\\''`)}'`)
      const text = typeof command === 'string' ? command : Array.isArray(command) ? command.map(w => quote(String(w))).join(' ') : ''
      if (input.tool_name === 'Bash' && text.length > 0) {
        const { formatRefusal, refusals } = await import('../olo-command-guards/hooks/guards.ts')
        const refused = refusals(text)
        if (refused.length > 0) {
          out = JSON.stringify({
            hookSpecificOutput: { hookEventName: 'PreToolUse', permissionDecision: 'deny', permissionDecisionReason: `${formatRefusal(refused)}\n\n(${what}; only the pure command rules ran.)` },
          })
        }
      }
    } catch {
      // Not even the pure rules load: the context note above is all that can be said.
    }
  }
}
if (capture !== undefined && capture.length > 0) {
  // Opt-in capture of what Codex really sends and what the adapter answered, one JSON line per
  // call: how the live check records real payloads rather than trusting a reading of Codex's source.
  // Best effort: a capture that cannot be written never costs Codex its verdict.
  try {
    const { appendFileSync } = await import('node:fs')
    appendFileSync(capture, `${JSON.stringify({ at: new Date().toISOString(), event, input: Buffer.concat(chunks).toString('utf8'), output: out })}\n`, 'utf8')
  } catch (error) {
    process.stderr.write(`olo codex adapter: could not append to OLO_CODEX_HOOK_LOG ${capture}: ${String(error)}\n`)
  }
}
if (out.length > 0) {
  process.stdout.write(out)
}
