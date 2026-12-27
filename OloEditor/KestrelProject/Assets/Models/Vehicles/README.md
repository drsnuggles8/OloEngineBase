# KESTREL vehicles

Cars and working vehicles for the car park and the valley road, all generated, all invented: those of the 1950s, a touring coach of about 1975, and six cars from 1975 to 2015. Each folder has its own README
that says what keeps the shape from being anybody's real vehicle.

| Folder | Models | Length | Triangles, whole and bare |
|---|---|---:|---:|
| [RoundSaloon](RoundSaloon/README.md) | `RoundSaloon`: two-door saloon, **the reference for all others** | 3.85 m | 35,000 |
| [BubbleCar](BubbleCar/README.md) | `BubbleCar`: egg-shaped two-seater | 2.59 m | 30,600 |
| [FamilyCar](FamilyCar/README.md) | `FamilySaloon`, `FamilyEstate`: one four-door car with two tails | 4.39 m | 35,000 and 35,200 |
| [PostCoach](PostCoach/README.md) | `PostCoach`: bonneted mountain coach with a door of its own | 8.25 m | 57,500 |
| [TouringCoach](TouringCoach/README.md) | `TouringCoach`: high-floor coach of about 1975 with a hold for skis | 11.0 m | 56,100 |
| [DeliveryLorry](DeliveryLorry/README.md) | `DeliveryLorry`: bonneted lorry with a timber platform | 6.10 m | 39,000 |
| [FarmTractor](FarmTractor/README.md) | `FarmTractor`: small tractor in snow chains | 2.72 m | 39,800 |
| [AngularSaloon](AngularSaloon/README.md) | `AngularSaloon`: two-door saloon of about 1975 | 4.25 m | 31,800 |
| [SlantFastback](SlantFastback/README.md) | `SlantFastback`: two-door fastback of about 1975 | 4.26 m | 31,200 |
| [SquareHatchback](SquareHatchback/README.md) | `SquareHatchback`: small three-door car of the early 1980s | 3.77 m | 28,700 |
| [WedgeEstate](WedgeEstate/README.md) | `WedgeEstate`: five-door estate of about 1990 | 4.49 m | 32,400 |
| [SmoothSaloon](SmoothSaloon/README.md) | `SmoothSaloon`: four-door saloon of about 1990 | 4.45 m | 28,300 |
| [TallTourer](TallTourer/README.md) | `TallTourer`: tall five-door car of about 2015 | 4.46 m | 31,500 |

These are the closest level's figures.

## Names

`<Shape><State><Paint>`, for example `RoundSaloonSnowWine`. Coaches, lorry and tractor have one livery each, so their names end with the state.

- **State:** nothing (bare), `Snow` (a night's snow on it), `Skis` (roof bars with two pairs, three on the cars after 1965), `Body` (without its wheels; the coaches also without their door, the touring coach without two flaps of its hold).
- **Load:** `PostCoachLoad`, `TouringCoachLoad` and `DeliveryLorryLoad` are what the vehicle carries, by itself. The place on the vehicle is in its README.
- **Paint:** `Dove`, `Ivory`, `Wine`, `Reed`, `Fawn`, `Night`. Dove, Reed and Fawn have a roof in a second colour. The six cars after 1965 have
  paints of their own: `Mandarin`, `Marine`, `Silver`.
- `<Shape>Wheel` is one wheel. Its pivot is the middle of its axle and its outer side faces +X; turn it by 180 degrees about +Y for the right side.

The six paints of a state share one `.bin`: a further paint is a descriptor of a few kilobytes. In the game the same can be done
by changing the one paint material, whose texture layout is the same for all.

A parked vehicle is one model with its wheels on. One that drives is `Body` plus its wheels:

| Shape | Axles, z | Half track, x | Axle height | Wheel radius |
|---|---|---|---:|---:|
| RoundSaloon | 1.130, -1.090 | 0.640 | 0.274 m | 0.302 m |
| BubbleCar | 0.795, -0.785 | 0.580, 0.560 | 0.210 m | 0.238 m |
| FamilySaloon, FamilyEstate | 1.330, -1.240 | 0.700 | 0.294 m | 0.322 m |
| AngularSaloon | 1.235, -1.185 | 0.668 | 0.264 m | 0.292 m |
| SlantFastback | 1.262, -1.208 | 0.672 | 0.268 m | 0.296 m |
| SquareHatchback | 1.155, -1.225 | 0.668 | 0.254 m | 0.282 m |
| WedgeEstate | 1.335, -1.285 | 0.722 | 0.277 m | 0.305 m |
| SmoothSaloon | 1.325, -1.275 | 0.722 | 0.274 m | 0.302 m |
| TallTourer | 1.365, -1.335 | 0.768 | 0.349 m | 0.377 m |
| PostCoach | 3.110, -1.620 | 0.985, 1.030 | 0.442 m | 0.470 m |
| TouringCoach | 3.050, -2.550 | 1.040, 1.075 | 0.472 m | 0.500 m |
| DeliveryLorry | 2.230, -1.280 | 0.790, 0.845 | 0.377 m | 0.405 m |
| FarmTractor | 1.030, -0.690 | 0.610, 0.665 | 0.302, 0.587 m | 0.330, 0.615 m |

- **Pivot:** the ground under the middle of the vehicle, which drives to **+Z**. Its left side, with the steering wheel, is +X.
- **Ground:** the tyres are pressed flat at the foot and stand 1.5 cm deep, as in trodden snow. A vehicle has to stand on level ground: nothing
  reaches further down. Tracks and crumbs of snow belong to the ground, not to the model.
- **Number plates** are invented: white on black as in Austria until 1989, with the letter R, which no province had; black on white with "TAL" on the cars of 1990 and 2015. Each paint
  of each shape has its own number, but SquareHatchback shares those of AngularSaloon and SmoothSaloon those of TallTourer.
- `Body` models are not in the specs: they float by design, and the validator has no pivot rule for that yet.

## Materials

Few, so that 200 cars need few draw calls:

- `CarPaint<Paint>`: body, second colour, seats and plates. Relief and ORM are one pair for all paints.
- `TrimVehicle`: chrome, rubber, tyres, black, cloth, wood, lamps, instruments. One sheet for the vehicles of all decades.
- `CarGlass`: windows, see-through, no maps. The cabin behind them is modelled.
- `CarLens`: the ribbed glass of the headlamps, see-through, on TrimVehicle's maps. Behind it are a bowl and a bulb.
- `CarPlastic`, `LampRed`, `LampAmber`, `CarAlloy`, `CarGlassDark`: plain colours without maps, on the six cars after 1965 only (`kestrel_modern_car_kit.py`). `CarGlassDark` is
  the tinted glass behind the front doors of the car of 2015.
- `CoachBrown`, `CoachOrange`, `CoachLinen`: the bands of the touring coach and its seats' head covers, plain colours without maps.
- `TrimSkiSeventies`: the printed skis of the 1970s in the touring coach's hold, shared with the ski bus.
- `SnowSettled` or `TrimSki` for the two states (the skis of the cars after 1965 are plain colours and need no `TrimSki`). The coach's and the lorry's wings and bumpers wear `CarPaintNight`.

They are painted by `Tools/ArtPipeline/kestrel_vehicle_sheets.py`; rebuild them with `build_vehicle_sheets.py` (`--check` compares).

## Levels of detail

The engine makes them from the import settings beside each model and changes level where the error falls below one pixel. Triangles, and the
distance from which a level is drawn on 1080 lines at 60 degrees, worked out from the errors that `KestrelArtPipeline` prints:

| Model | Second level | Third level | Fourth level |
|---|---|---|---|
| RoundSaloon | 17,500 from 15 m | 10,500 from 58 m | 7,300 from 253 m |
| BubbleCar | 17,400 from 6 m | 9,400 from 39 m | |
| FamilySaloon | 17,500 from 25 m | 10,800 from 63 m | 6,500 from 229 m |
| FamilyEstate | 17,700 from 35 m | 10,400 from 63 m | 7,000 from 229 m |
| AngularSaloon | 15,900 from 103 m | 9,300 from 602 m | 6,600 from 602 m |
| SlantFastback | 15,600 from 20 m | 9,200 from 64 m | |
| SquareHatchback | 15,400 from 8 m | 9,300 from 87 m | |
| WedgeEstate | 17,500 from 10 m | 10,400 from 89 m | |
| SmoothSaloon | 15,700 from 18 m | 10,100 from 188 m | |
| TallTourer | 16,500 from 38 m | 9,800 from 196 m | |
| PostCoach | 28,700 from 30 m | 16,500 from 134 m | 11,400 from 292 m |
| TouringCoach | 28,900 from 39 m | 16,700 from 169 m | 10,700 from 251 m |
| DeliveryLorry | 19,500 from 29 m | 11,300 from 81 m | 6,200 from 190 m |
| FarmTractor | 22,300 from 45 m | 11,900 from 105 m | 6,400 from 184 m |

- The figures are for the bare model in its first paint. Snow and skis differ a little; AngularSaloon with skis changes far sooner than bare.
- `KestrelArtCaptureEvidence` draws every model close up, at 50 m and at 250 m. Nobody has compared two levels at the distance where they change.
- A shadow is drawn from the level that fits the shadow map's texels, not the camera's distance (#2196).
- A panel and its own rolled edges share one patch of the sheet (`BodyShell.strip_uv`). As separate patches they count as a change of
  colour when they melt together, and a level begins later.
- `MaxStepError: 0.01` ends the chain before the panels are cut so flat that the lining behind them shows through.

## Adding a body

A body is not modelled from boxes. `Tools/ArtPipeline/kestrel_shell.py` melts a few rounded solids, each drawn by its side view and
plan, into one smooth surface, and `kestrel_vehicle_kit.py` cuts it along curves that are typed in as one would draw them from the
side, the front or the rear. Every corner gets the surface's exact normal, so that the paint mirrors like a smooth panel.

1. Copy the generator nearest to the new shape. Change `body()` first: side view, plan, wings. Study period photographs for the
   proportions, then draw a shape of its own.
2. Move the curves in `windows()` and `skin()`. "Curves cross or touch" names the two and the place.
3. Keep `at_least` and `near` in the solids: a kink in one of their curves becomes a crease in the paint.
4. The surface is seen from an axis inside the body, `CHART`. What a wing hides from that axis is bridged by long triangles, and the paint
   there ripples. Lower the axis, or fill the valley as a real car does with a closing panel. A steep windscreen over a bonnet
   cannot be seen at all: make two bodies that meet at the bulkhead, as the coach does.
5. The section of a thin sheet (a guard, a visor) needs a point a few millimetres before each of its edges. Without it the normal leans by
   45 degrees at the edge and the gloss tilts across the whole sheet, in steps.
6. Move the fittings, then give the snow and the ski bars their places. The snow fills valleys and thins out at a frayed edge; what lies
   under it is left out of the model.
