# AGENTS.md

The rules for working in this repository are in [CLAUDE.md](CLAUDE.md). Read it first. Do not copy
it into this file: a copy drifts within days.

Two parts of the setup are specific to Claude Code. If you are another agent, replace them yourself:

- **Path-scoped rules.** Claude Code loads each file in [.claude/rules/](.claude/rules/) when it
  touches a file matching that rule's `paths:` frontmatter. Read every rule whose globs match the
  files you are about to change before you change them.
- **Hooks and mods.** Claude Code's hooks and `olo-*` mods do not run in other agents, so do their
  work by hand:
  - **Task-loop Phase 0:** run the worktree check, but skip the `olo-command-guards` probe. Nothing
    can refuse it outside Claude Code, so it proves nothing, and the manual steps below replace the
    mods. Continue to Phase 1.
  - **Gated actions.** Never run a gated action from `CLAUDE.md` → *Committing and publishing*
    without the user's explicit approval for that action. Never use a bare `git push`; always
    `git push -u origin <branch>`. In Claude Code, `olo-command-guards` refuses these; here only you
    do.
  - **pre-commit.** Run `pre-commit run --all-files` at the end of a change and before every push,
    and re-stage what it fixes.
  - **Builds.** Route every build through `.claude/skills/run-oloengine/build-lock.ps1`.
  - **Own binaries only.** Build and run executables only from your own worktree: its `build*/`
    trees and its `bin/` directory, where `OloEditor`, `OloRuntime` and `OloServer` land. Never
    launch another worktree's `build*/` or `bin/` binaries to save a build: a running copy locks
    that worktree's files, so its owner can neither rebuild nor push until your run ends.
  - **Issues.** Give every issue filed from a task worktree the `Not fixed in … because:` line and
    `olo-score` block from [task-loop Phase 1a](docs/process/task-loop.md#1a-bugs-you-find-on-the-way--fix-them-here).
  - **PR evidence.** Before `gh pr create`, check by hand what `olo-evidence` checks in Claude
    Code: each test run the PR cites has its full gtest output, with the RUN lines and the summary.
    No stopped sweep or red negative control may go unreported
    ([claude-code-mods.md](docs/agent-rules/claude-code-mods.md)). For a run the PR relies on from an
    earlier session or another machine, say in the PR body where its result is (log path or CI run
    URL). That is what Claude Code's `OLO_LEDGER_INCOMPLETE` note asks for.

The `/start-work`, `/cleanup-worktree` and `/resume-worktrees` skills live in `.claude/skills/`;
Codex wrappers for them are in `.codex/skills/`. `/orchestrate` (the fleet loop in the base repo) has
none: it drives Claude Code background sessions (`claude --bg`) and its loop tools. The subagents the task loop names (`spec-reviewer`,
`rules-lookup`, `ci-triage`, `live-verifier`) are defined in `.claude/agents/<name>.md`: that body is
the source. A local `.codex/agents/*.toml` is per-user, git-ignored and absent from task worktrees, so
refresh it from the Markdown body rather than trusting it. Everything else applies as written.
