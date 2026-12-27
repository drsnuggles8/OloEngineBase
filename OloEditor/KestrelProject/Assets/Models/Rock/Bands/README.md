# Rock bands

Whole faces of slate (#2166, step 4), 7 to 11 m high, in place of many similar pieces: layers that slant 34 degrees, ledges that
hold snow, joints, a turf edge that hangs over a little, and a foot for rubble. **The look is not approved yet.**

| Mesh | What it is | Along the slope | Triangles |
|---|---|---|---:|
| `RockBandCalm` | one plate of 14 m, few ledges: what the photographs show, so the more common one | 26 m | 14,000 |
| `RockBandSteps` | ledges up to 1.2 m deep, broken smaller | 26 m | 14,000 |
| `RockBandEndLeft`, `RockBandEndRight` | the band runs out into the slope, on the left or right as seen from below | 13 m | 7,500 |
| `RockOutcrop` | a face that stands alone, for a foliage layer | 26 m | 14,000 |

## Joining bands

- Every piece begins at x = 0 and goes to +x, faces +Z, and has its origin at the foot. Put the next one 26 m on (13 m after an
  end piece). The cut is the same everywhere, so any piece may follow any other: `EndLeft`, then as many `Calm` and `Steps` as
  wanted, then `EndRight`. Two or three `Calm` to one `Steps`.
- For a band that climbs, tilt all its pieces by the same angle about +Z and go on along the tilted line. Do not set one higher
  than the next: they are surfaces without a back, and a slit would open between them.
- Do not mirror them: the layers would slant the other way.
- **Foot line:** y = 0, from z = -0.6 to 1.0. The rock goes on 1.4 m below it (`RockOutcrop` 5 m). Rubble belongs there.
  The scree of the boulders (`feature/kestrel-boulders-2166`) has its origin in the middle of the patch, so it has to move out
  of the rock: `ScreeFan` about 2.5 m towards +Z and 1.7 m down, `ScreeTongue` 3.6 m and 2.5 m. That is calculated for ground
  that falls 34 degrees, not tried; on flatter ground tip the patch with it. A layer cannot do this, it scatters.
- **Turf:** it runs 6 m back from the edge and 3.6 m up, to disappear in a slope of 48 degrees or more. In a gentler slope sink
  the piece, or its back stands in the air. Bushes and young spruces fit on the first 2 m behind the edge.

## Snow

The game lays snow only on what a **foliage layer** plants, not on a model placed as an entity. `RockOutcrop` therefore stands
in such a layer today, with `FaceDownhill: true` and `FollowsForest: false`, like the [rock faces](../Faces/README.md). The four
pieces that join cannot: a layer scatters at random. They need either snow on placed models (#2165 names it for buildings) or
a layer with fixed places.

## How they are built

`python Tools/ArtPipeline/build_rock_bands.py` (numpy, scipy, Pillow, meshoptimizer).

- No free scan of a slate wall is this long, so the **form** is computed: layers, ledges, joints, and flat pieces of three sizes
  that lie closer together along the cracks and at the foot. The **surface** is a scan of slate, 5 x 5 m. Each large piece shows
  a part of it of its own, 1.5 to 1.9 times its size, so its seams lie where the rock breaks.
- Colour: the mean and saturation of `build_rocks.py`. Change them there, and all rock follows.
- The sheet has about 150 pixels for each metre, `RockOutcrop` 120 in its height.

Tried and dropped: whole scans side by side (they look like shells, with holes between them), and a scan of a sea cliff
(pitted by salt, hollow at its foot, level like a quay).
