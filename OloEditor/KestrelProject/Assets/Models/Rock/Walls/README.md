# Dry-stone walls

Walls of gathered stones without mortar, as on alps about 1950 (#2166): 1 m high, 0.7 m thick at the foot. **The look is not
approved yet, and nothing places them yet.** They have no snow variant; whether the engine lays it is decided with #2165.

| Mesh | What it is | Along the wall | Triangles |
|---|---|---|---:|
| `StoneWall` | level, coping stones on top | 4 m | 800 |
| `StoneWallUneven` | 0.85 to 1.15 m high | 4 m | 800 |
| `StoneWallFallen` | a breach of about 2 m down to 0.3 m, its stones on both sides, more of them in front (+Z) | 4 m | 800 |
| `StoneWallEnd` | the wall ends at its right (+X) side | 2 m | 400 |

## Joining them

- The origin is on the ground in the middle. The next piece goes 4 m on (3 m between the middles of a whole piece and an end). Any
  piece may follow any other. Turn `StoneWallEnd` by 180 degrees for the left end.
- On a slope tilt each piece with the ground, about its own Z axis. Neighbours overlap by 12 cm each, enough for a change of about
  8 degrees from one piece to the next.
- They reach 0.42 m into the ground, which also covers ground that falls across the wall.

## How they are built

`python Tools/ArtPipeline/build_stone_walls.py` (numpy, scipy, Pillow, meshoptimizer).

One scan of a real wall, 2 x 2 m, is laid up one side and down the other. Every stone is found in it, set further out or in, and
given a tone of its own. The wall's edge is made of whole stones: those whose middle lies below the line. The mean colour is that
of the cliffs, `MEAN` in `build_rocks.py`: change it there, and the walls follow. All pieces share one pair of maps, 1 mm per pixel.

Compared with: [a wall on the Kühberg](https://commons.wikimedia.org/wiki/File:K%C3%BChberg_07.jpg) and
[one at Prappernitze](https://commons.wikimedia.org/wiki/File:Prappernitze_-_Lesesteinmauer_b.JPG).
