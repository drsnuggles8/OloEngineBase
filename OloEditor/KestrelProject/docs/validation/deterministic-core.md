# Deterministic core: random-number domains and the state digest

Status: implemented by [#1841](https://github.com/drsnuggles8/OloEngineBase/issues/1841) in the native game module (`OloEditor/KestrelProject/Source/Kestrel/Simulation/`). This is a technical contract, not a design decision: it implements the direction of [AUD-03](../gameplay/time-and-history.md#aud-03) and answers the generator part of the open question EXP-04 in [OPEN_QUESTIONS.md](../OPEN_QUESTIONS.md). The rest of EXP-04 (reseed scope as a player feature, lineage persistence policy, replay and version compatibility) stays open.

**Every KESTREL system draws random numbers from its own domain, never from the engine's thread-local stream, and every test that compares two simulation states compares their state digests.**

## Random-number domains

A domain is one independent generator per subsystem: `Weather`, `Snow`, `Guests`, `Lifts`, `Economy`, `Events` (`KestrelRngDomains.h`). A draw in one domain never changes the numbers another domain produces. That is what lets a later feature add a weather draw without shifting which skier falls on which run.

- **A domain's sequence depends only on the world seed and the domain's name.** Domain `d` starts as `PCG32(seed = SplitMix64(WorldSeed XOR id(d)), stream = id(d))`, where `id(d)` is the FNV-1a-64 hash of the name (`"Kestrel.Weather"`). Its position in the table does not matter, so adding a domain changes no other domain. Renaming a domain makes it a new domain.
- **A system draws only from the domains it declares.** It writes the domain's scheduler channel `Kestrel.Rng.<Domain>` and reads `Kestrel.Simulation`. Two systems that draw from one domain are then ordered by the scheduler, so their draws interleave the same way on every run (`KestrelSimulation.h` shows the pattern).
- **Draws are defined bit for bit** in `KestrelRng.h`: 32-bit and 64-bit integers, unbiased bounded integers (Lemire's method), floats on the exact `2^-24` and `2^-53` grids, and a chance roll. No `std::` distribution is used anywhere. Their algorithms are implementation-defined, so MSVC and libstdc++ would give different numbers for the same generator state.
- The engine's `FastRandom` global stream (#452) stays for engine use: particles, presentation, tools. KESTREL code does not draw from it.

### The generator

**PCG32** (XSH-RR 64/32, M. E. O'Neill 2014), with a selectable stream per domain. Chosen because:

| need | PCG32 | alternatives considered |
|---|---|---|
| state that saves and digests cheaply | 16 bytes: two `u64` | xoshiro256++ 32 bytes; `std::mt19937` 2.5 KB |
| independent sequences per domain | 2^63 streams by increment; starting states mixed through SplitMix64, so related seeds never give related streams | xoshiro256++ needs `jump()` per domain; the engine's `PCG32Algorithm` has one fixed increment and no state restore |
| the same numbers under every compiler | integer arithmetic only, reference vectors pinned by a test | `std::` distributions differ between standard libraries |
| output sized for the simulation | 32-bit draws match `f32` state; 64-bit draws on request | xoshiro256++ produces 64 bits per step, half wasted on `f32` |

A counter-based generator (Philox) would let a draw be keyed by an entity and a tick rather than by order. If a later system needs per-agent keyed draws that stay stable under population changes, add that as a separate helper. It does not replace the domains.

### Where the state lives

The world's `KestrelSimulationComponent` holds `WorldSeed` (authored in the scene file; the inspector shows it read-only, as it shows every 64-bit field), the six generators and the reseed lineage. There is one per scene. A scene that does not author it gets one, with the default seed `0x4B45535452454C31` ("KESTREL1"), on a fixed entity (`0x4B45535452454C53`) at its first simulation step. A random entity id would make two runs of one scene differ. With two components (a duplicated entity), every reader uses the one with the lowest entity id, and the `Kestrel.Simulation` system logs an error.

### Saving, loading and reseeding

- **Generator state is authoritative state.** It is copied into Play, saved by every save-game and restored by every load. A reloaded game draws exactly the numbers the saved one would have. There is no Ironman mode and no reload penalty ([AUD-03](../gameplay/time-and-history.md#aud-03)).
- **Reseeding is one explicit command, `Kestrel.ReseedFutureUncertainty`** (`NewSeed`, `DomainMask`). It replaces the masked domains with the generators `NewSeed` gives them and leaves everything already simulated alone. Reseeding every domain with `S` gives exactly the domains of a new world seeded with `S`. `WorldSeed` stays the world's provenance.
- **Every reseed is recorded in the lineage**: the simulated second it applied at (the [clock](simulation-clock.md)'s current second, the same at every speed), seed and mask. The lineage keeps the latest 65 536 records and counts the older ones it dropped, so every save stays loadable. It is saved with the game for diagnostics and is not in the state digest, because the generators it changed are.
- The save block is versioned (version 2; version 1 recorded the engine's step count in the lineage and is refused). Domains are matched by stream id, not position. A domain the save lacks starts from the world seed. A domain the build lacks, a domain listed twice, an even PCG32 increment, or more than 65 536 lineage records fails the load instead of loading wrong state.

## The state digest

`Kestrel::StateDigest::Compute(scene)` returns one 64-bit value. Its printed form is `kestrel-state-v<version>@<schema fingerprint>:<value>`, with both hashes in 16 hex digits. It is the same value everywhere it is shown.

| where | how |
|---|---|
| tests | `StateDigest::Compute`, or `GameModuleHost::ComputeActiveStateDigest` |
| editor | MCP tool `olo_game_state_digest` (the playing copy in Play mode) |
| OloServer | console command `digest`, and one log line after every scene load |
| headless fixtures | the `digest` field of each [CP0 batch report](headless-fixture.md) |

The headless runner compares the scheme, version, schema fingerprint and value for equal
fixture, configuration, seed, content fingerprint and completed steps. The
fixture tests compare same-process repeats, independent server processes,
the editor-style accumulator and a save-game continuation.

A world pins one content snapshot at startup and when it restores a checkpoint
(owner decision D-1, #1982). Hot reload updates the definitions available to the
next world. A checkpoint requires a matching content fingerprint before replacing
the running state.

### Definition

The digest is XXH64 (seed 0) over this sequence of writes, made with the engine's `CanonicalHasher`:

1. The string `kestrel-state`, followed by the `u32` version (`StateDigest::kVersion`), now `29`.
2. Section `Kestrel.Clock` ([simulation-clock.md](simulation-clock.md)): the calendar's rules (`i32` StartYear, then `u32` StartMonth, StartDay, TickSeconds, SkiSeasonOpenMonth, SkiSeasonOpenDay, SkiSeasonCloseMonth, SkiSeasonCloseDay, LiftsOpenMinute, LiftsCloseMinute), then the clock's state: `u64` Now, CalendarCursor, `u8` StartDelivered, `u64` DeliveredAtNow, NextSequence, the accrued LiftsOpen, Night and OffSeason seconds, `u32` event-class count and a `u64` delivered count per class, then `u64` queued-event count and every queued event in (Due, Sequence) order as `u64` Due, Sequence, Payload, `u32` Kind, `u8` Class. The pacing (speed, simulated time owed, an advance in progress, the last stop) and the rate report are not included. A scene without the clock is digested as the default clock, which its first step creates.
3. Section `Kestrel.Construction` (#1850). Writes a site presence flag, then the parcel ID, whether its terrain was initialized, the presence flag and `u64` value for the pinned terrain fingerprint, then the rights holder, opening capital, refund and recovery basis points, test duration, test and demolition costs, and the next record ID. (Version 11 removed the counted list of inherited prototype footprints that followed: the prototype-site migration is retired, #1849. Version 14 moved the next asset ID to the ledger, #1990.) Writes the record count and each [construction record](../gameplay/construction-transactions.md#records) in ascending record-ID order. A record includes its record and asset IDs, `u8` kind (added in version 14), stable definition ID, its footprint as a `u32` point count with each point's two `f32` coordinates, the `f32` half width and target height, center, size, paid cost, land and rights reservation, terrain signature, dependency and effect sources, its terrain deltas (a `u32` count, then for each its `u32` X0, Z0, width and depth, a `u32` count and every `f32` offset; one delta without the leading count before version 27), its ground sources (a `u32` count and each `u64` record ID; added in version 25, #2157) and forest delta (a `u32` count and every `u32` sample, then a `u32` count of the areas cleared at lift stations, each a `u32` corner count and every corner's `f32` X and Z; the areas were added in version 27, #2157), the `u64` piste ID (zero for a record without a named design), its trail design when present (name and advertised rule as strings, then six `u64` values for the two join IDs, their owners and the first node and segment IDs, then a `u32` count and each `u32` width in centimetres; added in version 20), a lift's engineered supports (a `u32` count and each support's `f32` distance, ground and rope height from the [lift tool](../gameplay/lift-tool.md)), build instant (`BuiltAt`, `u64` simulated seconds, 0 while undone; added in version 10), test deadline, closure flags, lifecycle, ever-opened flag and presence. Undo and redo follow as two counted lists in stack order. Published views and the derived building meshes are excluded.
4. Section `Kestrel.Economy` ([economy](../gameplay/economy.md#native-module-contract-1751), added in version 21): a `u8` presence flag (`0` when the scene has no `KestrelEconomyComponent`). When present, `u32` distress setting, `u64` next loan ID, active season-pass holders, season-holder participation credit, season-pass purchase credit, returning pool and returning candidates today, three `u64[3]` per-tier candidate counts (`RegionalCandidatesByTier`, `ReturningCandidatesByTier`, `SeasonHolderCandidatesByTier`), three `i64[3]` zero-sum tier-allocation credits (`RegionalTierCredit`, `ReturningTierCredit`, `SeasonHolderTierCredit`), `i64` unposted season-pass revenue and `i32` unposted season-pass revenue month index, `u64` evaluated day start and season-pass evaluated day start, `i32` daily noise, six `u64[3]` arrival-credit arrays (`CandidateCredit`, `VisitCredit`, `ReturningCandidateCredit`, `ReturningVisitCredit`, `SeasonHolderCredit`, `SeasonVisitCredit`), `u64` candidates, visitors, non-visitors, returning visitors and season-pass visitors today, `i32` snow and weather modifier points, `u32` weekday and season basis points, `u8` distress stage, `u32` consecutive distress months, `i64` distress assistance used; `u64` pass-record count and each record in `ProductId` byte order (`string` product ID, `i64` price, `u8` custom-price flag, `u64` sold today, `i64` revenue today); `u64` active-loan count and each loan in `LoanId` ascending order (`u64` loan ID, `string` product ID, `i64` remaining and original principal, `u32` annual interest basis points, term months and elapsed months, `i32` origination month index, `i64` interest remainder, `u8` distress-facility flag). Version 24 (#1866) adds the `u32` market percent, the `u64` count of today's candidates asked for a day pass and the `i64` sum of the prices they were asked, the `u64` midnight the current day began (all ones for none), the seven `i64` operating totals at that midnight, and the `u64` closed-day count with each day, oldest first (`u64` day start, candidates, visitors, season-pass visitors, day passes sold, season passes sold, meals and guests with the largest complaint, `i64` day pass price, the seven `i64` operating lines, `u32` satisfaction, `u32` largest complaint). The seven lines are passes, food, other income, wages, lifts, snow and other costs. Routing tables and publisher bookkeeping are excluded.
5. Section `Kestrel.Guests` ([guests](../gameplay/guests.md), added in version 15): `i64` day-pass price, `u64` next serial, `i64` unposted revenue, `u64` arrived and declined today, seven `u64` departures today by reason (none, tired, unhappy, closing, no terrain, recovered, injured), `u64` runs, rides, diversions, reroutes and turned-away queues today, `i64` revenue today, `u32` peak today, `u64` recovered at the last midnight, `i64` unposted food revenue, `u64` departed mood total, crashes and meals, `i64` food revenue, nine `u64` complaint counts in reason order (version 18, #1746); `u64` arrival-source count, then every source in node order: `u64` node, `u32` visitors a day, beginner and intermediate percent, `u64` arrival credit; `u64` count of coach runs guests have to do with, then every run in the order they stop: `u64` second it stops, `u32` people in, people out and coaches (version 29, #2209); `u64` count of guests still out, then every one in ID order: `u64` ID, home, where, destination, target, since, wake second and the two recent lifts, `i64` budget, `u32` seconds skied and stamina, `u16` skill, wanted challenge (its two's-complement bits), patience, variety, mood, runs and rides, `u8` lateral (two's-complement bits), activity, departure and commitment, `u8` errand, from the village and season pass, `u64` last place (version 29), `u64` queue lift, poor run and rest facility, `u32` hunger, cold and fatigue, `u16` complaint mask, `u8` ate and injured. A scene without the component is digested as the default one. Departed records, the wake heap, the run occupancy and the routing tables are derived and not included; nor is the publisher's bookkeeping.
6. Section `Kestrel.Ledger` (the resort ledger, #1844, [ledger.md](../gameplay/ledger.md)): `u32` account count; `u32` financial-year start month; `u64` next fixed-asset ID (added in version 14, #1990); `u64` book count, then for every book in key order `u64` Resort, `u64` Owner, `u64` posting count, `i32` closed-through month and every account's `i64` balance in chart order; `u64` month-record count, then for every record in book-then-month order `u64` Resort, `u64` Owner, `i32` month index, `u64` posting count, every account's `i64` debits, then every account's `i64` credits; `u64` fixed-asset count, then for every asset in book-then-id order `u64` Resort, `u64` Owner, `u64` asset id, `i64` cost, `i64` accumulated depreciation, `u8` method, `u16` useful life, `u16` residual and `u16` annual rate in basis points, `i32` acquisition month, `i32` first depreciation month, `i32` depreciation cursor. A scene without a ledger is digested as an empty one. The view publisher's bookkeeping (revision counters and publish serial) is not included.
7. Section `Kestrel.Lifts` ([operated lifts](../gameplay/lifts.md), added in version 13): `u8` staffing policy, `bool` loading disruption, `u64` next test rider ID, `i64` unposted energy and maintenance cost, `u32` operator limit, `u64` wage remainder and `i64` unpaid wages (version 22, #1750). The roster follows eligible IDs deterministically. Next come `u64` lift count, then every lift in ID order: `u64` ID, its `LiftType` ID as a string, `u64` construction object, `u32` length and rise, `u64` registration second, `u32` demand per hour and beginner and intermediate percent, three `u64` demand credits, `u32` carrier phase and load credit, the `u64` millisecond the front rider's missed carrier passed and its `u32` seat (version 25, #2191; both 0 for none), the queue and then the line as a `u64` count and each rider's `u64` ID, `u64` second and `u8` skill in FIFO order, `u64` energy and maintenance remainders, `u64` boarded, delivered, turned-away, seats offered, seats missed and wait seconds today, `i64` cost today, and a `u64` count of the last hour's boarding minutes with each `u64` minute and `u32` riders. A scene without the component is digested as the default one. The machine is derived from the pinned content, so it is not included; nor is the publisher's bookkeeping.
8. Section `Kestrel.Patrol` ([ski patrol](../gameplay/patrol.md), added in version 26, #1857): a `u8` presence flag. When present, `bool` automatic crew, `u32` patrollers and sweep policy, `bool` started, `u64` next task ID, today's and yesterday's response (each `u64` reached, by outside help and seconds waited, `u32` longest wait), `u64` wage remainder, `i64` wages today and unposted wages. Then four counted lists, each with a `u64` count: the crew in order (`u64` node, since, until and subject, `u8` duty), the open tasks by ID (`u64` ID, subject, segment, node and end node, `u32` seconds beyond the node, `i32` X and Z, `u32` work seconds, `u64` reported, reached and done seconds, `u32` patroller, `u8` kind and state), the runs by segment (`u64` segment and second, `u8` order and state) and finished control work by sector (`u64` sector and second). The ways and posts are derived and not included.
9. Section `Kestrel.PisteNetwork` ([piste network model](../gameplay/piste-network.md)): five record sets (nodes, corridors, lifts, named pistes, nonzero occupancy), each beginning with a `u64` count and sorted by ID. Nodes encode `u64` ID, `i32` X and Z, then `u8` kind and the `u64` construction binding (zero when unbound). A corridor or lift starts with its `u64` ID, source and destination, then `u32` travel seconds and capacity and its `u64` construction binding. A corridor then writes a `u64` sample count and each sample's `i32` X, Z and height and `u32` width. A named piste writes its `u64` ID and segment count, then the `u64` segment IDs in route order and strings for name, assessed, advertised and current rating. Each occupancy record writes its `u64` segment ID and `u32` count. No network hashes as five empty sets. The adjacency index is derived. Availability belongs to the provider.
10. Section `Kestrel.Probe`: `u64` probe count, then for every `KestrelProbeComponent` in ascending entity-id order: `u64` entity id, `f32` Rate, `f32` Accumulated, `u32` Ticks, then where the rate took effect: `u64` RateSince, `f32` AccumulatedAtRateSince, `u32` TicksAtRateSince (added in version 11, when the probe became a function of simulated time).
11. Section `Kestrel.Reputation` ([reputation](../gameplay/reputation.md), added in version 26, #1860): a `u8` presence flag (`0` when the scene has no `KestrelReputationComponent`). When present, today's nine `u64` counts (runs, bare, icy, crud, soft, too hard and crowded runs, lift queues, and their seconds past a short one), the evidence (`u64` guests, `u64` runs, `u64[16]` causes in enum order), `u64` guests rated, `u64` day count, then every rated day, oldest first: `u64` DayStart, `u64` guests, `u32` rating, `u32` day rating, `u32[6]` category scores (`0xFFFFFFFF` without evidence).
12. Section `Kestrel.Research` ([research](../gameplay/research.md), added in version 12): `u64` researched count, then every record in node-ID byte order: the node ID as a string, `u64` ResearchedAt, `i64` Paid. A scene without the component is digested as an empty list. The publisher's bookkeeping is not included; unlock statuses are derived from this list, the pinned content and the clock.
13. Section `Kestrel.Simulation`: `u64` WorldSeed, `u32` domain count, then for every domain in table order: its name as a string, `u64` State, `u64` Increment. A scene without the component is digested as the default component, because its first step creates exactly that. The reseed lineage is not included.
14. Section `Kestrel.SkiSchool` ([ski school](../gameplay/ski-school.md), added in version 26, #1859): `u8` whether the player set the lesson price, `i64` lesson price, unposted income and unposted wages, `u64` wage remainder, `i64` wages today; a `u64` count of staffed buildings, then for each in ID order `u64` building and `u32` instructors; a `u64` count of today's pupils, then for each in guest order `u64` guest and school, `i64` paid, `u16` skill before, gain and place, `u8` state. A scene without the component is digested as the default component, which a new world holds.
15. Section `Kestrel.Snowpack` ([snowpack](../gameplay/snowpack.md), added in version 16). A `u8` presence flag. When present, an `i32` split count and the tile indices in split order as `i32`, then 1600 + 15 per split columns in storage order. Each writes fresh, old, liquid and crust water, fresh and old densities, temperature, dry hours and wear, all `i32`. Tile origins and sizes follow from the split sequence. Version 23 inserts the snow operations before the flux history. An `i32` count precedes rows in construction ID order. Each row holds object and asset IDs (`u64`), service kind, priority and result (`u32`), stored milligrams (`u64`), work units and wet-bulb tenths (`i32`) and operating cost (`i64`). Version 25 appends to each row what a piste's opening waits for (#2169): its cover (`u32`), its thinnest snow in millimetres of depth and the usual days until it opens (both `i32`). Version 17 appends elapsed hours (`u64`), 1,600 sector drainage totals (`u64`) and min(hours, 72) rows of 1,600 sector wind transfers (incoming then outgoing, both `u32`) in physical ring order. Each row is in ascending sector order.
16. Section `Kestrel.Weather` ([climate-weather.md](climate-weather.md)). The geo-reference presence is a `u8`. When present, write latitude, longitude, base altitude and north angle as `f32`, azimuth reflection as `u8`, and the authored-origin presence as `u8`. When pinned, write the three authored origin coordinates as `f32`. Then write the weather presence byte. If present, write `u64` DayStart, the climate lookup and baked-grid presence bytes, the grid's `u64` fingerprint when present and the normals presence byte. Write each station in valley then summit order, with altitude and gust factor as `f32`, dry and wet wind-rose bytes in compass order, and each month's `f32` values in scene content schema order. For an open day, write both daily and both seasonal anomalies as `f32`, precipitation start and duration as `u8`, then both stations in the same order. Each station writes temperature, precipitation, wind, humidity and cloud fraction as `f32`, wind direction as `u8` and gust as `f32`. The Weather stream state is in the simulation section.

Sections are digested in name order. The encoding rules are the `CanonicalHasher`'s:

- integers are written little-endian at their declared width;
- a string or section name is written as a `u64` byte count followed by its bytes, and each section starts with a marker byte;
- **floats are canonicalised**: `-0` is written as `+0`, and every NaN as the one quiet NaN (`0x7FC00000` for `f32`). Values that compare equal therefore hash equal, and a NaN's payload bits, which differ between compilers and instruction sets, never reach the hash. Authoritative state should hold no NaN, so the digest counts them: `nanCount` in the MCP result, and a warning from OloServer.

Construction fingerprints the authored CPU height samples and parcel mapping at world start
(owner decision D-3, #1984). Checkpoints restore that fingerprint. Placement samples the CPU field
and refuses when its identity differs from the pin. The digest reads the stored value directly.
The mapping uses serialized Euler angles so a checkpoint restores the same authored transform.
Construction commands and building positions use authored absolute coordinates. The checkpoint
keeps the engine's floating origin and the parcel root's authored and expected rebased positions.
Camera shifts update the expected live position, preserving the original sub-metre precision.
Bake procedural parcels that use island falloff, a height exponent or hydraulic erosion to a
heightmap before construction. Those terrain-generation options use standard-library math whose
sample bits can differ across platforms. Placement preview refreshes its CPU source at most four
times per second. Submit and apply each verify the current source bytes.

**What is not in the digest:** camera transforms, renderer settings and post-process settings, the engine's simulation tick and fixed-step clock, the KESTREL clock's pacing, pending commands (inputs, recorded by #1849), published state views (derived from covered state), and the reseed lineage.

**Every module component is either covered by a section or excluded with a reason** (`GetComponentCoverage()`), and `KestrelStateDigestTest` fails for a component that is neither. When coverage, ordering or encoding changes, take the next free version on the target branch, update the section/field/type descriptor in `KestrelStateDigest.cpp` and this definition, then regenerate the pinned result in `TheDigestIsTheWrittenDefinitionOfTheState`. After a parallel digest change lands, take a fresh version and regenerate the golden value for the combined schema. The descriptor's constexpr FNV-1a hash distinguishes competing schemas even if their version numbers coincide.

### Comparison semantics

**Matching simulation state produces the same digest on Windows and Linux x64** for the same simulation revision, configuration and content fingerprint (owner decision D-2, #1985). Configuration includes the fixed simulation step (`Application::GetFixedTimeStep`). Both CI jobs check the same fixture golden and a second golden after seeded weather advances to January 3. Authoritative floating-point paths use explicit formulas with contraction disabled. Digest equality includes the scheme, version, schema fingerprint and value.

**Camera, render settings, frame rate, time speed and editor-versus-headless execution never change the digest.** `KestrelDigestInvarianceTest` simulates one world to tick 240 under two cameras, two presentation settings and four frame pacings (sixteen runs, one digest). It also runs the editor's Play copy against the server's scene-file load. A negative control changes the fixed step, so the same number of steps reaches another simulated instant, and must differ. `KestrelClockScene.EverySpeedAndFrameRateGivesTheSameStateForTheSameCommands` plays the same commands at the same simulated instants at every speed, at three frame rates and with pauses, and compares the full state and the digest. The module's self-test component, `KestrelProbeComponent` (#1731), is no exception since #1849: at simulated second `Now` a probe holds `AccumulatedAtRateSince + Rate × (Now − RateSince)` and one tick per clock tick, computed in one expression after the clock moves, so no grouping of engine steps changes it (D-4).

### Command traces and the foundation invariance suite

A command trace (#1849, [command-traces.md](../../../../docs/guides/command-traces.md)) records the
commands a world was given, with the simulated second and command point of each, its initial state
(a fixture or a save-game), the content fingerprint, the build, the seeds and RNG state of every
domain, and the clock's pacing. Checkpoints are keyed by simulated second (D-4): the start, every
simulated day the recording reaches (`Kestrel::World::kCheckpointInterval`), and the end. Each holds
the digest and its parts (`StateDigest::ComputeParts`): one hash per section and one per RNG domain
(`rng:Kestrel.Weather` and so on), so a mismatch names the subsystem or random stream that diverged.

A replay caps the clock at each checkpoint and command instant through the clock's drive
(`KestrelClockRate::DriveLimit`, [simulation-clock.md](simulation-clock.md#replays-and-the-drive)) and
runs it as fast as the step guards allow in between.

`KestrelInvariance` in `KestrelReplayTest.cpp` is the foundation invariance suite. It records one
trace the way the editor plays: uneven frames, the 8000 µs wall-clock step budget, the player's speeds
and pause, an engine pause with a command in it, an advance as fast as possible, a reseed, a placement
and a command refused at its command point. It then replays the trace headlessly at every speed
(1, 2, 3, 4 and 5, the maximum), at the recorded pacing, with step budgets of 0, 1 and 8000 µs, with a camera
that moves every step, under the Low and Ultra rendering presets, and through the editor's fixed-step
accumulator. Every variant must reach the recorded digest at every checkpoint.
`KestrelReplay.AnInjectedDivergenceNamesTheCheckpointAndTheRngDomain` is the negative control: a draw from
`Kestrel.Lifts` before the third checkpoint is reported at that checkpoint, naming `Kestrel.Simulation`
and `rng:Kestrel.Lifts`. `run_headless.py --verify` replays the editor-path traces, one from a fixture
and one from a save-game, in separate OloServer processes ([headless-fixture.md](headless-fixture.md)).

The [trail](../gameplay/piste-network.md#building-a-named-trail) scenario draws, undoes and redoes a named variable-width piste by command before advancing two hours.

The [snowpack](../gameplay/snowpack.md) scenario replays an editor-path storm
from a save with active traffic wear. Its section golden covers a split field
after traffic, and a one-unit wear perturbation must change the digest.

The Patrol scenario is the Guests scenario's day with a [ski patrol](../gameplay/patrol.md) and two injured guests. Its
resort also has a [ski school](../gameplay/ski-school.md) and a [reputation](../gameplay/reputation.md), and it runs past
midnight, so all three are carried together at every speed, budget and camera.

A later system joins the suite by adding a scenario row to `kScenarios` whose recorder drives the
system through its commands.

### Cost

Measured with `OLO_KESTREL_DIGEST_COST=1` on a Release build (`KestrelDigestCostTest`). The pull request that added the digest records the hardware and the timings.
