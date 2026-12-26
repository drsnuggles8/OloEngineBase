# KESTREL platter lift, about 1955

A drag lift for one person at a time: a pole with a disc hangs from the haul rope, and its grip lets go of the rope in the valley station, where the
empty poles wait in a row. **Models only: the game does not know this lift yet** (#2147).

| Part | What it is |
|---|---|
| `PlatterTower`, `PlatterTowerSnow` | one round mast, a braced bracket on each side with one large pulley |
| `PlatterPole` | sleeve, lever, spring, telescoping rod, tube and disc |
| `PlatterValleyStation`, `…Snow` | drive wheel on a column, the sloping track with eleven waiting poles, the pipes that lead the poles round, trestle, hut |
| `PlatterTopStation`, `…Snow` | the return wheel hanging between the haul rope and the tension rope, a raking mast with guys, the weight, a shelter |

The shared interface (pivots, line axis): [../README.md](../README.md). The parts are `kestrel_platter_kit.py`'s.

## For whoever puts it into the game

| | |
|---|---|
| Gauge | 2.4 m; riders at x = +1.2, empty poles at x = -1.2 |
| Rope on a tower | **two heights**: (1.2, 4.75, 0) going up, (-1.2, 5.95, 0) coming down |
| Valley wheel | axle at 5.00 m, radius 1.2 m, **its plane falls 7 degrees towards the line**, and both ropes with it |
| Rope at the valley station, going up | (1.2, 5.00, 0) to (1.2, 4.42, 4.71) under the end pulley (radius 0.46), then up to the first tower |
| Rope at the valley station, coming down | under the small pulley (radius 0.34) at (-1.2, 4.85, 1.23), then to the wheel |
| Top wheel | level, 5.20 m, radius 1.2 m |
| Pole | travels towards -Z, hangs on -X, the side away from the towers |
| Row in the station | part of the model; the poles on the line are the carrier |
| Get on | the guest stands at (1.3, 0, 4.4) and takes the first pole of the row: its grip is at (1.2, 4.50, 4.06), its disc hangs 0.7 m over the snow |
| Let go | under the notice at (1.3, 0, -3.4), then out to +x; an empty pole clears the snow by 1.3 m there |
| Ways and queue | `PlatterValley` and `PlatterTop` in [station_ways.json](../../../../Tools/ArtPipeline/station_ways.json); the models keep them free of their snow |

**The pole's length**, from the grip to the middle of the disc:

| | |
|---|---|
| at rest, as modelled | 3.80 m |
| where it lengthens | between y = -1.40 and -1.44 (`COLLAR`, `HEAD` in the kit): only the rod crosses there, all below follows the rider |
| pulling a rider | 4.3 to 4.9 m: the disc 0.74 m over the snow and 0.15 m behind the middle of the boots, the pole leaning back 25 to 35 degrees |
| at most | 5.7 m, 1.9 m more than at rest; the tube is 2.4 m long and has room for that much rod |

The lengths while pulling are reckoned from the rope's height and that lean, not measured on a real lift.

## How a guest uses it

Told by the owner on 26 December 2026, for the riding pose and the clips that come later. **The platter goes between the legs, from the front to the back.**
`ride_platter` in [preview_line.py](../../../../Tools/ArtPipeline/preview_line.py) sets the still pose of the pictures and holds the numbers below.

- **Riding.** The pole comes down from the rope in front of the guest, passes between the thighs, and the disc lies behind, upright against the seat. The disc
  pulls; nobody sits down on it, because the pole gives and the guest would fall. Skis parallel, 0.33 m apart from middle to middle, so that the tube has
  room; knees soft, back straight. The right hand holds the tube in front of the chest, 1.25 m over the snow; both ski poles are in the left hand, their tips to the back.
  The disc's middle is 0.74 m over the snow and 0.15 m behind the middle of the boots. The tube's curve is made for this: from the disc it runs forward under
  the crotch, then up.
- **Getting on.** Both ski poles go into the left hand while the guest waits. The guest slides to the mark, skis pointing up the line, takes the first pole
  of the row with the right hand at chest height, pulls it down and forward past the hip, and passes the disc between the legs from the front to the
  back until it lies against the seat. The guest stays standing; the grip closes, the rod runs out for two or three metres and the guest glides off.
- **Getting off.** At the notice the guest pulls on the tube, so that the disc comes away from the seat, bends the knees a little, takes the disc out **to the
  front** between the legs, lets the tube go straight ahead and skis away to +x. The empty pole swings and winds itself up.

**Simpler versions** are made by the engine from these files. Its own check gives 7 to 9 levels a part (26 December, run with a test binary of another
branch): tower 9,832, 4,916, 2,900, 1,470 triangles and on; valley station under snow 47,651, 23,968, 13,358, 5,913 and on.

The other lifts have level wheels and one rope height, and the game draws their ropes so. This one needs a rope that falls inside the station and two
heights on a tower. `Tools/ArtPipeline/preview_line.py` draws the whole lift with its ropes and shows how the numbers fit together.

## Sources

Looked at, not stored, because they are under another licence or none:

- **Tower and pole:** a platter lift in 1956, and the line of the Höllwies lift at Oberstdorf in 1962, both in [an article on that
  lift](https://www.verschoenerungsverein-oberstdorf.de/unser-oberstdorf/heft-75/der-hoellwies-lift-ein-oberstdorfer-original.html): the round mast on a block,
  the two brackets at different heights, one pulley each.
- **Valley station:** the same article's photograph of 1962: level-looking wheel on a column, props to the column's foot, slanting pipes to a crossed
  trestle, the hut.
- **The track and the wheel's lean, the end pulley, the motor beside the wheel:** [a station of the same maker](https://commons.wikimedia.org/wiki/File:Arve_t%C3%A9l%C3%A9ski.JPG)
  and [another](https://commons.wikimedia.org/wiki/File:Platter_lift_machinery.jpg) (CC BY-SA 4.0, later than our time).
- **Sleeve, lever, rails with the slot:** close photographs in [a ropeway historian's page on this
  system](https://www.ropewaygrips.ch/kuppelbare-poma-stangenschlepper/), which also says that the wheel hanging in the air was the usual return until 1983.
- **Large pulleys with guide pipes, the raking mast with weight and guys:** [La Mouille, towers](https://commons.wikimedia.org/wiki/File:Pyl%C3%B4nes_TK_La_Mouille.jpg)
  and [top](https://commons.wikimedia.org/wiki/File:Arriv%C3%A9e_TK_La_Mouille_1.jpg) (CC BY-SA 4.0, 2016).
- **The pole's curve and its parts' names:** [a drawing](https://commons.wikimedia.org/wiki/File:Schema_teleski_debrayable.jpg) (public domain).

**Reasoned**, no source shows it: gearbox and motor under the wheel in this exact place, the gate at the track's end, climbing irons, the signal wire on
the upper bracket, the yoke's inner parts, the size of the weight, and all heights in metres (measured off the photographs against the people in them).

## Rebuild

From this directory (Blender 5.3):

```powershell
blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_platter.py
blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_platter_stations.py
OloEngine-Tests --gtest_filter=KestrelArtPipeline*
```

The stations have foundations for 30 % slopes; the snowed ones need levelled ground, like the other lifts'
([on a slope](../README.md#on-a-slope)).

## Provenance

KESTREL original geometry, generated by the Python source in this directory under the [project licence](../../../../LICENSE). Its maps are the material
library's (`Assets/Materials/Library/`); the scan-based ones derive from CC0 scans ([NOTICE](../../../Materials/Library/NOTICE.txt)). No third-party
files were incorporated.
