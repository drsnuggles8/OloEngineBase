# Fun runs: the toboggan run's technical contract

What the player does and why is the approved page [Toboggan run](fun-areas.md) (#2185). This page says how the native
module does it. Code: `Source/Kestrel/FunAreas/`, `Presentation/FunRunVisuals.*`; the tool is
`Assets/Scripts/Source/RunTool.cs`. Every number is a placeholder under [EXP-05 and EXP-07](../OPEN_QUESTIONS.md).

A **fun run** is something the player draws and shapes on the snow. The toboggan run is the first kind, one `FunRun`
definition ([content](../validation/content-definitions.md#funrun)). Snow jumps (#2203) are meant to be the second.

## Building

A run is a construction record of its own kind (`Construction::Kind::Run`), so payment, the test, opening, undo, redo,
demolition and saving are those of every other [construction](construction-transactions.md).

`Kestrel.BuildFunRun` (`FunRuns::BuildCommand`, 432 bytes) carries 2 to 16 points in whole centimetres, start first, a
wall height for each point, a wave height for the stretch after each point, the name, the quoted price and `Edit`: 0 for a
new run, or the record to change. The C# struct in `RunTool.cs` mirrors it field for field.

| Rule | What the player reads |
|---|---|
| 100 to 1,500 m long, falling at least 4 % overall | *This ground is too flat for sleds. Start higher up.* |
| Never rises more than 1.5 m above its lowest point so far | *The line goes uphill here. A sled only goes down.* |
| Its own loops stay 7 m apart | *The run meets itself here. Keep its loops farther apart.* |
| No piste, building, lift or other run in its corridor of 10 m to either side | *A toboggan run cannot cross a piste. Lead it past the piste.* |
| The road and the village of the start valley stay free | *The road and the village stay free. Lead the run past them.* |
| Nothing built beside it later moves its ground ([level pads](construction-transactions.md)) | *This would move the ground under the toboggan run X. Build farther away from it.* |
| Changed only while closed | *Close this run before you change it.* |

**Too fast, too steep or too high a wave is a warning and never a refusal** (the owner's first answer).

Price: `BaseCost` + `CostPerMetre` × metres + `CostPerWall` × metres of wall height for each curve + `CostPerWaves` for each
stretch with waves. A changed run pays the difference. Before the first opening that can be a refund; afterwards the new
run never gives money back.

## The ride

`KestrelFunRunShape` knows neither the scene nor the clock: whole centimetres, thousandths and milliseconds, the same on
every machine ([G-17](guests-and-networks.md#g-17)). `Lay` rounds each corner over at most 20 m and cuts the line into steps
of 2 m. `RideDown` goes from step to step:

- the slope speeds the sled up; the snow and the air slow it down;
- the rider brakes with the feet, at most 1 m/s², for the speed they like and for what they see 40 m ahead;
- a curve holds more speed the wider it is, the higher its wall and the better the grip. Riders misjudge it by −30 % to
  +50 %, each time anew. Who comes in faster than it holds tips over, gets up and goes on from a standstill;
- a wave lifts a fast sled. Far too fast, they land beside the run.

Fun (0 to 100) counts curves taken near their limit, waves, length and pace. Falls, pushing, long dull stretches and more
speed than the rider likes take away from it. Every further curve or wave counts less than the one before.

| Snow | Friction, ‰ | Grip, ‰ |
|---|---|---|
| packed | 50 | 250 |
| powder / crud | 60 | 250 / 230 |
| ice | 30 | 130 |
| slush / wet | 85 / 100 | 200 |

`Assess` rates a run with an ordinary rider for the colours (easy to 22 km/h, fast to 35, above that too fast) and sends ten
different people down for *N of 10 tip over*.

## Snow

Walls and waves are the snow that lies there in another shape. The snowpack keeps every gram of it
([AUD-05](snow-and-weather.md#aud-05)). The snow on the ground limits how high a piece can stand: 125 cm of wall for each
100 mm of water. Under 25 mm stones show through and nobody rides.

## Wear and the evening

Each sled takes 0.1 % off every wall and wave, 0.3 % on slush or wet snow. In the evening shift the crew
([snowpack](snowpack.md)) mends the most worn pieces first, four an hour, and packs the bed with the time that is left.
The order *first, normal, natural* is the one pistes have, so the player decides what comes first.

## Who comes

`FunRuns::OffersOf` names each open run with enough snow that people can walk to. The [economy](economy.md) sends
`DailyGuests` × fun through its choice curve, at the same day pass price as for skiers. Everybody pays that pass; the ride
costs nothing (the owner's third answer). Seven of ten need a sled and hire one for the day, one for each pair.

Sledders are ordinary guests with an `Outing`. Two thirds come in pairs on one sled: the one with the lower ID decides, the
other does the same in the same second. They hire, go up, wait their turn (a sled every 12 seconds), ride, and go again
until they have had enough, are tired, hungry or cold, or the lifts close. Everybody has their own idea how much fun (0 to 59)
is worth another climb, and the same run is 3 points less fun every time, so the share who ride again falls with the fun of
their own rides, falls included. They need, eat, complain and leave like
[other guests](guests.md). One fall in 25 hurts, and the injured are brought down.

**The way up** is on foot beside the run (4 km/h and a minute for every 10 m of height: 20 minutes for 800 m and 80 m), or by
a lift whose stations stand within 250 m of the finish and the start and whose type the definition lists under `Lifts`. Today
that is the chairlifts: a tow pulls somebody who stands on skis. They ride with the pass everybody has.

## What the player sees

`Kestrel.FunRuns` has one row for each built run: today's riders, rides, falls and top speed, how many rode again, fun, wear,
the highest wall today's snow allows, the warning, the walk from the coach stop, whether a lift takes sleds up, and the hire
price. The panel leads with *N of 10 ride again*.

On screen: the bed, walls and waves as a mesh in the snow, start and finish gates, the hut, sleds and people. **Not finished:**
sledders still use the seated chairlift pose and wear skis until the animations of #1748 are in; the sounds of the page's part
3 are not built.

## Save and digest

Construction block 10 stores each run's name, wall and wave heights, laid line and pieces. Guest block 4 stores each sledder's
`Outing`, the sled hire's money, and for each run its wear, next start, credits and day. The state digest (version 30) covers
the same fields.

## Tests

`KestrelFunRunShapeTest` (the ride) and `KestrelFunRunsTest` (building, a whole day, chairlift and tow, low snow, wear and
mending, saving, demand, a good and a poor run, a day in the start valley, three runs with 300 people).
`KestrelFunRunEvidence` writes pictures of the run in the start valley, and a film: `OLO_KESTREL_FUNRUN=vulkan` or `gl`,
`OLO_KESTREL_FUNRUN_FILM=1`.

**The start valley is steep.** Straight down beside the first lift it falls 20 to 30 %, more than feet can brake (15 %), and
everybody tips over. A run that leads across the slope works: 634 m, 90 m down, 34 km/h, 2 falls in 114 rides
(`ValleyRun` in `KestrelFunRunTestSupport.h`).
