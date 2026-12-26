# CP0 headless fixture and population ladder

The [CP0 fixture](../../Fixtures/cp0-probes.json) starts one calendar and ledger and
populates a scene with deterministic probe IDs. The guest RNG domain draws one probe
rate per ID at setup. The ordinary probe, calendar and ledger view systems run on
every step. The fixture queues one scheduled event and makes an opening ledger
posting through the ledger rules. Each probe stands in for an entity for scale
measurements. The fixture has no skier behavior.

Build `OloServer` and `Kestrel-Tests` with `OLO_GAME_PROJECT=KestrelProject`.
From `OloEditor/`, run the shipped two-configuration batch.

```powershell
../bin/Release/OloServer/OloServer.exe --project KestrelProject/Kestrel.oloproj `
  --run-fixture KestrelProject/Fixtures/cp0-probes.json --seeds 42,43,42 `
  --config KestrelProject/Fixtures/cp0-batch.json --report ../build-cached/cp0-batch.json
```

The two configurations share identical seeds, draw order, and entity IDs. The
second reduces probe rates to 50%. The report records probe count and actual probe
updates, ledger posting count, and the guest RNG's final state. The rate change
changes the digest while preserving the guest RNG sequence.

From the repository root, run the [ladder](../../Fixtures/cp0-ladder.json) with each population
in a fresh process. Choose an idle host and a Release build when measuring scale.

```powershell
python OloEditor/KestrelProject/Fixtures/run_headless.py `
  --server bin/Release/OloServer/OloServer.exe --output build-cached/cp0-ladder --ladder 42
```

The 16-probe correctness rung and the 1k, 5k, 10k and 20k rungs check invariants.
The 16-probe run uses 1,200 engine steps so the process clock can measure its CPU time.
The other rungs use 120 steps. Compare rates over the reported simulated interval.
The 50k, 100k and 200k rungs record achieved work, rates, process memory and the
slowest measured scheduler system. These are synthetic technical measurements.
See the [engine runner guide](../../../../docs/guides/headless-game-fixtures.md) for all report fields.

In CI, the 1k rung also runs inside `Kestrel-Tests`. The verification driver
compares the server's baseline digest with the editor-style fixed-step test, then
compares repeated seeds within a batch and across separate server processes.
Each sample records the fingerprint of its pinned content. The fixture and the
KESTREL descriptor are loose development inputs.

The verification driver also reads the placement command bytes recorded by
`KestrelFixture.EditorRecordsPlacementBytesForOloServer` and runs them as a fixture command
(fixture schema 2, `commands`) at simulated second 0, with the configuration's
`construction_site` set, in a separate OloServer process. It requires one placed building
and the same final digest.

It then replays the HUD's advance (#1995, D-14). `KestrelFixture.EditorRecordsAdvanceBytesForOloServer`
records the `Kestrel.AdvanceTo` bytes the HUD sends for the morning seven days on that stops when the lifts close,
and checks that the fixture's step path stops at 16:30 on the first day at speeds 0, 1 and 5. The
driver runs them as a fixture command at simulated second 0, and requires OloServer's report to stop
on the same simulated second with the same event class (`advance_stop_at`, `advance_stop_class`,
`advance_stopped`). `KestrelHudScript.TheAdvanceDialogStopsWhereTheHeadlessClockStopsAtEverySpeed`
proves the HUD sends exactly those bytes and stops there with and without the HUD at speeds 0 to 5.

## Command traces

The driver replays eight command traces (#1849, [command-traces.md](../../../../docs/guides/command-traces.md))
with `OloServer --replay-trace`, each in its own process, and requires every checkpoint to match:

- the foundation trace `KestrelReplay.ReplayReachesEveryRecordedCheckpoint` records the editor's way
  (uneven frames, the 8000 µs step budget, the player's speeds and pause, an engine pause, an
  advance, a reseed, a placement and a refused command), from the probe fixture;
- the same scenario recorded from a save-game (`KestrelReplay.ATraceStartingFromASaveGameReplays`),
  as the editor's and the console's `trace start` record it mid-play;
- the [snowpack](../gameplay/snowpack.md) trace from a save during a storm with a refined, trafficked tile,
- a trace OloServer records itself with `--record-traces`,
- the four [First Descent traces](#first-descent-lab).

The first three are the interactive-versus-headless cells of the
[foundation invariance suite](deterministic-core.md#command-traces-and-the-foundation-invariance-suite).

## The start scene

The [start fixture](../../Fixtures/cp0-start.json) names `Scenes/KestrelStart.olo` and adds nothing:
NewWorld builds its starting state, as it does for the editor's Play and a new game, so it starts on
1 November 1950 after a [simulated October](../gameplay/snowpack.md#before-the-first-day). The
[January fixture](../../Fixtures/cp0-start-january.json) is the same scene on 1 January with bare ground,
for tests that need the lifts open on the first morning. A fixture on the start scene that needs its own
day states it in `data` ([parameters](simulation-clock.md#the-start-of-a-world)).
`KestrelWorld.TheStartSceneAndAFixtureNamingItBuildTheSameWorld` proves the two paths give the same
digest at the start and after 120 steps, and the driver runs the fixture in OloServer.

The Snowpack row of `KestrelInvariance` starts the January fixture with seed 42. A six-hour
storm supplies the initial snow. A save after the first hour includes traffic, then
the trace advances through hours two and three on every replay variant. See the
[layout and station experiments](snowpack-evidence.md).

## Slice Valley weather

The weather fixture runs a climate year in the normal headless scene. Each seed records
temperature and cold-day snowfall water equivalent at the valley and summit altitudes from
October through April. Run the 30-seed batch from `OloEditor/`.

OloServer does not create the report's parent directory, so create it first; otherwise the
report write fails after all 30 seeds have run.

```powershell
$seeds = (1735..1764) -join ','
New-Item -ItemType Directory -Force ../build-cached | Out-Null
../bin/Release/OloServer/OloServer.exe --project KestrelProject/Kestrel.oloproj `
  --run-fixture KestrelProject/Fixtures/cp0-weather.json --seeds $seeds `
  --config KestrelProject/Fixtures/cp0-weather-season.json --report ../build-cached/cp0-weather-30.json
```

The fixture isolates the regional fit on a flat reference frame. The weather tests exercise
terrain microclimate separately. See the [weather validation guide](climate-weather.md) for
the observation periods and snowfall units.

## Piste network workload

The [piste fixture](../../Fixtures/cp0-piste-network.json) adds 384 nodes, 705
directed ski segments and 24 lifts through the ordinary network edit commands.
The [piste ladder](../../Fixtures/cp0-piste-network-ladder.json) issues one
arrival query and one path query per synthetic guest. Both passes use the same
deterministic start and destination pairs against the same module availability snapshot,
including one closed segment. The report records query throughput, search nodes
settled and edges examined, path segments returned, and peak resident process
memory including the probe population. This is a network workload. The
probes represent request counts and memory pressure, and CP1 adds the
live guest and closing-policy integration.

Run one configuration per OloServer process for isolated peak memory. From the
repository root in PowerShell, with a Release build and an idle machine:

```powershell
$fixtureDir = 'KestrelProject/Fixtures'
$ladder = Get-Content "OloEditor/$fixtureDir/cp0-piste-network-ladder.json" -Raw | ConvertFrom-Json
Push-Location OloEditor
try {
    New-Item -ItemType Directory -Force ../build-cached -ErrorAction Stop | Out-Null
    foreach ($rung in $ladder.configurations) {
        $config = "../build-cached/$($rung.id)-config.json"
        @{ schema_version = 2; configurations = @($rung) } |
            ConvertTo-Json -Depth 6 | Set-Content -Encoding utf8 $config -ErrorAction Stop
        ../bin/Release/OloServer/OloServer.exe --project KestrelProject/Kestrel.oloproj --run-fixture "$fixtureDir/cp0-piste-network.json" --seeds 42 --config $config --report "../build-cached/$($rung.id)-report.json"
        if ($LASTEXITCODE -ne 0) { throw "Piste fixture process exited $LASTEXITCODE" }
    }
} finally {
    Pop-Location
}
```

The 20k run checks that queries complete, each path follows adjacent segments to its destination, and its travel time matches the arrival query. Verification runs outside the two timed passes.
The 50k, 100k and 200k runs report achieved rates and the slower query workload
as stress observations. The module's query measurements in `metrics.piste_network`
cover the routing work. The runner's general scheduler rate covers the one
fixture step.

<a id="lift-fixture"></a>

## Lift fixture

The [lift fixture](../../Fixtures/cp1-lifts.json) (#1743, [AUD-21](../gameplay/guests-and-networks.md#aud-21))
starts on 1 January 1958 and builds its lifts through the game's commands at simulated second 0:
the three lift technologies researched, a lift-kind construction record of the lift's type, as long as the lift, on a flat 4 km fixture parcel, opened for each lift (the opening capital of 10 000 000, `opening_capital_minor` 1 000 000 000, pays for the 96-lift stress run's records, research and test runs at the placeholder prices, with room for its running costs), the lift's line in
the piste network, the registration, the test-only staffing policy and the test rider source at
`demand_percent` of each lift's rated capacity with the configured skill mix. The lifts cycle through the
four 1950-65 types. The [batch](../../Fixtures/cp1-lifts-batch.json) runs 1 080 steps (00:01 to 18:01,
one tick a step): 48 lifts at 110 %, and a 96-lift stress run at 150 %.

The report's `metrics.lifts` holds riders made, boarded, delivered, queuing, on the line and turned
away, seats offered and missed, the average wait and the running cost. Two invariants hold within the
operating day: `lift_riders_conserved` (every rider made is boarded, queuing or turned away, and every
boarded rider arrived or is riding) and `lift_costs_posted`. The day's figures reset at midnight, so a
run past its first day leaves `lift_riders_conserved` out and reports
`metrics.lifts.riders_conserved_checked` as false. The CPU per simulated hour is
`performance.cpu_seconds` over the run's simulated hours. `KestrelLiftsScale` runs the 48-lift
configuration inside `Kestrel-Tests`.

```powershell
New-Item -ItemType Directory -Force ../build-cached | Out-Null
../bin/Release/OloServer/OloServer.exe --project KestrelProject/Kestrel.oloproj `
  --run-fixture KestrelProject/Fixtures/cp1-lifts.json --seeds 42 `
  --config KestrelProject/Fixtures/cp1-lifts-batch.json --report ../build-cached/cp1-lifts.json
```

## First Descent lab

Run the [playable fixture](../../Fixtures/cp1-first-descent.json) against the same
`Scenes/KestrelStart.olo` as a new game. The 10 km Slice Valley DEM supplies the
ground for every quote. Neither the scene nor the launcher builds anything. The fixture,
and the launcher's scripted check `--playtest-cp1`, submit the test staffing command and
advance to 08:25 on 1 January 1950, on the snow since October, because a run without snow does not open. No player can: a new game
starts on 1 November and
[hires operators automatically](../gameplay/lifts.md).
An eligible lift without coverage under the resort limit stops with `NoOperators`.
Continue restores the saved policy. Both use the native economy's morning visitors.

At this site guests [come by coach or from the village](../gameplay/guests.md#the-way-in-and-out)
and walk to any valley station within 15 minutes of the coach stop (#2209). The first
of them decide to come at 07:50, so a lift opened later in the morning misses their
coach and gets the next ones. The lab builds the unlocked
rope tow from the centre to (3545, −3059), then Larch Meadow from the top via
(3495, −3060) and (3483, −2804) to the bottom. The two end joins share the lift's
stations. The commands pay for both builds and two concurrent tests. Opening
follows one test duration later. The [day run](../../Fixtures/cp1-first-descent-day.json)
ends at 18:00. No manual visitor source runs on this map.

The 600-seat/hour tow offers one seat every six seconds before missed boardings.
The piste has 368 m of centre line at 12 m wide, or 4,420 m². Its three segments
hold 12 + 61 + 14 skiers at the trail tool's experimental 50 m² each. At 6 m/s
the three individually rounded travel times total 63 s. A roughly 106 s ride
including unloading plus the descent gives about 28 guests in motion at rated
capacity, before waiting, decisions, skill differences and breaks. The queue
absorbs excess demand. Report actual arrivals, peak concurrent visitors, riders,
skiers and departures separately. A rendered count belongs to a capture.

From the repo root, after building the Release server, run this in the PC timing
slot for the two loads and the pause control. Replace the seed to repeat another
world. The command keeps every report in the output directory.

```powershell
python OloEditor/KestrelProject/Fixtures/run_headless.py --server bin/Release/OloServer/OloServer.exe --output build-cached/cp1/rates --first-descent 42
```

The driver runs the playable day and the 20k rung of the existing guest ladder,
then pause and speeds 1–5 on each network, twice each. The
[playable windows](../../Fixtures/cp1-first-descent-speeds.json) start at 10:30
during arrivals. The regional windows start at noon. Each keeps 60 fixed steps,
the player's speed rates and the 8,000 µs budget. A pause must leave simulated
time unchanged. A running window must include a full second of engine time.
`cp1-summary.json` distinguishes the clock's achieved rate and saturation from
unpaced wall throughput and CPU seconds per simulated hour. A null CPU cost
means no measurable CPU interval or no simulated time elapsed. Saturation is
reported, never a reason to drop visitors. Compare digests at equal instants.

The four CP1 rows of `KestrelInvariance` record construction and guest circulation
from a fixture and from a save. `run_headless.py --verify` exports their traces
from the full test XML and runs OloServer for each. OloServer checks the aggregate
digest at every replay checkpoint. It compares domain parts only to diagnose a
digest mismatch. For each phase, the Python driver separately compares the final
instant, digest and domain parts of the fixture and save recordings.
The separate save during testing and deliberate guest RNG
divergence exercise resume and the comparison's negative control.

<a id="first-business-lab"></a>

## First Business lab

The CP2 lab (#1866) runs a ski season as a business and checks it with an audit that does
not trust the ledger. The [business day log](../gameplay/economy.md#native-module-contract-1751)
counts passes, visitors and meals; the ledger counts money; different code writes each. After
a run `BusinessAudit::Inspect` (`Source/Kestrel/Simulation/KestrelBusinessAudit.cpp`) reports
these invariants:

| invariant | holds when |
|---|---|
| `business_days_complete` | one closed day is logged for every midnight since the world began |
| `visits_conserved` | on every day visitors = day passes sold + season-pass visits, and never more than the candidates |
| `pass_sales_reconcile` | day passes at each day's price plus season passes at theirs equal the ledger's `PassSales` |
| `food_sales_reconcile` | meals at the meal price equal `FoodAndBeverage` |
| `days_match_ledger` | the operating lines of a month's days equal the ledger's own month, line by line |
| `cash_explained` | cash = owner's money + profit + depreciation - capex + loans, over every financial year |
| `running_costs_post` | lifts and wages cost at least their full rate for every opening hour ([D-18](../gameplay/economy.md#d-18)) |
| `running_costs_once` | energy, maintenance and wages each equal, to the minor unit, their rates times the seconds counted where the work is done: the lifts (`Lift::CostedSeconds`, `OperatorSeconds`), the last queue after closing included, the [ski patrol](../gameplay/patrol.md) and the [ski school](../gameplay/ski-school.md) (`PaidSeconds` of each) |
| `lesson_income_once` | the ledger's `SkiSchool` revenue equals what guests paid for lessons (a resort that had a staffed school) |
| `season_closed` | the run ended in May with April closed, season passes expired and depreciation charged (season configurations) |
| `native_demand`, `paid_operators` | no test arrival source and no test staffing took part |

Two loads, as in CP1:

- **The playable valley** ([fixture](../../Fixtures/cp2-first-business.json),
  [seasons](../../Fixtures/cp2-first-business-season.json)): the First Descent tow and piste on
  `Scenes/KestrelStart.olo` with a hired operator, from 1 January 1950 to 1 May. One season has the
  lift only. The other buys one restaurant beside the bottom station on the morning of day 30:
  the investment. Both report the 14 days before and after day 30 (`compare_day`), so the driver compares
  the same days with and without it: weather and snow change between the halves too.
- **The region** ([fixture](../../Fixtures/cp2-region.json)): the guest ladder's 64 lift groups with
  128 paid operators, ten restaurants and a market (`market_percent`) large enough that the resort's own
  demand passes 20,000 concurrent guests. The [season](../../Fixtures/cp2-region-season.json) runs from
  1 December 1958 to 1 May. The [price response](../../Fixtures/cp2-region-prices.json) runs the first open
  week at six day pass prices on one seed, so that only the price differs.

Each engine step is one simulated hour (`clock_rate` 216,000 at 60 steps a second); the clock still
ticks minute by minute inside it. From the repo root, after building the Release server:

```powershell
python OloEditor/KestrelProject/Fixtures/run_headless.py --server bin/Release/OloServer/OloServer.exe --output build-cached/cp2 --first-business 42
```

The driver runs every configuration twice on the seed and requires equal digests, then compares across
configurations: each dearer day pass sells fewer passes and keeps more people at home, the best takings
lie inside the price range, and the restaurant sells meals and raises satisfaction and the daily result. Over 12 seeds on the start area at 1,543 m it moved the
number of visitors by less than 0.5% either way, so they are printed and not checked. The driver prints the
response table and writes `cp2-summary.json`. `KestrelFirstBusiness.*` in `Kestrel-Tests` runs the
valley season and a four-group region through the same fixture, and checks that the audit fails when a pass, a
wage or a lift cost is posted twice or a day, a wage or a visitor goes missing.

<a id="reputation-lab"></a>

## Reputation lab

Any First Business configuration takes `"reputation": 1`, which switches on [reputation](../gameplay/reputation.md)
(#1860); without it, or with 0, the load is the CP2 one. The report then has `metrics.reputation` (the rating, the stars,
the six categories, every cause with its share and cost, and the day log) and two more invariants:

| invariant | holds when |
|---|---|
| `reputation_days` | every day the economy logged with visitors is in the reputation's day log once, with the same visitors, from the day the resort is rated (the last 60) |
| `reputation_explained` | the causes' costs add up to what the rating lacks, up to rounding |

[`cp4-reputation-season.json`](../../Fixtures/cp4-reputation-season.json) runs four winters of a four-group region on
the `cp2-region.json` fixture: without reputation, with it, with three times the market, and with a day pass at three
times the price. From `OloEditor/`:

```powershell
../bin/Release/OloServer/OloServer.exe --project KestrelProject/Kestrel.oloproj --run-fixture KestrelProject/Fixtures/cp2-region.json --seeds 42 --config KestrelProject/Fixtures/cp4-reputation-season.json --report ../build-cached/cp4-reputation.json
```

## Resort services lab

Any First Business configuration also takes `"patrol": 1`, with `patrollers` for a number instead of the automatic crew, and
the region takes `schools` (0 to 10). [`cp4-resort-services-season.json`](../../Fixtures/cp4-resort-services-season.json) runs four
winters of the same four-group region with reputation: nobody hired and no school, the automatic patrol, four schools, and
both. They differ in nothing else, so the reports compare what each service does to `metrics.reputation` (safety and its
`slow_rescue`, pistes and its `too_hard_runs`), to satisfaction and to the year's result. `metrics.business` has
`patrol_wages_minor`, `instructor_wages_minor` and `lesson_income_minor`. From `OloEditor/`:

```powershell
../bin/Release/OloServer/OloServer.exe --project KestrelProject/Kestrel.oloproj --run-fixture KestrelProject/Fixtures/cp2-region.json --seeds 42 --config KestrelProject/Fixtures/cp4-resort-services-season.json --report ../build-cached/cp4-resort-services.json
```

`KestrelResortServices.*` runs the first weeks of such a region, over a month's end, with every invariant.

<a id="first-winter"></a>

## First winter

The [first winter](../../Fixtures/cp2-first-winter.json) (#2169) plays a new game's own start: it states no day, so it
follows the start scene. The First Descent tow and piste are built and opened on the first morning with the opening
money, and nobody touches the resort after that. The lifts then run from the season's start on 15 December even while
the run is closed for want of snow, the dearest thing a player can do in a late winter. The [second configuration](../../Fixtures/cp2-first-winter-season.json)
also draws the whole bank credit line on the first morning and leaves it unspent, so the difference is the loan's cost.
Every day at 08:00 `WinterAudit` (`Source/Kestrel/Simulation/KestrelWinterAudit.cpp`) records the depth along the run,
the median depth and the white share of four altitude bands, the runs open, the panel's estimate and the cash; the First
Business audit checks the money. [The first winter](first-winter.md) has the results.

```powershell
python OloEditor/KestrelProject/Fixtures/run_headless.py --server bin/Release/OloServer/OloServer.exe --output build-cached/cp2 --first-winter
```

The default seeds are the start scene's own and the 30 climate fixture seeds
1735 to 1764. A day is **skiable** when at least 20 cm lie at 08:00, on average along the run or as the median above
1,800 m. The driver prints how the first such day, the first guests and the lowest cash are spread, and writes one row
per seed to `cp2-first-winter-summary.json`.

<a id="guest-fixture"></a>

## Guest fixture

The [guest fixture](../../Fixtures/cp1-guests.json) (#1745, [AUD-21](../gameplay/guests-and-networks.md#aud-21))
starts on 1 January 1958 and builds a representative busy region through the game's commands: one base
area (the access node) and `groups` lift groups, each a base lift to a mid station and an upper lift to a
summit, blue, red and black runs down to each lift, short connectors and a red run across to the next
group (at most 640 groups). The lifts cycle through the four 1950-65 types, each on its own lift
construction record of its type and length on the flat 4 km parcel (#1990). Day visitors arrive at the base area over the
three hours from the opening with the configured skill mix; everything else is the [guests](../gameplay/guests.md)
simulation itself: passes, choices, queues, rides and the way home.

Both the lift and guest fixtures advance through a 60-second construction test before measurement.
The [ladder](../../Fixtures/cp1-guests-ladder.json) runs 1 080 steps (00:01 to 18:01, one tick a step)
at 1k, 5k, 10k and 20k concurrent guests (`min_peak`, checked) and the 50k, 100k and 200k stress rungs.
For a second run with lunch, set `restaurant` to 1 in the rung's `data`. This places, tests and opens
a restaurant near the first lift. Leave the key out to repeat the original load. The first-day
`guest_meals_posted` invariant reconciles the meal count and revenue with the ledger in both runs.
For looking at the region (#1863's captures), `slope_percent` puts every height on one plane rising that
percentage along +Z, and moves the access node level with the first base station and each upper lift's
bottom level with its mid station, so the walks between them stay flat. Leave it out for every measured run:
it changes the network, so its digests are not the ladder's.

The [ski patrol lab](../../Fixtures/cp4-ski-patrol.json) (#1857) runs the 5k day with `patrol` 1 and no crew, 4, 16
or the automatic crew (`patrollers`, left out for automatic), and adds `metrics.patrol` and the
`injured_guests_reached` invariant ([ski patrol](../gameplay/patrol.md#lab)). Without `patrol` the world has none.

The [speed batch](../../Fixtures/cp1-guests-speeds.json) simulates the 20k day to noon without a budget,
then runs 60 steps (one second of engine time, the clock's rate window) at pause and each player speed under the
editor's 8 000 µs step budget and the speeds' default rates, so every window starts at the busiest hour;
`metrics.guests.rate` reports the rate the clock achieved and whether it saturated, or `null` with
`rate_status` unavailable when the run ended before a complete rate window.

The report's `metrics.guests` holds the guests present and their peak, by activity, arrivals,
declines, departures by reason, the last night's recoveries, runs, rides, diversions, reroutes, turned-away queues, revenue against
the ledger's `PassSales`, average mood, visitors resting, meals, food revenue, crashes, injury recoveries, daily satisfaction and the network's size; `metrics.guests_by_hour` the guests out
at each full hour. Invariants within the first day: `guests_conserved` (every arrival is out or left
for a counted reason), `guest_counts_consistent` (the counts the module keeps as guests change agree
with a count of the records), `guests_with_lifts_placed` (every guest with a lift is in that lift's queue or
line, and the lifts hold no other guest), `guest_revenue_posted`, `guest_peak_reached` and the lifts'
`lift_costs_posted`. The CPU per simulated hour is `performance.cpu_seconds` over the run's simulated
hours. `KestrelGuestsScale` runs the 1k rung inside `Kestrel-Tests`.

The [wait batch](../../Fixtures/cp1-guests-waits.json) runs the same day in a quiet and in a crowded resort on eight
lifts. Compare `metrics.lifts.average_wait_seconds` and `boarded` between two builds: a change to who boards when shows in
the quiet one as the wait, and must leave the crowded one's riders alone.

Run each rung in its own process for isolated peak memory, from `OloEditor/` with a Release build:

```powershell
New-Item -ItemType Directory -Force ../build-cached | Out-Null
../bin/Release/OloServer/OloServer.exe --project KestrelProject/Kestrel.oloproj `
  --run-fixture KestrelProject/Fixtures/cp1-guests.json --seeds 42 `
  --config KestrelProject/Fixtures/cp1-guests-ladder.json --report ../build-cached/cp1-guests-ladder.json
../bin/Release/OloServer/OloServer.exe --project KestrelProject/Kestrel.oloproj `
  --run-fixture KestrelProject/Fixtures/cp1-guests.json --seeds 42 `
  --config KestrelProject/Fixtures/cp1-guests-speeds.json --report ../build-cached/cp1-guests-speeds.json
../bin/Release/OloServer/OloServer.exe --project KestrelProject/Kestrel.oloproj `
  --run-fixture KestrelProject/Fixtures/cp1-guests.json --seeds 42 `
  --config KestrelProject/Fixtures/cp1-guests-waits.json --report ../build-cached/cp1-guests-waits.json
```

## Ski school lab

The `kestrel.cp5.ski-school` fixture (#1859) is the guest fixture's day with [ski schools](../gameplay/ski-school.md) beside
its first base stations. It measures who takes a lesson and what the mountain's guests can ski, hour by hour. The
configuration has the guest ladder's `visitors`, `groups`, `beginner_percent`, `intermediate_percent` and `min_peak`, and
`schools` (0 to 10), `instructors` at each and `lesson_price` in minor units. The same visitors come whatever the last three are,
so **the run with `schools` 0 is the control**.

The [day batch](../../Fixtures/cp5-ski-school-day.json) holds four runs at 20,000 guests at once: no school, ten schools with six
instructors at 3, the same at 6, and ten schools with one instructor each.

| metric | says |
|---|---|
| `ski_school.lessons`, `uptake_percent`, `takers_*` | who took a lesson, by ability at the start of it |
| `ski_school.no_place` | guests who came and never got a place |
| `ski_school.average_gain`, `promoted` | skill points per finished lesson, and guests who may ski a harder class of run since |
| `ski_school.pupils_before`, `pupils_after` | the pupils' skill distribution, in steps of 100 points and by the hardest run they may ski |
| `skill_by_hour` | the same distribution for every guest on the mountain at each full hour, and their mean skill had nobody been taught |

Beside the guest fixture's invariants the run checks that no gain exceeds the rules (`lesson_gain_bounded`), that no
school ever holds more pupils than it has places (`classes_fit`), that what pupils paid is in the ledger
(`lesson_income_posted`) and that every instructor is paid for every open hour, once (`instructors_paid`).

```powershell
cd OloEditor
../bin/Release/OloServer/OloServer.exe --project KestrelProject/Kestrel.oloproj `
  --run-fixture KestrelProject/Fixtures/cp5-ski-school.json --seeds 42 `
  --config KestrelProject/Fixtures/cp5-ski-school-day.json --report ../build-cached/cp5-ski-school-day.json
```

`KestrelSkiSchoolLab.*` runs the same configurations at a thousand guests.
