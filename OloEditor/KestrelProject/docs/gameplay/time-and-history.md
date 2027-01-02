# Time, calendar and historical operation

Status: consolidated v1.0 draft, adopted into the repository 2026-11-27 as documentation only (nothing here is implemented or human-playtested by adoption). Approved directions below are full-game design unless explicitly scoped; candidate algorithms, exact values and validation plans are not approved implementation mandates.

Implemented since adoption: the continuous calendar, pause, five speeds and advance-to with stop conditions ([simulation clock](../validation/simulation-clock.md)), RNG domains, reseeding and the state digest ([deterministic core](../validation/deterministic-core.md)), and versioned save blocks that refuse other versions ([D-6](#d-6)), under one KESTREL save version whose refused saves are backed up and explained ([save and resume](../validation/save-and-resume.md)). Nothing is human-playtested.

## Design contract

All ordinary play uses one continuous calendar with pause, five speeds and configurable intelligent advancement. Player-selectable calendar compression and day/year pacing are rejected. Internal experiments may vary parameters; one hour per year is a hypothesis, not a guarantee. Process intervening consequences, including nights and off-season, rather than silently removing them. Decouple animation and authoritative simulation.

Preserve RNG state by default, support optional future reseeding and diagnostic save lineage. No Ironman mode or ordinary reload penalties. Replay from a versioned initial state and timestamped commands; same seed/actions must give equivalent authoritative results across camera, speed, presentation presets, save/load and headless execution. A change of regional ruleset, such as simplified or frozen inactive-region operation ([T-08](#t-08), [T-11](#t-11)), is a different ruleset and need not replay equivalently (owner clarification, 2026-11-27). Keyed independent streams are a candidate, not a mandated algorithm.

Tester saves are generally preserved across ordinary playtest updates; a breaking change is versioned and announced, and an incompatible save is backed up and rejected without mutation, never silently overwritten ([AUD-27](#aud-27)). Until release there are no migrations: a save from another version is refused, unless the newer build can read it as it is ([D-6](#d-6)).

## Decision records

<a id="t-01"></a>

### T-01

**Disposition:** Accepted.

Hybrid continuous calendar and optional advancement over routine periods; discrete simulation ticks conceptually similar to grand-strategy games, at a cadence suitable for KESTREL rather than necessarily hourly. Provide pause and five selectable speed levels (1–5); actual multipliers and tick intervals are tunable.

<a id="t-02"></a>

### T-02

**Disposition:** Accepted as playtest target.

Approximately one hour of effective play per simulated year is the initial pacing hypothesis, not a fixed clock multiplier or mandatory year length. Era locking remains a separate unconfirmed option.

<a id="t-03"></a>

### T-03

**Disposition:** Partially accepted.

Day/night and seasonal effects should matter, including after-hours grooming. Owner is unsure whether non-skiing periods (late spring, summer, autumn) should be skipped or compressed and does not want repetitive nightly popups. Simplified summer initially; genuine summer activities eventually, including hiking, mountain biking, golf and alpine/mountain coasters or summer toboggan runs. Winter sledding (Schlittenfahren) is also a candidate activity. Specific activities and release scope are not committed.

<a id="t-04"></a>

### T-04

**Disposition:** Accepted.

Pause, five speeds and event-based advancement with configurable stop conditions. Speed changes alone must not change simulation outcomes. Routine operations should not require acknowledgment or repetitive intervention.

<a id="t-05"></a>

### T-05

**Disposition:** Preferred direction; validate.

Owner leans toward instant construction; fun takes precedence over realistic construction schedules. Immediate construction is the recommended default after comparison with competing games. Persistent plans and cosmetic construction effects are compatible. Optional scheduled projects in advanced settings or selected scenarios remain a hypothesis, not a requirement. Winter replacement feasibility is not itself a reason to mandate waiting.

<a id="t-06"></a>

### T-06

**Disposition:** Accepted direction.

Mix historical availability with player-controlled research/organizational expertise and improvements. Prioritize enjoyable progression rather than literal simulation of invention by resort operators. Exact research costs, gates and branches remain open.

<a id="t-07"></a>

### T-07

**Disposition:** Accepted.

Historical eras change more than available equipment. Older equipment can have lower throughput, lower comfort and higher failure rates, with condition and maintenance contributing rather than arbitrary age penalties alone. Broader era-specific tourism, expectations, architecture and regulatory changes are desired; exact data and scope remain open.

<a id="t-08"></a>

### T-08

**Disposition:** Accepted for prototyping; AUD-08 controls.

Shared empire calendar or independent regional calendars, explained before selection. Connected or directly competing resorts within a region must share its clock. Test detailed delegated, simplified global and frozen independent-region presets. Cross-era capital, technology, acquisitions, obligations and mode transitions remain open.

<a id="t-09"></a>

### T-09

**Disposition:** Accepted.

Scenario-specific deadlines, sustained targets and open-ended objectives; continue playing after success.

<a id="t-10"></a>

### T-10

**Disposition:** Accepted; constrained by AUD-02.

Compare pacing parameters and time presentation in internal prototypes. Ship one coherent continuous calendar, not player-selectable calendar compression. Track waiting, interruptions and speed changes. Intelligent fast-forward and stop conditions are configurable.

<a id="t-11"></a>

### T-11

**Disposition:** Accepted; clarified by G-17 and AUD-19.

Separate rendering, authoritative simulation ticks, operational time, calendar and regional scheduling. Never let FPS, viewing distance or speed silently change gameplay. Explicit simplified inactive-region mode is a separately chosen ruleset for testing, not rendering LOD. Headless and interactive rules agree.

<a id="aud-02"></a>

### AUD-02

**Disposition:** Accepted baseline.

One coherent continuous calendar with pause and five speed levels; configurable intelligent fast-forward targets and stop conditions. Owner explicitly rejects player-configurable calendar compression or day/year pacing: central gameplay requires a consistently balanced model. Internal experiments may compare pacing parameters; approximately one hour per year is a playtest hypothesis, not a shipping guarantee. All intervening economic, weather, snow, guest and research consequences must be processed; speed must not silently change outcomes. Off-season presentation and acceleration remain open.

<a id="aud-03"></a>

### AUD-03

**Disposition:** Accepted.

Preserve random state by default; optional reseeding of future uncertainty, deterministic action replay and save/load lineage for diagnostics. Owner explicitly rejects Ironman-style mode. Do not punish ordinary reloads. Independent keyed RNG domains and stable event identifiers are proposed implementation approaches. Restore authoritative state including randomness, validate camera/preset/speed/headless/save equivalence for identical actions, and record version/seed provenance. Exact reseed scope and lineage persistence remain implementation questions; no intrusive anti-cheat.

<a id="aud-27"></a>

### AUD-27

**Disposition:** Accepted (owner decision, 2026-11-28).

External tester saves are generally preserved across ordinary updates, through explicit migration of supported versions. Breaking changes will occur: they are versioned and communicated, the old save is safely backed up, and an incompatible save is clearly rejected without mutation; nothing is silently overwritten or lost. Saves carry versioned authoritative state, RNG state, the ledger, content IDs and fingerprint, and operating history. Internal experimental formats need not be supported indefinitely, and there is no guarantee of migrating every prototype. Provenance: [owner decisions of 2026-11-28 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7241796309), Q13.

<a id="d-2"></a>

### D-2

**Disposition:** Accepted (owner decision, 2026-12-09).

The state digest of matching simulation state is equal on Windows and Linux x64. Implemented by #1985 ([comparison semantics](../validation/deterministic-core.md#comparison-semantics)); both CI platforms check the same golden digests. Provenance: [owner decisions of 2026-12-09 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990), item 2.

<a id="d-4"></a>

### D-4

**Disposition:** Accepted (owner decision, 2026-12-09).

Replay checkpoints are keyed by simulated time, never by engine steps or wall-clock time. The clock's wall-clock step budget decides only how much simulated time a frame covers, never what happens at a simulated instant ([achieved rate and saturation](../validation/simulation-clock.md#achieved-rate-and-saturation)). Replay checkpoints themselves are #1849's work. Provenance: [owner decisions of 2026-12-09 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990), item 4.

<a id="d-6"></a>

### D-6

**Disposition:** Accepted (owner decision, 2026-12-09); narrows [AUD-27](#aud-27) until release.

Until release, a save written by another format version is refused, not migrated: there are no save migrations before release. This narrows AUD-27's migration of supported versions for the pre-release period; AUD-27's other rules (versioned, announced breaks; refusal without mutation; nothing silently overwritten) still apply. A module may still name an older version its blocks can read (`GameModuleRegistry::SetSaveVersion`), where nothing has to be translated. KESTREL's save version is 28, and it reads 27 too until the tests no longer need the owner's resorts of 1 January 2027; the game content they were made with is named in `KestrelModule.cpp` (`AddLoadedContent`), and a save of any other content is refused. Every save block is written in one version and refuses any it does not name as readable. Most read only the one they write; [construction](construction-transactions.md#state-saves-and-the-digest), for example, writes 11 and still reads 10. Provenance: [owner decisions of 2026-12-09 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990), item 6.

<a id="d-13"></a>

### D-13

**Disposition:** Accepted (owner decision, 2026-12-09).

At speed 5 the sky shows real day and night, smoothed, instead of pinning the sun at noon. Delivered by #1993: every numbered speed shows the calendar's own solar hour, and the sky and its ambient light change without steps ([simulation clock](../validation/simulation-clock.md#presentation)). Provenance: [owner decisions of 2026-12-09 on #1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727#issuecomment-7551880990), item 13.

<a id="d-25"></a>

### D-25

**Disposition:** Accepted (owner decision, 2026-12-22).

A new game starts on 1 November 1950, not in January. The mountain opens green and brown, the player builds before the season, and the first snowfall is the first big moment. October 1950 is simulated with the existing snowpack and the seeded weather before the game opens, without time passing for the player, so the high peaks can already be white while the valley is still green. The First Descent lab stays in January, with snow to ski on. The opening money and the first loan must last until the first guests, also in a winter that begins late. Fixtures, traces and labs keep their own start dates, and saves made before the change keep theirs.

Delivered by #2169 ([the start of a world](../validation/simulation-clock.md#the-start-of-a-world), [the October](snowpack.md#before-the-first-day)). The values that make a late winter survivable stay tunables. Provenance: [owner decision of 2026-12-22 on #2169](https://github.com/drsnuggles8/OloEngineBase/issues/2169#issuecomment-7949361285).

<a id="d-37"></a>

### D-37

**Disposition:** Accepted (owner decision, 2026-12-26). Not built yet: [#2340](https://github.com/drsnuggles8/OloEngineBase/issues/2340).

**The version for mid-2027 covers the whole time from 1950 to 2027.** "I want the full 1950-2027 in for mid-2027" ([#1727](https://github.com/drsnuggles8/OloEngineBase/issues/1727)). This replaces the limit of about 1965. The answers that go with it:

1. A winter takes 1 to 2 hours to play.
2. A new game can start in any year from 1950 to 2027.
3. There are no named eras and no change of everything on one day: each lift, machine, jacket and car has its own year. New technology comes on 1 November, before the season, not on 1 January: what the history gives the year 1952 can be researched from 1 November 1951 (owner decision, 2027-01-01; [how](research.md#the-tree-is-content)).
4. Guests expect more over the years. Old lifts keep working, and nobody is forced to replace them.
5. The climate changes as it really did, by region, from historical data.

Whether prices rise is open.

<a id="d-38"></a>

### D-38

**Disposition:** Accepted (owner decision, 2026-12-26).

On the last day of the winter season the game stops once and shows one page with the season's result. From there the player advances to 1 November, as in a new game, or to the first snow, or simply goes on. No spring, summer or autumn content is built for its own sake: summer becomes worth stopping for once there is something real to run in it, starting with chairlifts, which then earn a little by themselves. This settles for now the question T-03 left open, whether the months without skiing are skipped.

The first snow is the first morning on which it snows in the valley, looked for from 1 October on. The page says before the player goes on what the months until then cost. Delivered by #2179 ([the season's end](../validation/simulation-clock.md#the-seasons-end)), without summer income. Provenance: the owner's decision and answers of 2026-12-26 [on #2179](https://github.com/drsnuggles8/OloEngineBase/issues/2179).

## Validation and acceptance (proposed test focus)

Compare normal-day durations, fast-forward throughput, season pacing and visual motion; verify seed/action equivalence and absence of skipped expenses or RNG changes.

## Related design decisions

[AUD-08](empire-and-acquisitions.md#aud-08), [AUD-19](../validation/automated-balancing.md#aud-19), [G-17](guests-and-networks.md#g-17), [P-11](progression-and-research.md#p-11), [P-17](progression-and-research.md#p-17), [V-13](../validation/automated-balancing.md#v-13)

See [decision index](../DECISIONS.md) and [open questions](../OPEN_QUESTIONS.md).
