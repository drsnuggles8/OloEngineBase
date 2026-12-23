# AGENTS.md

The rules for working in this repository are in [CLAUDE.md](CLAUDE.md). Read it first. Do not copy
it into this file: a copy drifts within days.

Two parts of the setup are specific to Claude Code. If you are another agent, replace them yourself:

- **Path-scoped rules.** Claude Code loads each file in [.claude/rules/](.claude/rules/) when it
  touches a file matching that rule's `paths:` frontmatter. Read every rule whose globs match the
  files you are about to change before you change them.
- **Hooks and mods.** In **Codex**, the `olo-*` mods' guards and the repo's `.claude/hooks/`
  guards run through the Codex hook adapter, once the machine has it installed and the owner has
  trusted it ([codex-hook-adapter.md](docs/agent-rules/codex-hook-adapter.md)). Other agents have
  neither.
  - **Task-loop Phase 0, in Codex:** run the worktree check, then the probe from the PowerShell
    shell: `'a','b' | Set-Content -NoNewline "$env:TEMP\olo-mod-probe.txt"`. The answer must be a
    refusal that names `olo-command-guards`. If the command runs instead, or fails for another
    reason, no guard runs in this session. Stop and tell the user. The fix is the install and
    trust step in that guide, and only the owner can do the trust step. A refusal that also says
    `olo codex adapter: … could not finish` or `could not load` does not pass either: only the
    fallback text rules answered. Stop and tell the user.
  - **Task-loop Phase 0, in any other agent:** run the worktree check and skip the probe, which
    nothing can refuse there. Then do every duty below by hand.
  - The duties below bind in every agent. Where the adapter runs, it refuses the slips the mods
    refuse in Claude Code; elsewhere only you hold them.
  - **Gated actions.** Never run a gated action from `CLAUDE.md` → *Committing and publishing*
    without the user's explicit approval for that action. Never use a bare `git push`; always
    `git push -u origin <branch>`.
  - **pre-commit.** Run `pre-commit run --all-files` at the end of a change and before every push,
    and re-stage what it fixes. In Codex the adapter also runs it before a push and, minus
    what has not changed since the last clean run, at the end of each turn.
  - **Builds.** Route every build through `.claude/skills/run-oloengine/build-lock.ps1`.
  - **Own binaries only.** Build and run executables only from your own worktree: its `build*/`
    trees and its `bin/` directory, where `OloEditor`, `OloRuntime` and `OloServer` land. Never
    launch another worktree's `build*/` or `bin/` binaries to save a build: a running copy locks
    that worktree's files, so its owner can neither rebuild nor push until your run ends.
  - **Issues.** Give every issue filed from a task worktree the `Not fixed in … because:` line and
    `olo-score` block from [task-loop Phase 1a](docs/process/task-loop.md#1a-bugs-you-find-on-the-way--fix-them-here).
  - **PR evidence.** Before `gh pr create`, check by hand what `olo-evidence` checks in Claude
    Code, even where the adapter runs: in Codex it records a long build or test run only when the
    run is redirected to a log, because Codex reports nothing back for a call that outlasts the
    shell's yield. A
    renderer PR from Codex also names in its body the evidence PNG it looked at, because Codex
    cannot record an image view. Check that
    each test run the PR cites has its full gtest output, with the RUN lines and the summary.
    No stopped sweep or red negative control may go unreported
    ([claude-code-mods.md](docs/agent-rules/claude-code-mods.md)). For a run the PR relies on from an
    earlier session or another machine, say in the PR body where its result is (log path or CI run
    URL). That is what Claude Code's `OLO_LEDGER_INCOMPLETE` note asks for.

## Staged workers in Codex and Antigravity

Follow [the stage table](docs/process/task-loop.md#the-stages) and the one goal supplied by
`fleet.py launch <slug> --stage A|B|C|D --provider codex|agy`. Check the worktree in every
session. Codex requires the [trusted hook adapter](docs/agent-rules/codex-hook-adapter.md)
and the probe above. Antigravity skips the probe and performs the duties above by hand.

- A reads `HANDOVER.md`, implements, verifies and commits locally. Record the head, commands,
  logs, matrix, bugs and holds in `STATE.md`.
- B reviews the specified commit on a different provider from A; only when every other provider is
  over its quota line or not installed, a fresh session on A's provider reviews, and its findings
  open with the line that says so. Codex runs read-only,
  Antigravity uses plan mode and Claude gets read tools only. Return findings as the final answer. Fleet publishes
  `FINDINGS.md` after a successful exit. B writes neither handoff file.
- C starts fresh on A's provider, checks the reviewed head, addresses the findings and opens
  the PR with the full matrix and both bug sections. D reads `STATE.md` first and handles one
  supplied event (`--event` on manual launch). Classify red CI before editing.
- Before a C or D push, review this session's fixes against `REVIEW.md` and the PR's review
  categories, then have another model family review the diff read-only (`fleet.py fix-reviewer`
  picks one under its quota line and runs it). Fix valid findings,
  rerun affected tests and record both reviews in `STATE.md` and `fleet.py ledger <slug> --fix-review`.
  Push once when called for. A pre-PR GPU round commits locally.

On the owner's PC, open no visible window (console or app) unless the task is a live or visual
check the owner asked for: tests and helper launches run hidden (`CREATE_NO_WINDOW`,
`-WindowStyle Hidden`). GPU runs there go through `fleet.py gpu claim`
([task-loop 2c](docs/process/task-loop.md#2c-claim-the-gpu-box-before-you-measure-on-it)), and a
timing run starts with `fleet.py gpu start`: it freezes other worktrees' builds and can take 8 minutes,
so let the call run to its exit code before you measure.

A, C and D write their goal's unique handoff ID only with the terminal status. Leave CI and
CodeRabbit to the watcher. Never request a review or resolve threads on the orchestrator's behalf.

The `/start-work`, `/cleanup-worktree` and `/resume-worktrees` skills live in `.claude/skills/`;
Codex wrappers for them are in `.codex/skills/`. `/orchestrate` (the fleet loop in the base repo) has
none: it drives Claude Code background sessions (`claude --bg`) and its loop tools. The subagents the task loop names (`spec-reviewer`,
`rules-lookup`, `ci-triage`, `live-verifier`) are defined in `.claude/agents/<name>.md`: that body is
the source. A local `.codex/agents/*.toml` is per-user, git-ignored and absent from task worktrees, so
refresh it from the Markdown body rather than trusting it. Everything else applies as written.
