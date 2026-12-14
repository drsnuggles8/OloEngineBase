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
  // The adapter or a mod failed to load: no check ran. Say so where the agent and the user see
  // it, instead of passing the call as if every check had come back clean.
  const what = `olo codex adapter could not load, so no olo check ran on this call: ${error instanceof Error ? (error.stack ?? error.message) : String(error)}`
  const hookEventName = event === 'pre-tool-use' ? 'PreToolUse' : event === 'post-tool-use' ? 'PostToolUse' : undefined
  out = JSON.stringify(hookEventName === undefined ? { systemMessage: what } : { hookSpecificOutput: { hookEventName, additionalContext: what } })
}
if (capture !== undefined && capture.length > 0) {
  // Opt-in capture of what Codex really sends and what the adapter answered, one JSON line per
  // call: how the live check records real payloads rather than trusting a reading of Codex's source.
  const { appendFileSync } = await import('node:fs')
  appendFileSync(capture, `${JSON.stringify({ at: new Date().toISOString(), event, input: Buffer.concat(chunks).toString('utf8'), output: out })}\n`, 'utf8')
}
if (out.length > 0) {
  process.stdout.write(out)
}
