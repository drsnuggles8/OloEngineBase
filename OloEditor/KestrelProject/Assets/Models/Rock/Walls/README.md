# Dry-stone walls

Walls of gathered stones without mortar, as on alps about 1950 (#2166): 1 m high, 0.7 m thick at the foot. The owner approved the look on
27 December 2026; nothing places them yet. They have no snow variant; whether the engine lays it is decided with #2165.

| Mesh | What it is | Along the wall | Triangles | `...Far` |
|---|---|---|---:|---:|
| `StoneWall` | level, with flat coping stones | 4 m | 7,377 | 954 |
| `StoneWallUneven` | 0.85 to 1.1 m high | 4 m | 7,522 | 970 |
| `StoneWallFallen` | a breach of about 2 m, its stones on both sides, more of them in front (+Z) | 4 m | 6,472 | 1,180 |
| `StoneWallEnd` | the wall ends at its right (+X) side | 2 m | 3,634 | 484 |

## Where to use them

**Rare: stretches of 20 to 60 m near old huts and at the edge of the village.** Not along every pasture; the long lines are for the
[pasture fence](../../Props/PastureFence/README.md).

**Winter:** they stay bare, as the engine lays no snow on placed models yet. Do not place them widely before it does (#2165), or before
they have a snow variant, should that take long.

## Budget and distance

- Close by a wall has about 7,400 triangles per 4 m, far more than the 600 per 3 m first planned: only single stones look like a
  dry-stone wall from near. Kind `StoneWall` in `ArtPipeline.yaml` allows 8,000.
- **Always place a wall with its `...Far` version, and change at 30 m (at 1080p).** It has the same stones, each one a flat piece. Compared in the
  game at 1080p, in winter and in early summer: the change shows at 12 and 18 m, and not from 25 m on.
- To do so give the entity a `MeshComponent` and an `LODGroupComponent` with two levels, errors 0 and 0.0051, for
  `StoneWallEnd` 0 and 0.0105, as the error counts in lengths of the piece (at 1440p the change
  then comes at 39 m, at 2160p at 58 m). With the measured error of about 0.025 it would come only at 138 m.
- Do not use the engine's own levels (`ShareLods`): they lose stones, and the dark core shows, at 35 m too.
- Shadows pick their level from the same two errors, by the texel size of each cascade.
- The cost in frame time is not measured. That follows once walls are placed in the valley; if they cost noticeably, the near version
  has to become lighter.

## Joining them

- The origin is on the ground in the middle. The next piece goes 4 m on (3 m between the middles of a whole piece and an end). Rows and
  teeth are the same at all open ends and on both sides, so any piece may follow any other, either way round. Turn `StoneWallEnd` by
  180 degrees for the left end.
- On a slope tilt each piece with the ground, about its own Z axis. Its stones reach up to 12 cm into the next piece; keep the change
  from one piece to the next below about 6 degrees.
- They reach 0.36 m into the ground, which also covers ground that falls across the wall.

## How they are built

`python Tools/ArtPipeline/build_stone_walls.py` (numpy, scipy, Pillow, meshoptimizer).

The wall is laid in rows: long flat stones level, a taller one here and there through two rows, each a little further out or in. A
stone whose top or end shows is a whole block; the others have no back and run into the dark, with a dark core behind them. The
surface is one scan of gneiss, every stone from another place of it. The mean colour is that of the cliffs, `MEAN` in
`build_rocks.py`: change it there, and the walls follow. All pieces share one pair of maps.

Tried and dropped: a scan of a whole wall laid over a thin mesh. Close by it read as stones painted on a flat face, and the breach as paper.

Compared with: [a wall on the Kühberg](https://commons.wikimedia.org/wiki/File:K%C3%BChberg_07.jpg) and
[one at Prappernitze](https://commons.wikimedia.org/wiki/File:Prappernitze_-_Lesesteinmauer_b.JPG).
