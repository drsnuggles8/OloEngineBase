# KESTREL fast chairlift for four, about 1981

Chairs that let go of the rope: 5 m/s on the line, 1 m/s where guests get on and off. **Models only: the game does not know this lift yet** (#2353, #2340).
How the real thing works, with sources and measures: [fast-chairlift-1981.md](../../../../docs/content/reference/fast-chairlift-1981.md) and the
[sheet of proportions](../../../../docs/content/reference/fast-chairlift-proportions.svg).

| Part | What it is |
|---|---|
| `FastQuadChair`, `…Open`, `…Snow` | four moulded seats in a bent tube frame; bar and footrests down; up over the heads; up, with snow on seats and frame |
| `FastQuadHoodChair`, `…Open` | from 1985: with a tinted weather hood, shut; and open, turned up and back round the backrest. Its frame has no stays behind the guests, so that the hood can pass; the bar hangs on uprights inside it |
| `FastQuadTower`, `…Snow` | a round galvanised mast, a box beam, six wheels a side, gratings, the frame the rope is lifted from |
| `FastQuadValleyStation`, `…Snow` | the drive: wheel, gearbox and motor in a cage, the rail with 20 tyres a side, the chain round the bend, four columns, the hood, the attendant's cabin |
| `FastQuadTopStation`, `…Snow` | the return: the same, turned round, with a hydraulic ram in place of the drive |

The shared interface (pivots, line axis): [../README.md](../README.md). The parts are `kestrel_fastlift_kit.py`'s; every number below is in `fast_quad_numbers.py`.

## For whoever puts it into the game

A chair's way through a station, in the station's own frame (at the top z has the other sign):

| Stretch | z | Speed | Time |
|---|---|---|---|
| on the rope | beyond 16.4 | 5 m/s | a chair every 6 s, 30 m apart |
| grip opens, or closes | 16.4 to 15 | 5 m/s | 0.3 s |
| tyres | 15 to 5 | 5 to 1 m/s, or 1 to 5 | 3.3 s, 1.2 m/s² |
| chain: 5 m, the bend (radius 2.4 m), 5 m | 5 to -2.4 to 5 | 1 m/s | 17.5 s, chairs 6 m apart |

| | |
|---|---|
| Gauge, rope on a tower | 4.8 m; 12.0 m (the lift tool's stretch: only the mast between 0.9 and 10.3 m gets longer) |
| Rope and wheel in the station | 3.42 m, level as far as z = 17; wheel radius 2.4 m |
| Chair at rest | hangs plumb under the grip all the way, turns with the rail in the bend, its hanger always on the outer side |
| Seats | y = -2.95 under the rope, 0.47 m over the ground in the station; x = -0.735, -0.245, 0.245, 0.735; the hips about 0.20 m behind the rope |
| Bar | turns about (y -2.16, z 0.36), 99 degrees; down it lies 0.40 m over the seat; it always comes **from above** |
| Grip | nothing of it that stands more than 2 cm over the rope comes nearer to it than 5.5 cm, and the wheels that press the rope down before a station hang from their inner side: so it passes under them. Tested every 5 cm |
| Number | the plate under the frame is **blank on purpose**: no two chairs may carry the same number. Its two faces are 0.17 m square, flat, at z = 0.038 and 0.062, middle at (0, -1.285); on the hooded chair, where the plate stands on the frame, at (0.42, -0.97), with an even map of the sheet's cell `chairNumber`; the game cuts the field out and writes on it, as on the [blank piste signs](../../Piste/ArrowBoard/README.md) |
| Hood | one low, flat shell that turns about (y -2.28, z 0.26), 121 degrees up and over to the back; open, it stands behind the raised bar and the backrest, its front edge 1.99 m over the ground in the station. Shut, its inside is 1.79 m under the rope over the heads, 0.19 m above the tallest hat in the sitting clip. **Order: hood up, then bar up; bar down, then hood down.** **Still to check: helmets**, once a guest wears one (#2353, clothes of 2015); a guest 0.15 m taller than today's tallest fits with 3 cm to spare. Tested every 11 degrees with `dry/touching.py`: it touches nothing, but with the bar up the footrests' rods are in its way |
| Past a tower | the arm passes 3 cm over the rope catchers. Hanging plumb it is free, tested every 5 cm; swinging sideways it stays free up to **2 degrees towards the tower** and at least 12 degrees away from it: wind must not swing a chair further in while it passes the wheels |
| Get on | valley, (2.4, 0, 2.1), four abreast 0.49 m apart, looking up the line; the next chair comes from behind. The guests come in from the side, behind the chair that has just gone by |
| Get off | top, stand up at (2.4, 0, -3.4), slide **straight on** under the hood and out on +x; the chair turns off to -x |
| Ways and queue | `FastQuadValley` and `FastQuadTop` in [station_ways.json](../../../../Tools/ArtPipeline/station_ways.json) |

**What moves and is still part of the model:** wheel, tyres and chain. They want to be parts of their own when the lift goes into the game; the tyres each turn at
their own steady speed, `v / 0.215` radians a second, with v between 1 and 5 m/s.

## Own design and what is reasoned

No maker's form, badge or name (D-009). Ours: the hood's outline and its white, orange and brown; four separate plastic seats; the chair's frame; the cabin; all lettering.
**Reasoned**, no source shows it for 1981: the station open below (the very first ones were closed all round, those of 1985 are open), the length of the tyres' part (from the two speeds and
1.2 m/s²), the wheel as wide as the gauge, the ram's place, the hood's radius, its exact outline and the place of its hinge in centimetres (its shape, rim, rod and movement have sources), all sizes of chair and columns (measured off photographs of a lift of 1985 against the people in them).

## Rebuild

Without Blender, to look at a change: [`dry_run.py`](../../../../Tools/ArtPipeline/dry/README.md).

```powershell
blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_fast_quad.py
blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_fast_quad_stations.py
OloEngine-Tests --gtest_filter=KestrelArtPipeline*
```

## Provenance

KESTREL original geometry, generated by the Python source in this directory under the [project licence](../../../../LICENSE). Its maps are the material library's
(`Assets/Materials/Library/`); those derived from CC0 scans are named in the [NOTICE](../../../Materials/Library/NOTICE.txt). No third-party files were incorporated.
