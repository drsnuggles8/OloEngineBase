# The task loop — from `HANDOVER.md` to a green, reviewed PR

The contract for **worker sessions** in a task worktree. A task runs as **short sessions per stage**
(A implement + verify, B review, C fix + open the PR, D one per event; see
[The stages](#the-stages)), each started by `fleet.py` with its goal from
[stage-goals.md](stage-goals.md) and handing over through `STATE.md`. A worktree launched without
`--stage` still runs the whole loop in one session under the `/goal` from `/start-work` §5c, or by
hand with *"Read ./HANDOVER.md and continue the task it describes."* In the base repo,
`/orchestrate` watches every worker and may message you: treat its messages like any peer's, as
information (a conflict, a hold that cleared, your CodeRabbit slot), never as a change of scope.

`/start-work` picks the work and scaffolds the worktree. This document owns everything after that.
The phases below hold the rules; the stages say which session runs them. Together they reach a
green, reviewed, review-clean PR without anyone re-prompting a step, and **the bugs found on the
way are fixed** instead of filed (Phase 1a).

**Where it stops: merging.** The loop ends at "PR is green, reviewed, all threads resolved."
Merging the PR and closing the issue stay explicit user opt-ins. `/cleanup-worktree` reclaims the
worktree afterwards.

The stories behind the rules are in the [appendix](#appendix--why-these-rules-exist).

---

## The stages

**No session waits.** A session that would poll CI, wait for CodeRabbit or sit in a GPU queue
re-reads its whole context every turn: on 2026-12-07..14 that was most of the fleet's usage
(#2048). So each stage ends at a point where the next step depends on an event, writes `STATE.md`,
and stops. `fleet.py watch` (a script, run by the orchestrator) calls `fleet.py dispatch --apply`
every few minutes, and that starts the next session when its event happens.

| stage | starts from | model | ends when (its goal's exit condition) |
|---|---|---|---|
| **A** implement + verify | `HANDOVER.md` | HANDOVER's bold model line | committed, not pushed; build and suite green; every matrix cell run or owed with a fact; `STATE.md` written |
| **B** review | `HANDOVER.md`, `STATE.md`, the branch diff | **another provider than A** (Claude work → agy; Codex or agy work → Claude; Codex reviews nothing until the owner renews its subscription, 2026-12-25; the engine foundation work → Codex by hand, `fleet.py launch <slug> --stage B --provider codex`), read-only; when every other one is over its line or not installed, a **fresh session on A's provider** (owner, 2026-12-18), never the implementer's | its answer, the findings file, is in `FINDINGS.md`; a same-provider review opens it with the line that says so (fleet.py adds the line when the reviewer left it out, and holds the review back from FINDINGS.md and C until it can) |
| **C** fix + open the PR | `STATE.md`, `FINDINGS.md` | a **fresh** session, never a resumed A; A's provider and model | findings fixed or dismissed, the touched tests green, the fix diff reviewed before the push (5c), pushed, PR open with the full body |
| **D** one event | `STATE.md` + the event in its goal | short; the provider `STATE.md`'s `provider:` names, else the last hand `launch --provider` of A, C or D, else A's; A's while the named one is over its quota line or not installed | Handle the event and review any fix diff yourself and with another model (5c). For a GPU round before the PR exists, commit without pushing. Otherwise push fixes once and keep the PR body current. |

Every model comes from the roster, `.claude/fleet/models.json`
([model-guidelines.md](model-guidelines.md)): the providers' defaults, agy's fix and review models,
B's provider order and each model's effort cap. On agy, A, C and D default to Gemini Neon at medium.
A Gemini model (agy) runs at effort medium at
most and Codex at high, review fallback included: a higher effort in the model id or from
`HANDOVER.md`, `--model`, `--effort` or `STATE.md` is lowered to the cap at launch, with a printed
note (owner, 2026-12-18); a Claude or Codex launch with no effort gets the roster's default. A
model the roster does not list, or a stopped one, is refused; a trial model runs only when named
by hand, so an automatic stage does not inherit one from A.

Which rules each stage runs:

| phase below | stage |
|---|---|
| How turns end | every stage, with the stage's exit condition in place of the Phase 6 gate |
| 0 orient, worktree check, mod probe | every stage. Only A reads the KESTREL design documents; B, C and D read what `STATE.md` names |
| 1 implement | A |
| 1a bugs found on the way | A, C and D: a bug found while fixing is fixed there |
| 2 build, 2a matrix, 2b live editor | A; C and D re-run what their changes touch |
| 2c GPU claim | the stage that needs the box queues the claim without `--wait`, writes `holds: gpu` and stops; the dispatcher starts a D session when the ledger grants it |
| 3 `/code-review` + spec-reviewer | B (another provider runs the same review against [REVIEW.md](../../REVIEW.md) and the spec); C folds the findings in; C and D review their own fix diff before the push, themselves and by another model (5c), which is Phase 6 item 4 for their commits |
| 4 commit, push, PR body | C; the staging and commit rules bind every committing stage |
| 5a complete picture | the dispatcher: a red-CI round starts only once every check is terminal |
| 5b classify failures | D (red CI); infrastructure re-runs stay with `fleet.py ci rerun-infra`, and an all-cancelled picture is reported, not given a D |
| 5c batch, push once | C and D: one push per round, after the review of the fix diff (5c) |
| 5d CI mechanics, conflicts | D (conflict); the `ci-full-checks` label goes on in C |
| 5e review threads | D (CodeRabbit round) |
| 6 exit gate | items 1–3 are the dispatcher's and `fleet.py status`'s; items 4–7 are C's and every D's. When items 1–3 hold, no other event is pending and `STATE.md` holds for no GPU claim, the dispatcher starts a closing D (`gate` event) that confirms 4–7 and sets `next: done` |
| 7 close the loop, lessons | C (repo edits); the last D (memory, report) |

### `STATE.md`

Git-ignored, at the worktree root. The **header** is `key: value` lines before the first `## `
heading; `fleet.py dispatch` reads only these, so they are exact:

```markdown
# STATE: <slug> (#<issue>)

stage: A | B | C | D        the stage that wrote it last
status: done | working | blocked
next: B | C | D | done      what the dispatcher starts next (D: on the next event)
head: <full sha>            the commit this state describes (pushed from C on)
handoff: <id>               copy from this launch's goal only when handing over
pr: <number>                from stage C on
holds: none | gpu pc <kind> | after-pr <N> | <a person's decision>
provider: claude | codex | agy    the provider stage D runs on (optional; the stage table's D row says what applies without it)
effort: low | medium | high | xhigh    optional override for A, C and D

## Build and test commands
## Verification matrix — run / owed
## Bugs found          (fix commit sha, or issue # with its Phase 1a reason)
## Findings            (B's, each fixed in <sha> or dismissed: <reason>)
## Gates still owed    (Phase 6 items not yet true, and why)
## Notes for the next stage
```

`fleet.py state <slug>` prints and checks the header. Each A, C and D launch puts a unique
`handoff:` ID in its goal and ledger row. Write that ID only in the final update, for example
`fleet.py state <slug> --set stage=C status=done next=D head=HEAD pr=2050 handoff=<id>`.
For a blocker, record the reason under *Notes* and write the same run's ID with `status: blocked`.
Leave the ID unchanged during operator edits and working checkpoints. An idle worker stays live
until its stage, ID and terminal status match. Older launches without IDs still use the file
stamp or modification time.

Use `fleet.py state <slug> --set effort=medium` to change the effort for future A, C and D
launches by hand or by the watcher. An explicit `launch --effort` wins for that launch.
Otherwise the header overrides both A's recorded effort and the recommendation in `HANDOVER.md`.
Clear it with `--set effort=` to restore the usual defaults. B ignores the override.
Earlier ledger rows keep the effort each run used.

The dispatcher reports a blocked or interrupted stage to the orchestrator. An exited worker
that left an earlier ID behind counts as interrupted even if an operator updated the provider.
A relaunch is `launch <slug> --stage X`. A D
relaunch passes the original `--event`; `--event` on stage A, B or C appends a
`Message from the orchestrator:` section after the stage body for every provider (for example, an
owner decision clearing a blocker), and `--event` without `--stage`, with empty text, or repeated is refused.
An A relaunch is allowed into the worktree its
interrupted A left dirty: the new A keeps those edits. A hand-launched C is refused until a B run for
`STATE.md`'s head wrote findings, and is keyed on that head. Stage B writes no `STATE.md`: it cannot write
at all, so the dispatcher marks it done after a successful exit with nonempty findings and starts C. That mark moves
only `next:` when the newest run was not B (a GPU round D handed back to B for a head whose findings
exist), so a C deferred for quota does not make that D read as one that never wrote `STATE.md`.
Each B or C goal uses `{head}` for the commit recorded for that run. Automatic B and all C runs
use the head in `STATE.md`. The dispatcher reports a different checkout and routes neither stage.
A manual B reviews the checked-out head even when the handoff names an older commit.
C's launch puts that head's findings back into `FINDINGS.md` from its B run's own file, since a
later B for another head may have overwritten the shared file.

### Evidence across sessions

`olo-evidence` keeps its record per branch, not per session, so stage C's `gh pr create` passes on
stage A's build and test runs. In Claude Code a background shell completion notification freezes
the outcome from the log before the temporary file disappears. If the notification never arrives
or the log is unreadable, a different filter cannot establish that run's outcome. Codex needs a
durable redirected log for long calls. **Stage A runs its final build and suite in the
foreground, or redirects them to a log inside the build tree** (the Phase 2 snippet does). A stage
refused for an earlier stage's run re-runs that same command (the refusal names it) the same way;
only when that is impossible does it end the gh command with `# OLO_LEDGER_INCOMPLETE` and cite
`STATE.md`'s evidence in the PR body.

The other `olo-*` mods hold no per-session state that a later stage trips on: `olo-read-gates`
asks a fresh session to read a guide once before its first edit of a shader, test or component,
and `olo-output-truth`, `olo-known-traps` and `olo-context-saver` only de-duplicate within a
session. One thing does not carry over, by design: an owner approval (`# OLO_USER_APPROVED`) is
for the session it was given in, so a later stage asks again.

### Launching and the watcher

    python .claude/scripts/fleet.py launch <slug> --stage A        # the orchestrator, under its capacity rule
    python .claude/scripts/fleet.py dispatch                      # what would start now, per worktree (changes nothing)
    python .claude/scripts/fleet.py watch                         # dispatch --apply every 5 min
    python .claude/scripts/fleet.py ledger <slug>                 # the per-PR ledger
    python .claude/scripts/fleet.py usage                         # the three providers' quota meters

Whole-loop and staged launches check live workers, pending launches and current holds under
the same dispatch lock. A hold saved first prevents launch until cleared. A hold saved after
admission applies to future launches and does not stop that worker. A manual stage persists
finished predecessors before a new handoff can replace theirs. A launch leaves
`<git-common-dir>/olo-fleet/runs/<slug>.launching.json` until the ledger records the worker.
If interrupted, both launch routes stop for reconciliation. Check the marker's log, event and
handoff against the ledger, live sessions, processes and worktree. Pause dispatch before recovery.
If the run is recorded, remove only its leftover marker. Otherwise confirm the worker is gone
and inspect its work before archiving the marker and logs and deciding whether to relaunch.
Never retry while an unrecorded worker might still run.

The B runner writes a unique success marker only on exit zero. A partial file alone never
advances C. When a review predates the marker requirement, dispatch requests a fresh B for
that head. If that attempt fails, inspect the log before relaunching B.

The dispatcher launches B after A on another provider (a hand-run `launch --stage B --provider`
naming A's is refused). When every other provider is over its quota line (Claude also over the
review line) or not installed, B runs as a fresh session on A's provider instead of deferring,
while that one is installed and under its quota line (owner, 2026-12-18): its goal names what was
passed over and why, its findings file opens with `Cross-provider review replaced: ...`, and its
ledger run carries `review_replaced`. Stage C copies that line into the PR body's review guide. C once the B run for the current head has written its findings
(copied to `FINDINGS.md`; a `next: C` at a head no review wrote findings for, after a GPU round
committed, starts B for that head first), and one D per **new** event. A worktree whose `STATE.md`
names a PR the fleet view does not have open (a view read before the PR opened), or another PR
than the one the view shows for the branch (a replacement PR), is reported, not decided on that view:

- a CodeRabbit review on the PR while threads are open;
- architecture findings in the text of a CodeRabbit review: they open no thread, so look for them in the review
  bodies and answer them in one PR comment;
- a CodeRabbit answer that leaves its thread open: it has the last word on an unresolved thread,
  after someone else's reply, since the newest `review` or `reply` round started. A hand-run
  `--event` round does not move that floor, since its goal may be about something else. These
  answers are not reviews, so the review event never sees them;
- red CI, once every check is terminal and at least one check failed rather than being cancelled.
  A picture where every red check is `CANCELLED` starts no session: a cancel needs no code, so
  `dispatch` reports it with the `gh run rerun --failed <run>` lines for a person or the
  orchestrator. `ci rerun-infra` does not see cancels, because it reads failed logs;
- a merge conflict;
- a GPU claim granted to a worktree whose `STATE.md` holds for it, inside the claim's window and,
  for a timing claim, once no build runs that `gpu start` could not freeze. A claim whose
  window ran out first, or that holds as another kind than `holds:` names, is reported;
- once nothing else is pending and `STATE.md` holds for no GPU claim, the machine half of the
  Phase 6 gate (MERGEABLE, every check `SUCCESS`, no open thread). That closing D confirms items
  4–7 and runs Phase 7. Dispatch checks items 1–3 live before launching it. D checks them
  again immediately before setting `next: done`. If they no longer hold, keep `next: D`.
  After two consecutive closing attempts at one head, dispatch reports the deferral for inspection.
  Other events can still launch D.

Several events at once go to one D session (5c: one push), up to about 1500 characters of event
text: a GPU grant always goes, and an event that does not fit stays unhandled and gets the next
round. **Every goal fits Claude Code's 4000-character `/goal` limit.** A launch whose goal is longer
is refused before any session starts (a GPU round's grant goes back to the queue), and a launched
Claude session whose transcript shows its `/goal` refused is reported `NEEDS A LOOK`: by the launch
(exit 6), which waits for the transcript's answer, or by the dispatcher's next pass when the answer
came later (after a startup dialog). It runs idle until stopped. The length is counted as Claude
Code counts it, in UTF-16 units. Long instructions belong in this document, with the event naming the
section, as a GPU round's does ([The GPU grant round](#the-gpu-grant-round)). On 2026-12-18/19 a
6450-character grant goal was refused four times and each round sat idle under its grant.
**While dispatch is active, operators
must use `fleet.py state <slug> --set status=blocked` or the corresponding `--set` for other
header changes.** It takes the same `dispatch.lock` as the B-to-C advance and launch. An edit
that gets the lock second takes effect after the pass and cannot cancel a session already started.
Pause dispatch for direct file edits. The dispatcher prepares the B-to-C header and C's findings
in temporary files. It checks the `STATE.md` stamp just before replacing each file and checks it
after preparation for other automatic launches too. A detected change defers the launch and leaves
the event unhandled. A direct edit after the last check can still be overwritten by the advance
or arrive too late to prevent the launch.

A stage session that handed over `status: done` and sits idle
is stopped (`claude stop`) when its run is closed, so finished D sessions do not pile up beside the
next one; one that handed over `blocked` is left for the person to attach to, and reported. It never launches twice for the same
event, into a worktree with a live session or a hold, past the Claude capacity cap, or on a
provider whose meter is over 90 % of its five-hour or 95 % of its weekly quota. Each launch is a row
in the ledger (model, effort, wall hours, tokens, quota moved), which is how the staged loop's cost
is measured against the single session's. `dispatch` without `--apply` changes nothing: it closes
no run in the ledger and writes no `FINDINGS.md`.

## How turns end

This session runs unattended. It normally runs under the `/goal` from `/start-work` §5c, whose
evaluator starts another turn when one ends early; without a goal, a message with no tool call ends
the work until someone notices. Either way, do not end a turn in any of these four ways while work
the task owes is still open:

1. a summary of what was done that closes by announcing the next step, with no tool call;
2. an offer to carry on "unless you'd prefer otherwise";
3. a list of decisions for the user when, by your own account, none of them blocks the rest;
4. stopping to report because the turn has been long or a milestone is done.

Status notes and recommendations are welcome: put them in the same message as your next tool call
and carry on with whatever does not depend on an answer. The stops that are wanted: nothing can move
without the user; the next step is a gated action (see `CLAUDE.md` → *Committing and publishing*);
the Phase 6 exit gate has passed; or, in a stage session, the stage's exit condition holds and
`STATE.md` says so. A stage that would otherwise wait for CI, CodeRabbit or the GPU stops there:
the dispatcher starts the next session when the event comes.

## Phase 0 — Orient

Read `HANDOVER.md`. `CLAUDE.md` is already in context (re-read only its *Definition of done* if it
has been compacted away). The `docs/agent-rules/` guides for the files you touch load on their own
through `.claude/rules/`; for a symptom or a subsystem without a rule, ask the `rules-lookup` agent
rather than reading [agent-rules/README.md](../agent-rules/README.md) whole. The model and effort
`HANDOVER.md` recommends are set at kickoff.

**KESTREL gameplay task**, as the
[agent guide](../../OloEditor/KestrelProject/docs/AGENT_GUIDE.md#when-this-guide-applies) classifies
it (a *Design context* section that is not one of its one-line forms; a KESTREL task whose handover
lacks the section is classified first): read the guide and the design documents its *What to read*
list names, and complete *Design context*. Any other task, engine-only and mechanical doc edits
included, leaves the game-design documents unopened (a mechanical doc edit opens only the files it
changes) and owes no *Design validation* section.

Confirm you are in the worktree, not the base repo, and that the guards are live:

```bash
git rev-parse --path-format=absolute --git-common-dir --show-toplevel
```

If `--show-toplevel` equals the base repo, **stop**: you would put branch work on `master`.

Then prove the `olo-*` mods are loaded with their positive control, from the PowerShell tool:
`'a','b' | Set-Content -NoNewline "$env:TEMP\olo-mod-probe.txt"`. `olo-command-guards` must
**refuse** it. If the command runs instead, the mods are not installed on this machine and nothing
refuses a bare push or backs the PR gate: stop and tell the user (install steps:
[claude-code-mods.md](../agent-rules/claude-code-mods.md#installing-them)). The mods also run inside
subagents.

**Codex** runs the same guards through the Codex hook adapter
([codex-hook-adapter.md](../agent-rules/codex-hook-adapter.md)). It runs the same probe, and the
probe must be refused there too ([AGENTS.md](../../AGENTS.md) → *Hooks and mods*). **Another
agent** cannot load them: skip the probe and do the manual equivalents in AGENTS.md for the rest
of the loop. The worktree check above applies everywhere.

## Phase 1 — Implement

Work the plan in `HANDOVER.md`, covering its **full** scope. If the plan is wrong, say so and adapt;
the handover is a brief, not a spec. If the task is already done, stop and report that instead of
manufacturing work.

Honour the *Definition of done* cross-binding checks as you go: an ECS component change has
touch-points the pre-commit hook cannot catch.

### 1a. Bugs you find on the way — fix them here

**A bug you find while working is fixed in this worktree, on this branch.** You have just proven it,
you have the context loaded, and you have a build and a verification setup running. Filing it
instead costs a future session all of that from cold. The measured pattern before this rule was
several issues a day, each opening with "Found while verifying #N", many of them a one-line fix.

The fix goes in **its own commit** (`fix(<scope>): …`, not folded into the task's commits) with
its own test or evidence, sized like the neighbouring tests, and it is listed in the PR body under
*Found and fixed* (Phase 4). It goes through the same verification matrix as the task where it
reaches a rendering path.

**File an issue instead only when one of these is true**, and name which:

| reason | what it means |
|---|---|
| **needs a decision** | the fix needs a design, scope or trade-off call from the user |
| **needs access** | hardware, an asset, a licensed SDK or a credential this session does not have |
| **too big** | the fix is larger than the task itself, or is a redesign of another subsystem |
| **owned elsewhere** | a sibling worktree (`HANDOVER.md` registry snapshot, `git worktree list`) is changing those files |

"It widens the diff", "it is out of scope", "it is a different subsystem" and "it needs its own
verification" are not reasons. They describe the fix, not something that blocks it.

A filed issue carries, in its body:

```markdown
Found while working on #<task issue> (or the task's source, for a non-issue task).
Not fixed in #<PR> because: <needs a decision | needs access | too big | owned elsewhere> — <the fact>.
```

Before the PR exists, write the branch name in place of `#<PR>`. Add an `olo-score` block ([issue-scoring.md §5](issue-scoring.md), scored against the §4
anchors, with its `areas:`): `gh issue create --body` bypasses the issue templates, and an unscored
issue is invisible to `/start-work`. Score Fun honestly and never write `fun_by: user`: the Pull-override is the user's
(issue-scoring.md §3.4), and `olo-command-guards` refuses it. For **owned elsewhere**, also message the owning session if it is live
(`ListAgents`, then `SendMessage`) so the fix lands there instead of waiting in the backlog.

A partial fix is still a fix: make the part you can, commit it, and file only the remainder with the
reason the remainder is blocked.

## Phase 2 — Verify locally, before anyone else sees it

Build and run the suite via the `run-oloengine` skill.

**Trust the build's own exit code and its log, nothing else.** Every build goes through
`build-lock.ps1` (a `PreToolUse` hook blocks one that does not), and the lock returns the status of
the **last** command in its `-Command`: a pipe, a `Select-Object -First N` (which also stops the
build early) or a trailing statement replaces ninja's status. Keep the build the only command,
redirect to a file inside the git-ignored build tree (not `/tmp`, which Git Bash and Python resolve
differently), then check the status, the log and the artifact:

```bash
log=build-cached/olo-build.log
pwsh -NoProfile -File .claude/skills/run-oloengine/build-lock.ps1 -Command \
  'cmake --build build-cached --target OloEngine-Tests --config Debug --parallel 6' > "$log" 2>&1
status=$?
if [ $status -ne 0 ] || grep -q "build stopped" "$log"; then
    echo "BUILD FAILED (exit $status)"; grep -E "error:|build stopped" "$log" | head -20; exit 1
fi
test -f build-cached/OloEngine/tests/Debug/OloEngine-Tests.exe || { echo "no artifact despite exit 0"; exit 1; }
```

`olo-output-truth` reads the log behind a background build's exit code and flags a failure too.

A new or renamed test `.cpp` needs its `// OLO_TEST_LAYER:` classification, or pre-commit blocks
the commit.

### 2a. The verification matrix — run every cell, or give a fact for the one you didn't

**A change with more than one execution path is verified on every path a user can reach it
through.** `HANDOVER.md` names the axes (`/start-work` §5a); if it does not, derive them and say so.

| subsystem | always a cell | additionally, when the change reaches it |
|---|---|---|
| renderer / anything visual | `{OpenGL, Vulkan}` × `{Forward, Forward+, Deferred}` | MSAA on/off; upscale mode; a non-native resolution |
| serialization | `{scene YAML, asset pack, save-game}` | a prior on-disk version, if the change is versioned |
| scripting | `{C#, Lua}` | — |
| physics | `{Box2D 2D, Jolt 3D}` | — |
| assets | `{loose, cooked}` | — |

A second-column axis is a cell only if the change can reach it, and that is decided once, in the
HANDOVER, with the reason written down: "MSAA: not a cell, this pass runs after the resolve" is a
decision; leaving MSAA unmentioned is not.

A cell is evidenced in one of two ways, fixed by the cell:

- **Artefact-backed**: a headless evidence test captured it, so the proof is the test name and the
  file it wrote, named after the cell: `<Feature>_<Backend>_<Path>[_<Angle>].png`, with
  `<Feature>Off_…` as the A/B control. The file stays in its git-ignored output directory; the matrix
  row cites its name and the measurement taken from it, and a reviewer regenerates it by running the
  test. Never commit it ([generated-evidence-stays-out-of-git.md](../agent-rules/generated-evidence-stays-out-of-git.md)).
  An unrun cell is then a row with no test and no measurement.
- **Live-only**: no test can produce it, so the proof is a measurement plus a log check from a real
  editor session. **A Vulkan cell is artefact-backed when its scene suite runs in the
  `OloEngine-Tests --olo-rhi=vulkan` process** (a windowless `VulkanContext`; the ported suites
  override `RunsInVulkanProcess()`, and CI's lavapipe job runs the ones in
  `OloEngine/tests/vulkan_scene_filter.txt`), and live-only otherwise, with the reason the suite
  is not ported. The present, the ImGui overlay and window behaviour stay live-only
  ([testing-architecture.md](../agent-rules/testing-architecture.md) rule 13).

The PR body carries the matrix, one row per cell, both kinds (Phase 6, item 5). An abbreviated
table says so above itself.

### 2b. Live-editor verification

CPU or contract tests are not sufficient for a visual change. Capture from several angles and **look
at the images**: an assertion that passes on an empty frame is the normal failure here.

**A new look goes to the owner before the full tests.** As soon as the change can be seen, take a first
picture or short film, save it where the owner looks at pictures, and tell the orchestrator or the owner.
Go on working, but run the long suites and the full matrix after that first look: a rejected look makes them worthless.

The `run-oloengine` skill's `attach` action starts the editor with the MCP server; `olo_screenshot`,
`olo_camera_*`, `olo_render_capture_target` and `olo_shader_errors` inspect the real frame. Write
access needs both `OLO_MCP_AUTOSTART=1` and `OLO_MCP_ALLOW_WRITES=1` set *before* launch.

- **Vulkan needs `-Rhi vulkan`**, and `[RHI] Backend: Vulkan (source: --rhi flag)` in
  `OloEditor/OloEngine.log` is the only proof it took. A Vulkan pass-suite test passing is not this.
- **`attach -Rhi vulkan` can time out and still succeed** on a cold shader cache: check for a live
  `OloEditor` process and poll `%TEMP%\oloengine-mcp-<port>.json` before relaunching.
- **`olo_shader_errors` answers `notInitialized` in a Debug Vulkan editor** (the shader debugger is
  GL-only) and `unavailableInThisBuild` in Release. Grep the log for `[error]` and `VUID`.
- **Prefer a measured A/B to an eyeball.** `olo_render_toggle_pass` flips a feature in place;
  diff the two frames. "61 000 pixels differ, max delta 89/255" is a result; "looks the same" is not.
- **Attribute a failure in a pass you touched.** Shaders are runtime assets: restore the base
  commit's copy and re-run, no rebuild. For C++, build a probe with the suspect line reverted.
- **Something judged in motion is a film, not a loop of screenshots**: write a plan and run
  [film.py](../guides/play-and-film.md). `check` needs no GPU and no claim, so run it before you
  queue one. `run` is the windowless film on both backends, `live` the same poses in the editor.
- Before concluding "it drew nothing", read
  [live-verification-noise-floor.md](../agent-rules/live-verification-noise-floor.md): an iconified
  editor answers every read tool with a stale frame.

**Delegate the capture work to the `live-verifier` agent**, one cell or one A/B per call: say the
backend, render path, scene, camera poses and the toggle to measure. Screenshots are the most
context-hungry thing this loop does, and the agent keeps them out of your context. It returns the
measurements, the PNG paths, the backend proof line and the log's error/`VUID` counts. You still
**open the one or two PNGs that decide the cell yourself**: a pixel count cannot settle whether a
frame looks right. One live-verifier at a time: the editor and the GPU are shared.

### 2c. Claim the GPU box before you measure on it

**First decide where the run executes.** There are two GPU machines, and only one has a ledger:

- **The owner's PC** (this machine, the RTX 4090; "the GPU box" below). The owner games and works
  on it, so it has a ledger, a queue and the 23:00-08:00 timing rule. Claim it with `--on pc`.
- **The olo-ci server** (the self-hosted Radeon runners, reached by dispatching a workflow such as
  `gpu-conformance-amd.yml`). Nobody sits at it, and the 23:00 rule does **not** apply to it.
  `gpu claim --on server` records nothing and prints the server's rules: dispatch the run **now**,
  in the daytime too, once no other GPU job runs on the server (`gh run list --status in_progress`).
  Its two runner slots share one card and nothing serialises their GPU jobs, so a timing run beside
  another GPU job measures nothing. The other constraint is the server's own nightly, 00:47-09:00
  UTC: don't dispatch while it runs, because a dispatch of `gpu-conformance-amd.yml` cancels it, and
  finish before 00:47 UTC, because the nightly cancels a run still in progress when it starts. On 2026-12-13 a server timing run
  booked here sat behind the PC's 23:00 rule for hours while the server was idle; never again.

A task that times on the server **and** renders or runs GPU tests on the PC claims the PC part
separately, with `--on pc`.

**Claim the PC with `fleet.py gpu claim --on pc`; don't message the orchestrator for a slot.** The
claim is ledger state every worktree, the orchestrator and the `olo-fleet` status line read:

    python .claude/scripts/fleet.py gpu claim <slug> --on pc --kind timing|correctness --minutes MAX [--estimate N] --wait
                                                           # timing also needs --ready <binary>...
    python .claude/scripts/fleet.py gpu release <slug>     # the moment the run ends (exit 1: you had no claim)
    python .claude/scripts/fleet.py gpu start <slug>       # timing: ready to measure. Freezes other builds, starts your minutes
    python .claude/scripts/fleet.py gpu status             # who holds it, the queue, your start, what is frozen
    python .claude/scripts/fleet.py gpu ready <binary>...  # exit 0: each binary is current with its worktree

- **A timing grant is for measuring, never for building.** Build and verify every binary the run
  measures before you claim, and name them: `gpu claim --kind timing --ready <binary>...` refuses
  (exit 1) without `--ready`, and refuses a binary that is missing, outside a git worktree, or older
  than a compiled source (C/C++, CMake, vcpkg, C#) its worktree changed after it was built, by a
  commit made after the build or an uncommitted edit. A source deleted or renamed away counts when
  its folder changed after the build. Build then commit passes; shaders and assets
  load at run time and do not count. Start measuring within 2 minutes of `gpu start` and compile or link
  nothing until the claim is released. If a binary turns out to need a build, release
  at once, build and verify after the release, and queue the claim again with `--ready`. On
  2026-12-17 #2059's worker spent 25+ minutes of a 120-minute timing grant linking the editor, at
  night, while every other worktree's build waited on it.

- **`gpu start` makes the box quiet and starts your minutes** (#2158). A timing grant alone holds
  nothing off: other worktrees go on building, and none of your minutes run. Right before the first
  measurement, with the binaries checked, run `gpu start <claim>`. Every other worktree's running
  build is frozen where it stands (`build-lock.ps1` does it to its own build), waiting ones are held
  off, and it returns once the box is quiet, usually within 15 seconds. Exit 0: measure now, your full
  `--minutes` from this moment. Exit 3: something that cannot be frozen still runs (a configure, a
  script under the lock, a build of your own worktree, a worktree whose `build-lock.ps1` predates
  #2158); no minute is used and the frozen builds went on. Exit 4: too late for the window, the claim
  is queued again. The builds resume by themselves at your release, at the claim's end, when its
  `--pid` process ends, or when the lock script dies, so **release the moment the last cell is done**.
  How it works and what cannot be frozen: [build-pause.md](../agent-rules/build-pause.md).
- **On the PC, timing and benchmark runs go only between 23:00 and 08:00 local time, start to
  finish** (server runs: above). A
  `--kind timing` claim that starts in the daytime, or whose `--minutes` would run past 08:00, is
  refused (exit 4) with the next allowed start. A daytime timing A/B is contended by the owner's
  own use, and its numbers get thrown away. Only an owner-opened window
  (`gpu window --open-until HH:MM`, one night) starts it earlier; book a timing run as timing even
  then, because the build lock holds other worktrees' builds off only for a timing claim.
- **Open no visible window on the owner's PC.** Tests, helper scripts and launches run hidden: a
  child process gets `CREATE_NO_WINDOW` (Python: `creationflags=subprocess.CREATE_NO_WINDOW`), a
  PowerShell `Start-Process` gets `-WindowStyle Hidden`. The owner works and games on this machine,
  and a console or app window takes their focus. The one exception is a live or visual check the
  owner asked for, which includes the 2b live-editor cells a task's matrix names. On 2026-12-17
  #2059's launcher tests opened CMD windows running `ping 127.0.0.1` on the owner's desktop.
- **Correctness runs may claim at any time.** Exit 0 means the box is yours. Exit 3 means you're
  queued: run `gpu status` later. You become the holder when the claim ahead of you releases. At
  night a timing claim goes ahead of queued correctness claims.
- **In a stage session, queue the claim without `--wait`** (with `--not-before` and `--ready` for a timing run),
  write `holds: gpu pc <kind>` and the cells to run into `STATE.md`, and stop. A stage session
  never waits for a grant, however close it looks: the grant starts its own round. The dispatcher starts
  a stage D session with the grant as its event; that session runs the cells and releases, following
  [The GPU grant round](#the-gpu-grant-round). Before
  the launch the dispatcher re-reads the claim from the ledger. A timing round starts with `gpu ready`
  and `gpu start <claim> --grant <grant>`, whose exit code says what to do. The rest of this
  paragraph is the correctness round: its first step is
  `gpu ack <claim> --grant <grant>` followed by `gpu status --no-ack`. Each acquisition gets a
  unique grant ID. The ack checks that ID under the ledger lock. Use `--no-ack` for every status
  read in this round, including after an extension. The claim's line must read `grant <grant>` with no
  `WAITING` (and `gpu status --no-ack` must not warn that it cannot tell whether builds still run). An ack
  that exits 1, a status that does not list the claim itself as holding, a `WAITING` line or that
  warning, a line `reserved between runs` (a `gpu release --hold-for` kept the box for a chain's next
  run: released, extended or queued by nobody in this round), or too little time left after `gpu
  extend` means run no cell. Every `gpu extend` and `gpu release` of the round carries `--grant
  <grant>` and the requeue `--after-grant <grant>`: each then leaves a replacement grant of the same
  slug untouched (exit 1), and so does a grant-scoped extend or release of a reservation; a requeue
  never renews a holder (exit 1 names why: still this grant, so release it first, or another grant
  or a reservation, so queue nothing) nor rewrites a claim someone else queued. Release the claim at
  once if it still holds under this grant, not reserved, (held, it keeps other builds and claims off for the whole round,
  and a holder's re-claim would renew it under the grant already handled, with no round to follow),
  handle the round's other events, then, as the last step, queue it again
  (without `--wait`, a side claim with its `--for <slug>`, and `--not-before 23:00` when a timing
  run no longer fits before 08:00) and keep `holds:`. A line under another grant (the claim was
  released and granted again) also runs no cell. Leave the new grant for its own round.
  Resuming a reservation by claim or extension gives the next run a fresh grant. Keep `holds:`
  for cells still owed and clear it when they have run. A grant for a stage before the PR (A) goes first,
  without a PR: that D commits without pushing and writes `stage: D` with the `next:` it found (B or
  C; an A's `next: D` goes back to B), which is the one stage D state valid without a `pr:`, so the
  interrupted loop carries on where it stopped. With an open PR sent back to B or C, the grant also
  goes first, and that D pushes its evidence before it writes the same `next:`.
- **In a whole-loop session, claim with `--wait` and start the run when it returns.** It blocks until
  you hold the box and, for a timing claim, runs `gpu start` for you: exit 0 means the box is quiet
  and your minutes run. Exit 3 is a timeout, and its message says which: still queued after
  `--minutes` (plus 15 for a timing claim), or holding the box while a build that cannot be frozen
  runs on after 45 min. Run it in the background only if you watch for its exit: that is the start
  signal. For a timing claim, run `fleet.py gpu ready` on the same binaries as soon as it returns: the
  claim checked them when it was queued, and a commit made while it waited can leave them stale.
  Exit 1 means release at once, build and verify, then queue the claim again with `--ready`.
- **Give the max and the estimate.** `--minutes` (alias `--max`) is the most the run may take:
  `gpu-overdue` and the 08:00 rule use it. `--estimate` is what you expect, and the queue's start
  times use it. `--pid <test process>` ends the claim by itself when that process exits.
  `--not-before HH:MM` queues now and becomes eligible then, so nobody has to stay awake for 23:00.
  `--shareable` lets two plain correctness sweeps (image comparisons, no timings) share the box;
  never for a flake hunt or anything timed.
- **A promotion reaches you without polling,** if you are watching. When a release makes you the
  holder, the olo-fleet status line reads `GPU: YOURS` and a toast says so; a session busy with
  other work misses both (#1893 sat 13 min on a 10-min claim), which is what `--wait` is for. Your next `gpu` command from your worktree
  acknowledges it (or `gpu ack <slug>`), except for `status --no-ack` and grant-scoped commands. Only
  a successful scoped ack or extension acknowledges its own grant. A promotion unacknowledged for 10 min becomes a
  `gpu-unacked` row for the orchestrator.
- **A grant goes only to a worktree that will use it** (#2100). The ledger promotes a queued
  claim only when its worktree has a live session, or when the dispatcher can start the grant's
  stage D round in the same pass (`holds:` a GPU claim of this claim's kind, a stage that handed
  over `done` and is not blocked or interrupted, not held, D's provider installed, under its quota
  line and with a model the roster allows, one grant per worktree, Claude capacity free, counted per
  round, so two sessionless sharers never get grants for one free worker slot). The claim a
  `gpu claim` command makes is its caller's own and needs neither, even where the session list
  cannot be read (a runner with no `claude`); a `--for` side claim is its worktree's. **The slug is
  the branch without `feature/`**, also in a folder with another name. `gpu claim` refuses a slug that
  is no worktree's and names the right one, because nothing would show that anyone uses the grant;
  with `--pid` it is accepted, and promoted while that process runs. If a
  round's launch is refused before any worker starts, its grant goes straight back to the head of
  the queue (`gpu-requeued`); a launch deferred because STATE.md changed meanwhile gives it back
  at the head of the queue too, without the requeue mark, so the next pass promotes it first again if its
  round can still start. A claim
  passed over keeps its place, `gpu status` shows `PASSED OVER since` and the reason on its line, and
  the watcher logs `gpu-not-promoted <slug>`. The
  watcher also frees a grant nobody uses: a timing claim that has not run `gpu start` 15 min after it
  could have (acknowledged or not), a measuring one whose worktree has had neither a live session nor
  a GPU process for 5 min (its run crashed), a correctness promotion unacknowledged for 15 min, with no GPU process
  of its worktree running, goes back to the head of the queue behind every claim ready to run, for
  the second place of a shared box too (`gpu-requeued`), and a holder 10 min past its max whose
  worktree runs no GPU process, live session or not, or that has no worktree at all and no
  `--pid` (a removed worktree, a claim made by hand under another name), is released
  (`gpu-reclaimed`). A GPU process still running keeps the grant: releasing would stop nothing,
  and the next holder's run would overlap it, so its `gpu-overdue` row asks a person instead. On 2026-12-18
  the box sat idle under a grant three times: #1759's 180-min grant went to a worktree whose D was
  deferred for Claude capacity, #2086's session went idle holding a 45-min grant that ran 46 min
  over, and #2070 and #2075 planned to wait for hours in a session for a queued grant.
- **An idle session does not keep a round from starting** (#2158). When `STATE.md` says `status: done`
  and `holds: gpu`, a session in the worktree that has been idle for 10 min is finished by its own
  account: the dispatcher ends a background one before it launches the round, and starts the round
  beside an interactive one, which it never touches. A session still working, or one that handed over
  `blocked`, blocks the launch as before.
- **Run GPU tests only under your own grant (or as the short correctness run below, which needs
  none), and stop them when it is released.** **Stop only the
  processes your own commands started, by their PID**, never by image name (`taskkill /IM`,
  `Stop-Process -Name`, `pkill`): other worktrees run the same binaries. On 2026-12-18 #2085 killed
  every `OloEngine-Tests.exe` on the box and ended #2091's sweep, which was itself running after
  its own grant had been released.
- **One holder at a time** (two only when both claims are `--shareable`). Release as soon as you
  finish. To run longer, `gpu extend <slug> --minutes N` (or claim again): the new minutes count
  from now. A claim held past its minutes becomes a `gpu-overdue` row for the orchestrator.
- **Keep one claim across chained runs.** Between run 2 and run 3 of an A/B, release with
  `gpu release <slug> --hold-for MIN` (at most 30): the box stays yours, idle, and your next
  `gpu claim` takes it straight back. A plain release frees the box, and on 2026-11-30 another
  worktree built in a 5-minute gap between one worker's runs. An unused reservation ends by itself.
- **A side check claims under its own name `--for` your worktree**: `gpu claim <slug>-check --for
  <slug> ...` (inferred when you run it from that worktree). The claim is your worktree's: your
  status line reads `GPU: YOURS`, and the orchestrator asks your session.
- **While you measure, other worktrees' builds stand still** (`build-lock.ps1` reads the ledger);
  `gpu start` waits for one of your own worktree's that still runs, and a new one of yours waits for your
  release. Release promptly.
- **Due timing claims run back to back** (#2158). When a timing run ends and the next timing claim is
  due, the builds stay frozen for up to 10 min until it starts, no correctness claim slips in, and the
  watcher starts its round within seconds instead of at its next 5-min pass.
- **A timing claim that cannot start leaves the box usable** (#2158). While a build that cannot be
  frozen runs, it stays queued (`gpu status`: `due since HH:MM behind a build that cannot be frozen`),
  so correctness claims and builds go on. After 15 min it takes the box: the lock then starts no
  further build of that kind in another worktree (`-IgnoreGpuClaim` aside), so the wait ends with the
  ones already running. Start none in your own. If its minutes no longer fit the window by then, it goes
  back to the queue for the next one.
- **A claim made from a worktree older than #2158** has no `gpu start`. It keeps the old rules: builds
  are held off from its grant, running ones are waited for, not frozen, and the dispatcher counts its
  minutes from the launch of its round, never past the window's end. Merge master to get the new ones.
- **A short correctness run may skip the claim** when it takes under ~15 min and no
  `OloEngine-Tests`, `OloEditor` or `OloRuntime` process runs. A full sweep or anything longer
  claims.

### The GPU grant round

A stage D session whose event says a GPU claim is granted follows this section. The event names the
claim `<claim>`, the grant `<grant>` and the round's ack, release and requeue commands, filled in:
run those as the event prints them (the requeue already carries `--for`, `--kind`, `--ready` and
`--after-grant`). The branches live here, not in the
event, because Claude Code refuses a `/goal` over 4000 characters, and on 2026-12-18/19 four grant
rounds (#2086 three times, #1759 once) started idle with a 6450-character goal while the box sat
unused under their grants.

**A timing round** (the event names a `start` command). Everything up to step 2 costs nobody anything:
builds run on and no minute is used.

1. `fleet.py gpu ready` on the binaries the event's `gpu status --no-ack` line names after `measures`.
   Exit 1, or a cell needs a binary the claim does not name: release, build and verify, and queue the
   claim again as the last step, with `--ready` naming them.
2. The event's start command, with a 10-minute tool timeout. It freezes the builds and waits for the
   box to be quiet. By its exit code:
   - **0**: measure now, within 2 minutes. All of the claim's minutes are yours; a longer run takes
     `fleet.py gpu extend <claim> --grant <grant> --minutes N` **before** the claim's end. Past the end
     the builds go on: what you measured after it is void, and another `gpu start` is needed. Release
     the moment the last cell is done, then write `holds: none`.
   - **3**, not quiet in 8 minutes: release, and queue the claim again as the last step.
   - **4**, it no longer fits the window: it is queued again already. Do nothing, keep `holds:`.
   - **1**, this grant no longer holds, or not as a timing claim (the message says how): run no cell and release nothing. Queue
     the claim again only if the message says it holds no grant at all.
3. `gpu status --no-ack` reads `NOT QUIET` when a build runs beside the measurement: discard that cell
   and run it again.

The rules under *Around every branch* below apply to it too.

**A correctness round** (the event names an `ack` command), or a timing round of a worktree older than
#2158. Run the ack, then `fleet.py gpu status --no-ack`, and take the first branch, in this order, that
matches. A reservation reported by the ack ends the GPU part as in (c). "The line" is `<claim>`'s own
line in that status.

- **(a)** The status does not list `<claim>` itself as holding (the box moved on after the dispatcher
  read it; another claim of this worktree does not count): run no cell; queue the claim again.
- **(b)** The status lists `<claim>` as holding, but the line does not read `grant <grant>` (it was
  released and granted again), the ack failed, or the line names another kind than `holds:` (a
  renewal as another kind, which the dispatcher reports): run no cell, and neither release nor queue
  it again: that grant starts its own round once it is usable.
- **(c)** The ack exits 0, the line reads `grant <grant>` and says `reserved between runs` (a `gpu
  release --hold-for` kept the box for a chain's next run): run no cell, and release, extend or queue
  nothing: the reservation is not this round's; say so in `STATE.md`.
- **(d)** As (c) but the line says `WAITING`, or `gpu status --no-ack` warns that it cannot tell
  whether builds still run: run no cell; release at once and queue the claim again.
- **(e)** As (c) with none of these, and less time left than the cells need: `fleet.py gpu extend
  <claim> --grant <grant> --minutes N`. Exit 0:
  read `gpu status --no-ack` again and take the branch it matches now; (e) a second time runs no cell,
  releases at once and queues the claim again. Exit 4 (refused): run no cell, release at once, queue
  the claim again. Exit 1, the extension left the claim untouched: run no cell; if its message says
  reserved between runs, queue nothing, as in (c); otherwise (the claim is gone, or holds under
  another grant) queue the claim again.
- **(f)** As (c) with none of these, and the time the cells need: run the GPU cells `STATE.md` owes,
  then release at once and write `holds: none`.

Around every branch:

- **Handle the round's other events in every branch.** A claim this round still holds under its own
  grant, not reserved, and cannot use is released at once, before the other work, so it holds no
  build or claim off; never left held to the end, where a re-claim would renew it under a grant
  already handled and no round would come.
- **Queuing the claim again is the round's last step**, with the event's requeue command, which
  carries `--after-grant <grant>` and no `--wait`, so its grant starts the next round. Exit 4 (a
  timing run that no longer fits before 08:00): add `--not-before 23:00`. Exit 1: read its message;
  the slug still holds this grant, then release and queue again; it holds under another grant or is
  reserved between runs, then queue nothing, that grant or chain has its own round. With no matching
  release, stop requeuing and report it in `STATE.md`.
- **Every extend and release of the round carries `--grant <grant>`**, so none touches a replacement
  grant of the same slug. Any `--grant` command that exits 1 because the claim is reserved between
  runs ends the round's GPU part as (c) does: no cell, nothing queued.
- **After any branch that ran no cell**, keep `holds:` and leave the cells owed.
- **A timing grant is for measuring only:** compile and link nothing while it holds. In an older
  worktree's timing round, before (f) runs a cell, `fleet.py gpu ready` on the binaries the line names after `measures` must exit 0, and the
  first measurement starts within 2 minutes of the ack. If it exits 1, a cell needs a binary the claim
  did not name, or the measurement cannot start in time: run no cell, release at once, build and
  verify the binaries after the release, then queue the claim again as the last step with `--ready`
  naming them. A requeue refused (exit 1) because a `--ready` binary is older than a file changed
  after it was built is the same case.
- **A grant that interrupted stage B or C** (the event names the `next:` to write) ends the round with
  `stage: D`, `status: done`, `holds:` as above, the new head and that `next:`. With a PR, push what
  the round committed, once, and update the PR body's matrix rows for the cells that ran. Before the
  PR, commit the evidence but push nothing.

## Phase 3 — Self-review your own diff

Required before the PR exists.

```bash
git fetch origin && git diff origin/master...HEAD --stat
```

Run `/code-review` at `medium` for a small focused change, `high` for a substantive or multi-file
one. (`ultra` is user-triggered and billed: recommend it in your report if warranted, don't launch
it.) Fold every real finding into a fix. A finding you judge wrong gets a one-line dismissal, never
a silent drop. A real bug the review finds in code you did not write is a Phase 1a bug: fix it here.

Then run the **`spec-reviewer` agent** on the same diff. `/code-review` hunts bugs; it does not ask
whether the branch delivers what `HANDOVER.md` and the issue asked for. The spec reviewer checks the
diff against the plan and every acceptance criterion, the verification matrix (Phase 6, item 5), the
bug accounting (Phase 6, item 6) and, for a `*Component` change, the cross-binding touch-points.
It reports only gaps against those stated requirements; style preferences and speculative
hardening are not findings, and chasing them is how a reviewer's brief turns into over-engineering.

Re-run Phase 2 afterwards.

## Phase 4 — Commit, push, open the PR

**Close the loop in the repo first**, so it ships in this push and passes the same review and gate:
tick the `docs/` checkbox, delete the resolved `// TODO`, and write any engine lesson to
`docs/agent-rules/` (Phase 7, item 2, says where). A repo edit you only think of after Phase 6
goes back through commit, push and the exit gate.

Pre-authorized on a `feature/*` branch in a task worktree (`CLAUDE.md` → *Committing and
publishing*), and nowhere else.

**Never `git add -A` after a test run.** Evidence output is git-ignored, but a test case that writes
under a golden's name still dirties that tracked golden, and the `generated-evidence` pre-commit hook
rejects a force-added capture. Stage deliberately:

```bash
git status --short
git add <the files you actually changed>
git checkout -- OloEditor/assets/tests/visual/   # unless a golden legitimately moved
git commit -F - <<'MSG'
<type>(<scope>): <summary>

<why, not what>
MSG
```

**Always pass `-m` or `-F`**: a bare `git commit` opens `$EDITOR` and hangs. A golden that
legitimately moved is explained in the diff; see
[procedural-generator-golden-coupling.md](../agent-rules/procedural-generator-golden-coupling.md).
If the `Stop` hook reformats anything, re-stage and commit again.

**Never a bare `git push`:**

```bash
git push -u origin feature/<slug>
gh pr create --title "<type>(<scope>): <summary>" --body-file <file>
```

Open a normal PR, including in stage C. CodeRabbit reviews drafts too, so the orchestrator's
slot scheduler paces reviews.

The body states what changed and why, the verification (named evidence: test names, screenshot
paths), and `Closes #N` only when the PR completes the issue. For one item of an umbrella tracker,
reference it as a bare `#N`.

A KESTREL gameplay task adds a `## Design validation` section before the ones below: the
[design-acceptance block](../../OloEditor/KestrelProject/docs/AGENT_GUIDE.md#the-design-acceptance-block)
with actual results, keeping what the session verified apart from the human validation still owed.

End the body with these sections:

```markdown
## Found and fixed
- <commit sha> fix(<scope>): <bug> [S<n>] — <how it was found, the test or evidence that pins it>
  (or "None.")

## Filed, not fixed
- #<N> <title> — <reason from Phase 1a> (or "None.")

## Review guide

**Where I'd look hardest**
1. `<file:line>` — <why this is the riskiest part>
2. …  (2–3 entries, ranked; not a file list)

**What I verified, and how** — <named evidence; the check that would have failed if this were wrong>

**Least confident about** — <what you'd want a second opinion on, or "nothing" and why>
```

When `FINDINGS.md` opens with `Cross-provider review replaced: ...` (stage B ran on A's provider
because every other one was over its line), the review guide repeats that line, so a reader knows
the branch had no second model family's review before CodeRabbit.

"Least confident" is for uncertainty about work that is done. Unrun work belongs in the matrix with
a factual reason, or it gets run.

**Every *Found and fixed* bullet carries one severity tag**, `[S1]`, `[S2]`, `[S3]`, `[S5]`, `[S8]`
or `[S13]`: the bug's severity on the Stability rungs of
[issue-scoring.md §1](issue-scoring.md#1--the-axes) (`[S3]` a minor or rare bug, `[S8]` data loss
or silent corruption, `[S13]` a crash or corruption in a core path). One bullet is one bug. The
picker's discovery term weights each found bug by its tag; an untagged bullet falls back to a
keyword guess marked *estimated* (issue-scoring.md §1, *Discovery*). A filed issue needs no tag:
its own `stability:` is its severity. Keep both headings exactly as written, because the picker
parses them.

## Phase 5 — Drive the PR to green

A round costs 2–3 hours: Actions runs ~137–201 min and CodeRabbit reviews about once an hour. A push
into a running CI run cancels it and throws that time away. So while CI is running: **gather
everything, decide once, push once.** A push does **not** use up a CodeRabbit review: if its window
is closed, it posts when the next one is available. Once every check is terminal, push finished work
without waiting for CodeRabbit.

### 5a. Wait for a complete picture

One failed check does not end the run. Decide once every check that can reveal a code problem is
terminal (`SUCCESS`/`FAILURE`/`CANCELLED`/`TIMED_OUT`). Never push into a healthy in-flight run with
a CI-only fix; a CodeRabbit round's fixes go at once (a push does not burn a review). On the staged
loop the dispatcher does this waiting and starts the red-CI session only once every check is
terminal; a whole-loop session polls with background execution at a cadence matched to what is
left.

```bash
gh pr view <#> --repo <owner/repo> --json mergeable,statusCheckRollup
```

### 5b. Classify every failure before you touch code

Get the log first; `gh run view --log` is empty in this repo, so use
`gh api repos/<owner>/<repo>/actions/jobs/<job-id>/logs`. Job logs run to tens of thousands of
lines: **hand the triage to the `ci-triage` agent** (give it the PR number) instead of reading them
here. It classifies each failed job into the three buckets below against the flake and CI memories,
quotes the deciding log lines, and recommends an action; you decide and act.

- **Infrastructure** (vcpkg setup disconnect, `packages.microsoft.com` apt 403, runner drop,
  SonarCloud 6 h cap): `gh run rerun --failed`. No code change, no push.
- **Known flake**: check the flake memories first. Re-run, and say so with evidence.
- **Real** (compile error, genuine test failure, sanitizer report): the only bucket that earns code.

A retry, a loosened assertion, a disabled test or a widened tolerance is acceptable only for a
confirmed infra or known-flake failure, stated with evidence. "It passed on re-run" is not a
diagnosis.

### 5c. Batch, then push once

All real failures across all jobs plus all review findings, fixed together, pushed once.

**Review the fix diff before the push.** A session that fixes findings, review threads or CI (stage
C, every D, and a whole-loop session answering CodeRabbit) reviews only its own diff,
`<head at session start>..HEAD`, before it pushes:

1. Itself, against [REVIEW.md](../../REVIEW.md) and the categories CodeRabbit raised on this PR.
2. Then one read-only review of that diff by **another model family** than the one that wrote the
   fix, with the diff and the findings it answers as the prompt. Write that prompt to
   `<dir>/<name>.goal.txt` and run `fleet.py fix-reviewer --author <provider> [--model <agy model>]
   --prompt <file>` in the worktree (`--model` is required with `--author agy`: agy runs both
   Claude and Gemini). It picks another family (an Opus fix, Claude Code or agy's
   Opus pool, goes to agy's Neon; a Codex or Gemini fix to Claude, which runs with read
   tools only), never a pool at or over its quota line (owner, 2026-12-19) or whose meter has no
   reading (one with neither window read counts as none: an empty Codex meter once passed as
   under its line while Codex stood at 100 %), and with every one
   over, a fresh session on the fix's own provider, as for stage B. It runs that review read-only,
   writes `<name>.findings.md` beside the prompt and checks that HEAD and the content of every
   modified, untracked and ignored file `git status` lists are unchanged (`--dry-run` only says who
   and how). Exit 1: no pool can take it, or the review failed; do not
   push, and say so in `STATE.md`.

Fix what is valid, re-run the tests the fixes touch, then push. A round that commits nothing (a
rebuttal-only review round, a re-run, the closing gate) has no fix diff and skips this. Record the result in `STATE.md`
(the findings and what became of each) and in the ledger:
`fleet.py ledger <slug> --fix-review "self: <n>, <model>: <n>, fixed: <n>"`. On 2026-12-15, 53–80 %
of the findings in confirming CodeRabbit reviews sat in the previous fix round's own code (#2037,
#2050, #2032, #2009, #2025), and each extra CodeRabbit round costs an hour.

### 5d. CI mechanics

- For the literal all-`SUCCESS` gate, apply the `ci-full-checks` PR label before
  the next head update. For eligible PR runs, it enables the Steam stub build and routes ASan + LSan
  (Linux) to hosted shards, including their coverage job. Ordinary PR routing
  stays unchanged, including workflow-level path filters: a PR that touches only tooling or docs
  starts no engine build, with or without the label (`scripts/test_ci_path_filters.py`). Label-only edits do not start or cancel a run; wait for the current
  checks to become terminal before the next push. **Do not close/reopen to activate it:**
  the close-event cleanup cancels the initial runs, and their `CANCELLED` contexts remain in
  the same head's `statusCheckRollup`, even after replacement checks succeed. Wait for the
  current runs, collect their findings, then push the next change with the label already set;
  the new head gets its own complete check rollup. A successful manual dispatch can
  coexist with a `SKIPPED` PR check; inspect the PR rollup instead of assuming replacement.
- **`mergeable == CONFLICTING`**: merge master in (`git fetch origin && git merge origin/master`),
  never rebase or force-push. If either side touched an ECS component, re-check the cross-binding
  touch-points. Rebuild after. **Resolve within the same turn**: the `Stop` hook clang-formats a
  file left mid-conflict and mangles the markers (`== == == =`).
- SonarCloud (~201 min) and the Linux sanitizer jobs (~170 min, once 499) are usually last. That is
  normal; don't cancel or re-dispatch them.

### 5e. Review threads

Use **unresolved review threads** as the signal, never the comment count:

```bash
gh api graphql --paginate   -f query='query($o:String!,$r:String!,$n:Int!,$endCursor:String){repository(owner:$o,name:$r){pullRequest(number:$n){reviewThreads(first:100,after:$endCursor){pageInfo{hasNextPage endCursor} nodes{id isResolved path line comments(first:1){nodes{author{login} body}}}}}}}'   -F o=<owner> -F r=<repo> -F n=<#>   --jq '.data.repository.pullRequest.reviewThreads.nodes[]|select(.isResolved==false)|"\(.id)  \(.path):\(.line)  [\(.comments.nodes[0].author.login)]"'
```

Every thread ends as **Fix** (it is right; the change ships with the next push) or **Rebut** (reply
with the reasoning). A real bug a reviewer points at outside your diff is a Phase 1a bug.

```bash
gh api graphql -f query='mutation($t:ID!,$b:String!){addPullRequestReviewThreadReply(input:{pullRequestReviewThreadId:$t,body:$b}){comment{id}}}' -F t=<threadId> -F b="False positive: <one-line reason>."
gh api graphql -f query='mutation($t:ID!){resolveReviewThread(input:{threadId:$t}){thread{isResolved}}}' -F t=<threadId>
```

**Check the premise of each finding against the code; a severity label is not evidence.**
CodeRabbit's sandbox often has no git history, and a tiny `Length of output:` in its analysis chain
means it inferred history that isn't there. CodeRabbit usually resolves its own thread within a
minute or two of a substantive reply, so reply, wait, re-query. Because a reply alone can resolve a
thread, a zero count never substitutes for the fix being **pushed**.

## Phase 6 — Exit gate

You may **not** report the task done while any of these is false:

1. `mergeable == MERGEABLE`.
2. Every check `SUCCESS`.
3. Unresolved review-thread count is **0**:

   ```bash
   gh api graphql --paginate      -f query='query($o:String!,$r:String!,$n:Int!,$endCursor:String){repository(owner:$o,name:$r){pullRequest(number:$n){reviewThreads(first:100,after:$endCursor){pageInfo{hasNextPage endCursor} nodes{isResolved}}}}}'      -F o=<owner> -F r=<repo> -F n=<#>      --jq '[.data.repository.pullRequest.reviewThreads.nodes[]|select(.isResolved==false)]|length' | awk '{s+=$1} END {if (NR==0) {print "no output from the query" > "/dev/stderr"; exit 1} print s}'
   ```

4. The self-review covers the **current** head; if you pushed after it, re-review the new commits.
5. **The verification matrix in the PR body has no blank rows.** Each cell is run, citing an
   artefact filename or a measurement, or explicitly not run with a reason that is a fact about the
   world (no hardware, unreachable on that path, backend does not implement it). "Ran out of time",
   "assumed equivalent" and "the other path covers it" are not reasons.
6. **Every bug you found is accounted for.** Each is either a commit listed under *Found and fixed*,
   or an issue listed under *Filed, not fixed* whose body carries the `Not fixed in #<PR> because:`
   line with one of the four Phase 1a reasons. A bug mentioned only in prose fails this.
7. **A KESTREL gameplay PR has a complete *Design validation* section**: every field of the
   [design-acceptance block](../../OloEditor/KestrelProject/docs/AGENT_GUIDE.md#the-design-acceptance-block),
   with results. Human validation still owed is stated with its question, and is not a failure
   (decision V-17).
   Agent play presented as playtesting, or an approved decision changed without the owner's approval
   cited in the commit message and PR body, fails this.

A matrix looks like this; the last row is the one the gate exists for:

```
Complete matrix — 6 cells from {GL, Vulkan} x {Forward, Forward+, Deferred}.

| backend | path      | kind     | evidence                           | result             |
|---------|-----------|----------|------------------------------------|--------------------|
| GL      | Forward   | artefact | SkinDiffusion_GL_Forward.png       | 54 258 px, max 86  |
| GL      | Forward+  | artefact | SkinDiffusion_GL_ForwardPlus.png   | test passes        |
| GL      | Deferred  | artefact | SkinDiffusion_GL_Deferred.png      | 31 002 px, max 84  |
| Vulkan  | Forward   | live     | A/B + log: 0 errors, 0 VUIDs       | 52 301 px, max 88  |
| Vulkan  | Deferred  | live     | A/B + log: 10 VUIDs, pre-existing  | 29 856 px, max 41  |
| Vulkan  | Forward+  | live     | NOT RUN — no reason                | <- gate fails here |
```

The one legitimate open thread is one CodeRabbit posted against your final push that hasn't landed
yet: name it as outstanding.

Post one self-review summary comment (additive, no ask):

```bash
gh pr comment <#> --repo <owner/repo> --body "## 🤖 Self-review @ \`$(git rev-parse HEAD)\`
Reviewed the PR diff at <effort> effort.
- **Findings:** <n> · **Fixed:** <one-liner per fix>
- **Dismissed:** <finding> — <reason>"
```

Do **not** submit a formal approval (`gh pr review --approve`): it can satisfy branch protection.

## Phase 7 — Close the loop, then report and stop

1. **Confirm the source is marked done.** The checkbox and `// TODO` edits went in before Phase 4. If
   the PR only advanced an umbrella tracker, comment which item landed (a comment, not a repo edit).
   Leave the umbrella's checkbox alone: once the merge closes the child issue, `/cleanup-worktree`
   ticks it with [sync_umbrella_checklists.py](../../.claude/scripts/sync_umbrella_checklists.py).
2. **Capture any reusable lesson, repo first.** Repo lessons belong in the PR (Phase 4); if one
   only surfaces now, it goes back through commit, push and the exit gate. A non-obvious engine gotcha goes to
   `docs/agent-rules/`: a failure story as its own postmortem file, an incremental fact appended to
   the relevant `notes-*.md`. A fix for an owner's playtest finding says in its PR body
   [what should have caught it](../../OloEditor/KestrelProject/docs/validation/player-stories.md#after-every-playtest):
   a test, a player story, or only a person. Link a new file from both parts of
   [agent-rules/README.md](../agent-rules/README.md) (subsystem index and failure-mode table). Rule
   first, story second, under about 10 KB. `CLAUDE.md` gets nothing.

   A machine, tool or CI fact goes to persistent memory with one line in `MEMORY.md`. Claude Code
   gives every worktree of this repository the base repo's memory store, so you start with every
   durable fact the project has and other sessions write the same `MEMORY.md`: **append** your line
   under its section rather than rewriting the file. Only the first 200 lines / 25 KB of
   `MEMORY.md` load into a session and the rest is silently dropped, so when it nears that limit,
   merge related lines or fold detail into the topic file instead of adding another line.

Then **report and stop**: the PR number and link, what changed, how it was verified (named
evidence), the bugs found and fixed, any issues filed and why, what CI and review needed, for a
KESTREL gameplay task its design status and the human validation still owed, and what is left for
the user, which is normally just *merge it*. Do not merge, and do not close the issue.

---

## Notes on the tooling here

- `gh issue view <N>` errors on this repo (Projects classic); use `--json <fields>`.
- `gh pr edit --add-label` returns 0 and applies nothing; use
  `gh api repos/<owner>/<repo>/issues/<N>/labels -f labels[]=<label>`.
- Merges use a merge commit, not squash.
- Never build `build/` and `build-clang/` concurrently; always cap parallelism (`CLAUDE.md` →
  *Build & run*).

## Appendix — why these rules exist

- **Fix found bugs here (1a).** In the two days before this rule, worker sessions filed #1421,
  #1422, #1431, #1439, #1440 and #1441 as side findings. #1431 was a per-frame log line needing a
  rate limit; #1441 was one wrong argument (`glTextureStorage2D(…, 1, …)`) that the issue itself
  pinpointed. Each then needed its own `/start-work` slot, worktree and cold re-onboarding. The old
  rule allowed "report it as a follow-up if it would widen the diff a lot", and a filed issue reads
  as rigour, so filing always won.
- **Every matrix cell (2a).** #1241 shipped its first PR with OpenGL verified and Vulkan not run,
  although the rule was written in `CLAUDE.md`, in memory and in that task's HANDOVER. The gap was
  disclosed in prose as "not yet verified". The same correction had been made on #708. Hence the
  two forcing functions: a missing file and a blank table row.
- **One push per round (5).** PR #785's checks show `CANCELLED` 37–38 minutes into a 137-minute
  build, thrown away by a push. The measured median is 3 commits per merged PR.
- **No `git add -A` after a test run (4).** Two runs of the identical binary moved
  `VirtualGeometry_Debug_ClusterId` by 158/255 and `Fluid_Waterline` by 80/255. Committing that
  noise on #732 implied a visual change that did not happen and needed a revert commit.
- **Bare `git push` (4).** Under `push.default` it has pushed a real branch straight to `master`.
- **Check the premise (5e).** PR #373's "🔴 Critical" `operator==` finding was a false positive (the
  helper memcmps a byte range against `o` at the same offset). PR #400's "add a protocol-version
  guard" assumed `Scale` had been added to the wire; the diff only moved an existing
  `ar << Scale.x/y/z` above the load branch. CodeRabbit's history commands had returned nothing.
- **How turns end.** Adapted from Anthropic's *Prompting Claude Opus 5.5* guide, section
  *Unattended agentic runs*, which names these four early stops as the ones that halt an unattended
  run while work is owed.
