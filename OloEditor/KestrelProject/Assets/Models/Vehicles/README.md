# KESTREL vehicles

Cars of the 1950s for the car park and the valley road, all generated, all invented. Each folder has its own README that
says what keeps the shape from being anybody's real car.

| Folder | Models | Length | Triangles |
|---|---|---:|---:|
| [RoundSaloon](RoundSaloon/README.md) | `RoundSaloon`: round two-door saloon, **the reference for all others** | 3.73 m | 32,600 |
| [BubbleCar](BubbleCar/README.md) | `BubbleCar`: egg-shaped two-seater | 2.65 m | 8,700 |
| [FamilyCar](FamilyCar/README.md) | `FamilySaloon`, `FamilyEstate`: one four-door car with two tails | 4.35 m | 9,200 |

## Names

`<Shape><State><Paint>`, for example `RoundSaloonSnowWine`.

- **State:** nothing (bare), `Snow` (a night's snow on it), `Skis` (roof bars with two pairs), `Body` (without its wheels).
- **Paint:** `Dove`, `Ivory`, `Wine`, `Reed`, `Fawn`, `Night`. Dove, Reed and Fawn have a roof in a second colour.
- `<Shape>Wheel` is one wheel. Its pivot is the middle of its axle and its outer side faces +X; turn it by 180 degrees about +Y for the right side.

The six paints of a state share one `.bin`: a further paint is a descriptor of a few kilobytes. In the game the same can be done
by changing the one paint material, whose texture layout is the same for all.

A parked car is one model with its wheels on. A car that drives is `Body` plus four `Wheel`s:

| Shape | Axles, z | Half track, x | Axle height | Wheel radius |
|---|---|---|---:|---:|
| RoundSaloon | 1.12, -1.08 | 0.632 | 0.285 m | 0.300 m |
| BubbleCar | 0.85, -0.83 | 0.580, 0.560 | 0.223 m | 0.238 m |
| FamilySaloon, FamilyEstate | 1.32, -1.24 | 0.690 | 0.305 m | 0.320 m |

- **Pivot:** the ground under the middle of the car, which drives to **+Z**. Its left side, with the steering wheel and the mirror, is +X.
- **Ground:** the tyres stand 1.5 cm deep, as in trodden snow. A car has to stand on level ground: nothing reaches further down.
- **Number plates** are invented: white on black as in Austria until 1989, with the letter R, which no province had. Each paint
  of each shape has its own number.

## Materials

Three for a bare car, four with snow or skis, so 200 cars need few draw calls:

- `CarPaint<Paint>`: body, second colour, seats and plates. 1.3 MiB a paint; relief and ORM are one pair for all paints.
- `TrimVehicle`: chrome, rubber, tyres, black, cloth, wood, lamps, instruments. One sheet for the vehicles of all decades.
- `CarGlass`: see-through, no maps. The cabin behind it is modelled.

They are painted by `Tools/ArtPipeline/kestrel_vehicle_sheets.py`; rebuild them with `build_vehicle_sheets.py` (`--check` compares).

## Adding a body

A body is not modelled from boxes. `Tools/ArtPipeline/kestrel_shell.py` melts a few rounded solids, each drawn by its side view and
plan, into one smooth surface, and `kestrel_vehicle_kit.py` cuts it along curves that are typed in as one would draw them from the
side, the front or the rear. Every corner gets the surface's exact normal, which is why 5,000 triangles reflect like a smooth panel.

1. Copy the generator nearest to the new shape. Change `body()` first: side view, plan, wings. Study period photographs for the
   proportions, then draw a shape of its own.
2. Move the curves in `windows()` and `skin()`. "Curves cross or touch" names the two and the place.
3. Keep `at_least` and `near` in the solids: a kink in one of their curves becomes a crease in the paint.
4. Move the fittings, then give the snow caps and the ski bars their places.
