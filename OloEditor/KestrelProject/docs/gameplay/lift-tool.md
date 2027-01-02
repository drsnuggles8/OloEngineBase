# The lift tool: a line, its towers, its refusals and its crossings

Status: technical contract of the native module (#1741), implemented 2026-12-13. It applies
[C-03](construction.md#c-03) (assisted engineering, optional fine-tuning),
[AUD-23](construction.md#aud-23) (crossings allowed when a conservative 3D clearance check passes),
[AUD-01](construction.md#aud-01) and [D-7](construction.md#d-7) through the
[construction transactions](construction-transactions.md) (#1850, #1990), and registers stations in the
[piste network](piste-network.md) (#1845) and the lift with [operated lifts](lifts.md) (#1743). It is not a
design decision. Every number is a `LiftType` tunable (schema 6,
[content definitions](../validation/content-definitions.md#lifttype)); the clearances are game tuning, not
engineering certification. Nothing here is human-playtested.
Code: `Source/Kestrel/Lifts/KestrelLiftLine.h` (the engineering), `KestrelLiftTool.h` (the command),
`Assets/Scripts/Source/LiftTool.cs` (the C# tool).

**A lift runs straight from its bottom station to its top station; the module places its towers so the
loaded rope keeps the type's clearance over the ground, refuses every line it cannot build with the
reason, and builds the record, the stations in the network and the operated lift in one command.**

## The engineering

The ground is sampled along the line (the engine's `TerrainProfile::SampleLine`, reading the construction
ground: the parcel's pinned height field plus every present record's moved ground, the line's own level pads included) every 2.5 m, at every pinned tower,
and wherever the line crosses a cell line of the height field. Between two samples the bilinear ground is
then one quadratic, whose largest departure from the straight line between them is its departure at the
midpoint, which is read too. The rope between two supports hangs as a catenary (the engine's `Catenary`)
of the type's `CatenaryMetres` when loaded, and is the straight chord between them when empty.

- **Reachability first.** A taller tower only raises the rope (two catenaries of one parameter through a
  common support meet nowhere else, and the empty chord rises with its ends). The clearance at the
  samples is therefore monotone in the towers' heights. The interval bound is not: a taller tower steepens
  the rope and widens its sag allowance. Every span the bound passes also passes the samples-only check.
  The engineering first asks whether a chain of spans reaches the top station, each with the loaded rope
  clear at the samples when its towers are at their tallest and the empty rope low enough when they are at
  their lowest. If none does, no tower heights do, and the line is refused at once with the place no span
  works.
- **Supports.** From the bottom station, each next support is the farthest sample within
  `MaxSpanMetres` (and at least `MinSpanMetres` on, and at least `MinSpanMetres` short of the next pinned
  tower or the top station) where a tower may stand and some tower height works; where that leads to a
  dead end, the search backs up and tries nearer supports, remembering the dead ends. A tower that leads
  to a dead end is tried taller in turn, unless the line beyond failed on nothing a taller tower changes;
  such a dead end (no place to stand within reach, or every span from it passing and leading nowhere) is
  remembered for every height. A stated budget of 24 million intervals read in span checks, over both
  passes, ends the engineering with a reason; a span check stops at the first interval where the rope is
  too low. A tower may stand where the ground over ±5 m is no steeper
  than `MaxTowerSlopePercent` and not under another lift's swept band.
- **Tower height.** The lowest height, in 0.5 m steps from `MinTowerHeightMetres` (raised by the
  player's margin, which a line needing no tower ignores) to `MaxTowerHeightMetres` (and never above
  `MaxRopeClearanceMetres`), at which the loaded rope stays at least `MinRopeClearanceMetres` and the empty
  rope at most `MaxRopeClearanceMetres` above the ground over every interval between two samples,
  including those next to a support: the bound is the lower end's clearance less the interval's crest and
  the rope's own sag below its chord there (interval² × the catenary's largest curvature on the span / 8),
  so a span with no sample inside it is checked too. The search bisects with the samples-only check, which
  is monotone, for the lowest height that can work, then tries the full bound from there up: a span still
  too low (the bound can fall as a tower grows) or too steep (a downhill span gets flatter as its end
  tower grows) tries the next height, and one that hangs too high ends the climb.
- **Stations** carry the rope `StationRopeHeightMetres` above the ground: the height of the wheel in the
  type's station model. A surface lift's is within its rope clearance. A chair comes in low, at 3.2 m (single)
  and 3.6 m (double), so that people board from a low deck (owner decision of 2026-12-22, #2175). Within
  `MinSpanMetres` of such a station, where no tower may stand, the loaded rope need only keep the carriers
  0.3 m off the ground (`CarrierDropMetres` + 0.3); everywhere else the type's `MinRopeClearanceMetres`
  holds, from the metre the approach ends (`LiftLine::NeededClearance`). The clearance the tool shows is the line's, without those approaches.
  Each station stands on
  [level ground](construction-transactions.md#level-ground) (#2157), `StationPadWidthMetres` across the line by
  `StationPadLengthMetres` along it and a margin; the engineering reads the ground with both pads in it.
  On a slope the pad ends in an edge just below the top station. A chairlift's rope, 3.2 or 3.6 m high at the
  wheel, passes it with a tower in front of the station, so on a slope a chairlift shorter than two spans (40 m)
  is refused, and the tool says from which length on it works. A rope tow's rope is only a metre high there, so its
  `MinSpanMetres` is 5: a tower can hold the rope up over that edge.
- **Stored precision.** The record keeps each support's distance, ground and height as `f32`. The
  engineering works on supports rounded the same way, span lengths included, and checks the stored line
  once more, so the saved line is the one that keeps its clearance.
- **Guarantee.** With the cell crossings as samples, the bounds hold everywhere along the line for the
  bilinear construction ground. The ridge test checks it every 0.25 m; ground that bends between every
  two samples is refused for its crests (`GroundBendingBetweenSamplesIsBounded`).
- **Determinism.** The catenary and the swing use the engine's `PortableMath` (series built from
  correctly rounded IEEE operations), so the supports are the same bits on Windows and Linux; they are
  authoritative state. One verified read of the parcel serves the whole line (`WithGroundHeights`).
- **Length.** A line is at most 20 km on the map, measured exactly, and at most 20,000 m on the ground
  station to station in whole metres (rounded, as the operated lift registers it): a 20 km run rising
  100 m is 20,000.25 m long and passes.

The record stores the supports (distance along the line, the ground under each and the rope's height
above it, `Record::Supports`), and every later check, the save, the digest and the drawing read them, so
a lift never moves its towers when the world around it changes. #1744's models stand a tower's pivot at
the line's point at `Distance` on `Ground`, face up the line (`Layout::Heading`) and carry the rope at
`Ground + Height`.

### Optional fine-tuning (C-03)

- **Pinned towers.** The command's line may carry up to 14 points between its stations, each on the
  straight line (within 0.5 m), in order, and at least `MinSpanMetres` from the stations and from each
  other: the engineering stands a tower exactly at each (never on a nearby sample instead) and places the
  rest.
- **Raised towers.** The command's `TargetHeight` (0 to 30 m) raises every tower's lowest height, to
  carry the rope higher, for example over another lift.

## Refusals

Every refusal has a kind for the code (`LiftLine::Refusal`, the preview's `LiftRefusal`). The player reads only its
text: in plain words what is wrong, where and by how much, and what to do about it. The order is the order they are checked:

| kind | refused when |
|---|---|
| land | the corridor leaves the parcel, the resort has no rights there, it lies on more than one grading or clearing, it overlaps a building, a station's ground is steeper than `MaxStationSlopePercent` or cannot be [levelled](construction-transactions.md#level-ground), or the line leaves the readable ground (the construction transaction's checks) |
| line (`Shape`) | the line is shorter than one span, a pinned tower is off the line or out of order, or its corridor is narrower than the type's `CorridorHalfWidthMetres` |
| gradient | the top station is lower than the bottom one; a surface lift's ground is steeper than `MaxGradientPercent` over a 10 m baseline; an aerial lift's line, or one of its spans, climbs more steeply |
| span | a stretch longer than `MaxSpanMetres` has nowhere a tower may stand, or a pinned tower cannot stand where it was put |
| clearance | no tower height keeps the rope's clearance over some sample (named with the clearance it would have), or the towers cannot be raised as far as asked |
| crossing | the 3D check against another lift or a named trail fails (below) |
| cost | the ledger cannot pay the price (the construction transaction's check) |

## Crossings (AUD-23)

Two lifts may cross. The check runs against every present lift, as built, wherever their swept bands
(corridor half width plus `CarrierDropMetres × sin(SwingDegrees)`) come within each other's reach, and is
conservative:

- two surface lifts never cross;
- no station of either line stands in the other's reach, no tower of the new line stands in the other's
  band (the engineering avoids it) and the new line passes over no tower of the other;
- over the whole stretch where the bands overlap, in intervals of at most 0.5 m split at every cell line of
  the height field and every support, each bounded from its ends and its midpoint (the loaded rope's own
  sag below its chord there, the bilinear ground's midpoint departure under a surface lift's riders), the line
  whose loaded rope runs higher is the upper one; the upper line's lowest loaded carrier (aerial: the
  loaded rope less `CarrierDropMetres`) must clear the lower line's highest point (the empty rope, or a
  surface lift's riders `CarrierDropMetres` above the ground) by the larger of the two types'
  `CrossingClearanceMetres`;
- bands that come within reach where no interval lies in both cannot be measured, nor can ground that
  cannot be read there, nor a surface lift's ground when the height field's cell lines are not given,
  and the crossing is refused.

The reason says by how much it misses ("The line crosses Lift #4 with 1.8 m between them and needs 3.0 m.
Raise the towers with ], or cross somewhere else."). A pinned tower beside the crossing and raised towers are how a player makes
one pass.

A [named trail](piste-network.md#building-a-named-trail) uses the same check in both build orders.
The wider end of a span bounds the search. The final overlap uses the tapered sides and round ends
of the trail. Over the overlapping length of the cable, the four vertex heights bound each bilinear
terrain cell that can touch both bands, including peaks between the centre lines. An aerial lift must
leave its required gap above a provisional 2 m skier height (EXP-05). A tower inside the trail,
a surface lift crossing, unreadable terrain or missing cell boundaries cause a refusal.

A trail can leave a joined station directly away from the lift or at right angles to it. Only the
station approach is exempt from the vertical gap. Its proposed length (EXP-05) is half the default
24 m piste width plus the lift's swept half width. Check every tower and the other station even there.
Beyond the approach a wide departure must clear the cable like any other crossing.

## Price

`BaseCost` + `CostPerMetre` × the line's length in whole metres (station to station on the ground) +
`CostPerTower` × towers + the [earthworks](construction-transactions.md#level-ground) of its two level pads +
the [clearing](construction-transactions.md#station-clearing) of the trees at both stations and along the line. The preview shows it with the length, rise, capacity (the machine's hourly
capacity), towers and least clearance.

## The command

`Kestrel.BuildLift` carries a lift-kind `PlacementCommand` (192 bytes: bottom station, pinned towers, top
station, corridor half width, the raise in `TargetHeight`, the quoted price and the grading and clearing
it lies on). Its apply, all or nothing:

1. places the lift-kind construction record, engineered and paid (red);
2. registers its two stations as lift-station nodes and the line as a directed lift segment from the
   bottom to the top, all bound to the record, with the next free node and segment IDs, a segment ID
   no operated lift keeps either (`PisteNetwork::AddLiftLine`); the segment's travel time is the ride, its capacity the riders the line
   holds at once;
3. registers the operated lift on that segment with the line's length and rise (`Kestrel.RegisterLift`).

A refused step takes back the earlier ones; the preview and the command's validation already refuse what
the registration would (the 4,096-lift limit, a station-to-station length over 20,000 m once rounded
to whole metres). `Kestrel.PlaceConstruction` still places a lift-kind record
alone (engineered and checked the same way), for a fixture that binds its own network. A paid
replacement (`Kestrel.ModifyConstruction`) of a lift-kind record that a lift segment of the network
follows is refused: its stations stand at the old line's ends ("A lift line in the piste network
follows this lift: demolish it and build the new line with the lift tool.").

## Lifecycle

The record follows the construction lifecycle like every kind: red until tested, yellow for its paid
test run (the lift is `TestRun`, the stations and segment `TestRun`), green once opened (the network
elements open; the lift's later gates decide whether it runs). Undo before first opening refunds the
payment at the site's refund rate (100 % by default, [AUD-22](construction.md#aud-22)) and clears the
supports; redo re-quotes and re-engineers the line at current prices. After opening, only paid
replacement (refused while a lift runs on the record) and [demolition](construction-transactions.md#taking-something-away) change it. The stations and segment
stay in the network, closed, while the record is undone or demolished; a guest never routes through them.
The build clears the trees at its two stations and [along its line](construction-transactions.md#station-clearing). They
come back when it is undone or demolished.

## Beside another lift, and on the end of a piste

`LiftTool::SnapStation` moves the pointer's place before the first click (owner's playtest of 1 January 2027: "Ideally, I'd like
to build a parallel lift directly next to another"):

- **Beside a lift's bottom station**, on the side the pointer is on, the new station goes to the least distance at which the two
  run side by side (`LiftLine::LeastSideBySide`: the [crossing check](#crossings-aud-23)'s own number). If the ground refuses
  that place, the tool looks up to 12 m farther aside, a metre at a time, and then does the same with one or both of the new
  stations 10 to 32 m farther up or down the line, where they need not share the old station's level ground. The whole lift is
  shown there, with its price. The first
  click sets the bottom station, and the top one then stands level with the other lift's top, or anywhere on the way up there.
- **A piste that ends at the lift beside makes room.** Its first or last stretch lies where the new station goes, so it is led
  round that station when the lift is built: same ends, same segments, no harder than before, checked like a drawn piste
  (`PisteNetwork::YieldTo`). Nothing is charged for it. It keeps its new line when the lift is undone. Where no way round passes
  the checks, or another piste joins that stretch midway, the lift is refused and names the piste.
- **On the end of a piste that has lost its lift** the station takes that end over, so the piste belongs to the new lift.

## The C# tool

The build mode's tool (`LiftTool.cs`): **L** picks the next unlocked lift type (cheapest first; past the
last, the tool is put away), as does the build menu's Lifts tab. A click places the bottom station; the
line then follows the cursor, the native preview (`Construction_GetLiftQuote`, the command's own
validation with a preview terrain read) places the towers, and the tool's line shows the price, length,
rise and capacity, or the refusal ("This reaches over the edge of the resort's land. Move it inside.").
Its tooltip holds all the stats; a line refused before its towers were placed shows its towers, clearance and
price as "-". The
tool asks for a new quote only when the line, its pins, the raise or the type change, before a click
submits, and every 30 frames otherwise, since the engineering samples the whole line.
`KestrelLiftTool.APreviewQuoteOfALongLineIsRecorded` records the time of one quote of a 3 km double chair.
A second click on a valid line submits `Kestrel.BuildLift`; an invalid one is never sent. **Shift+click** fixes the top station instead; then each Shift+click pins a
tower where the cursor meets the line (up to four), and a plain click builds. **]** and **[** raise
and lower every tower by a metre (Page Up and Page Down zoom the camera); **Backspace** takes back the latest pin, then the fixed top station, then
the bottom station; **Escape** puts the tool away. The preview shows the lift's real station and tower models in transparent grey (or red when refused), sharing `LiftVisuals`'s part selection and tower-height fitting (quantized to 0.25 m), with a faint depth-test-off pass for slope-covered parts, the rope as a line between support tops, and only the pad outlines while models load (#2287).

In the start valley guests come by coach and walk to the bottom station of any lift within
[15 minutes](guests.md#the-way-in-and-out) of the coach stop. A lift may start anywhere, and the tool says what that
means (`ValleyWalk.cs`): the minutes on foot while the bottom station is placed; then, as long as no lift brings guests up,
that nobody will come, behind the price and in the message once the lift is built. Until then a bus floats over the
coach stop while the tool is open (`ArrivalMarker.cs`); out of the picture it waits at the edge and an arrow points the way.

The same line of the panel says how exposed the lift is (#1864): `The wind stops it on about 7 days a winter, up to 14 in a windy one`, or
`Sheltered: the wind hardly ever stops it` below half a day. [Wind](lifts.md#wind) has the rules. Which stretch of the
line is to blame is not said.

## Built lines on screen

The frame callback draws the stored supports and the loaded catenary (#1744). Both rope runs pass
over the tower sheaves and wrap around the station wheels, which lie level. From a wheel to the guide wheels in front
of it (1.35 to 2.7 m, `StationLevel`) both ropes run level, and only then climb to the first tower: a rope that left the wheel
climbing would jump out of its groove. The clearance check above takes the span straight from the wheel, which is higher
where the ground climbs. The level ground of the station lies under the level piece. Should it still bring a chair within
0.3 m of the snow, the rope leaves that wheel as it was checked, over the guide wheels, and the log says so. The shafts adjust to the stored heights.
The [1950s parts](../../Assets/Models/Lifts/README.md) set the gauge and grip pivots. The drawing leaves
the ground, ownership and existing rights unchanged.

A station is its model (#2147, #2175). The type carries the rope at the height of the model's wheel
(`StationRopeHeightMetres`): rope tow 1.0 m, T-bar 5.0 m, single chair 3.2 m, double chair 3.6 m. A type that
disagrees with its model is an error in the log. The wheel is cut out of the model and turns at the rope's
speed; the game adds nothing to the model. A model may stand outside the corridor the tool reserved, which is still the line's alone.

The [machine](lifts.md) sets the speed, seats and dispatch interval. The two runs keep this spacing. The drawn rope is 28 mm thick, a tow's 22 mm; far away the renderer widens it to a pixel.
The turns take up the remainder of an interval so a whole number of carriers can circulate. The
rope tow has handles clamped to its rope and a return strand that rises from the guide wheels to 1.25 m above the other on its posts. A T-bar is drawn down only behind its riders and is wound in on
the rest of its way. No text stands over a lift (#2207): a symbol over
the valley station says when the lift is closed, stopped by the wind, its queue too long, or it cannot run, and its
name, state and queue are under the pointer and in its panel. A closing lift drains its queue. A gate that shuts the line stops travel
and the machine releases its riders at the next tick.

A running chairlift moves in the drawn [wind](../../../../docs/guides/wind-field.md). Each span of cable
leans aside by its sag and carries its chairs with it, and the chairs swing below it. The cable stays
on the wheels at every tower and on a station's guide wheels. The lean stays inside the type's `SwingDegrees`. The cables of rope tows
and T-bars do not sway. A stopped line holds the pose it stopped in. None of this decides anything:
when wind slows and stops a lift is [its own rule](lifts.md#wind) (#1864).

The lift and its [riders](guests.md) share one displayed instant. Between ticks the presentation
projects people already in the queue, and at the [watch speed](guests.md#at-the-watch-speed) those about to join it, using the machine's loading credit. The next tick replaces
that projection with the actual FIFO. The render entities, motion history and projected seats are
transient. A restored game builds them again from the register and the operated lifts.
If a gate closes and reopens between ticks, the first second back in service advances a double
chair by 2.2 m. The drive and its passengers skip the time spent on hold. The symbols keep
their size on the screen, so they read at any distance and from either side of the line.

## State, saves and the digest

The supports are part of the construction record: saved in the construction block (version 6) and
digested in `Kestrel.Construction` (digest version 19). The network and the operated lift keep their own
blocks unchanged.

## Verification

`KestrelLiftToolTest.cpp`: the towers keep the clearance over a synthetic ridge for the T-bar and both
chairs, checked every 0.25 m against the ground's own height query, with the negative control that the
tower near the crest is what keeps the rope clear; every refusal kind, refused the same way by the preview
and the command with the world unchanged; a crossing refused and then allowed with a pinned tower and
raised towers, the built gap measured; the lifecycle with its refund rules; the stations as network nodes
following the record; the line saved, restored and digested; and the C# tool's preview and two-click
build. `KestrelGuestsTest.GuestsRideALiftTheLiftToolBuilt`: guests ride a tool-built lift.
`KestrelReplayTest`'s `Lifts` scenario builds a lift with the command and replays to the same digest at
every speed and on the editor's path. The engine's helpers are pinned by `CatenaryTest` and
`TerrainProfileTest` in OloEngine-Tests.

### Measuring motion on screen

Run `LiftVisualEvidence.*` in OloEngine-Tests from the OloEditor directory with
`OLO_LIFT_MATRIX=1`, once with the default backend and once with `--olo-rhi=vulkan`.
The red grip travels 1.1 m in half a second. Each cell compares its silhouette with the
projected position, repeats the last pose to measure drift and compares against an empty frame.
Weighting the two visible faces by brightness biased the native side view by 2.8 pixels.
Counting each red pixel once at its centre preserves the original two-texel position tolerance.

On 2026-12-16 the Windows Release run on an RTX 4090 passed all 120 cells at 1920 × 1080 output.
The table gives the smallest number of pixels changed by adding the lift and by moving it,
then the largest absolute displacement error and stopped drift in output pixels.

| Backend | Path | Cells | Added | Moved | Error | Drift |
|---|---|---:|---:|---:|---:|---:|
| OpenGL | Forward | 11 | 8,290 | 15,586 | 0.750 | 0.392 |
| OpenGL | Forward+ | 11 | 8,290 | 15,586 | 0.750 | 0.392 |
| OpenGL | Deferred | 38 | 7,335 | 15,559 | 0.739 | 0.392 |
| Vulkan | Forward | 11 | 15,049 | 19,846 | 0.395 | 0 |
| Vulkan | Forward+ | 11 | 15,049 | 19,846 | 0.395 | 0 |
| Vulkan | Deferred | 38 | 14,191 | 19,846 | 0.395 | 0 |

Quality, Balanced, Performance and Ultra Performance rendered at 1280 × 720, 1132 × 637,
960 × 540 and 639 × 359. Both Deferred paths accepted 2×, 4× and 8× MSAA. Temporal requests
used spatial reconstruction on Vulkan and after MSAA resolve. All twelve single-sample
OpenGL temporal requests used temporal reconstruction.

## Open and not built

- Every tunable above (the `LiftType` line fields, the 2.5 m sampling, the 0.5 m tower steps, the ±5 m
  tower-slope reading) is a placeholder for the owner's balancing pass.
- Angle stations, lifts that bend, mid-stations and a lift's stations joined to an existing node (a
  station snaps to nothing yet: runs join it by their own corridors).
- Lifting the network elements out on demolition (they stay, closed).
