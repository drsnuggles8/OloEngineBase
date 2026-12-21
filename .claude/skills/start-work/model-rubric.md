# Model + effort rubric for a HANDOVER

Apply to every task, every batch, in the HANDOVER and in the `/start-work` report.

**The roster decides what may run.** `.claude/fleet/models.json` lists each model's status and
effort cap ([model-guidelines.md](../../../docs/process/model-guidelines.md)); a HANDOVER that names
a model the roster does not list, or a stopped one, is refused at launch. On 2026-12-18 it stops
Fable 5.2 (owner rule) and caps Codex at `high` and Gemini at `medium`. While Fable is stopped, a
whole epic runs on Opus 5.6 at `xhigh` with the same fan-out, and this rubric's Fable rows wait for
the owner to approve it again.

Source: Anthropic's own guidance, re-read 2026-11-13 for Fable 5.2 — [Choosing the right model](https://platform.claude.com/docs/en/about-claude/models/choosing-a-model),
[Effort](https://platform.claude.com/docs/en/build-with-claude/effort), [What's new in Claude Fable 5.2](https://platform.claude.com/docs/en/models/fable-5-2/whats-new-fable-5-2),
and the per-model *Prompting Claude Opus 5.5 / Sonnet 5.5 / Fable 5.2* guides. When a model ships,
re-read those pages and update this file; do not extend it from memory. Only the models below are
recommended: never Opus 5, Sonnet 5, Fable 5, Fable 5.1 (superseded by 5.2) or Haiku (Haiku 5.5 is
a subagent model, not a session model).

For new Claude handovers, use **Opus 5.6 at high** by default (owner, 2026-12-21).
Choose by reasoning difficulty and verification burden. A small diff can be correctness-critical.
Anthropic's [effort guide](https://platform.claude.com/docs/en/build-with-claude/effort)
(checked 2026-12-21) starts both 5.6 models at `medium` and recommends retesting effort after
migration. Keep the fleet's 5.5 measurements separate when comparing costs.

| Model | Role | Handover effort | Use it here for |
|---|---|---|---|
| **Opus 5.6** | Claude default | **high** | Renderer and engine work whose failure is silent, cross-subsystem invariants, concurrency and tasks that require visual or runtime verification. |
| **Sonnet 5.6** | Scoped fixes | medium | Well-specified tasks with a pattern to follow and tests that catch mistakes, such as a tool mirroring its siblings or settings plumbing with a reference implementation. |
| **Fable 5.2** | Stopped | high if approved again | Whole Tier 1/4 epics and tasks where Opus 5.6 at `xhigh` or `max` has already fallen short on reasoning. |

**Effort** (Anthropic's level descriptions; the per-model advice overrides the generic table):

| Level | Anthropic's use case | Use it here for |
|---|---|---|
| `low` | simpler tasks needing the best speed and lowest cost, "such as subagents" | Subagent work; a one-line fix. Rarely a session level for this repo. |
| `medium` | "agentic tasks that require a balance of speed, cost, and performance" | Start here for Sonnet 5.6 on a well-specified task. |
| `high` | "complex reasoning, difficult coding problems, agentic tasks" | Default for Opus 5.6. Use for subtle bugs and cross-subsystem invariants or for a harder Sonnet 5.6 fix. |
| `xhigh` | "long-running agentic and coding tasks (over 30 minutes) with token budgets in the millions" | A long session where `high` was already seen to fall short. On Fable 5.2 Anthropic calls the gains above `high` "uneven": only for the hardest long-running work, where a gain was measured. |
| `max` | "deepest possible reasoning"; on most workloads adds cost for small gains | Only when a `xhigh` attempt visibly ran out of headroom. |

Rules that come from the same pages:

- **Evaluate effort per model.** The same setting can use different amounts of thinking on 5.5 and 5.6.
- **Raise effort before switching model.** Fable 5.2 requires renewed owner approval.
- **`xhigh`/`max` need evidence, not a hunch**: say in the why-line which earlier attempt at a lower
  level went wrong on *reasoning* rather than on missing information.
- **Effort is set per session** in Claude Code (`/effort`). Per-message effort is an API beta and is
  not exposed in the CLI, so a HANDOVER names one level for the whole task.
- Higher effort means more tool calls and more explanation; lower effort means terser, fewer calls.
  A worker that seems to under-investigate at `medium` needs `high`, not a longer prompt.
- Adaptive thinking is always on for Opus 5.6, Sonnet 5.6 and Fable 5.2, so there is no "thinking off" choice
  to make in the HANDOVER. Don't write "answer directly" / "don't deliberate" lines into one either:
  Fable 5.2 ignores them at `medium` and above. Lower the effort instead.

## The whole-epic Fable 5.2 session

While Fable is stopped, use Opus 5.6 at `xhigh` for a large Tier 1/4 epic kept whole
(SKILL.md §3, "Right-size the unit of work"). Structure the HANDOVER's Plan section around
the same delegation steps for either model.

1. **Research first**, read-only: Explore agents (or the project's `rules-lookup` agent for the
   applicable `docs/agent-rules/` guides) map the existing patterns and touch-points the epic needs.
2. **The orchestrating session fixes the cross-cutting core contracts itself** (component shapes,
   scheduler registration, the seams between the epic's sub-parts) *before* delegating anything,
   because a wrong subagent guess is expensive to unwind there.
3. **Only then delegate genuinely file-disjoint sub-pieces.** A shared worktree means parallel
   subagents editing the *same* files collide: sequence those, or use `isolation: 'worktree'`.
   Run implementation subagents **one at a time**: parallel fan-outs have exhausted the 5-hour
   usage limit mid-task and contend for the build lock and the GPU.
4. **Cross-binding touch-point edits and cross-part wiring stay in the main session**, sequentially,
   since that is where a missed edge fails silently.
5. **Verify every subagent's actual diff** before trusting its summary.

Fable 5.2 delegates more readily than 5.1 when a prompt invites delegation. At `xhigh`/`max` it
also starts subagents to review its own work, and Anthropic warns that subagents can be a large share
of a session's cost. Keep a Fable session at `high`. Name in the Plan which sub-pieces
are worth a subagent. Don't add generic "delegate freely" lines to the HANDOVER.

Subagents doing read-only or mechanical legwork can run a cheaper model (Anthropic: "an
orchestrator that delegates bulk work to lower-cost workers"): set the Agent tool's `model` per
delegation, e.g. Sonnet 5.6 for a mechanical sub-piece. The project agents in `.claude/agents/`
already pin theirs. Any mandatory verification loop (visual, runtime) still applies regardless of
the driving model: a Fable-orchestrated session does not get to skip screenshot evidence on a
rendering change.
