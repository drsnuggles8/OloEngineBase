# KESTREL 1950s lifts

Production art for the slice's lifts (#1930): [SingleChair](SingleChair/README.md),
[DoubleChair](DoubleChair/README.md), [TBar](TBar/README.md) and [RopeTow](RopeTow/README.md).
Each is a set of static parts; placing them along a line and running the rope and carriers is
#1744 (functional lift visuals) and #1741 (the lift tool). This is the interface they consume.

- **Line axis.** A part's local +Z points up the line (uphill). Units are metres, +Y up.
- **Tower pivot.** The middle of the footing at ground level. The new parts' footings reach 1.3 m
  below ground and their stations 2.1 m, the older parts 0.5 m: the game levels nothing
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

| lift | gauge | rope height on a tower | wheel height | wheel radius |
|---|---:|---:|---:|---:|
| SingleChair | 2.4 m | 8.91 m | 3.2 m | 1.2 m |
| DoubleChair | 4.2 m | 10.91 m | 3.6 m | 2.1 m |
| TBar | 3.0 m | 7.41 m | 2.8 m | 1.5 m |
| RopeTow | 1.8 m | 1.12 m (uphill), 2.37 m (return) | — | — |

Every part has a `.oloassetspec`; see [the pipeline guide](../../../../../docs/guides/kestrel-art-pipeline.md).
