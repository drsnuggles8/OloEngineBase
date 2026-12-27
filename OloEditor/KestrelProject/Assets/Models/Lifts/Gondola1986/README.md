# KESTREL gondola with cabins for eight, 1986

Cabins that let go of the rope: 5 m/s on the line, 0.3 m/s past the platform, doors that open by themselves. **Models only: the game does not know this lift yet** (#2353).
How the real thing works, with sources and measures: [gondola-1986.md](../../../../docs/content/reference/gondola-1986.md).

| Part | What it is |
|---|---|
| `Gondola1986Cabin`, `…Open`, `…Snow` | the cabin on its arm and grip: doors shut; doors apart, as along the platform; snow on the roof |
| `Gondola1986Tower`, `…Snow` | a round galvanised mast, box beam, eight wheels a side in pairs, gratings one reaches from the ladder, the portal the rope is lifted from |
| `Gondola1986ValleyStation`, `…Snow` | the drive: a boarded hall over the bend, wheel with gearbox and motor in a cage, rail, chain and tyres, the hood towards the line, its edges rolled; wide entrance behind; a low room for the ticket desk beside the hall, x 6.45 to 9.15, z -10.9 to -6.5 |
| `Gondola1986TopStation`, `…Snow` | the return: the same, turned round, a hydraulic ram in place of the drive, windows in place of the entrance behind, no side room |

The shared interface (pivots, line axis): [../README.md](../README.md). The parts are `kestrel_gondola_1986_kit.py`'s; every number below is in `gondola_1986_numbers.py`.

## For whoever puts it into the game

A cabin's way through a station, in the station's own frame (at the top z and x have the other sign):

| Stretch | Where | Speed | Time |
|---|---|---|---|
| on the rope | beyond z = 15.8 | 5 m/s | a cabin every 12 s, 60 m apart |
| grip opens, or closes | z 15.8 to 14.4 | 5 m/s | 0.3 s |
| tyres | z 14.4 to 4 | 5 to 0.3 m/s, or 0.3 to 5 | 3.9 s, 1.2 m/s² |
| chain | down x = -2.6 to z = -5, the bend about (0, -5) with radius 2.6 m, up x = +2.6 | 0.3 m/s | 87 s, cabins 3.6 m apart |

| | |
|---|---|
| Gauge, rope on a tower | 5.2 m; 14.0 m |
| Rope and wheel in the station | 4.40 m, level as far as z = 16.5; its axis at z = 0. **The wheel's radius is 2.42 m, less than half the gauge**: the rope runs out to x = ±2.6 as far as z = 16.5, so that a grip on the rail passes the rim. The bend is not round the wheel but 5 m behind it |
| Cabin at rest | hangs plumb under the grip, turns with the rail in the bend, door side (-X) always outside |
| Doors | two leaves, `leaf(way, opened)`: each comes out by 0.085 m in the first fifth of its way, then slides 0.390 m along z. Open from 0.5 to 2 m after the chain begins, shut again before it ends. Tested at eleven positions with `dry/touching.py`: they touch nothing |
| Skis | four pairs stand upright in each box, 0.05 m over its floor: box floor y = -4.175, four wells at 0.148 m along z (`SKI_CELLS`) about z = ±0.325 shut and ±0.715 open, x = -1.08; 0.085 further out when open. A long slot before and one behind the wells take a wide board |
| Seats | y = -3.71; hips at z = ±0.72, looking at one another; x = -0.69, -0.23, 0.23, 0.69 |
| Cabin's floor | y = -4.15; in the station 0.25 m over the ground and 0.13 m over the platform. The cabin's lowest edge passes **0.15 m over the ground**: the deck under the hood must stay free of snow |
| Platform | 0.12 m over the ground from 3.44 m beside the middle, under the cabins' sills, to the walls; the ski boxes pass 0.05 m over it, ramps at both doorways |
| Get on | valley, from the platform on +x, (4.6, 0.12, -2.1) and round the bend; no skis on |
| Get off | top, (4.6, 0.12, 2.1), out by the doorway on +x; on the arriving side |
| Number | two **blank** plates 0.23 m square at the ends, y = -3.92, for the game to write on: no two cabins carry the same number |
| Ways | `Gondola1986Valley` and `Gondola1986Top` in [station_ways.json](../../../../Tools/ArtPipeline/station_ways.json) |

A cabin was sent through the station every 1.4 m with `touching.py` (`cabins(s)` in the stations' script): it touches nothing but the rail it rolls on and
the tyres on its friction plate. Under the wheels that press on the rope at z = 16.5 only the jaws pass; those wheels hang from the inner side, so nothing may be added to them outside.
Past a tower it is free hanging plumb and swung 6 degrees inwards (`past_tower(z, swing)` in the cabin's script); at 11 degrees the arm meets the wheels' rockers, so the game must not swing it further than 6.

**What moves and is still part of the model:** door leaves with their ski boxes, wheel, tyres, chain. The cabin has seven materials (two sheets, glass, and four plain colours without maps: red, white, grey, seat cloth), eight under snow; the game draws carriers in batches of one, as the
hooded chair of 1981 already asks it to change.

## Own design and what is reasoned

No maker's form, badge or name (D-009). Ours: the body's curve (every face bulges, by 3 cm on the sides and 5.5 cm at the ends), red with a white band and roof, one fender all round, the hall, all lettering.
**Reasoned**, no source shows it: the cabin's exact size for 1986 (between the six-seater of 1984 and an eight-seater of 2005), 0.3 m/s and the 3.6 m between cabins (so that they pass each other in the bend), 5.2 m from rope
to rope, the wheel's 2.42 m, all sizes of doorway, box, bench and columns (measured on photographs against the people in them), the ram's place, the attendant's cabin inside the hall (the fast chairlift's).

**The building is our own idea:** the rolled edges of the cover, the side room for the ticket desk and the small roofs over the doorways are on no photograph we have; the photographed cover has
straight edges. They are there because the first version looked too blocky.

## Rebuild

Without Blender, to look at a change: [`dry_run.py`](../../../../Tools/ArtPipeline/dry/README.md); `busy()` in the stations' script shows the station with its cabins.

```powershell
blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_gondola_1986.py
blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_gondola_1986_stations.py
OloEngine-Tests --gtest_filter=KestrelArtPipeline*
```

## Provenance

KESTREL original geometry, generated by the Python source in this directory under the [project licence](../../../../LICENSE). Its maps are the material library's
(`Assets/Materials/Library/`); those derived from CC0 scans are named in the [NOTICE](../../../Materials/Library/NOTICE.txt). No third-party files were incorporated.
