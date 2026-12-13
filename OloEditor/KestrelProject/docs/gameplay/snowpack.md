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
experiment below starts in May so it builds a winter from precipitation. The clock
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
  pooling. The hour's sky is computed once. Its projection onto the local normal
  distinguishes aspect and steepness, with attenuation for clouds.
- The solid fraction falls linearly from 1 at −1 °C to 0 at 2 °C. Above 1,400 m
  the provisional solid input rises by 5% per 100 m, capped at 50%. This models
  the tendency of exposed gauges to miss snow. [Maier et al.](https://hess.copernicus.org/articles/30/5901/2026/)
  motivate the direction. The coefficients are game tuning, not measured station
  corrections. Rain stays unchanged. Inputs are rounded to whole g/m². The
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
in the 256 × 256 terrain address space, passes, travelled width in metres and the
side of the bank (−1 or +1 along terrain X). Bin the passes over the actual lanes
used. Wider lanes pack more slowly for the same number of passes. Skis compress
both layers and move surface material to the bank. New snow covers wear. The
first 384 distinct operational tiles split on demand. Further tiles keep receiving
traffic at coarse resolution. No skier is dropped. A tile never coarsens. CP4
will test real guest routing and the consequences of this budget on busy resorts.

Choose **Depth** or **Quality** on the left dock. Choose it again to close the
map. The depth bands end at 10, 30, 60, 100 and 150 cm, with separate bare and
deeper classes. Quality distinguishes bare, powder, packed, crud, ice, slush and
wet. Liquid takes precedence, enough fresh cover hides crust, and heavy wear
can expose ice. Both maps have named patterns as well as colours. They refresh
on the existing map poll. Neither a map nor its display thresholds open a run.

## Layout comparison for EXP-06

Run `KestrelSnowEvidence.CompareLayoutsOnSliceValley` with
`OLO_KESTREL_SNOW_COST=1` on a quiet Release host. The benchmark drives 504
hourly steps from 1 March 1950, seed 1737. All four layouts use the same
80 mm water-equivalent start, hourly weather and six synthetic tracks on the
10 × 10 km Slice Valley terrain. The timed loop includes local weather, heat,
settling, drift and seven hours of traffic per day on one thread. It includes
the first terrain-cache fill and on-demand splits. Initial layout creation and
scoring are outside the timer.

Uniform uses 64 × 64 columns. Adaptive splits the 384 steepest tiles. Hybrid
starts coarse and splits tiles as each track first receives traffic on snow.
Fine splits every tile into
4 × 4 children. One fine address spans about 39 m. Fine is a numerical
reference using the same smoothed weather grid, not a survey of the mountain.
Depth and quality compare all 65,536 addresses each evening. The two decision
probes compare a travelled lane and a control beside it at 384 points each day.
Open requires at least 20 cm and no ice. Groom requires 15 cm and crud or
slush. Both are probes, independent of future operations policy.

Release, Core i7-14700KF, one thread, 13 December 2026. Times are in ms per
game hour. Quality is the fraction of different classes. The last two columns
count different decisions out of 16,128 probes each.

| Layout | Final columns | Median / p95 / max | Mean absolute depth error | Quality | Open | Groom |
|---|---:|---:|---:|---:|---:|---:|
| Uniform | 4,096 | 0.129 / 0.172 / 0.243 | 19.62 mm | 5.19% | 3,052 | 2,084 |
| Adaptive | 9,856 | 0.300 / 0.402 / 0.581 | 17.78 mm | 4.70% | 2,702 | 1,832 |
| Hybrid | 9,856 | 0.295 / 0.398 / 0.561 | 9.20 mm | 3.47% | 99 | 72 |
| Fine | 65,536 | 1.963 / 2.562 / 3.345 | reference | reference | — | — |

Use the hybrid layout provisionally. It had the smallest decision error of the
three candidates under 2 ms. Real tracks will differ from these straight lanes.
The benchmark starts the lanes after ten hours of coarse history. A new lane
first used after a long winter inherits more history at the coarse resolution.

Revisit the allocation when CP4 brings real traffic, when corridors exceed the
split budget or when the weather bake gains finer terrain data. Splitting
copies every intensive field and wear into each child. One cell becomes the
first child and 15 more follow. No parent retains mass.

## Winter reference

Reproduce the observed ranges with `python tools/kestrel-climate/snow_depth.py`.
[GeoSphere Austria daily observations](https://doi.org/10.60669/gs6w-jd70)
([CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)), 1961–1990,
adapted to February means of manual total depth (`sh_manu`, cm at 06 UTC,
−1 means bare). Exclude missing values and months with fewer than 25 readings.
These regional stations differ in exposure and location. The high site is
above the upper calibration station. Changes of site, wind and snow observation
practice limit the comparison.

| Station (ID) | Elevation | Februaries | Observed min / median / max, cm |
|---|---:|---:|---:|
| Enzingerboden (15300) | 1,480 m | 28 | 22.1 / 63.1 / 107.4 |
| Schmittenhöhe (85) | 1,964 m | 29 | 63.1 / 143.3 / 269.1 |
| Rudolfshütte (82) | 2,317 m | 20 | 95.9 / 194.7 / 510.0 |

`KestrelSnowEvidence.SeededFebruaryBaseDepthAtThreeElevations` uses seed 42
and the 30 climate fixture seeds 1735–1764. It compares 07:00 local February
1951 depth after a May 1950 start at the slice latitude. Level columns isolate
the altitude response without traffic or lateral transport. The test checks
the single winter and the ensemble median against the historical envelope.
It does not require each synthetic winter to lie inside that sample.

| Elevation | Seed 42, cm | Seeds 1735–1764 min / median / max, cm |
|---|---:|---:|
| 1,480 m | 95.96 | 1.51 / 56.92 / 205.45 |
| 1,964 m | 166.50 | 3.44 / 95.89 / 331.75 |
| 2,317 m | 189.44 | 3.91 / 101.47 / 378.48 |

Seed 42 fits at every height. The ensemble includes very dry years. For
example seed 1737 gives 34.18, 49.83 and 52.79 cm, below the observed range at
the upper two stations. Median depth is low by about a third at the summit and
nearly half above it. Test station exposure, the upper precipitation limit and
the melt response against more sites before using these figures for operational
balance. The experiment establishes plausible individual seasons only.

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
