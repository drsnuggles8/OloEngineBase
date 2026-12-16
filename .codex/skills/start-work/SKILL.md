---
name: start-work
description: Select and scaffold one or more registry-aware OloEngine tasks in separate git worktrees, then hand them to Codex. Use when asked to start work, choose the next task, or create a task worktree; not to implement work in the current base-repository task.
---

# Start OloEngine Work

Read `.claude/skills/start-work/SKILL.md` from the repository root before doing
any work. It is the authoritative task-selection, registry-sweep, worktree-safety,
and handover procedure. Follow it in full except for the Codex adaptations
below.

## Codex adaptations

- Do not create, link, or delete any Codex state outside the repository.
- Keep `HANDOVER.md` as the cross-agent handover artifact. The guardrails
  line keeps `CLAUDE.md` → *Committing and publishing* (`AGENTS.md` has no such
  heading) and adds "with the manual duties in `AGENTS.md`".
- State near the top of `HANDOVER.md` that the worker runs in Codex. Tell it to
  run task-loop Phase 0's probe as `AGENTS.md` → *Hooks and mods* says: the
  Codex hook adapter must refuse it
  (`docs/agent-rules/codex-hook-adapter.md`). Before handing the task over,
  check that the adapter is installed with
  `node .claude/mods/codex/install.mts --check` from the base checkout. If it
  is not, the worker stops at Phase 0.
- Use Codex recommendations verified against the
  [official GPT-6 guidance](https://developers.openai.com/api/docs/guides/latest-model?model=gpt-6.1-sol)
  on 2026-10-05: `gpt-6.1-sol` is the default, with medium effort for normal,
  well-scoped engine work and high effort for subtle correctness, concurrency,
  architecture or demanding runtime/visual verification. Recommend `gpt-6-astra`
  with high effort for the most demanding whole epics or a demonstrated reasoning
  ceiling; use `gpt-6-luna` with low effort for mechanical, strongly patterned
  work. Higher effort needs task-specific evidence. Recheck official guidance
  when model availability changes, and preserve an explicitly requested model.
  Recommendations do not authorize changing a task's model.
- The source's "fresh Claude session" means a new Codex task rooted at the new
  worktree. Create it only when the user explicitly asked to create task(s).
  Otherwise, stop after writing the handover brief and report the path, branch,
  model recommendation, and exact prompt for the user to use in a new task.
- Opening a separate editor window remains optional user-interface convenience;
  it is not a substitute for the file-based handover.

This task only selects, scaffolds, and hands off work. Do not implement the
chosen task in the base-repository task after the handover is ready.
