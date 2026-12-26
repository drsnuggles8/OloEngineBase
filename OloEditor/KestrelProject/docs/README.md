# KESTREL — Game design documentation

Consolidated v1.0 draft • 2026-11-27 • adopted into the repository at `OloEditor/KestrelProject/docs/` on 2026-11-27. Synthesized from owner-reviewed register v0.15 and consistency audit v0.4. Adoption is not evidence of implementation or human playtesting, and it does not change the existing milestone.

## Start here

- [Vision](VISION.md) — product identity, core loop and milestone boundary.
- [Constitution](CONSTITUTION.md) — approved overarching principles.
- [Decision index](DECISIONS.md) — canonical location and status for every recorded decision.
- [Open questions](OPEN_QUESTIONS.md) — remaining experiments, tunables and decisions.
- [Agent guide](AGENT_GUIDE.md) — when these documents apply to a task, what to read, and what gameplay plans, PRs and reviews must contain.

## Authority and precedence

The latest owner-approved dispositions supersede older conflicting proposals. The topic documents contain current contracts and individually identified decisions; an accepted direction does not approve numerical examples, implementation options or unresolved parts. `OPEN_QUESTIONS.md` and sections explicitly labeled proposed are not requirements. The archive is historical evidence only. Existing repository instructions and north-star milestone remain in force; resolve conflicts with the owner, not by silently changing either. In the repository those are [CLAUDE.md](../../../CLAUDE.md), the [north star](../../../docs/process/north-star.md) (the vertical slice's scope and date) and [ADR 0027](../../../docs/adr/0027-kestrel-lives-in-the-engine-repo-as-a-second-project.md) (the engine/game boundary).

## Topic specifications

- [Construction and terrain editing](gameplay/construction.md)
- [Construction transactions: commands, lifecycle and refusals](gameplay/construction-transactions.md) — technical contract of the native module (#1850).
- [Time, calendar and historical operation](gameplay/time-and-history.md)
- [Guests, transport and piste networks](gameplay/guests-and-networks.md)
- [Piste network model and native interfaces](gameplay/piste-network.md) - corridors, directed routing, named pistes and construction commands (#1845) and the [trail tool](gameplay/piste-network.md#building-a-named-trail) (#1742).
- [Economy, finance and recovery](gameplay/economy.md)
- [Resort ledger: accounts, sign conventions and posting rules](gameplay/ledger.md) — technical contract of the native module (#1844).
- [Snow, mountain operations and weather](gameplay/snow-and-weather.md)
- [Slice Valley snowpack](gameplay/snowpack.md) — hourly water balance, skier traffic, terrain maps and the EXP-06 benchmark (#1737).
- [Geography and land development](gameplay/geography.md)
- [Empire, ownership and acquisitions](gameplay/empire-and-acquisitions.md)
- [Fair competition and AI operators](gameplay/competition.md)
- [Scenarios and sporting events](gameplay/scenarios-and-events.md)
- [Progression, research and personal mastery](gameplay/progression-and-research.md)
- [What there is to do when the resort is already big](gameplay/built-out-resort.md) — **proposal, not approved** (#2181): six ideas for always having something new to build, first a toboggan run.
- [Snow parks: what the player builds and why](gameplay/snow-parks.md) — approved design (#2203): small jumps on a ski run, parks with several lines, a natural park, landings, wear and the research packages. With [the full list of pieces](gameplay/snow-park-pieces.md) and its sources.
- [Lift tickets: what the player sells and why](gameplay/ticket-types.md) — approved design, not built (#2211): the kinds of ticket, how guests choose, the ticket office, the research packages and the build order.
- [Research and the 1950s tech tree: statuses, command, views and save](gameplay/research.md) — technical contract of the native module (#1752).
- [Operated lifts: the machine, queues, gates, costs, views and save](gameplay/lifts.md) — technical contract of the native module (#1743).
- [The lift tool: a line, its towers, its refusals and its crossings](gameplay/lift-tool.md) — technical contract of the native module (#1741).
- [Guests: day visitors, routes, needs and satisfaction](gameplay/guests.md) — technical contract of the native module (#1745, #1746).
- [Ski patrol: opening sweeps, crash response and avalanche duties](gameplay/patrol.md) — technical contract of the native module (#1857).
- [Reputation and the star rating: what counts, the switch, views, the panel and save](gameplay/reputation.md) — technical contract of the native module (#1860).
- [Ski school: lessons, instructors, prices and skill](gameplay/ski-school.md) — technical contract of the native module (#1859).
- [Problems: what does not work, why, and what helps](gameplay/problems.md) — one source of causes for the list, the panels and the pointer (#2177).
- [User experience and interaction](experience/UX.md)
- [Sketches for pistes, messages, Advance, research and the resort map](experience/mockups/2026-12-piste-ui/README.md) — approved as the starting point (#2287, #2288, #2294 to #2296), not built.
- [Camera and mouse pointer: how they behave](experience/camera-and-pointer.md) — for the owner's trial (#2205).
- [Advisors, automation and onboarding](experience/advisors-and-onboarding.md)
- [Art direction, animation and audio](experience/art-direction.md)
- [Resort sound](experience/resort-sound.md): what drives each ambience bed, where the sounds come from and what a person must still judge (#1756).
- [Winter look](experience/winter-look.md)
- [Modding, content integrity and sharing](content/modding-and-sharing.md)
- [Regional and historical data](content/regional-and-historical-data.md)
- [Environment quality standard: trees, rock and ground](content/environment-quality-standard.md) — what they must look like at each distance (#2166).
- [Human playtesting and findings](validation/playtesting.md)
- [Player stories](validation/player-stories.md) — ten short games a session plays in the packaged build before the owner gets it, and what every playtest finding answers.
- [Automated balancing, replay and acceptance](validation/automated-balancing.md)
- [Deterministic core: random-number domains and the state digest](validation/deterministic-core.md) — technical contract of the native module (#1841).
- [CP0 headless fixture and population ladder](validation/headless-fixture.md) — run the same simulation core in repeated and paired seed batches and record its synthetic scale (#1848).
- [Content definitions: schemas, IDs and the content fingerprint](validation/content-definitions.md) — technical contract of the native module (#1843).
- [Slice Valley weather](validation/climate-weather.md) — climate provenance, local queries, forecasts and verification (#1735).
- [Measured winters of the start valley](validation/weather-history.md) — source, licence, gaps and import of the daily weather of 1950–2025, and the simulated snow depth against the measured one (#2184).
- [The first winter of a new sandbox](validation/first-winter.md) — how often the first run opens after a start on 1 November, and what that does to the money (#2169).
- [Simulation clock and calendar](validation/simulation-clock.md) — technical contract of the native module (#1842): the tick model, the calendar, speeds, stop conditions and rate reporting.
- [Save and resume: the versioned KESTREL save](validation/save-and-resume.md) — technical contract of the native module (#1755): what a save holds, the save version, refusal, backup and the message.
- [Steam distribution, feedback and privacy](validation/steam-and-feedback.md)
- [Integrated checkpoints and roadmap reconciliation](validation/production-checkpoints.md)
- [Scenario catalogue](content/scenario-catalogue.md) — candidate scenarios.
- [Asset catalogue](content/asset-catalogue.md) and [asset quality standard](content/asset-quality-standard.md) — what the slice needs through about 1965, how good it has to be, and the three reference assets (#2147, proposed); [reference photographs](content/reference/NOTICE.md).
- [Mountain quality standard](content/mountain-quality-standard.md) — what ridges, faces and the horizon must look like at 500 m, 2.5 km, 10 km and beyond, and how the shape is added without moving the ground (#2173, direction approved 2026-12-22); [reference photographs](content/reference/mountain/NOTICE.md).
- [Gameplay feature acceptance template](validation/acceptance-template.md) — the design-acceptance block for gameplay plans and PRs.

## Archive

[Workshop and audit history](archive/README.md). Prior versions are unmodified.

## Integration status

The v1.0 draft package was prepared without repository or Steam writes. On 2026-11-27 it was adopted here unchanged except for mechanical integration: status lines, navigation (this file, the archive index), links to the repository's own documents, and the [agent guide](AGENT_GUIDE.md) and [acceptance template](validation/acceptance-template.md), which were reconciled with the repository's agent workflow. Every archived snapshot is byte-identical to the package.

The repository's agent instructions now route KESTREL gameplay work here: `CLAUDE.md` names this directory, `.claude/rules/kestrel-design.md` loads the agent guide when a file under `OloEditor/KestrelProject/` is touched, `/start-work` §5a puts a *Design context* section in a gameplay task's `HANDOVER.md`, and the task loop requires a *Design validation* section in its PR. Codex reaches the same files through `AGENTS.md`. Engine-only work does not load this corpus.

Not done by adoption: no code, asset, issue, milestone or Steam setting changed, no decision was revised and no open question was resolved. The initial requirements-to-code-and-backlog reconciliation ([AUD-18](validation/production-checkpoints.md#aud-18), EXP-17) was completed on 2026-11-28: the [integrated audit v0.3](validation/backlog-audit-v0.3.md) records the owner decisions AUD-21 to AUD-28, the milestone issues they produced, the dependency graph and the playable checkpoints.
