# Codex workers get the olo guards through the hook adapter

**Rule.** A Codex worker gets the guards a Claude Code worker has through one Codex command hook,
[`.claude/mods/codex/adapter.mts`](../../.claude/mods/codex/adapter.mts). It calls the mods' own
exported functions and the repo's `.claude/hooks/*.py` guards, so both agents refuse the same
commands with the same text. Install it once per machine from the base checkout, and have the owner
trust its three hooks once. Never register `.claude/mods` as a Codex plugin marketplace.

**Why.** Codex workers ran none of the mods (#2043). On 2026-12-14, #2037 reached CI without its
licence-register entries, a pre-commit failure that the pre-push guard would have caught.

## Installing it

Requires **Node 24** on `PATH` (matches CI; the installer and adapter run TypeScript directly via
Node's type stripping). From the base checkout (not a worktree):

```powershell
node .claude/mods/codex/install.mts           # merges its hooks; prints what to trust
node .claude/mods/codex/install.mts --check   # exit 0 when all three are in place
```

- **Where it writes.** It writes `<base>/.codex/hooks.json`, which is git-ignored. Codex reads a
  trusted project's `.codex/hooks.json`, and a linked worktree takes its hooks from its root repo,
  under the root's trust. So this one file covers the base checkout and every task worktree, and
  no other folder. This needs a `.codex/` folder **in the worktree**: without one, Codex finds no
  project layer there and loads no project hooks. OloEngine worktrees all have one, because
  `.codex/skills/` is tracked. Verified live with Codex 0.177.4 on 2026-12-14: in a throwaway repo,
  a linked worktree with no `.codex/` folder ran none of the root's trusted hooks, and the same
  worktree with one ran all of them.
  `--user` writes `$CODEX_HOME/hooks.json` instead, which covers every Codex session on the machine.
- **The trust step.** Codex runs a hook only after the owner has trusted it, and a hook nobody
  trusted is skipped **silently**: `codex exec` cannot ask. The owner runs `codex -C <base>`
  interactively once and trusts the three hooks in the startup review or under `/hooks`. A session
  that is already running does not pick up newly trusted hooks.
- **Trust is keyed on position and definition.** The key is `<file>:<event>:<group>:<handler>`
  plus a hash of the entry. So the installer appends new entries at the end, never reorders or
  removes one, and backs the file up before writing. It edits only its own entry, in place, when
  that entry is outdated, which needs the owner's trust again. For the same reason the commands never change:
  `node "<base>/.claude/mods/codex/adapter.mts" pre-tool-use|post-tool-use|stop`. A pull changes
  what they run without a new approval.
- **Check it is live.** Codex workers run task-loop Phase 0's probe too. On Windows, Codex runs
  shell commands in PowerShell, and the probe pipe into `Set-Content -NoNewline` must be refused.
- **Not as a plugin.** Codex 0.177.3 removed plugin hooks (`codex features list`:
  `plugin_hooks removed`), and the mods' `hooks/hooks.json` is Claude Code's `{"modules": [...]}`
  format anyway. A `[marketplaces.olo-mods]` registration runs nothing, and every session prints
  seven `failed to parse plugin hooks config` warnings. Removing an existing one from
  `~/.codex/config.toml` is the owner's call.

## What runs on which event

| Codex event | Runs |
|---|---|
| PreToolUse `Bash` | `olo-command-guards`' `guardCommand`: every refusal, the `OLO_USER_APPROVED` audit, the "local checks still running" gate and the busy-GPU timing note. Then the build-lock and issue-create guards. Then `olo-evidence`'s PR gate. Then the pre-push pre-commit guard, only when nothing else refused (it rewrites files). Last, a build or test run redirected to a log is recorded. |
| PreToolUse `apply_patch` | `olo-read-gates`: refuses vendor, vcpkg and generated files, and wants the guide read before a shader, component-header or new-test edit. A shell command that names the guide's path counts as reading it, because Codex reads files through the shell. |
| PostToolUse `Bash` | `olo-evidence` records builds and test runs; `olo-output-truth` and `olo-known-traps` annotate the output; guide reads are recorded. |
| PostToolUse `mcp__<server>__olo_*` | `olo-evidence` records a live capture or check (`olo_screenshot`, `olo_render_capture_target`, …) whose result is not an error. |
| PostToolUse `apply_patch` | The new-test-source note (CMakeLists entry, `OLO_TEST_LAYER`); known traps. |
| Stop | `.claude/hooks/claude-stop-check.py` in a checkout that has `.claude/hooks/claude-stop-hook.ps1`, like Claude Code's Stop hook: `pre-commit run --all-files`, minus what cannot have changed since the last run that passed. If it is not clean, the turn continues once with its output as the prompt, so an unattended `codex exec` commits the fixes. `stop_hook_active` stops a second continuation. |

The `.claude/hooks/*.py` guards run from the checkout the command runs in, as Claude Code runs
them from `CLAUDE_PROJECT_DIR`. The mods run from the base checkout, as their user install does.

## Not ported, and why

- **`olo-fleet`**: a status line, toasts and `/fleet`, and Codex hooks have no UI surface. Run
  `python .claude/scripts/fleet.py status` instead.
- **`olo-context-saver`**: it rewrites tool output before it is stored. A Codex PostToolUse hook
  can only add context (`updatedMCPToolOutput` applies to MCP tools only).
- **`olo-output-truth` on background-task notifications**: Codex sends no such notification.
- **`/evidence`**: hooks cannot add a Codex command. The ledger is in
  `%LOCALAPPDATA%/olo-mods/codex/olo-evidence/` on Windows, or
  `~/.local/state/olo-mods/codex/olo-evidence/` when `LOCALAPPDATA` is unset (such as on Linux),
  overridden by `OLO_CODEX_STATE_DIR`, apart from Claude Code's store.

## Limits

- **Visual evidence works differently.** Codex's image viewer (`view_image`) fires no hook, so a
  PNG the worker looked at cannot be recorded. Codex's PR gate therefore wants the PR body to name
  the evidence PNG that was looked at, plus a recorded live capture. A shell call does not count as
  a capture: it reports no exit status, so a failed capture script would pass for a good one. Use
  the `olo_*` MCP tools instead.
- **A long run sends no PostToolUse.** Codex sends none for a shell call still running when
  `exec_command` yields (after about 10 s), and none ever carries an exit status. So redirect every
  build and test run to a log (task-loop Phase 2): the adapter records such a run at PreToolUse,
  with its log's absolute path and the log's state then, and `olo-evidence` judges it from its log
  at PR time, as it judges a Claude Code background run. If the log is unchanged since the run was
  recorded (same mtime and size), the run has not run (yet), and the PR gate counts it as unknown,
  without storing that.
  A short unlogged run can use the shell response only when it is the sole source of output.
  Run setup steps like `cd` separately. Other statements can print diagnostics, and filters
  such as `tail` can read another file. Log the run before filtering its display.
  **Give every run in one Bash call its own distinct log file** (never split):
  within one call, a log is attributable to a run only when that run's redirect is the only build or
  test invocation on that log, neither the resolved basename, the raw redirect target basename, nor a
  filename-position environment-variable name appears elsewhere in the call's command text (and no
  directory-prefix variable in the target is assigned or mutated), the call has no unresolved
  redirect anywhere in it, and the call does not change directories (`cd`/`pushd`/`Set-Location`) or
  use an opaque wrapper.
  Two runs redirecting to the same log in one call are always marked unknown, whatever separates
  them. Across separate calls, also give runs that may overlap their own log files: when two calls
  share one log, an earlier run may be frozen or marked unknown, and so may the new one while the
  earlier call could still write that log. Each then needs re-running: the adapter prefers a
  needless re-run to crediting a run with another run's result. It can only tell a run that never
  started; a queued or still-running one looks finished to it, so two runs writing one log at the
  same time can still be mixed up.
- **Failures are reported, not hidden.** An adapter that cannot load says so in the hook's
  context. `olo-command-guards` falls back to its pure text rules. In `olo-evidence`, an unreadable
  store refuses an unapproved `gh pr create` / `gh pr edit --body`, and a PreToolUse recording or
  ledger-key lookup failure refuses the logged build or test call so it is not admitted without a
  record; PostToolUse recording, unresolved-redirect freezing, and `olo-read-gates` store checks
  fail open with a note naming what did not run.
- **The stores are separate.** Each mod has a directory of record files under
  `%LOCALAPPDATA%/olo-mods/codex/` on Windows, or `~/.local/state/olo-mods/codex/` when
  `LOCALAPPDATA` is unset (`OLO_CODEX_STATE_DIR` overrides either). Parallel tool calls run
  parallel hook processes, so no hook rewrites a shared file and nothing is locked. Each write adds
  a record file of its own with only the entries it changed: a uniquely named temp file, renamed
  into place. A read merges every record. For one entry (one ledger run, one read guide) the later
  record wins, and a write is always later than every record its writer read. Past 32 records, a
  write folds them into one record and deletes the ones it folded. A record that cannot be read
  makes the step that needed it fail, the context says so, and the file is left as it is.

### Known limits: the guard catches mistakes, not deliberate evasion

These shell-obfuscation edge cases are intentionally out of scope for the command parser:

- Double-quote escape edge cases (`\\"` in bash, trailing `\"` in PowerShell paths such as `"C:\dir\"`, and odd PowerShell `` `" `` escapes) can flip quote tracking and hide a following redirect.
- GNU `env --default-signal` / `--block-signal` / `--ignore-signal` without `=SIG` consumes the next word, skipping the wrapped command.
- Double-quoted backtick command substitutions (`` "`...`" ``) are not recursively scanned for redirects or wrappers.
- POSIX noclobber redirects (`>|`) are not parsed as redirect targets by the unresolved-redirect scanner.
- PowerShell path parameter aliases and shortened prefixes on `Out-File` / `Tee-Object` / `Set-Content` (`-File:`, `-lp`, `-pspath`) are not recognised by the unresolved-redirect scanner.
- Windows PowerShell slash-prefixed options (`/e`, `/EncodedCommand`) are not parsed as PowerShell flags.

## Changing it

- **Put a rule change in the mod.** It goes in the mod's exported function (`guardCommand`,
  `beforeCall`, `afterCall`) or its pure module, so both agents get it. The adapter holds no rule.
- **No TypeScript that Node cannot strip.** Node 24 runs the TypeScript itself, so no parameter
  properties, enums or namespaces in any file the adapter loads, the mods' hooks included.
  `codex/resolve.ts` adds the `.ts` that the mods' extensionless imports leave out.
- **Never change the command format.** Leave `adapterEntries` in `install.mts` alone: a changed
  command needs the owner to trust it again on every machine. If an entry's matcher or timeout
  has to change, the installer replaces the old entry where it stands and lists it as needing
  trust again, and `--check` fails until it is re-run.
- **Tests:** `node --import ./.claude/mods/codex/resolve.ts --test ".claude/mods/codex/tests/*.test.ts"`.
  The `codex-adapter-tests` pre-commit hook runs them.
- **Capture before guessing.** Set `OLO_CODEX_HOOK_LOG=<file>` in the environment Codex starts in,
  and the adapter appends every input and answer to that file.
- **What Codex 0.177.3 sends**, from its source (`codex-rs/hooks`, `codex-rs/core/src/tools`):
  - A shell call is `tool_name: "Bash"` with `tool_input.command` set to the command string. An
    edit is `apply_patch` with the patch text in `tool_input.command`.
  - PreToolUse accepts `permissionDecision: "deny"`, a reason, and `additionalContext`. It rejects
    `continue: false`, `stopReason` and `suppressOutput`.
  - On Windows, the shell is `cmd /C` or PowerShell, so a hook command must parse in both.
