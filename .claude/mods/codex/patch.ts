// Reads the files a Codex `apply_patch` call touches. Codex edits files through this one tool
// (its hook name is `apply_patch`; `tool_input.command` is the patch text), where Claude Code
// has Edit and Write.
//
//   *** Begin Patch
//   *** Add File: path          every following line starts with `+`
//   *** Update File: path       optionally `*** Move to: path`, then `@@` hunks of ` `/`-`/`+` lines
//   *** Delete File: path
//   *** End Patch

export type PatchOp = {
  kind: 'add' | 'update' | 'delete'
  /** The path as written in the patch: relative to the call's working directory, or absolute. */
  path: string
  /** Where an update moves the file, if it does. */
  moveTo?: string
  /** The text the patch writes: an added file's content, or an update's `+` lines. */
  incoming: string
}

const HEADER = /^\*\*\* (Add|Update|Delete) File: (.+)$/

export function parsePatch(patch: string): PatchOp[] {
  const ops: PatchOp[] = []
  let current: (PatchOp & { lines: string[] }) | undefined
  const flush = () => {
    if (current !== undefined) {
      const { lines, ...op } = current
      ops.push({ ...op, incoming: lines.join('\n') })
      current = undefined
    }
  }
  for (const raw of patch.replace(/\r\n?/g, '\n').split('\n')) {
    const header = HEADER.exec(raw)
    if (header !== null) {
      flush()
      const kind = (header[1] ?? '').toLowerCase() as PatchOp['kind']
      current = { kind, path: (header[2] ?? '').trim(), incoming: '', lines: [] }
      continue
    }
    if (raw.startsWith('*** End Patch') || raw.startsWith('*** Begin Patch')) {
      flush()
      continue
    }
    if (current === undefined) {
      continue
    }
    const move = /^\*\*\* Move to: (.+)$/.exec(raw)
    if (move !== null) {
      current.moveTo = (move[1] ?? '').trim()
      continue
    }
    if (raw.startsWith('+')) {
      current.lines.push(raw.slice(1))
    }
  }
  flush()
  return ops
}
