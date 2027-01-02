# Construction transactions: commands, lifecycle and refusals

Status: technical contract of the native module (#1850), implemented by PR #1978 for buildings and generalised to
every construction record kind by #1990; #2157 levels the ground under buildings and lift stations. It implements [AUD-01](construction.md#aud-01) as refined by
[D-7](construction.md#d-7), [AUD-13](construction.md#aud-13) (revalidate at placement), [AUD-22](construction.md#aud-22)
(the 100 % pre-opening refund default), [C-04](construction.md#c-04) (volume-priced grading) and
[D-3](construction.md#d-3) (terrain pinned at world start). It is not a design decision. Rates, costs, the test
duration, the overlap and dependency rules for each kind and the unit prices of works are **defaults under EXP-03**
([open questions](../OPEN_QUESTIONS.md)), not decisions; nothing here is human-validated. Code:
`Source/Kestrel/Construction/` (`KestrelConstruction.h` is the API).

**Every construction change is one command that either commits its site change, its terrain and forest change and
its ledger postings together, or is refused with a reason and changes nothing.** C# and the UI submit commands and
read state views; nothing outside the module writes a construction record.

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

## Records

Every construction is one **record** of one kind. The kind decides what definition prices it, the shape of its
footprint, what it may not overlap and what it does to the ground; the lifecycle, payments, undo, redo,
replacement and demolition are the same for every kind.

| kind | definition | footprint | price | effect |
|---|---|---|---|---|
| building | `Building` | the definition's `Size` as a rectangle around one anchor point, [turned](#turned-buildings) by `TargetHeight` | `Cost` + [earthworks](#level-ground) | a level pad under it |
| lift | `LiftType` | a corridor along a straight line from its bottom station to its top station, with any pinned towers on it (2 to 16 points) | `BaseCost` + `CostPerMetre` × metres of line (station to station on the ground) + `CostPerTower` × towers + [earthworks](#level-ground) + [clearing](#station-clearing) | a level pad under each station; the trees around each station and along the line; the line's engineered supports ([lift tool](lift-tool.md)) |
| trail | `Work` (`Kind: Trail`) | a corridor along a centre line | `BaseCost` + `UnitCost` × metres of centre line | named designs add a network route and mask trees |
| grade | `Work` (`Kind: Grade`) | a convex polygon or a corridor, and a target height | `BaseCost` + `UnitCost` × cubic metres moved (cut plus fill) | a terrain delta |
| clear | `Work` (`Kind: Clear`) | a convex polygon or a corridor | `BaseCost` + `UnitCost` × square metres cleared | a forest delta |

Sizes are rounded to the nearest whole unit before they are priced. A **corridor** is the area within its half
width (at most 100 m) of a polyline; an **area** is a convex polygon of 3 to 16 points. Footprints are absolute
X/Z coordinates, as authored.

- A **terrain delta** is the CPU region delta [#1855](https://github.com/drsnuggles8/OloEngineBase/issues/1855)
  amends in: one height offset per height-field sample of the parcel, over the sample rectangle it
  covers. A grading's brings every sample strictly inside the footprint to the target world height; a building's or
  a lift station's is its [level pad](#level-ground). The ground every placement, foundation and undo reads is the
  authored height field plus the deltas of every present record. Before each physics step `ProjectGround` writes
  that ground into the parcel terrain's own height field (`Scene::EditTerrainHeights`), so the renderer, its LODs,
  shadows and foliage, physics and every engine height query stand on it. The projection is derived: it is neither
  saved nor digested, and a load writes it again. #1855 still owns grading as a player's tool on the full mountain.
- A **forest delta** is the list of parcel samples strictly inside the footprint whose forest is cleared. The
  forest is cleared where a present clear's delta says so (`Construction::IsForestCleared`).
- **The trees** of every tree layer and of the distant forest leave the ground that present named trails, clearings and
  [lift stations](#station-clearing) have cleared: `ProjectForest` gives it to the terrain
  (`TerrainData::SetForestClearings`) in the same step as the moved ground. A trail's trees follow its local widths and a
  clearing's its drawn footprint, both to within 2 m; prices keep counting samples. The projection is derived: it is neither
  saved nor digested, and a load writes it again.
- **Asset ids** come from the ledger (`Ledger::AllocateAssetId`), so every system that capitalizes assets draws
  from one id space that rolls back with the ledger draft it was taken from.

### Station clearing

Building a lift clears the trees on the ground its two stations use, including where guests queue, board and leave, and
those along its line. The clearing is a part of the lift's price, and only real forest costs anything (owner's playtest of
2026-12-31; the stations since [#2157](https://github.com/drsnuggles8/OloEngineBase/issues/2157)).

- **The ground** is one rectangle per station and one along the line between them, as wide as its swinging chairs or its
  riders need (`LiftLine::SweptHalfWidth`). `LiftType` gives its four edges as metres from the station, looking up the
  line (`BottomClearLeftMetres` and so on), because the queue and the way out make it uneven. It covers the station's level
  ground and margin. A line of guests longer than about 7 m reaches past it.
- **The price** is the `UnitCost` of the `Clear` work the `Pad` definition names, per square metre where trees grow
  (`MeasureLiftClearing`: the mountain's forest mask, and a tree layer that grows at that height and slope, asked every 2 m; grass does not count). There is
  no `BaseCost`. Open snow is free, and so is ground that a piste or another lift has cleared **once that one has been open**.
  Before that it can be undone for a full refund, and the lift would keep the ground cleared for nothing. The preview, the
  price paid and the refund of an undo are the same number.
- **The record** keeps all three rectangles in its forest delta, so undo, demolition, a save and the digest treat them like any
  other clearing, and `Construction::IsForestCleared` knows them. They are exact shapes, not samples: a station is smaller
  than the space between two samples of the mountain.
- **The trees** may go up to 2 m past the rectangle: it reaches the terrain as strips up to 4 m wide with round ends.

### Level ground

**Placing a building or a lift levels the ground it stands on, in the same transaction and at a price the preview
names** (#2157, owner decision of 2026-12-22, under [C-04](construction.md#c-04)). The record carries the pad as its own
terrain delta (`Record::Terrain`: one for a building, one per station for a lift), so it is paid, undone, refunded,
replaced and demolished with it. The rules are the content's first `Pad`
([content definitions](../validation/content-definitions.md#pad)); all its numbers are first values for the owner's
playtest.

- **Which ground.** Every cell of the height field that the footprint and `MarginMetres` around it touch. On the real
  mountain the samples are 9.8 m apart, so a hut's level ground is about 20 m wide. The outline in the preview is
  that ground, not only the footprint.
  The level ground and its margin have to lie on the parcel. At a lift station that stands diagonally to the field, the preview
  draws the upright rectangle around those cells, so its corners show ground that stays as it is.
- **At what height.** The mean height of the ground inside the margin, so there is as much cut as fill. If the pad reaches
  ground another building, a lift station or a tower stands on, it takes that level instead: neighbours share a
  terrace. If that ground is not level, the site is refused.
- **Banks.** Around the level cells the ground stays as it is wherever the bank is at most `MaxBankPercent`; otherwise it is
  graded outwards until it meets the mountain. The track of a surface lift is graded to 95 % of the lift's
  `MaxGradientPercent` near its stations, because a level station would otherwise leave a step the riders cannot be
  pulled over.
- **Limits.** The deepest cut and the highest fill inside the margin, its edge included, are at most `MaxCutMetres` and
  `MaxFillMetres`, read at least every metre and at every sample of the field. A
  building's ground also keeps the 18 degree rule, and a lift station's the type's `MaxStationSlopePercent`, measured as
  the slope of the plane that fits its ground best. Both slopes are those of the mountain and its gradings: a
  neighbour's bank does not count, since the new pad replaces it.
- **Price.** `Pad.Grading`'s `UnitCost` × the cubic metres of cut and fill that the footprint, its margin and their banks
  need, integrated over the ground's surface at 1 m steps. It is not the volume between the height field's samples: those reach
  far past a small building, and the price must not depend on how fine the field is. Level ground costs nothing.
- **Neighbours.** The change is checked against every record whose ground it reaches. A building never moves. A lift keeps
  the ground under its stations, towers and surface track, and its rope clearance and gradient. A named trail follows the
  ground: its profile is measured and its rating assessed again in the same transaction, and the change is refused if the trail
  would be steeper than advertised or no longer clear a lift. An undo or a demolition returns the ground where the
  same checks pass, and [leaves it as it is](#taking-something-away) where they do not.
- **Dependencies.** A record whose pad, towers or surface track stand on another record's moved ground lists it in
  `Record::GroundSources`. That record cannot be replaced first. When it is taken away, its ground stays
  ([below](#taking-something-away)). An undone record keeps the list, so
  demolishing the other one takes it off the redo stack. Nothing has to be named in the command. A trail lists none: it follows the ground.

Lift towers get no pad: they stand on footings of at most 2.6 m, which reach below the ground.

### Turned buildings

**R** turns a building by 15° before it is placed and **Shift+R** turns it back. The heading is `TargetHeight` of the
building's record, in radians about the vertical axis, 0 to one full turn. Every building had 0 there, so the save format
did not change. The footprint, its level pad, the model, the camera's obstacle, the box signs keep clear of and the walls guests walk
round turn with it. A turned ticket office has its door before its windows, and its line, its boards and the way aside turn
too. With heading 0 its door is on the side of the coach stop, as before.

### Beside another lift

Two lifts may stand as close as their queues and crews allow. The refusal names that distance in metres, or for lines that
are not parallel how much farther aside the new one has to go, and that is enough for both ends. The
level ground of the new stations may settle the ground under the other line by 15 cm, which a tower's footing hides, but
not under its stations. A fault the other lift already had is not blamed on the new build as long as the ground under that
line stays as it was. A rope that hung wrong does not excuse a track that gets too steep. Taking a lift back may settle as
much under its neighbours, and an older one is never in its way for a fault on the ground it was built on.

### What may share ground

A building may not overlap another building, a lift or a trail. Two grades may not overlap,
and neither may two clearings. Two lifts, or a lift and a named trail, may cross only where the
[3D clearance check](lift-tool.md#crossings-aud-23) passes in either build order. The trail may
join a station or another trail. Touching footprints do not overlap because
the test uses the exact boundaries.

A record whose footprint lies on a present grade-kind or clear-kind record **relies on it**: the placement must name that grade as
its `TerrainSource` and that clear as its `ForestSource`, exactly, or it is refused. The build tools read both from the quote, so
the player never meets that refusal. A footprint on two gradings, or in two clearings,
is refused. The preview quote says which records the footprint lies on, and the build tools send them. `Support`
names any older present record the new one relies on. A grading may only move ground under a record it relies on.
Two kinds of ground must stay fixed even when named as support. Remove a named trail before grading beneath it
so its stored profile and rating still match the terrain. Remove an operated lift first because it runs along
the line it registered and its towers must stand on that line.

## Commands

The [trail tool](piste-network.md#building-a-named-trail) stages its network edit alongside the placement or refund. It reserves a conservative envelope at the widest point for land, buildings, ground effects and foundations. The network and [foliage mask](../../../../docs/guides/corridor-mask.md) use the local widths. Joins depend on the older constructions at both ends. Undo removes just the owned part of the graph and keeps the design and IDs for redo. A paid demolition removes the design. To edit a named run, close it and submit its construction ID with the new sketch. The command replaces the network and ledger entries together. It preserves the construction ID, piste ID and first-opening history. A dependent branch or occupied section prevents replacement, not [demolition](#taking-something-away). Before opening the old payment is reversed at the refund rate. After opening the asset retires at the recovery rate. Both paths charge the new quote.

| command | payload | what it does |
|---|---|---|
| `Kestrel.BuildTrail` | `TrailCommand` (392 bytes) | places or replaces a red trail, publishes its named piste and reserves the join dependencies in one transaction |
| `Kestrel.PlaceConstruction` | `PlacementCommand` (192 bytes): stable definition handle, kind, up to 16 points, half width, target height (a grade's; a lift's tower raise), the quoted cost, and the support, terrain and forest sources it relies on | quotes against the definition and the current ground, reserves rights, land and footprint, writes its terrain or forest delta, capitalizes the cost and adds the record: a building open, everything else red |
| `Kestrel.BuildLift` | a lift-kind `PlacementCommand` | the [lift tool](lift-tool.md#the-command)'s: places the lift-kind record as `Kestrel.PlaceConstruction` does, adds its stations and segment to the piste network and registers the operated lift, all or nothing |
| `Kestrel.ModifyConstruction` | `PlacementCommand` with `Object` set | a paid replacement of an opened record of the same kind: retires the old asset at the recovery rate and places the new design as a new asset. Refused for a named trail or for a lift-kind record a registered lift runs on, or that a lift segment of the piste network follows |
| `Kestrel.UndoConstruction` | `ObjectCommand` (0 = the newest undoable step) | before first opening, or for a building within 15 minutes (`kUndoSeconds`) of being built: reverses the capital expenditure at the refund rate, takes back its terrain and forest delta and moves the record to the redo stack. Where a neighbour has come to touch it since, it [goes for good](#taking-something-away), still for its full price. On a piste that waits to go it takes the demolition back |
| `Kestrel.RedoConstruction` | `ObjectCommand` (0 = top of the redo stack) | re-places an undone record, re-quoted and revalidated as a new placement (its deltas quoted again) |
| `Kestrel.TestConstruction` | `ObjectCommand` | lifts only: red to yellow; posts the test expense and starts the test timer (refused for buildings, pistes and other kinds) |
| `Kestrel.OpenConstruction` | `ObjectCommand` | lifts: yellow to green once the test run is complete; buildings and other kinds: red to green immediately; nothing changes for an open one; places the asset in service, which starts depreciation |
| `Kestrel.CloseConstruction` | `ObjectCommand` | back to red; never resets the ever-opened flag |
| `Kestrel.SetConstructionClosures` | `ClosuresCommand`: a mask of daily, weather and safety closures | temporary closures; the lifecycle stays as it is |
| `Kestrel.ExtendConstruction` | `ObjectCommand` | a building whose content has an extension, once: capitalizes it as a second asset and gives the building its seats |
| `Kestrel.DemolishConstruction` | `ObjectCommand` | retires the asset at the recovery rate, posts the demolition expense and removes the record and any undone entries that depended on it. What can still be undone is refunded instead. [What it changes around it](#taking-something-away) |

Unused payload fields must be zero: a building sends one point and no half width, and only a grading sends a
target height.

## Lifecycle

- **Red** (closed or under construction), **yellow** (test run, no ordinary guests or passenger revenue),
  **green** (open). A record accepts ordinary guests, and earns passenger revenue, only when it is green with no
  temporary closure (`QueryAvailability`, which also reports the record's kind).
- **First opening is the refund boundary.** The sticky `EverOpened` flag is set by the first opening and
  never cleared ([D-7](construction.md#d-7)). Before it, undo is the correction path; after it, only a paid
  replacement or a demolition changes the record, and closing or retesting never restores the refund.
- **Only lifts are tested** (owner decision of 2026-12-25 ([#2287](https://github.com/drsnuggles8/OloEngineBase/issues/2287)) and 2026-12-30; pistes since [owner CP1 playtest, #2068](https://github.com/drsnuggles8/OloEngineBase/issues/2068)). Pistes and other kinds open when the player opens them, with no test cost. For lifts, **a test run is paid** and takes `TestDurationSeconds` of simulated time; opening before it ends is refused, and test expenses stay posted when a lift is undone ([D-7](construction.md#d-7)). While the game is paused, a lift's panel says that its test waits for the clock and offers a button that starts it.
- **A building opens by itself when it is built, a lift when its test ends** (owner's playtest of 31 December 2026: a hut that
  was never opened let 150 guests a day go hungry). Close keeps guests out. A building can still be undone for its full price
  during the first 15 simulated minutes, if the player has not closed it; then its asset goes into service
  (`Construction::ClockListener`). Loading a save changes no state: what was closed stays closed, and a lift whose test
  had ended before still waits for **Open**.
- **An extension is an asset of its own** (#2318): it is paid at once, can be undone alone for its full price during the first 15 minutes,
  and wears from then on. It becomes the newest step on the undo stack. Demolishing or replacing the building takes it along.
- `BuiltAt` records the simulated second the record was last placed, redone or replaced; it is 0 while the
  record is undone.

## Undo is dependency-safe

A step is **undoable** when it has never opened (a building or an extension: when it was built less than 15 minutes ago) and no present record relies on it. `Kestrel.UndoConstruction`
with no target undoes the newest undoable step, passing over opened steps and steps something relies on; with
nothing undoable it is refused with the reason. A named step is undone or refused on its own. The history view
publishes the undo stack's depth and the undoable count, and the build mode shows the undoable count.

## Taking something away

**What only touches a lift, a building or a piste does not hold it back** (owner's playtest of 1 January 2027: "Demolishing
anything is super annoying"). `Departure` holds what goes on around it, in the one transaction that removes it:

- **A lift goes, its pistes stay.** The ends they shared with its stations become free ends of the pistes
  (`TrailDraft::TakeOut`). An open piste that no present lift leads to any more, directly or over other pistes, is closed. The next
  lift with a station on such an end takes it over ([lift tool](lift-tool.md#beside-another-lift-and-on-the-end-of-a-piste)).
- **A piste goes, those that branch off it stay** with an end of their own, and one it had joined midway is whole again.
- **People in the lift's queue** turn to another lift and those on the rope get off at the top, as at any lift that stops.
- **A piste with people on it** closes and waits (`Record::Leaving`). The clock listener asks every minute, and takes it away
  once nobody skis or lies hurt on it; the demolition is paid then. **Undo** keeps it, open if it was;
  **Open** keeps it and opens it. A save keeps both.
- **Levelled ground** that a neighbour stands on, or that cannot go back without harm to one, stays (`Site::Kept`). A
  building or lift on it costs no levelling again.
- **The player is asked once**, by a second click, and only when open pistes would close (`PreviewDeparture`): for **Demolish**,
  **Undo build** and Ctrl+Z alike, and before a piste with people on it starts to wait, as the others close only when it goes. A way up
  that is itself waiting to go does not count in the question; the closing itself happens when the last way up has gone.

Still refused: a record another one names as its support, grading or clearing, and land that has changed hands. An undo
that has to leave something behind cannot be done again; every other undo goes to the redo stack.

## Postings

Each financial command posts through the [resort ledger](ledger.md#rules) inside the same transaction as the
site change:

- **Placement and redo** capitalize the quoted cost as a new fixed asset, awaiting opening.
- **Opening** places the asset in service; depreciation starts in that month ([D-10](economy.md#d-10)).
- **Undo** reverses the capitalization at the refund rate of the amount actually paid, in the current month,
  with no depreciation to undo ([D-10](economy.md#d-10)).
- **Replacement and demolition** retire the asset and recover `RecoveryBasisPoints` of its original cost.
- **Test runs and demolition** post their cost as an expense.

Placement, modification, undo, redo, test runs and demolition change drafts of the site and the ledger. The site's
draft carries every record and with it every terrain and forest delta; the ledger's carries the postings and the
asset-id allocator. A refused posting, or an injected failure at any placement stage (dependencies, rights, land,
terrain after the terrain delta is written, forest after the forest delta is written, money), discards both
drafts without a compensating posting. Opening and closing change the live state: opening places a paid record's
asset in service before it changes the site (not a posting; a free record has no asset), so a refused asset update
leaves both unchanged. Only the first opening sets the depreciation schedule; reopening after a close and retest
validates the asset and month and leaves the schedule as it was. Closing touches only the site. While the clock
owes the ledger a month close, every command except close and temporary closures is refused with "The books
for last month are being closed. Try again in a moment."

## Validation and refusals

Every refusal the player can meet is one or two short sentences in plain words: what is wrong, and what to do about it
("This lift has been open, so it cannot be undone. Demolish it instead."). `KestrelRefusals.EverySentenceIsInPlainWords`
reads them from the source and fails on a word of the code. A payload no tool of the game sends, or a scenario that
was authored wrong, is refused with `Construction::Fault`, in words for whoever wrote it. A placement is refused when:

- the scenario has no parcel, the resort has no rights on it, or the definition's required technology is
  unavailable;
- the definition does not exist or is not the kind's definition type, or the payload is malformed;
- the quoted cost differs from the current quote ("The price has just changed. Look at the new one and confirm
  again.");
- the footprint is not a valid shape for its kind, leaves the parcel, overlaps a record it may not share ground
  with, lies on a grading or in a clearing it does not name, is too steep (buildings 18 degrees, lift stations their
  type's limit), needs more cut or fill than the [level ground](#level-ground) rules allow, or samples
  invalid ground; a grading would move the ground under a record it does not rely on, or covers no ground sample;
- the parcel's terrain differs from the terrain pinned when the world started
  ([D-3](construction.md#d-3)), or the parcel is procedural terrain with non-portable shaping that has not
  been baked to a heightmap;
- a named support, terrain or forest source is not an older present record of the right kind, or the ledger
  cannot pay.

Undo additionally refuses when another record names the target as its support, grading or clearing, when the land and rights reservation
cannot be reversed, or when the original payment cannot be verified in the ledger. Redo uses the content snapshot the world pinned at
start ([D-1](../content/modding-and-sharing.md#d-1)), so a hot reload never changes a redo's price.

## Who follows a record's lifecycle

Anything that runs on a construction binds to its record ID and reads `QueryAvailability`, whatever the kind:

- the [piste network](piste-network.md): a lift segment binds a lift-kind record, a ski corridor a trail-kind
  record, a station or junction a record of any kind; the binding must name a present record (an undone one
  may be dropped by the next placement), and a record removed later closes the element;
- [operated lifts](lifts.md): `Kestrel.RegisterLift` follows a lift-kind record and must name its lift type,
  and the length and rise of its line on the ground to the metre, so a lift runs as the line that was paid
  for. One record builds one lift, and a paid replacement of a record a lift runs on is refused until the
  lift is removed.

## State views

- `Kestrel.ConstructionRecords`: one row per present record with `Id`, `Kind`, `DefinitionKey`, `Center`, `Size`, `Heading` (radians, a turned building),
  `Paid`, `Lifecycle`, `Closures`, `BuiltAt` and `Extended`. For a building, `Center` and `Size` are its box; for the other
  kinds, the ground under the first point and the footprint's horizontal extent.
- `Kestrel.ConstructionHistory`: `Undo` (the undo stack's depth), `Undoable` and `Redo`.
- `Kestrel.ConstructionSite`: the ledger book the site pays from.

C# reads a building's placement preview through `Construction_GetPlacementQuote` and a lift's through
`Construction_GetLiftQuote` ([lift tool](lift-tool.md)), each running the same validation as the command with a
preview terrain read and returning the price, the earthworks and the clearing in it, and the grading and clearing the footprint lies on.
`Construction_GetPreviewPad` lists the last preview's pads. The build tools draw each as a string at the pad's height
around four stakes (`PadOutline.cs`): where the string hangs over the slope the ground will be filled, where it runs into the
slope it will be cut. The price line reads "Cost 710 (earthworks 260)", for a lift "Cost 15,282 (earthworks 256, clearing 206)". C++ callers use `QuotePlacement`
for any kind, which reports the current price rather than refusing a stale one, and for a lift the engineered line
and the kind of any refusal. Buildings appear as boxes and lifts as stand-in stations, towers and rope until #1744.
The trail preview draws both corridor edges. The Runs overlay shows named pistes. Grading as a tool on the full mountain stays with #1855.

## State, saves and the digest

The construction block is written as version 11; 10 is read too. It rejects yellow non-lift records on save and load, and saves the site, records, footprints, deltas, ground sources, lift supports, trail designs, pistes that wait to go, ground kept for a neighbour, undo and redo stacks and
pinned terrain fingerprint. It refuses every other version under [D-6](time-and-history.md#d-6).
The `Kestrel.Construction` section of the [state digest](../validation/deterministic-core.md#the-state-digest)
covers these fields. The ledger saves and digests the asset ID allocator. Published views, building meshes
and foliage masks are derived and excluded.

## Verification

`KestrelConstructionTest.cpp` (`KestrelConstruction.*`, `KestrelConstructionScript.*`) covers the refusals,
an injected failure at every placement stage, ledger rollback, refund and recovery amounts, the month-close
pause, dependency-safe undo, checkpoint restoration of the pinned terrain, and equal results
at speed 1, speed 5 and advance-to. `KestrelConstructionRecordsTest.cpp` covers the footprint geometry
(`KestrelConstructionShape.*`), the ledger's asset ids, a lift-kind and a trail-kind record through the whole
lifecycle with refunds and replacement, the refusal reason of every kind, terrain and forest deltas rolled back at
each injected stage, dependency-safe undo over gradings, network binding by kind, and every kind saved, restored
and digested. `KestrelLevelGroundTest.cpp` (`KestrelLevelGround.*`) covers the level pads on a 1 m and an 8 m height
field: level ground under every lift type's stations and a building, price, refusals, neighbours, rated trails, and the
same ground for the renderer's field, physics and a restored save. `KestrelTakingAwayTest.cpp` (`KestrelTakingAway.*`)
covers what stays and what closes when something is demolished or undone, and `KestrelBuildSideBySideTest.cpp` building beside a lift and zigzags. The CP1 checks are listed in
[production checkpoints](../validation/production-checkpoints.md#cp1-construction-verification).
