# Content definitions: schemas, IDs and the content fingerprint

Status: implemented by [#1843](https://github.com/drsnuggles8/OloEngineBase/issues/1843) in the native game module (`OloEditor/KestrelProject/Source/Kestrel/Content/`) on the engine's generic loader ([content-definitions.md](../../../../docs/guides/content-definitions.md)). This is a technical contract, not a design decision. The content format, packaging, semantic fingerprint and migration questions of EXP-16 in [OPEN_QUESTIONS.md](../OPEN_QUESTIONS.md) stay open: YAML here is a recorded evaluation for the slice, not the modding format.

**KESTREL's gameplay definitions are `.olocontent` files under `Assets/Content/`, each with a stable ID and a schema version, and the game exposes one fingerprint of the content it runs on, plus the definitions' IDs, for saves, traces, experiments and feedback reports to record.** Each of those records it in its own issue (#1755, #1849, #1848, #1852); none does yet.

## The definition types

Every definition carries `Type`, `Id` and `SchemaVersion`. The fields below are those of version 1 of each type. A field marked *presentation* is validated but stays out of the fingerprint.

### Building

IDs `kestrel.building.*`. File: `Buildings.olocontent`. The build mode (`StrategyBuildMode.cs`) offers every building, ordered by `MenuOrder` and then ID, on keys 1 to 9: pressing a key again steps nine buildings down the list (key 1 selects the 1st, then the 10th, then the 19th, then back), and the status line labels them `1`, `1x2`, `1x3`. It reads the content again within about a second of a definition file changing, and always before a click or a redo pays for a building, so the cost charged is the current content's. A redo replays only a placement priced under the current content: each placement records the content revision it was charged under, and a redo of one from an earlier revision is refused and clears the redo steps. Undo still refunds what was charged. These rules live in `BuildToolCatalog.cs` and are checked in the real Mono runtime by `KestrelBuildMode.ContentChangesReachEveryChargeAndRedo` (`OLO_KESTREL_BUILD_MODE=1`; [kestrel-game-ui.md](../../../../docs/guides/kestrel-game-ui.md)).

| field | kind | rule |
|---|---|---|
| `Name` | string | presentation; the build-mode label |
| `MenuOrder` | integer 1–99 | key order, lowest first, ties by ID; gameplay, since it decides which key (and how many presses) reaches each building |
| `Size` | vec3, each 0.1–500 | width, height, depth in metres: the footprint and height placement checks |
| `Cost` | integer ≥ 0 | price charged on placement |
| `Color` | vec4, each 0–1 | presentation; optional, default grey `[0.5, 0.5, 0.5, 1]` |
| `RequiresTech` | list of `TechNode` IDs | optional, default none; no game system reads it yet |

The five buildings are the values the build mode carried as C# literals before #1843, unchanged. Hard-coded copies left are named test fixtures: `kLegacyBuildModeBuildings` in `KestrelContentTest.cpp` (the proof of the move; a deliberate balancing change to one of the five updates it in the same commit) and `PlacedTicketOfficeFixture` in `HudSeamChecks.cs` (a placed building the HUD seam check feeds the panel).

`PlaceholderResort.cs` still carries lift values in C#: two placed lifts and a staff count and daily operating cost per lift kind. It is the HUD's stand-in for simulation state until the lift work replaces it, and no simulation reads it. When a system first needs staffing or operating cost per lift type, they become `LiftType` fields (a schema version bump) and the stand-in reads them.

### LiftType

IDs `kestrel.lift.*`. File: `LiftTypes.olocontent`.

| field | kind | rule |
|---|---|---|
| `Name` | string | presentation |
| `Kind` | enum `Surface`, `Aerial` | |
| `CarrierCapacity` | integer 1–200 | passengers per tow bar, chair or cabin |
| `RopeSpeed` | number 0.1–15 | metres per second |
| `BaseCost`, `CostPerMetre` | integer ≥ 0 | construction price |
| `RequiresTech` | list of `TechNode` IDs | optional, default none |

### PisteRule

IDs `kestrel.piste_rule.*`. File: `PisteRules.olocontent`. A difficulty class of one regional rating convention.

| field | kind | rule |
|---|---|---|
| `Name` | string | presentation |
| `Convention` | enum `European`, `NorthAmerican` | |
| `Rank` | integer 1–10 | easiest first within the convention |
| `MaxGradientPercent` | number 0–200 | the steepest sustained gradient the class allows |
| `Color` | vec4, each 0–1 | presentation; optional |

### TechNode

IDs `kestrel.tech.*`. File: `TechTree.olocontent`.

| field | kind | rule |
|---|---|---|
| `Name` | string | presentation |
| `Year` | integer 1900–2100 | first year it can be researched |
| `ResearchCost` | integer ≥ 0 | |
| `Prerequisites` | list of `TechNode` IDs | optional; must not form a cycle |

**The lift-type, piste-rule and tech-node values are placeholders.** No game system reads them yet, and technology dates and prices remain tunable ([OPEN_QUESTIONS.md](../OPEN_QUESTIONS.md)). They exist so the schemas, references, cycle check and fingerprint run on real data. The work that first reads a type replaces its values with balanced ones.

### ClimateMonth

IDs `kestrel.climate.slice_valley.month_01` to `kestrel.climate.slice_valley.month_12`.
`Climate.olocontent` holds the seven numeric values per month described in
[Slice Valley weather](climate-weather.md) and the [engine climate guide](../../../../docs/guides/climate.md).
The weather system checks that the full year exists and that the temperature bounds and wet-day
counts agree with each other. A running world retains its first climate snapshot.

## Changing content

- **Adding or changing a definition is a data edit.** No game or engine code changes, and the next read sees it: the editor hot-reloads the file, and the host rebuilds the content when a definition file is added, removed or reloaded. The one exception is deliberate: changing one of the five original buildings also updates the `kLegacyBuildModeBuildings` fixture above.
- **Adding, removing or renaming a field, or changing what a field means, is a schema change** in `KestrelContent.cpp`. It bumps that type's `Version`, and every file of the type moves to the new version in the same change: there are no migrations yet (EXP-16).
- **An ID is never reused for something else.** Retire a definition by deleting it; a later one gets a new ID.
- **Refused content stops the game's use of all content**, with every error in the log (`[GameContent]`), each naming the file, line, definition and field. The build mode then offers no buildings and says why in its status line.

## What records the fingerprint

`Kestrel::Content::CurrentFingerprint()` (`KestrelContent.h`) returns the fingerprint of the content the game runs on; `Kestrel::Content::CurrentIds()` lists the IDs. Their printed form is `kestrel-content-v1:<16 hex digits>`.

| consumer | records | issue |
|---|---|---|
| save-games | the fingerprint, so a load can say the content changed | [#1755](https://github.com/drsnuggles8/OloEngineBase/issues/1755) |
| simulation traces | the fingerprint, and the IDs a traced decision used | [#1849](https://github.com/drsnuggles8/OloEngineBase/issues/1849) |
| experiments | the fingerprint of every run, so results of different content are never pooled | [#1848](https://github.com/drsnuggles8/OloEngineBase/issues/1848) |
| feedback reports | the fingerprint the player ran | [#1852](https://github.com/drsnuggles8/OloEngineBase/issues/1852) |

Each of those issues does its own recording; this contract only provides the values. The editor (MCP `olo_game_state_digest`) and OloServer (console `digest`, and the log after each scene load) print the content fingerprint beside the [state digest](deterministic-core.md#the-state-digest), so a headless run and an editor session can be checked to run the same content.

The fingerprint covers gameplay values only: renaming a building or recolouring it leaves it unchanged. What it hashes, exactly, is the engine's [fingerprint definition](../../../../docs/guides/content-definitions.md#the-fingerprint).
