# Slice Valley snowpack

Read the snow field on the simulation thread. A terrain point owns one column, even
where several runs cross. The depth clipmap and visible tracks have no authority over it.

This implements [W-04](snow-and-weather.md#w-04), [W-05](snow-and-weather.md#w-05)
and the experiment in [AUD-05](snow-and-weather.md#aud-05) for #1737. **All layout
choices, response coefficients, display bands and decision thresholds here are
EXP-06 proposals.** The experiment does not settle the design question.

## Clock and water

The first delivered day with [terrain weather](../validation/climate-weather.md)
creates a bare field. A new January game has no invented autumn history. The station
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
- The solid fraction falls linearly from 1 at −1 °C to 0 at 2 °C. Above 1,400 m
  the provisional solid input rises by 5% per 100 m, capped at 50%. This models
  the tendency of exposed gauges to miss snow. [Maier et al.](https://hess.copernicus.org/articles/30/5901/2026/)
  motivate the direction. The coefficients are game tuning, not measured station
  corrections. This factor does not affect rain. Inputs are rounded to whole g/m². The
  adapter caps extreme content at 10,000 mm of precipitation in one hour.
- Settling raises density and moves fresh water to the old layer. Air exchange,
  incident sunlight, radiative loss and sensible heat from rain first change the
  thermal state, then melt snow or freeze retained liquid. Only the upper 40 mm
  of water equivalent supplies thermal inertia. Excess water drains. The
  balance is previous mass plus corrected input minus drainage. Saturation
  above 100 m water equivalent counts as export.
- Wind can move loose, dry snow to a more sheltered downwind neighbour.
  All sources reserve before any deposits arrive. Transport uses only whole
  units common to both cell areas. Edges retain material.

## Traffic and inspection

The native guest simulation can call `Snow::RecordTraffic` with integer X and Z
in the 160 × 160 terrain address space, passes, travelled width in metres and the
side of the bank (−1 or +1 along terrain X). Bin the passes over the actual lanes
used. Wider lanes pack more slowly for the same number of passes. Skis compress
both layers and move surface material to the bank. New snow covers wear.
Every skied tile splits on first use, even after 384 tiles. That number is
the benchmark workload only. An untouched lane never inherits another lane's
wear. All 1,600 tiles can split. A tile never coarsens. CP4 will test actual
guest paths.

Choose **Depth** or **Quality** on the left dock. Choose it again to close the
map. The depth bands end at 10, 30, 60, 100 and 150 cm, with separate bare and
deeper classes. Quality distinguishes bare, powder, packed, crud, ice, slush and
wet. Liquid takes precedence, enough fresh cover hides crust, and heavy wear
can expose ice. Both maps have named patterns as well as colours. They refresh
on the existing map poll. Neither a map nor its display thresholds open a run.

## Bare ground and rendering

The start scene's automatic material can paint alpine snow on bare columns.
Disabling visual accumulation in the weather director does not switch off
that layer. For #1736, bound **all** snow material contributions by simulated
cover, including the automatic layer, procedural snow and clipmap. A zero
depth means zero final snow weight and displacement. Taking the maximum of
any of those masks with simulated cover fails this case. Renormalize the
remaining ground layers. Keep the two inspection maps independent.

Run `KestrelSnowpack.BareGroundRendersBare` per backend and path. It checks
the bare start and the authored high-altitude counterexample today. To
activate the render comparison in #1736, set `OLO_KESTREL_COVER_MASKS` to a
directory containing `start.r8` and `noon.r8` from the default KestrelStart
world at second 0 and 43,200. Read the final snow weight before lighting,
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
  ground. Use the difference from a saved reading, area conversion and a
  saved last-credit hour to avoid double credit. The counter measures
  outflow before routing, losses or storage. It does not award water.
- **Save v5, block 2, digest v17.** Both flux records and the elapsed hour
  count survive loading. The count determines the ring cursor and filled
  length. A reader rejects implausible volumes and any hour whose whole-grid
  wind imports and exports differ. `SectorWindExpiresAt24And72HoursAndDrainageSurvivesRefinementAndReload`
  exercises both readers, the clock and digest perturbations.
