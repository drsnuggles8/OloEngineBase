# Content definitions: schemas, IDs and the content fingerprint

Status: implemented by [#1843](https://github.com/drsnuggles8/OloEngineBase/issues/1843) in the native game module (`OloEditor/KestrelProject/Source/Kestrel/Content/`) on the engine's generic loader ([content-definitions.md](../../../../docs/guides/content-definitions.md)). This is a technical contract, not a design decision. The content format, packaging, semantic fingerprint and migration questions of EXP-16 in [OPEN_QUESTIONS.md](../OPEN_QUESTIONS.md) stay open: YAML here is a recorded evaluation for the slice, not the modding format.

**KESTREL's gameplay definitions are `.olocontent` files under `Assets/Content/`, each with a stable ID and a schema version, and the game exposes one fingerprint of the content it runs on, plus the definitions' IDs, for saves, traces, experiments and feedback reports to record.** The [headless runner](headless-fixture.md) records it for experiments (#1848).

## The definition types

Every definition carries `Type`, `Id` and `SchemaVersion`. The field tables describe each type's current schema. A field marked *presentation* is validated but stays out of the fingerprint.

Prices are authored as whole currency units. Building, lift-type and tech-node schemas scale
them by 100 when the database is built. Code, C# and the content fingerprint use the resulting
integer hundredths from either loose or cooked files.

### Building

IDs `kestrel.building.*`. `Buildings.olocontent` defines the tools' names, sizes and prices. The build tool sorts by `MenuOrder` and then ID. Pressing a tool key again moves nine buildings down the list. The managed catalog refreshes on content revision, and the native placement checks the revision of the submitted quote. History stores the stable ID and the amount that was paid. Redo resolves the current definition by its stable ID and revalidates the site and price. Undo bases the ledger reversal on the paid amount. The `KestrelBuildMode.*` suite checks catalog selection in Mono, and `KestrelConstruction.*` checks the native command and price behavior.

| field | kind | rule |
|---|---|---|
| `Name` | string | presentation; the build-mode label |
| `MenuOrder` | integer 1–99 | key order, lowest first, ties by ID; gameplay, since it decides which key (and how many presses) reaches each building |
| `Size` | vec3, each 0.1–500 | width, height, depth in metres: the footprint and height placement checks |
| `Cost` | integer ≥ 0 | whole currency units charged on placement |
| `SeatsInside`, `SeatsTerrace` | integer 0–10,000 | optional, default 0; how many guests a restaurant or hut seats at once ([seats](../gameplay/guests.md#seats)) |
| `Color` | vec4, each 0–1 | presentation; optional, default grey `[0.5, 0.5, 0.5, 1]`; tints the build box of a building drawn without a model |
| `Mesh` | string | presentation; optional, default `"0"` (no model: the tinted build box, so a mod can add a building before its art): the building's model as its decimal `MeshSource` asset handle, drawn base-down across `Size` ([art pipeline](../../../../docs/guides/kestrel-art-pipeline.md)); a handle that does not load logs an error and draws the box |
| `SnowMesh` | string | presentation; optional, default `"0"` (the building looks the same all year): the same building with snow on its roof, drawn while snow lies where it stands ([winter look](../experience/winter-look.md#buildings)). One that does not load is an error in the log and the bare model is drawn |
| `RequiresTech` | list of `TechNode` IDs | optional, default none; construction refuses the building until research unlocks them ([research](../gameplay/research.md)) |

The five buildings are the values the build mode carried as C# literals before #1843, unchanged, except that the ski school now needs the Ski school technology (#1752); the First-aid hut (#1752) needs Mountain first aid. Hard-coded copies left are named test fixtures: `kLegacyBuildModeBuildings` in `KestrelContentTest.cpp` (the proof of the move; a deliberate balancing change to one of the five updates it in the same commit) and `PlacedTicketOfficeFixture` in `HudSeamChecks.cs` (a placed building the HUD seam check feeds the panel).

Native lift operation (#1743, [operated lifts](../gameplay/lifts.md)) reads the machine from the `LiftType` fields and the HUD reads its `Kestrel.Lifts` view. The HUD seam fixture carries sample lift values for presenter tests. All lift types require one operator under the resort policy (#1750).

### LiftType

IDs `kestrel.lift.*`. File: `LiftTypes.olocontent`. Schema version 6 (#1743 added the operated machine, #1741 the line's
engineering, read by the [lift tool](../gameplay/lift-tool.md#the-engineering), #2157 the stations'
[level ground](../gameplay/construction-transactions.md#level-ground), #1864 the [wind](../gameplay/lifts.md#wind)). Every line field is a placeholder tunable.

| field | kind | rule |
|---|---|---|
| `Name` | string | presentation |
| `Kind` | enum `Surface`, `Aerial` | |
| `CarrierCapacity` | integer 1–200 | passengers per tow bar, chair or cabin |
| `RopeSpeed` | number 0.1–15 | metres per second |
| `CarrierSpacing` | number 1–1000 | metres of rope between two carriers; with `RopeSpeed` it sets the carrier interval |
| `RatedCapacity` | integer 1–10 000 | the catalogue's riders an hour, which the machine must deliver within 5 % under a saturated queue (`KestrelLifts.RatedCapacity*` tests) |
| `BeginnerLoading`, `IntermediateLoading`, `ExpertLoading` | integer 1–100 | percent of offered seats a rider of that skill takes ([G-07](../gameplay/guests-and-networks.md#g-07)) |
| `UnloadSeconds` | integer 0–120 | seconds a rider needs to get clear of the top station; added to the ride |
| `PowerKilowatts` | number 0.1–5000 | the drive's electrical power, shown with the lift; the energy cost is its own figure |
| `EnergyCostPerHour`, `MaintenanceCostPerHour` | integer 0–5,000,000,000 | whole currency units per operating hour, posted as `Energy` and `Maintenance` expense. Signed 64-bit minor units must hold a loaded balance plus 31 days of unpaid costs for 4,096 lifts. |
| `WindSlowKmh`, `WindStopKmh` | integer 1–300 | gusts across the line from which it runs slower, and from which it stops; the first at most the second |
| `WindSlowPercent` | integer 10–100 | its speed in between, in percent of `RopeSpeed` |
| `BaseCost`, `CostPerMetre` | integer ≥ 0 | whole currency units per lift and per metre of line: the price of a lift-kind construction record ([construction transactions](../gameplay/construction-transactions.md#records)) |
| `MaxGradientPercent` | number 1–300 | a surface lift's steepest ground over 10 m; an aerial lift's steepest line and span |
| `MinSpanMetres`, `MaxSpanMetres` | number 1–1000, 1–5000 | horizontal metres between two supports (stations and towers); the minimum at most the maximum |
| `StationRopeHeightMetres` | number 0.1–50 | the rope's height above the ground at a station, which is the wheel's in its model; within the rope clearance range, or for an aerial lift down to `CarrierDropMetres` + 0.3 |
| `MinTowerHeightMetres`, `MaxTowerHeightMetres` | number 0.1–100 | a tower from its base (pivot) to the rope |
| `MinRopeClearanceMetres`, `MaxRopeClearanceMetres` | number 0–100, 0.1–200 | the loaded rope's least and the empty rope's greatest height above the ground between supports; near a chair's low station less ([the lift tool](../gameplay/lift-tool.md#the-engineering)) |
| `CatenaryMetres` | number 10–100 000 | the loaded rope's catenary parameter: mid-span sag about span² / (8 × this) |
| `CarrierDropMetres` | number 0–50 | aerial: how far a loaded carrier reaches below the rope; surface: how high a standing rider reaches |
| `SwingDegrees` | number 0–45 | the carriers' sideways swing, which widens the band a crossing is checked over |
| `CrossingClearanceMetres` | number 0–100 | the vertical gap a crossing needs between the upper line's carriers and the lower line ([AUD-23](../gameplay/construction.md#aud-23)) |
| `MaxTowerSlopePercent` | number 1–1000 | the steepest ground a tower stands on |
| `CorridorHalfWidthMetres` | number 0.5–50 | the line's corridor either side; a lift-kind record's half width is at least this |
| `TrackWidthMetres` | number 0–10, optional, presentation only | surface lifts: the [packed track](../gameplay/snowpack.md#the-tracks-of-surface-lifts) riders go up in; 0 for none |
| `CostPerTower` | integer ≥ 0 | whole currency units per tower, added to the lift record's price |
| `StationPadWidthMetres`, `StationPadLengthMetres` | number 1–50 | the level ground a station stands on, across and along the line, before the margin |
| `MaxStationSlopePercent` | number 1–300 | the steepest ground a station is levelled on |
| `BottomClearDownhillMetres`, `BottomClearUphillMetres`, `BottomClearLeftMetres`, `BottomClearRightMetres` | number 1–100 | from the bottom station to the edges of the ground [cleared of trees](../gameplay/construction-transactions.md#station-clearing), looking up the line |
| `TopClearDownhillMetres`, `TopClearUphillMetres`, `TopClearLeftMetres`, `TopClearRightMetres` | number 1–100 | the same at the top station |
| `RequiresTech` | list of `TechNode` IDs | optional, default none; published as available or not in `Kestrel.Unlocks` ([research](../gameplay/research.md)) |

### Work

IDs `kestrel.work.*`. File: `Works.olocontent`. Schema version 1 (#1990). A construction work priced by its size:
a trail, a grading or a forest clearing ([construction transactions](../gameplay/construction-transactions.md#records)).
The values in the file are placeholders under EXP-03 (and [C-04](../gameplay/construction.md#c-04) for grading:
volume pricing is approved, its coefficients and the substrate factor are open).

| field | kind | rule |
|---|---|---|
| `Name` | string | presentation |
| `Kind` | enum `Trail`, `Grade`, `Clear` | the record kind it prices |
| `BaseCost` | integer ≥ 0 | whole currency units per work |
| `UnitCost` | integer ≥ 0 | whole currency units per metre of trail centre line, cubic metre of ground moved (cut plus fill), or square metre of forest cleared |
| `RequiresTech` | list of `TechNode` IDs | optional, default none |

### Pad

IDs `kestrel.pad.*`. File: `Works.olocontent`. Schema version 1 (#2157). How the ground under a building or a lift
station is [levelled](../gameplay/construction-transactions.md#level-ground); the game uses the first one, and content
without one cannot place either. The values are first values for the owner's playtest (EXP-03,
[C-04](../gameplay/construction.md#c-04)).

| field | kind | rule |
|---|---|---|
| `Name` | string | presentation |
| `Grading` | list of `Work` IDs | the first one is a `Grade` work, whose `UnitCost` prices each cubic metre of cut and fill |
| `Clearing` | list of `Work` IDs | the first one is a `Clear` work, whose `UnitCost` prices each square metre of forest cleared at a lift's stations and along its line |
| `MarginMetres` | number 0–20 | level metres around the footprint |
| `MaxBankPercent` | number 10–300 | the steepest bank between the level ground and the mountain; 100 is 45 degrees |
| `MaxCutMetres`, `MaxFillMetres` | number 0.1–50 | the deepest cut and the highest fill inside the margin; a site that needs more is refused |

### PisteRule

IDs `kestrel.piste_rule.*`. File: `PisteRules.olocontent`. A difficulty class of one regional rating convention. Schema version 3.

| field | kind | rule |
|---|---|---|
| `Name` | string | presentation |
| `Convention` | case-sensitive identifier string | names the regional convention. All three of a piste's rules must share the same nonempty identifier. |
| `Rank` | integer 1–10 | easiest first within the convention |
| `MaxGradientPercent` | number 0–200 | the steepest sustained gradient the class allows: the mean over any `SustainedMetres` of the line |
| `SustainedMetres` | number 5–1000 | optional, default 100 |
| `ShortGradientPercent` | number 0–200 | optional, default 0. What the mean over any `ShortMetres` may reach instead; below `MaxGradientPercent` there is no exception for short stretches |
| `ShortMetres` | number 5–1000 | optional, default 25 |
| `OpenSnowCm` | integer 3–1000 | optional, default 30. A run closed for want of snow opens again when its thinnest place holds this much |
| `CloseSnowCm` | integer 3–1000 | optional, default 15. An open run closes before the morning's opening when its thinnest place holds less. A value above `OpenSnowCm` counts as `OpenSnowCm` |
| `MinimumWidthCm` | unsigned 32-bit integer | optional, default 0 selects a caller-supplied threshold. A positive value imposes a minimum for the rating class. |
| `Color` | vec4, each 0–1 | presentation; optional |

### TechNode

IDs `kestrel.tech.*`. File: `TechTree.olocontent`.

| field | kind | rule |
|---|---|---|
| `Name` | string | presentation |
| `Branch` | string | optional, presentation; its row on the Research page |
| `About` | string | optional, presentation; what it brings, a sentence or two for the player |
| `Year` | integer 1900–2100 | the winter it comes with: it can be researched from 1 November of the year before ([research](../gameplay/research.md#the-tree-is-content)) |
| `ResearchCost` | integer ≥ 0 | whole currency units; 0 makes the node known once its year and prerequisites have come |
| `Prerequisites` | list of `TechNode` IDs | optional; must not form a cycle |

**The lift-type, piste-rule and tech-node values are placeholders.** The [piste network](../gameplay/piste-network.md#geometry-ratings-and-saves) reads rating IDs and gradient limits. Gradient limits, technology dates and prices remain tunable ([OPEN_QUESTIONS.md](../OPEN_QUESTIONS.md)).

### PassProduct, LoanProduct and EconomyModel

File: `Economy.olocontent`. EconomyModel version 2 adds `OperatorHourlyWage` (#1750), a whole amount from 1 to 10,000 per hour. Version 3 adds [word of mouth](../gameplay/economy.md#word-of-mouth) (#2293). PassProduct and LoanProduct use schema version 1 (#1751, [economy](../gameplay/economy.md#native-module-contract-1751)). Money amounts (`OperatorHourlyWage`, `DefaultPrice`, `ReferencePrice`, `MinDraw`, `MaxPrincipal`, `MaxStandardDebt`, `IlliquidityCashThreshold`, `SoftDistressCreditLimit`) are authored in whole currency units and scaled ×100 into minor units on build ([D-8](../gameplay/economy.md#d-8)). Every value in `Economy.olocontent` is an unselected placeholder proposal under EXP-05, EXP-07 and EXP-10.

`PassProduct` (`kestrel.pass.*`):

| field | kind | rule |
|---|---|---|
| `Name` | string | presentation |
| `Kind` | enum `Day`, `Season` | single-day admission or ski-season holder pass |
| `DefaultPrice` | integer 0–1 000 000 | whole currency units before player price overrides (matches `kMaxPassPrice` ×100 in minor units) |
| `ReferencePrice` | integer ≥ 1 | whole currency units where price utility delta is zero |
| `ExpectedVisitsPerSeason` | integer 1–366 | expected visits represented by the product |
| `ElasticityBasisPoints` | integer 1–100 000 | utility points ×100 lost per 100 % price increase over `ReferencePrice` |

`LoanProduct` (`kestrel.loan.*`):

| field | kind | rule |
|---|---|---|
| `Name` | string | presentation |
| `Availability` | enum `Standard`, `Distress` | ordinary borrowing or `Soft`-distress recovery facility |
| `AnnualInterestBasisPoints` | integer 0–10 000 | annual interest rate in basis points, settled monthly via `PayInterest` |
| `TermMonths` | integer 1–600 | months until principal matures |
| `MinDraw`, `MaxPrincipal` | integer ≥ 1 | whole currency units per draw and per product |

`EconomyModel` (`kestrel.economy.*`): candidate pools (`BaseDailyCandidates`, `SeasonPassCandidates`, `BeginnerSharePercent`, `IntermediateSharePercent`), choice utilities (`NoVisitUtility`, `BaseVisitUtility`, `MatchedTerrainUtility`, `CapacityReferenceRidersPerHour`, `CapacityUtilityMax`, `DailyNoisePoints`, `PriceMoodPenaltyPerReference`), returning-guest parameters (`SatisfiedReturnThreshold`, `ReturnRateBasisPoints`, `ReturnDailyVisitBasisPoints`, `ReturnLoyaltyUtility`, `SeasonPassDailyVisitBasisPoints`), snow and weather modifiers (`GoodSnowWaterMm`, `MinSkiableSnowWaterMm`, `PowderSnowUtility`, `ThinSnowPenalty`, `StormWindMetresPerSecond`, `ColdDayCelsius`, `RainTemperatureCelsius`, `BadWeatherPenalty`, `ClearWeatherBonus`), calendar multipliers (`WeekdayDemandBp`, `FridayDemandBp`, `SaturdayDemandBp`, `SundayDemandBp`, `EarlySeasonDemandBp`, `PeakSeasonDemandBp`, `SpringSeasonDemandBp`), word of mouth (`KnownLeastBasisPoints` 0–10 000, `WordPoorSatisfaction` 0–999, `WordGoodSatisfaction` 1–1000, above the poor one, `WordOfMouthDays` 1–1000, `WordOfMouthGuests` ≥ 1) and distress caps (`MaxStandardDebt`, `IlliquidityCashThreshold`, `SoftDistressCreditLimit`, `DistressGraceMonths`). No field represents a star rating.

### SkiSchoolModel

IDs `kestrel.ski_school.*`. File: `SkiSchool.olocontent`. Schema version 1 (#1859). The [ski school](../gameplay/ski-school.md)'s
rules; the first definition by ID is used. Every value is a placeholder tunable (EXP-05, EXP-07).

| field | kind | rule |
|---|---|---|
| `Name` | string | presentation |
| `DefaultLessonPrice` | integer 0–10 000 | whole currency units until the player sets a price |
| `LessonWorth` | integer 0–10 000 | whole currency units a lesson is worth to a guest who wants and needs it most |
| `InstructorHourlyWage` | integer 0–10 000 | whole currency units per instructor and operating hour |
| `GroupSize` | integer 1–20 | pupils an instructor teaches at once |
| `DefaultInstructors`, `MaxInstructors` | integer 0–20, 1–20 | at each school: when it opens, and at most |
| `LessonMinutes` | integer 1–480 | |
| `MaxSkillGain` | integer 0–500 | skill points (0 to 1000) for a first-day skier on good snow, falling evenly to 0 at the ceiling; the module cuts a gain that would open two harder classes of run at once |
| `SkillCeiling` | integer 1–1000 | nobody at or above it takes a lesson, and no lesson passes it |
| `PoorSnowGainPercent` | integer 0–100 | the share of the gain on ice, crud, slush or wet snow |
| `MoodGain` | integer 0–200 | mood points (0 to 1000) a finished lesson adds |

### ClimateStation and ClimateMonth

The station IDs are `kestrel.climate.slice_valley` and `kestrel.climate.slice_summit`. Each
`ClimateStation` declares its altitude, gust factor and cumulative wind percentages for wet and
dry days. The twelve `.month_01` to `.month_12` definitions at each station declare means,
temperature variability and precipitation calibration.
The weather system checks that the full year exists and that the temperature bounds and wet-day
counts agree with each other. Weather reads its normals from the world's pinned definitions.

## Changing content

- **Adding or changing a definition is a data edit.** The editor reloads the project definitions. The next world pins the new definitions, and the running world keeps its original snapshot. Changing one of the five original buildings also updates `kLegacyBuildModeBuildings`.
- **Adding, removing or renaming a field, or changing what a field means, is a schema change** in `KestrelContent.cpp`. It bumps that type's `Version`, and every file of the type moves to the new version in the same change: there are no migrations yet (EXP-16).
- **An ID is never reused for something else.** Retire a definition by deleting it; a later one gets a new ID.
- **Refused content stops the game's use of all content**, with every error in the log (`[GameContent]`), each naming the file, line, definition and field. The build mode then offers no buildings and says why in its status line.

## What records the fingerprint

`GameModuleHost::GetSceneContentFingerprint(scene)` identifies the world's pinned definitions as `kestrel-content-v1:<16 hex digits>`. Gameplay reads the database through `Kestrel::Content::ForScene(scene)`. Placement commands carry a stable `ContentRef` and the quoted price. The C# catalog uses the process-local revision as a cache key.

| consumer | records | issue |
|---|---|---|
| save-games | the pinned fingerprint in the checkpoint, checked before replacing a world | [#1982](https://github.com/drsnuggles8/OloEngineBase/issues/1982) |
| simulation traces | the fingerprint, and the IDs a traced decision used | [#1849](https://github.com/drsnuggles8/OloEngineBase/issues/1849) |
| experiments | the fingerprint of every run, so results of different content are never pooled | [#1848](https://github.com/drsnuggles8/OloEngineBase/issues/1848) |
| feedback reports | the fingerprint the player ran | [#1852](https://github.com/drsnuggles8/OloEngineBase/issues/1852) |

Fixture reports include the pinned fingerprint for each sample. The editor's `olo_game_state_digest` tool and OloServer's `digest` command print it beside the [state digest](deterministic-core.md#the-state-digest).

The fingerprint covers gameplay values only: renaming a building or recolouring it leaves it unchanged. What it hashes, exactly, is the engine's [fingerprint definition](../../../../docs/guides/content-definitions.md#the-fingerprint).
