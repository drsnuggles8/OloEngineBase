# KESTREL 1950s lifts

Production art for the slice's lifts (#1930): [SingleChair](SingleChair/README.md),
[DoubleChair](DoubleChair/README.md), [TBar](TBar/README.md) and [RopeTow](RopeTow/README.md);
and the [platter lift](Platter/README.md) (#2147), whose rope and wheel differ from what is written here and which the game does not know yet.
The [fast chairlift for four](FastQuad/README.md) of 1981 (#2353) is the first of the later decades; the game does not know it yet either.
Nor does it know the [small gondola](Gondola1954/README.md) of 1954, the [gondola with egg-shaped cabins](Gondola1972/README.md) of 1972, the [gondola with cabins for eight](Gondola1986/README.md) of 1986
and the [small cable car](CableCar1950/README.md) of 1950 (#2353), whose cabins go to and fro: its station pivot is a cabin at rest, not a wheel.
The [moving carpet](MovingCarpet1996/README.md) of 1996 has no rope at all: it is put together from pieces that lie on the slope, and the game does not know it either.
Each is a set of static parts; placing them along a line and running the rope and carriers is
#1744 (functional lift visuals) and #1741 (the lift tool). This is the interface they consume.

- **Line axis.** A part's local +Z points up the line (uphill). Units are metres, +Y up.
- **Tower pivot.** The middle of the footing at ground level. Footings reach 1.3 m below ground and
  stations 2.1 m: the game levels nothing
  ([ground and snow](../../../docs/content/asset-quality-standard.md#ground-and-snow)).
- **Rope attachment points.** On a tower the ropes rest on the sheave trains at
  `(±gauge/2, rope height, 0)`: the uphill rope at +x, the returning one at -x.
- **Station pivot.** The bullwheel axis at ground level; the wheel turns about +Y at its
  wheel height, radius gauge/2, so the ropes leave it at `(±gauge/2, wheel height, 0)` along
  +Z (valley station) or -Z (top station).
- **Carrier pivot.** The grip's contact point on the rope; the carrier hangs along -Y.
- **Footprint.** Each tower and station spec declares `Footprint: [x0, z0, x1, z1]`, the ground
  rectangle in its own space that everything of it at or below ground level stays inside; the
  validator holds the model to it. The lift tool (#1741) does not read it yet: it reserves the
  lift type's corridor, `CorridorHalfWidthMetres` either side of the whole line, stations
  included, and levels the lift type's station pad (`StationPadWidthMetres` by
  `StationPadLengthMetres`, #2157) under each station. A footprint wider than that corridor (the double chair's
  stations reach 8 m to one side) is not reserved until the parts are placed (#1744).

| lift | gauge | rope height on a tower | wheel height | wheel radius | level up to (valley / top) |
|---|---:|---:|---:|---:|---:|
| SingleChair | 2.4 m | 8.91 m | 3.2 m | 1.2 m | 1.42 / 1.77 m |
| DoubleChair | 4.2 m | 10.91 m | 3.6 m | 2.1 m | 2.70 / 2.70 m |
| TBar | 3.0 m | 7.41 m | 5.0 m | 1.5 m | 2.05 / 2.05 m |
| FastQuad | 4.8 m | 12.00 m | 3.42 m | 2.4 m | 17.00 / 17.00 m |
| Gondola1954 | 3.8 m | 10.00 m | 3.15 m | 1.72 m | 5.90 / 5.90 m |
| Gondola1972 | 4.4 m | 12.00 m | 3.25 m | 2.02 m | 6.60 / 6.60 m |
| Gondola1986 | 5.2 m | 14.00 m | 4.40 m | 2.42 m | 16.50 / 16.50 m |
| CableCar1950 | 6.0 m | 16.00 or 24.00 m | 6.30 m (track rope) | 1.30 m, top only | 3.40 / 3.40 m |
| RopeTow | 1.8 m | 1.12 m (uphill), 2.37 m (return) | 1.0 m, both ropes | 0.90 m | 1.35 / 1.35 m |

**Level up to:** every big wheel lies level, and small guide wheels stand this far before its axle, on the side of the line. Between
them and the big wheel both ropes run level at the wheel's height; beyond them they climb to the first tower. A rope that
left the big wheel already climbing would jump out of its groove. In a valley station the guide wheels press on the rope from
above, in a top station they carry it from below.

The game carries the rope at a station at the wheel's height given here, and level as far (#2175).

Sources for how the stations work: Constam's T-bar, [US patent 2,087,232](https://patents.google.com/patent/US2087232) (filed 1935,
figure 6: wheel under a frame, guide wheels, carriage and weight at the top); the first chairlift, [US patent
2,152,235](https://patents.google.com/patent/US2152235) (filed 1937, figures 1 to 4: level wheels, carriage and weight tower, level
rope up to the first post); [the T-bar drive at Igls, 1960](../../../docs/content/reference/t-bar-drive-igls-1960.jpg); [the Hoadl lift's
top station, 1963](../../../docs/content/reference/lift-top-station-axamer-lizum-1963.jpg) (wheel on a post, guide wheels on a cross arm); a fixed-grip single chairlift
of 1959 in the [Swiss ropeway inventory](https://www.seilbahninventar.ch/objekt.php?objid=43232&lang=de) (level wheel on raking legs, T-post with guide
wheels, plank deck).
**Reasoned**, no source shows it: gearbox and shaft from the chairlifts' machine houses, and that the double chair's machinery stands
inside a timber hall.

## On a slope

The plain stations have foundations for 18 degrees. The snow ones need levelled ground, 2 degrees at most (#2157): the outer
edge of their banks goes straight down below the pivot's ground, so it shows on the downhill side. Measured on the eight models:
5 to 24 cm on 2 degrees, 17 to 50 cm on 4, 29 to 76 cm on 6, more than 1 m on 12.

## Where people stand

In a station's own space, on level ground. A level or the boarding code must keep these ways clear of other things. The stations keep them clear of
their own snow: [station_ways.json](../../../Tools/ArtPipeline/station_ways.json) holds the game's ways (`LiftBoarding::PlanValley` and `PlanSummit`), and a station
with snow higher than 6 cm in one of them is not exported. A change of a way has to be made in both places.

| station | way in, and where the guest waits | where the guest gets off, and the way out |
|---|---|---|
| T-bar | from behind on the +x side, past the hut's door and between wheel and leg; waits at (1.5, 2.2). Clear: x 0.9 to 2.3 at z = 0 | lets go before the notice at z = -3.1, leaves to +x under the brace by (2.6, 0.85) to (4.7, 1.1). Clear: 1.0 m to each side and 1.3 m round the end, up to 2.2 m |
| Double chair | a snow ramp from (5.05, -0.55) in at the side door and up to the deck, about 1 in 4; waits at (2.1, 2.3) | on the deck at the front, then down the ramp on +x |
| Single chair | a snow ramp round to the deck's front edge, about 1 in 4; waits at (1.2, 2.6) | the deck behind the wheel |
| Rope tow | between the wheel and the plank fence at x = 1.3; waits at (1.19, 2.0) | lets go at z = -5.1, turns out in front of the notice by (1.19, -3.7), (3.0, -3.0), (3.9, -0.8). Clear: 1.0 m to each side |

**Nobody climbs a step or stands on wood with skis on** (#2332). Ramps, decks and what leads off them carry packed snow, 5 cm over the planks, in the plain
models as well, because the game shows those in winter too. `snow_ramp` and `trodden_floor` in `kestrel_station_kit.py` take their heights from the way
in `station_ways.json`, so people's skis and the snow's surface cannot part. T-bar, rope tow and platter lift were looked at: their ways lie on the ground,
with no step and no planks. Gondola and cable car are another matter: there guests take their skis off first.

Every part has a `.oloassetspec`; see [the pipeline guide](../../../../../docs/guides/kestrel-art-pipeline.md).
