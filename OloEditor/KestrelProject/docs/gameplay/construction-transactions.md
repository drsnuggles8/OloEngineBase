# Construction transactions: commands, lifecycle and refusals

Status: technical contract of the native module (#1850), implemented by PR #1978. It implements
[AUD-01](construction.md#aud-01) as refined by [D-7](construction.md#d-7), [AUD-13](construction.md#aud-13)
(revalidate at placement), [AUD-22](construction.md#aud-22) (the 100 % pre-opening refund default) and
[D-3](construction.md#d-3) (terrain pinned at world start). It is not a design decision. Rates, costs and the
test duration are **defaults under EXP-03** ([open questions](../OPEN_QUESTIONS.md)), not decisions; nothing
here is human-validated. Code: `Source/Kestrel/Construction/` (`KestrelConstruction.h` is the API).

**Every construction change is one command that either commits its site change and its ledger postings
together, or is refused with a reason and changes nothing.** C# and the UI submit commands and read state
views; nothing outside the module writes a building.

## The site

One `KestrelConstructionComponent` per scene is the construction site: the parcel (the terrain entity), the
rights holder, and the scenario's tunables. Amounts are whole currency units, scaled into the ledger's minor
units on load ([D-8](economy.md#d-8)).

| field | default | meaning |
|---|---|---|
| `OpeningCapital` | 0 (10 000 on the prototype parcel) | cash the site's ledger book opens with |
| `RefundBasisPoints` | 10 000 (100 %) | share of the actual payment an eligible pre-opening undo returns ([AUD-22](construction.md#aud-22)) |
| `RecoveryBasisPoints` | 0 | share of the original cost a paid replacement or a demolition recovers ([D-10](economy.md#d-10)) |
| `TestDurationSeconds` | 60 | simulated seconds a test run lasts |
| `TestCost` | 10 | expense of one test run; never refunded |
| `DemolitionCost` | 25 | expense of a demolition |

A refund or recovery rate above 100 %, or a zero test duration, refuses every placement and lifecycle command on the site.
The site pays from one ledger book (`kBook`, published in the `Kestrel.ConstructionSite` view).

## Commands

| command | payload | what it does |
|---|---|---|
| `Kestrel.PlaceBuilding` | `PlacementCommand`: stable definition handle, X and Z, the quoted cost, the support, terrain and forest sources it relies on | quotes against the definition and the pinned terrain, reserves rights, land and footprint, capitalizes the cost and adds a red building |
| `Kestrel.ModifyBuilding` | `PlacementCommand` with `Object` set | a paid replacement of an opened building: retires the old asset at the recovery rate and places the new design as a new asset |
| `Kestrel.UndoConstruction` | `ObjectCommand` (0 = top of the undo stack) | before first opening only: reverses the capital expenditure at the refund rate and moves the building to the redo stack |
| `Kestrel.RedoConstruction` | `ObjectCommand` (0 = top of the redo stack) | re-places an undone building, re-quoted and revalidated as a new placement |
| `Kestrel.TestConstruction` | `ObjectCommand` | red to yellow; posts the test expense and starts the test timer |
| `Kestrel.OpenConstruction` | `ObjectCommand` | yellow to green once the test run is complete; places the asset in service, which starts depreciation |
| `Kestrel.CloseConstruction` | `ObjectCommand` | back to red; never resets the ever-opened flag |
| `Kestrel.SetConstructionClosures` | `ClosuresCommand`: a mask of daily, weather and safety closures | temporary closures; the lifecycle stays as it is |
| `Kestrel.DemolishConstruction` | `ObjectCommand` | after first opening only: retires the asset at the recovery rate, posts the demolition expense and removes the building and any undone entries that depended on it |

## Lifecycle

- **Red** (closed or under construction), **yellow** (test run, no ordinary guests or passenger revenue),
  **green** (open). A building accepts ordinary guests, and earns passenger revenue, only when it is green
  with no temporary closure (`QueryAvailability`).
- **First opening is the refund boundary.** The sticky `EverOpened` flag is set by the first opening and
  never cleared ([D-7](construction.md#d-7)). Before it, undo is the correction path; after it, only a paid
  replacement or a demolition changes the building, and closing or retesting never restores the refund.
- **A test run is paid** and takes `TestDurationSeconds` of simulated time; opening before it ends is refused.
  Test expenses stay posted when a building is undone ([D-7](construction.md#d-7)).
- `BuiltAt` records the simulated second the building was last placed, redone or replaced; it is 0 while the
  building is undone.

## Postings

Each financial command posts through the [resort ledger](ledger.md#rules) inside the same transaction as the
site change:

- **Placement and redo** capitalize the quoted cost as a new fixed asset, awaiting opening.
- **Opening** places the asset in service; depreciation starts in that month ([D-10](economy.md#d-10)).
- **Undo** reverses the capitalization at the refund rate of the amount actually paid, in the current month,
  with no depreciation to undo ([D-10](economy.md#d-10)).
- **Replacement and demolition** retire the asset and recover `RecoveryBasisPoints` of its original cost.
- **Test runs and demolition** post their cost as an expense.

Placement, modification, undo, redo, test runs and demolition change drafts of the site and the ledger. A
refused posting, or an injected failure at any placement stage (dependencies, rights, land, terrain, forest,
money), discards both drafts without a compensating posting. Opening and closing change the live state:
opening places a paid building's asset in service before it changes the site (not a posting; a free
building has no asset), so a refused asset update leaves both unchanged. Only the first opening sets the
depreciation schedule; reopening after a close and retest validates the asset and month and leaves the
schedule as it was. Closing touches only the site. While the clock owes the ledger a month close, every command except close and temporary closures is refused with
"Construction is paused until the ledger closes the previous month."

## Validation and refusals

Every refusal states its reason. A placement is refused when:

- the scenario has no parcel, the resort has no rights on it, or the definition's required technology is
  unavailable;
- the quoted cost differs from the definition's current cost ("The building price changed. Refresh the quote
  and try again.");
- the footprint leaves the parcel, overlaps an existing structure or building, is too steep, or samples
  invalid ground;
- the parcel's terrain differs from the terrain pinned when the world started
  ([D-3](construction.md#d-3)), or the parcel is procedural terrain with non-portable shaping that has not
  been baked to a heightmap;
- the support, terrain or forest source it relies on is unavailable, or the ledger cannot pay.

Undo additionally refuses when another building depends on the target, when the land and rights reservation
cannot be reversed, when the original payment cannot be verified in the ledger, or when the terrain under the
building changed since placement. Redo uses the content snapshot the world pinned at start
([D-1](../content/modding-and-sharing.md#d-1)), so a hot reload never changes a redo's price.

## State views

- `Kestrel.Buildings`: one row per present building with `Id`, `DefinitionKey`, `Center`, `Size`, `Paid`,
  `Lifecycle`, `Closures` and `BuiltAt`.
- `Kestrel.ConstructionHistory`: the undo and redo stack depths.
- `Kestrel.ConstructionSite`: the ledger book the site pays from.

C# reads a placement preview through `Construction_GetPlacementQuote`, which runs the same validation as the
command with a preview terrain read.

## State, saves and the digest

The site, its buildings, the undo and redo stacks and the pinned terrain fingerprint are authoritative state:
saved in the module's save block (version 3; any other version is refused, [D-6](time-and-history.md#d-6))
and digested as the `Kestrel.Construction` section of the
[state digest](../validation/deterministic-core.md#definition-version-10). Published views and the building
meshes are derived and excluded.

## Verification

`KestrelConstructionTest.cpp` (`KestrelConstruction.*`, `KestrelConstructionScript.*`) covers the refusals,
an injected failure at every placement stage, ledger rollback, refund and recovery amounts, the month-close
pause, dependency-safe undo and demolition, checkpoint restoration of the pinned terrain, and equal results
at speed 1, speed 5 and advance-to. The CP1 checks are listed in
[production checkpoints](../validation/production-checkpoints.md#cp1-construction-verification).
