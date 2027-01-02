# Slice Valley snowpack

Read the snow field on the simulation thread. A terrain point owns one column, even
where several runs cross. The depth clipmap and visible tracks have no authority over it.

This implements [W-04](snow-and-weather.md#w-04), [W-05](snow-and-weather.md#w-05)
and the experiment in [AUD-05](snow-and-weather.md#aud-05) for #1737. **All layout
choices, response coefficients, display bands and decision thresholds here are
EXP-06 proposals.** The experiment does not settle the design question.

## Clock and water

The first delivered day with [terrain weather](../validation/climate-weather.md)
creates a bare field, unless the world asks for the weeks
[before its first day](#before-the-first-day). The station
experiment starts in May so it builds a winter from precipitation. The clock
listener integrates every **completed** local solar hour, including the outgoing
23:00 bin before the next midnight rolls weather. It handles elementary ticks that
straddle hours. A pause, replay budget, rebase or a camera move never supplies an
input. Flat fixtures without a mountain run without a field.

Each column carries fresh and old solid water, two bulk densities, liquid, a
refrozen portion of the old layer, temperature and hours since snowfall. Mass per
horizontal area is in g/m² (one micrometre of water equivalent), temperature in
tenths of a degree Celsius, density in kg/m³. Depth in millimetres is the sum
of each solid layer's mass divided by its density, truncated per layer. Liquid
occupies pore space. A completely melted column drains and resets.

- The 65 × 65 weather bake supplies ground height, gradient, exposure and cold
  pooling. Above Schmittenhöhe, local precipitation rises toward the
  Rudolfshütte estimate. The hour's sky is computed once. Its projection onto the local normal
  distinguishes aspect and steepness, with attenuation for clouds.
- The solid fraction falls linearly from 1 at 0 °C to 0 at 3 °C, as the observers of both stations
  [recorded it](../validation/weather-history.md#simulated-against-measured-snow-depth), and the sky shows the same kind of
  precipitation (`Climate::kAllSnowC`, `kAllRainC`). Above 1,400 m
  the provisional solid input rises by 5% per 100 m, capped at 50%. This models
  the tendency of exposed gauges to miss snow. [Maier et al.](https://hess.copernicus.org/articles/30/5901/2026/)
  motivate the direction. The coefficients are game tuning, not measured station
  corrections. This factor does not affect rain. Inputs are rounded to whole g/m². The
  adapter caps extreme content at 10,000 mm of precipitation in one hour.
- Settling raises density and moves fresh water to the old layer. What settles on a crust buries it for good, so an
  old crust never comes back to the surface as ice. Air exchange,
  incident sunlight, radiative loss and sensible heat from rain first change the
  thermal state, then melt snow or freeze retained liquid. Only the upper 40 mm
  of water equivalent supplies thermal inertia. Excess water drains. The
  balance is previous mass plus corrected input minus drainage. Saturation
  above 100 m water equivalent counts as export.
- Wind can move loose, dry snow to a more sheltered downwind neighbour.
  All sources reserve before any deposits arrive. Transport uses only whole
  units common to both cell areas. Edges retain material.

### Before the first day

A new game starts on 1 November on the snow of its own October ([D-25](time-and-history.md#d-25)).
`KestrelWeatherComponent::SnowFromMonth` names a month (0: none): before the world's first instant,
`Snow::SimulateAutumn` runs the ordinary weather draw and the ordinary hourly snow step from the first of
that month up to the start date, while the scene loads. Nothing is invented and no clock time passes:

- The result equals the snow, the weather and the `Kestrel.Weather` stream of a world that started on 1 October
  and was played to 1 November. `KestrelNovemberStart.TheOctoberIsTheOneAWorldStartedInOctoberLivesThrough`
  compares the two digests, on the first day and three days later. Every other random stream is untouched.
- It runs only for a world that has not started and holds no weather or snow yet, so a loaded save keeps
  its own mountain. The field is therefore neither saved nor digested; the snow and weather it leaves are both.
- The log line `Simulated 31 days of weather and snow before 1950-11-01 in ... ms` gives its cost.

The start scene authors 10. The [First Descent lab](../validation/headless-fixture.md#first-descent-lab) starts
on 1 January with the same field, so it opens on the snow since October. A fixture on the start scene states
`"snow_from_month": 0` for bare ground.

## Traffic and inspection

The native guest simulation calls `Snow::RecordTraffic` with integer X and Z
in the 160 × 160 terrain address space, passes, travelled width in metres and the
side of the bank (−1 or +1 along terrain X). Bin the passes over the actual lanes
used. Wider lanes pack more slowly for the same number of passes. Skis compress
both layers and move surface material to the bank, down to 30 cm of packed snow (`kPackedBase`). Only the
weather takes the rest, so skiers alone never close a run ([#2169](https://github.com/drsnuggles8/OloEngineBase/issues/2169)). New snow covers wear.
Every skied tile splits on first use, even after 384 tiles. That number is
the benchmark workload only. An untouched lane never inherits another lane's
wear. All 1,600 tiles can split. A tile never coarsens. Each descent counts once at the segment midpoint with the local width. The skier's stable ID selects a bank without drawing from the route stream. A fully traced set of downhill lanes remains an EXP-06 experiment.

Choose **Depth** or **Quality** on the left dock. Choose it again to close the
map. The depth bands end at 10, 30, 60, 100 and 150 cm, with separate bare and
deeper classes. **Quality** colours only the pistes and the tracks of surface lifts, by what the player can do there:
good, needs grooming (loose new snow or bumps), icy, wet, too thin. The mountain beside them keeps its own look. Point
at a piste and the label says how deep its snow is and why it is so (`Overlays::NeedAt`, `DescribeSnowAt`).

Underneath, `Snow::Classify` distinguishes bare, powder, packed, crud, ice, slush and
wet. Liquid takes precedence, enough fresh cover hides crust, and heavy wear
can expose ice. Both maps have named patterns as well as colours. They refresh
on the existing map poll. Neither a map nor its display thresholds open a run.

## Night shifts and snow guns

The following are CP4 tuning proposals for [W-06 and W-07](snow-and-weather.md#w-06),
[C-11](construction.md#c-11) and [AUD-15](snow-and-weather.md#aud-15). The
numbers are open under EXP-06 and EXP-14.

Select a piste on the map or in **Built**. **Groom every night** in its panel switches between
normal service and natural snow, the box under it gives it first priority, and the line beside it says what
the last shift did and cost. Look at **Quality** when
the lifts open. A powder lane left natural can still turn to crud under traffic.

The crews work in the last hour before the lifts open, on the days of the ski season. When it begins, the planner reserves natural areas, then serves
first priority and normal routes in construction order, and the shift is paid. Then the crews go down one piste after
the other in that order, and what they have passed is packed. They go at 0.5 m/s on foot, 1.5 m/s with the roller and
2.8 m/s with the machine, start so late that they finish as the lifts open, and hurry when the hour is too short. A piste
opened during that hour is done at its end. Where a night's work does not reach the foot of a piste,
they turn back where it ends. Where they are follows from the time and the saved plan, so a save in the
middle goes on there. Open, unblocked trails share the
same ground. Each covers its authored width, around the outside of bends too.
Moist snow is packed like dry snow. Slush is left alone, and the panel says so. Crews break crust, raise the minimum
density to 320 kg/m³ and clear wear. Total water stays constant. The hour stands
for the work of a night: a crew packs what it can in eight hours. One crew is included and each open
depot adds one from the roller era. Research upgrades the fleet together.

| Equipment | Fine cells per crew hour | Maximum grade | Minor units per cell |
|---|---:|---:|---:|
| Boots | 2 | 25% | 90 |
| Rollers | 8 | 40% | 45 |
| Machine | 20 | 60% | 35 |

Build a reservoir and a gun from **Buildings** after researching snow guns.
Place the gun beside an open run, within 45 m of its centre line. Keep an
open reservoir within 500 m of the gun. Each installation needs a paid test
and opening. The depot, underground reservoir pump house and gun shelter
use existing building models. Their panels identify the service.

An empty reservoir collects 10% of new drainage in its sector, up to two
million litres. Additional tanks there receive overflow in construction order.
Closing a tank retains its water. Replacing it starts empty. A gun draws from
the first supplying tank in range. The conversion rounds the horizontal area
of a fine address to 0.001 m² and stores the corresponding water in milligrams.
Only whole g/m² can be deposited. Remainders stay in storage.

Each completed hour uses the station's local temperature and humidity. The
ventilated [wet-bulb relation](https://www.fao.org/4/X0490E/x0490e07.htm)
uses a provisional 85 kPa. Output rises linearly from zero at −2 °C to
20,000 L/hour at −8 °C. The nearest open piste receives at most 20 mm of
water equivalent per hour per gun at the closest point. Guns idle on a base
of 50 cm or more. A start costs 25 minor units plus one per full 100 L for
pumping and power. The ledger must accept the expense before a gun draws
water or a crew starts a pass. Inspect the Snowmaking and Grooming accounts.

`Kestrel.SetGrooming` takes the construction ID, priority (0 natural,
1 normal, 2 first) and a zero reserved word. `Kestrel.SnowOperations`
publishes each service's status, wet bulb, water in litres, work and cost.
The [save](../validation/save-and-resume.md) and [digest](../validation/deterministic-core.md)
include orders and reports. The hourly collector has no independent timer.

## The tracks of surface lifts

Riders of a rope tow or a T-bar go up in a packed track under the rope (`Snow::TreadTracks`). Every surface lift has one
from the hour it runs: its operator treads it, at no cost and without the night crews. 3 cm of new snow in the night
bury it until the lifts open again. With under 3 cm of packed snow at its thinnest place it has no track. The lift keeps
running then and its panel warns about it (the owner's decision of 2027-01-01). The width is `TrackWidthMetres` of the
[LiftType](../validation/content-definitions.md): 1.5 m for one rider and 2.0 m for two side by side, after the Austrian
ministry's drag lift guideline of 1999 (Schleppliftrichtlinien).

## Runs need snow

The owner decided on 2026-12-22 ([#2169](https://github.com/drsnuggles8/OloEngineBase/issues/2169)) that a run without
enough snow closes by itself, says why, and opens again by itself. `KestrelRunSnow.h` holds the rules:

- **Measured every hour**, over every snow cell the run covers. The thinnest cell counts. A new or edited run is
  measured within one clock tick and is closed until then.
- **Counted as packed snow**, at the 320 kg/m³ grooming packs it to. 30 cm of powder is about 10 cm of packed snow, and
  packing a run never closes it. The depth map shows the depth of today, which differs.
- **Opens** at any hour once the thinnest place holds `OpenSnowCm` of its advertised
  [PisteRule](../validation/content-definitions.md#pisterule).
- **The first one stops an advance.** A run that gets its snow while the lifts are open, when no other run is open, raises
  a clock alert. So does one that the player opens, or that is no longer closed for the weather, while an advance runs. Every advance stops for alerts unless the player unticks them.
- **Closes** below `CloseSnowCm`, but only between midnight and the lifts' opening, when nobody is on the mountain.
- **Closes at any hour** below 3 cm, so guests never ski on grass.
- **The player's own open or closed state does not change.** Routes, demand and guests treat the run as closed
  (`Snow::IsRunClosedForSnow` in `PisteNetwork::MakeAvailabilitySnapshot`), and grooming and snow guns go on working on it.
- **The estimate** on the run's panel ("It usually opens around New Year.", `Snow::DescribeOpening`; snow guns are named as what helps, only once they are researched) comes from the region's average weather at the
  thinnest cell's altitude. It draws from no random stream and does not know the coming weather.

A scene without a snow field, such as a flat fixture, has no such closures. The view publishes `Cover`, `SnowMm`,
`OpensAtMm` and `OpensInDays` for each run. The depths are proposals; [the first winter](../validation/first-winter.md) shows what they do.

## Bare ground and rendering

The simulated depth is the only source of snow in the picture (#2165). Ground materials carry no
white, the procedural height-and-slope cover and the camera's accumulation clipmap stay off in the start
scene, and a zero depth means zero snow weight, except
where snow [passes over from the next tile](../experience/winter-look.md#between-the-tiles). Never combine another mask with the simulated cover by
its maximum. How a column becomes a look: [Winter look](../experience/winter-look.md). The two inspection maps
are independent of it.

Run `KestrelSnowpack.BareGroundRendersBare` per backend and path. It checks
the bare start and an authored layer rule that covers high ground at any depth. To
activate the render comparison, set `OLO_KESTREL_COVER_MASKS` to a
directory containing `start.r8` and `noon.r8` from the KestrelStart world on
1 January with bare ground (`clock_start_month` 1, `snow_from_month` 0)
at second 0 and 43,200. Read the final snow weight before lighting,
160 × 160 unsigned bytes per file, one per fine cell centre, terrain UV row-major with X fastest.
The first mask must be zero everywhere. The second must show some snow and
none on bare cells. The test skips the readback check without these files.

## Calibration and cost

See [layout, altitude and exposure experiments](../validation/snowpack-evidence.md).
The hybrid refines in response to traffic. The weather bake is fixed at
world start. The simulation computes the site's day once, then samples its
temperature wave, precipitation window and projected sun each game hour.
Changing the terrain fingerprint, map frame, weather inputs or grid size
invalidates cached site values. No derived caches are saved.

## Persistence and evidence

The [save](../validation/save-and-resume.md) and [digest](../validation/deterministic-core.md)
include the split sequence and every column and wear value. Cached samples,
wind buffers and map revisions are derived. `KestrelSnowpack` exercises
continuation, invalid blocks, camera movement, maps and a changed-wear negative
control. `KestrelInvariance` replays an in-progress storm after traffic. The
[headless fixture](../validation/headless-fixture.md) uses the same scene.
Technical evidence cannot tell us whether a player can explain which slope
needs attention after snow, rain or heavy use. That question remains for
human playtesting.

### Wind loading and drainage

A sector is a permanent 1/40 × 1/40 part of the terrain, indexed by
`z * 40 + x`. One integrated unit is 1 g/m² times the horizontal area
of one fine address. A coarse column contributes 16 times its per-area
flux. A split leaves the sector's existing records in place.

- **Avalanche risk (#1739).** `Field::RecentWind(sector, hours)` sums
  incoming and outgoing dry snow separately over up to 72 completed hours.
  Subtract exports for net loading. Within-sector drift appears on both
  sides. The oldest slot expires on the next step even in calm weather.
  This records transport only. Snowfall by hour, warming and hazard policy
  remain separate from this signal.
- **Water supply (#1738).** `Field::Drained(sector)` counts all water
  exported by `AdvanceHour` since initialization, including rain on bare
  ground. The collector takes the difference across one clock step, before any save or next hour can intervene. The counter measures
  outflow before routing, losses or storage. It does not award water.
- **Flux history since save v5, block 2, digest v17.** Both flux records and the elapsed hour
  count survive loading. The count determines the ring cursor and filled
  length. A reader rejects implausible volumes and any hour whose whole-grid
  wind imports and exports differ. `SectorWindExpiresAt24And72HoursAndDrainageSurvivesRefinementAndReload`
  exercises both readers, the clock and digest perturbations.
