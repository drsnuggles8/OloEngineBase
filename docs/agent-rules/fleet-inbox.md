# The orchestrator reaches a running Codex or agy worker through its inbox file

**Rule.** To tell a running Codex or Antigravity (agy) worker something mid-task, write
`%LOCALAPPDATA%\codex-runs\inbox\<worktree folder name>.md`, for example
`OloEngine-kestrel-trail-authoring-tool-1742.md`. The worker gets it as context after its next tool
call, and the file is renamed `<name>.delivered-<ns>-<n>.md`, so it arrives once. Keep a PR comment
too, as the durable record. Claude Code workers don't need it: message them with `SendMessage`.

**Why.** Before the inbox (2026-12-14), a Codex worker could not hear the orchestrator until it
opened a PR.

## Installing it

Once per machine, from any checkout:

```powershell
pwsh -NoProfile -File .claude/scripts/install-fleet-inbox.ps1          # installs what is missing
pwsh -NoProfile -File .claude/scripts/install-fleet-inbox.ps1 -Check   # exit 0 when all is in place
```

It installs three pieces:

- **The hook script.** [`fleet_inbox_hook.py`](../../.claude/scripts/fleet_inbox_hook.py) is copied to
  `%LOCALAPPDATA%\codex-runs\inbox_hook.py`. Rerun the installer after the script changes.
- **The Codex user hook.** A `PostToolUse` entry in `$CODEX_HOME\hooks.json` (default `~\.codex`)
  that runs `python "<LOCALAPPDATA>/codex-runs/inbox_hook.py"`. It is appended, never reordered,
  and its command never changes, because Codex keys trust on position and exact command
  ([codex-hook-adapter.md](codex-hook-adapter.md)). The owner trusts it once in interactive Codex
  under `/hooks`. Until then Codex skips it silently, and a session started before the trust never
  reads its inbox.
- **The agy plugin `olo-inbox`.** It runs the same script on agy's `PreInvocation` event, the only
  agy event that can inject context; `PostToolUse` cannot. Installed with `agy plugin install`.

## Gotchas

- **A stopped Codex worker** reads no inbox. Queue the message with
  `codex queue --thread <session id> --message "..."` and resume it with `codex exec resume <session id> -`.
  The session id is on the `session id:` line of the worker's `.err.log`.
- **An agy message sent on stdin mid-turn** (`--input-format stream-json`) is queued as the next
  turn and never interrupts the current one. The inbox reaches the worker within the turn.
- **Hook commands run in PowerShell** on Windows, in both Codex and agy, so bash syntax fails there.
