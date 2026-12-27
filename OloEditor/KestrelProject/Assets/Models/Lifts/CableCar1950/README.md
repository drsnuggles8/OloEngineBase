# KESTREL small cable car, 1950

Two cabins for 24 people and an attendant that go to and fro, one up while the other comes down. **Models only: the game does not know this lift yet** (#2353).
Sources, photographs and measures: [cable-car-1950.md](../../../../docs/content/reference/cable-car-1950.md).

| Part | What it is |
|---|---|
| `CableCar1950Cabin`, `…Snow` | the whole cabin with its hanger, all doors shut; with snow on the roof |
| `CableCar1950CabinBody`, `CableCar1950DoorA`, `…DoorB` | the same cabin without doors, and the two sliding leaves of a doorway, for doors that move |
| `CableCar1950Carriage` | eight wheels on the track rope, the brake, the ends of the haul rope |
| `CableCar1950Tower16`, `…Tower24`, each with `…Snow` | lattice masts, the rope 16 m and 24 m over the ground |
| `CableCar1950ValleyStation`, `…Snow` | hall with two bays and one platform between them, a wing on each side, walls that spread outwards before the bays |
| `CableCar1950TopStation`, `…Snow` | the same hall on rubble stone with one wing; the drive hangs under its roof |
| `CableCar1950HaulWheel` | the top station's wheel, to turn. **The station by itself has none** |

The shared interface (line axis, foundations): [../README.md](../README.md). `kestrel_cable_car_1950_kit.py` builds cabin and carriage, `…_tower.py` the towers, `…_station.py` the stations;
the cabin's curved wall is cut with the tools of the [gondola of 1986](../Gondola1986/README.md).

## For whoever puts it into the game

Every carriage and cabin on the track at x = +3 stands as modelled; on the track at x = -3 it is turned half round about the upright axis, so that its hanger is outside there too.

| | |
|---|---|
| Tracks | 6.0 m apart, at x = -3 and +3. Each has one track rope of 40 mm; its **middle** is the height given here |
| Carriage | pivot: the track rope under its middle. It lies along the rope and pitches with it |
| Cabin | pivot: the hanger's joint, **0.16 m over the track rope**. It hangs plumb whatever the rope does |
| Haul rope | 25 mm, 0.168 m outside the track rope; at the carriage 0.075 m under it, on the towers' rollers and in the stations 0.11 m. It ends in the carriage's sockets, 1.85 m before and behind the middle |
| Towers | the track rope lies on a shoe 5.2 m long, bent with a radius of 13 m: 0.26 m lower at its ends. Between z = -2.6 and +2.6 the rope follows it |
| Doors | four leaves, two on each long side. A leaf's pivot in the cabin's space: (-0.90, -5.66, 0). `DoorA` closes the half of the -X side towards +Z, `DoorB` the half towards -Z. For the +X side take the same two turned half round, pivot (0.90, -5.66, 0): there `DoorA` lies towards -Z. To open: 0.44 m along z, away from the middle |
| Cabin's floor | y = -5.575 under the joint; 24 people stand at 0.2 m² each. A shelf at each end, 0.52 m over the lowest edge |
| Attendant | (0.35, -5.575, 1.0), at the brake wheel in the corner |
| Number | two **blank** plates 0.27 m square at both ends, y = -5.06 |

**In a station**, in its own space (at the top x and z have the other sign):

| | |
|---|---|
| Pivot | the ground under the middle of the hall; a cabin at rest has its middle at z = 0 |
| Track rope | 6.30 m over the ground. The station has its own ropes from z = 3.4 inwards; the game's end there |
| Platform | 0.90 m over the ground, level with the cabin's floor; between the bays from x = -1.9 to 1.9, behind them from wall to wall. Outside each bay a walk for the attendant |
| Way in and out | behind, in the middle: five steps, a door 2.2 m wide. In the valley (0, 0, -11.5), (0, 0, -9.3), (0, 0.9, -7.9), (0, 0.9, -2.6), then to a cabin's door at (±1.3, 0.9, 0). Each door place has a chain; people take their skis off before the steps |
| Haul wheel (top) | (0, 6.19, 4.70) in the station's own space, radius 1.30 m, turns about the upright axis |
| Room | a cabin at rest is 0.07 m from the platform's planks at its widest and 0.09 m from the walk's; the opening is 9.1 m wide and 7.25 m high |

Speed of such lifts: 4 to 7 m/s on the line, walking pace into the station.

## Own design and what is reasoned

No maker's form, badge or name (D-009). From photographs: the octagonal cabin with a pale window band, the hanger like an A, eight wheels in a row, the lattice tower with one deep arm, long shoes, bumper boards and a
frame on top, the high open hall with lower wings, the planked walls that spread before the bays. **Reasoned**, no photograph shows it: the inside of the cabin, the doors' two leaves, everything in the hall behind the bays,
the drive under the roof, one platform for both cabins, all colours.

## Rebuild

```powershell
blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_cable_car_1950.py
blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_cable_car_1950_towers.py
blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_cable_car_1950_stations.py
OloEngine-Tests --gtest_filter=KestrelArtPipeline*
```

## Provenance

KESTREL original geometry, generated by the Python source in this directory under the [project licence](../../../../LICENSE). Its maps are the material library's
(`Assets/Materials/Library/`); those derived from CC0 scans are named in the [NOTICE](../../../Materials/Library/NOTICE.txt). No third-party files were incorporated.
