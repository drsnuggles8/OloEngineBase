# Model guidelines — which model the fleet runs, how, and what it costs

**Routing principle (owner, 2026-12-19): stick with the most efficient models that still do good
enough.** Among the models allowed for a stage, the fleet picks the one with the lowest measured
quota per worker-hour (`%wk/h`, below) whose quality record is acceptable. `Roster.pick` applies it
to every roster fallback: the declared default stands until an approved model listed for the stage
and its kind of work, on the same quota pool and at an effort up to the cap, has a lower measured
rate over at least 3 runs: of that stage when the default has 3 of them (a review hour costs more
than a fix hour: Astra `high` 11.9 %wk/h on B, 2.3 on D), else of all stages. The owner marks an effort that does not do good enough in the entry's
`not_good_enough` (`{"<effort>": "<date>: <why>"}`), and routing never picks it; the roster refuses
a default marked at its own effort. Rates of different
pools are not compared: a percent of one plan is not a percent of another. A trial model is judged
on the same ratio (trial procedure, step 5). On agy, stages A, C and D default to `gemini-4-neon-medium`.
If a default cannot run a stage, the fleet picks the first approved model listed for that stage,
checking the default's pool first, and reports the substitution. If none qualify, it refuses the launch.

The fleet picks every model from the roster, [`.claude/fleet/models.json`](../../.claude/fleet/models.json)
(#2099): each model's provider, quota pool, allowed efforts and the owner's cap, status
(`approved` / `trial` / `stopped`, with date and reason), stages and kinds of work, the provider
rules below that apply to it, and its measured usage. `fleet_roster.py` validates it, and
`fleet_stages.py` reads the stage defaults, the stage-B review order and the effort caps from it.
An explicit `--model` wins. For C and D, an eligible model from A on the same provider takes
precedence over the matching HANDOVER recommendation. That recommendation takes precedence
over the roster default. Use [the current rubric](../../.claude/skills/start-work/model-rubric.md)
for new handovers. Existing handovers that name Opus 5.5 still select it.
A model id the roster does not list, or a stopped one, is refused at launch with a message naming
the roster. A model inherited from stage A's run gives way to the HANDOVER line or the default
when it is stopped, a trial model (a trial runs only where it is named by hand: `--model` or the
HANDOVER line) or not listed for the stage. A Claude or Codex launch with no effort chosen gets the
roster's default effort for the provider, then the cap. The dispatcher checks the quota pool and
Claude capacity of the model the launch will run, after those fallbacks. The owner approves every
status change. The watcher re-reads the roster at the start of each pass, so a model stopped in
the file is not launched by a watcher that read it earlier; an invalid roster fails the pass until
it is fixed. The usage numbers it stores are validated too (a count must be a count) and kept
unrounded, through the merge of two ids at one effort too: `usage --models` rounds only what it
prints, since routing compares the rates and any stored rounding can swap two close ones.

    python .claude/scripts/fleet.py models               # the roster
    python .claude/scripts/fleet.py models --check       # diff it against what agy, Codex and Anthropic list today
    python .claude/scripts/fleet.py usage --models       # quota per worker-hour and per stage, per (model, effort)
    python .claude/scripts/fleet.py usage --models --write   # record those numbers, dated, in the roster

## Provider rules that change how the fleet uses a model

Pages were read on 2026-12-18 unless dated below. Every quote was checked against the page's own text.

**Anthropic.**

- The owner lifted the Claude pause on 2026-12-21 and approved Opus 5.6 and Sonnet 5.6.
  Use Opus 5.6 at `high` by default. Sonnet 5.6 suits scoped fixes. The roster carries
  over the 5.5 guidance. Anthropic recommends starting both 5.6 models at `medium` and
  retesting effort after migration ([effort, 2026-12-21](https://platform.claude.com/docs/en/build-with-claude/effort)).
- During the doubled limits from 2026-12-21 through 2027-01-03, the owner set
  `review.claude_weekly_max` to 100. The fleet still skips Claude at 95% weekly or 90%
  five-hour usage. Restore the review setting to 70 on 2027-01-04. It has no automatic expiry.
- The 2026-12-18 guidance for 5.5 said "Most workloads start with Claude Opus 5.5."
  Fable 5.2 is the escalation when Opus at `xhigh` or `max` still falls short
  ([choosing a model](https://platform.claude.com/docs/en/about-claude/models/choosing-a-model)).
- Opus 5.5's default effort is `medium`, and at `medium` it "matched or beat Claude Opus 5 at
  `high` effort" on repository tasks. "Reserve `xhigh` and `max` for work where you've measured a
  quality gain" ([prompting Opus 5.5](https://platform.claude.com/docs/en/build-with-claude/prompt-engineering/prompting-claude-opus-5-5),
  [effort](https://platform.claude.com/docs/en/build-with-claude/effort)).
- `xhigh` suits "Long-running agentic and coding tasks (over 30 minutes) with token budgets in the
  millions" ([effort](https://platform.claude.com/docs/en/build-with-claude/effort)).
- `high` is for "Work where verification matters or edge cases are likely, such as fixing a bug in
  an existing codebase"; "`max` may show diminishing returns and is prone to overthinking"
  ([Claude Code model config](https://code.claude.com/docs/en/model-config)).
- Opus 5.5 reviews well: "more bugs caught than on Claude Opus 5 and fewer false alarms". A fresh
  reviewer helps "because it hasn't seen your reasoning"
  ([best practices](https://code.claude.com/docs/en/best-practices)).
- Plan mode is not a sandbox: "a shell command that runs during planning can change your files"
  ([permission modes](https://code.claude.com/docs/en/permission-modes)). A reviewer that cannot
  edit is an agent limited to read tools, "enforced by Claude Code rather than requested in a
  prompt" ([best practices](https://code.claude.com/docs/en/best-practices)).

**Google (Gemini in Antigravity).**

- "Use Neon for complex software engineering, knowledge work, and science workflows"
  ([Gemini 4 Neon](https://aistudio.google.com/docs/whats-new-gemini-4-neon)).
- "Start with `high` for most complex tasks, and reserve `xhigh` for hard, multi-step problems
  where `high` falls short." `medium` is for "Interactive coding, live UI prototyping, responsive
  chat, and latency-sensitive tool calls" ([thinking levels](https://aistudio.google.com/docs/thinking)).
- Carbon is "Built for long-horizon asynchronous work and deep verification"; pick "the lowest
  `thinking_level` that passes your quality bar" ([choosing a model](https://aistudio.google.com/docs/choosing-a-model)).
- Helium (new on 2026-12-18) is "built for focused execution, high-frequency coding workflows, and
  parallel subagent tasks" ([Antigravity models](https://antigravity.google/docs/models)) and
  "matches Gemini Hydrogen's top intelligence score at its High setting while using over 40% fewer
  output tokens" ([Helium in Antigravity](https://antigravity.google/blog/gemini-helium-in-google-antigravity/)).
- Plan mode uses "read-only search and file-viewing tools" ([CLI modes](https://antigravity.google/docs/cli/modes/));
  `agy -p` "still exits cleanly with `0`" when actions were blocked, "so scripts should check its
  output" ([unattended runs](https://antigravity.google/docs/learn/permissions-and-unattended-runs/)).
- Not documented as of 2026-12-18: what Hydrogen is meant for, Helium's recommended thinking level,
  the `gemini-pro-orchestrator` ids by that name, and any Carbon outage (the docs still list Carbon).

**OpenAI (Codex).**

- GPT-6.3 Astra: "choose it for demanding work across code, apps, or research". "High and Extra
  High suit difficult work with multiple steps"; "Most tasks do not need Max or Ultra"
  ([models](https://learn.chatgpt.com/docs/models)).
- "If GPT-6.2 Sol is available to you, start there for most tasks"; "Extra High for long, agentic,
  reasoning-heavy tasks" ([best practices](https://learn.chatgpt.com/guides/best-practices)).
- In the API, `xhigh` is for when "your evals show a clear benefit that justifies the extra latency
  and cost" ([reasoning](https://developers.openai.com/api/docs/guides/reasoning)).
- "By default, `codex exec` runs in a read-only sandbox" ([non-interactive mode](https://learn.chatgpt.com/docs/non-interactive-mode)).
- Not documented: which model or effort suits review rather than implementation.

## The fleet's defaults against those rules

| default (roster) | the sources | for the owner |
|---|---|---|
| Opus 5.6 is the Claude workhorse at `high` for A, C and D | Anthropic starts at `medium` | Owner decision, 2026-12-21. A cheaper measured effort can take over through `Roster.pick` on a roster fallback. |
| Opus `xhigh` allowed, cap `max` | `xhigh` on measured gain or runs over 30 min; `max` discouraged | kept by the owner, 2026-12-19, efficiency: Opus runs at `high`, higher only by hand |
| Codex Astra at `high`, never `xhigh` (cap `high`) | **contradicted** for long agentic work, where Extra High is recommended | kept by the owner, 2026-12-19, efficiency (Astra `xhigh` costs 5.0 %wk/h against 2.3 at `high`, below) |
| Gemini at `medium` at most (cap `medium`) | **contradicted**: Google starts complex coding at `high`; `medium` is the interactive tier | kept by the owner, 2026-12-19, efficiency (Neon `high` costs 2.1 %wk/h against 0.8 at `medium`) |
| Sol 6.2 stopped | **contradicts** OpenAI's "start there for most tasks" | an owner policy; recorded, not changed |
| Fable stopped | consistent: Fable is the escalation | the owner, 2026-12-19: its usage is too high, the same problem as Carbon |
| Mythos 5, 5.1 and 5.2 stopped (on Anthropic's models page since `models --check` of 2026-12-18) | not addressed | the owner, 2026-12-19: their usage is too high, the same problem as Carbon |
| Carbon stopped (404s since 2026-12-15) | not addressed; Carbon is for background verification, not speed | — |
| B on Claude runs `claude -p` with read tools only: `--restricted --strict-mcp-config --tools Read,Grep,Glob --permission-mode dontAsk` | confirmed: "limited to read tools, enforced by Claude Code"; plan mode alone let a shell command write | fixed (owner, 2026-12-19): no shell, so the launch writes the diff, the files at the reviewed head when HEAD moved, and the issues beside the run (`<run>.diff`, `.files/`, `.issues.md`) and the goal names them |
| B with `codex exec -s read-only` | confirmed | — |
| B with `agy --mode plan` | read-only tools confirmed; shell blocking undocumented; `-p` exits 0 when blocked | the dispatcher already requires a success marker and nonempty findings |
| agy reviews Claude work first: Neon, and Opus in agy's Claude pool for engine work. Codex is out of the review order since 2026-12-25, until the owner renews the ChatGPT subscription; before that it reviewed only when both agy pools were over their line | not addressed; a fresh reviewer is supported | the owner, 2026-12-23: Codex "basically only for the Unreal Engine stuff, everything else Claude and Antigravity". Opus on Claude's engine work is a review by the same model family |
| A fix diff's review (task-loop 5c) goes to another family on a pool under its line: `fleet.py fix-reviewer` | a fresh reviewer is supported | the owner, 2026-12-19: an over-line pool is refused here too; a C round's review had run on Neon at its 95 % line |
| With every other pool over its line, B is a fresh session on A's provider (owner, 2026-12-18) | a fresh reviewer is supported; no source covers a same-family review | the findings file and the PR body say the cross-provider review was replaced |

## Usage per model and effort

`fleet.py usage --models` reads the ledger's finished stage runs: how far each run moved its
meter's weekly percentage, over its wall hours, per (provider, model, effort), and per stage. Every
other session on the same meter moves it too, so `%wk/h` is a ceiling; `solo` counts only runs no
other finished fleet stage run overlapped on that meter, a run left out of the samples included
(the orchestrator and whole-loop sessions stay invisible). A run whose meter fell (a weekly reset)
or has no readings is left out and counted. `--write` records the numbers in the roster's `usage`
blocks with the date, merging two ids of one entry that ran at the same effort; the seeds known
before the ledger had samples stay beside them.

From the ledger on 2026-12-18 (2026-12-14 on; 5 runs left out for a weekly reset):

| model | effort | runs | wall h | %wk/h | solo runs | solo %wk/h |
|---|---|---|---|---|---|---|
| claude-opus-5-5 (Claude plan) | high | 29 | 59.2 | 1.0 | 10 | 0.9 |
| gpt-6.3-astra (Codex) | high | 77 | 47.5 | 2.3 | 23 | 2.3 |
| gpt-6.3-astra (Codex) | xhigh | 18 | 23.0 | 5.0 | 2 | 2.4 |
| gemini-4-neon (agy Gemini pool) | high | 31 | 22.9 | 2.1 | 11 | 1.7 |
| gemini-4-neon (agy Gemini pool) | medium | 9 | 13.7 | 0.8 | 0 | — |
| claude-opus-5-5 (agy Claude pool) | high | 5 | 0.6 | 23.5 | 3 | 32.9 |

Seeds: Astra ~0.5 % weekly per worker-hour and Carbon at `high` ~3.5–4 % per job-hour (the owner's
snapshots). The ledger's Astra figure is four times the seed, and its solo runs agree with it, so
the seed is stale or was taken over a different mix of work. agy's Claude pool moves in whole
percents over runs of a few minutes, so its figure is not yet a rate.

## The new-model check

`fleet.py models --check` lists `agy models`, `codex debug models` (the ids it shows users) and the
Claude models (the API's `/v1/models` when `ANTHROPIC_API_KEY` is set, otherwise Anthropic's
[models overview](https://platform.claude.com/docs/en/about-claude/models/overview), generation 5
on, any family name, so a new family shows without a code change), diffs them against the roster
and prints, per provider, `new: <family>-*: trial?`, `vanished: <ids>` (runnable roster ids the
provider no longer lists) or `matches the roster`. Exit 0 matches, 3 something changed, 1 a listing failed. The watcher runs it every 7 days and prints its
lines as `models-check ...` in its log, which the orchestrator reads; a manual run records nothing.

## Trial procedure for a new model

1. **List it.** Add the model to the roster with `status: trial`, its pool, efforts, the owner's
   cap and the provider's rules for it (`guidelines`: the roster refuses a runnable entry without
   them). A trial model runs only when named by hand; no default or fallback picks it, and an
   automatic stage does not inherit it from A.
2. **One review with known answers.** Run it as stage B on a PR whose findings are known (a merged
   PR's CodeRabbit threads and the B review it had) and whose stage A ran on another provider than
   the trial model's: a hand launch of B on A's own provider is refused, whatever the model:
   `fleet.py launch <slug> --stage B --provider <p> --model <id>`. Compare its findings with the
   known ones: real bugs found, false alarms, misses.
3. **One small real task.** Give it one effort-3 task as stage A or C and let the loop run.
4. **Judge from the ledger.** `fleet.py ledger <slug>` and `usage --models` give its cost per hour
   and per stage; count the findings CodeRabbit raised afterwards and any dead or hung session.
5. **The owner decides, on the ratio.** Report the three numbers (findings against the known set,
   CodeRabbit's later findings, %wk/h) beside the incumbent's on the same pool: a trial that does
   good enough at a lower %wk/h is the routing principle's pick. Only the owner moves it to
   `approved` or `stopped`, with the date and reason in the roster.

Candidates on 2026-12-18: Gemini Helium first, then Hydrogen, once the Gemini pool resets on Monday
2026-12-21 at 11:48.
