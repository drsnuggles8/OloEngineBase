# Snowpack experiments

Compare candidates under the same weather, traffic and terrain. These are
EXP-06 proposals for the [snowpack](../gameplay/snowpack.md), subject to
human validation and to CP4 integration with actual guests.

## Layout comparison for EXP-06

Run `KestrelSnowEvidence.CompareLayoutsOnSliceValley` with
`OLO_KESTREL_SNOW_COST=1` on a quiet Release host. The benchmark drives 504
hourly steps from 1 March 1950, seed 1737. All four layouts use the same
80 mm water-equivalent start, hourly weather and twelve synthetic tracks on the
10 × 10 km Slice Valley terrain. The timed loop includes local weather, heat,
settling, drift and seven hours of traffic per day on one thread. It includes
the first terrain-cache fill and on-demand splits. Initial layout creation and
scoring are outside the timer.

Uniform uses 40 × 40 columns. Adaptive splits the 384 steepest tiles. Hybrid
starts coarse and splits tiles as each track first receives traffic on snow.
Fine splits every tile into
4 × 4 children. One fine address spans 62.5 m. Fine is a numerical
reference using the same smoothed weather grid, not a survey of the mountain.
Depth and quality compare all 25,600 addresses each evening. The two decision
probes compare a travelled lane and a control beside it at 384 points each day.
Open requires at least 20 cm and no ice. Groom requires 15 cm and crud or
slush. Both are probes, independent of future operations policy.

Release, Core i7-14700KF, one thread, 13 December 2026. Times are in ms per
game hour for the first of three consecutive runs. Quality is the fraction of different classes. The last two columns
count different decisions out of 16,128 probes each.

| Layout | Final columns | Median / p95 / max | Mean absolute depth error | Quality | Open | Groom |
|---|---:|---:|---:|---:|---:|---:|
| Uniform | 1,600 | 0.037 / 0.063 / 0.102 | 41.82 mm | 9.01% | 3,223 | 2,265 |
| Adaptive | 7,360 | 0.144 / 0.255 / 0.398 | 31.34 mm | 6.87% | 2,339 | 1,637 |
| Hybrid | 7,360 | 0.139 / 0.250 / 0.457 | 11.58 mm | 4.34% | 148 | 80 |
| Fine | 25,600 | 0.469 / 0.802 / 1.432 | reference | reference | — | — |

Use the hybrid layout provisionally. It preserves a lane's wear regardless of
the order in which the first 384 tiles receive traffic. The previous cutoff
gave the 385th tile's untouched control the same wear as its skier. The new
layout also splits the adjacent bank when a pass scrapes across a boundary.
All tiles may eventually split, so the test fails if **any measured hour**
of Hybrid or Fine takes 2 ms or longer. Include the cold start, daily weather
preparation and splits. No samples are discarded. The gate uses elapsed time
on one thread. Use a quiet host, with other builds excluded.

| Run | Hybrid p95 / max (ms) | Fine p95 / max (ms) | Fine peak hour (from 0) |
|---|---:|---:|---:|
| 1 | 0.250 / 0.457 | 0.802 / 1.432 | 0 |
| 2 | 0.258 / 0.467 | 0.834 / 1.939 | 129 |
| 3 | 0.241 / 0.469 | 0.803 / 1.528 | 0 |

All 1,512 ticks per layout stayed under 2 ms. The second run left only
0.061 ms of headroom. The earlier full-occupancy run on this layout **missed**
the per-tick target at 2.723 ms despite a 1.536 ms p95. Three diagnostic
runs put the peak at the cold start. The current version constructs each site
once and avoids pre-filling scalar buffers that it immediately overwrites.
Performance varies between runs. The difference between measurements cannot
all be attributed to the change.

With the same weather, physics and saved histories, a 256 × 256 trial gave
0.346 / 0.558 / 1.005 ms on 9,856 active columns, but 2.246 / 3.600 / 6.494 ms
when all 65,536 were active. The smaller grid keeps the entire 10 km extent
and trades 39 m fine spacing for 62.5 m. The two trials both used 384 traffic
points, six tracks of 64 tiles on the larger grid and twelve of 32 on the
smaller one. Each comparison uses its own fine reference. Errors are relative
to that reference, not estimates of absolute accuracy at metre scale.

Real tracks will differ from these straight lanes. The first traffic arrives
after ten hours of coarse history. A late opening inherits more coarse history.
Revisit the spacing at CP4 with actual guest paths, especially for narrow runs
or a finer terrain weather bake. Splitting copies all intensive fields and
wear. The original owner becomes the first of 16 children.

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
the ensemble median against the historical envelope, and that at least 18 of the 30
winters lie inside it. One winter proves nothing: seed 42 is a snowy one and lies above
the lowest station's envelope since the [melt of 2027](weather-history.md#what-was-wrong-until-2027-and-what-is-left).

| Elevation | Seed 42, cm | Seeds 1735–1764 min / median / max, cm |
|---|---:|---:|
| 1,480 m | 114.06 | 3.46 / 74.98 / 218.53 |
| 1,964 m | 205.59 | 9.13 / 122.88 / 339.95 |
| 2,317 m | 353.47 | 40.41 / 236.16 / 578.65 |

All three medians are inside the observed ranges, 19% above, 14% below and 21% above the observed
medians. Seed 1737 gives 42.28, 61.94 and 119.48 cm. The ensemble has longer tails than the observations.

Under the measured weather of 1950–2025 the same column can be compared winter by winter
([measured winters](weather-history.md#simulated-against-measured-snow-depth)).

## Isolating the high-altitude bias

The same test replays identical storms for each trial. The controls below
change one input from the previous proposal. Values are 30-seed February
medians in cm. Exposure controls bracket possible conditions at the station
elevations. Actual gauge slope, local shading and drift were not measured.

| Trial | Enzingerboden | Schmittenhöhe | Rudolfshütte |
|---|---:|---:|---:|
| Previous, level with no drift | 71.16 | 115.02 | 132.99 |
| South-facing, 50% grade | 59.05 | 104.83 | 111.49 |
| North-facing, 50% grade | 76.27 | 127.63 | 150.38 |
| Windward donor | 54.52 | 66.91 | 75.99 |
| Lee receiver | 85.74 | 160.01 | 181.29 |
| Suppress warm-air and rain heat after phase selection | 128.95 | 278.90 | 383.72 |
| Remove incident sunlight | 76.41 | 127.63 | 149.51 |
| Extend precipitation above summit only | 71.16 | 115.02 | 228.90 |
| Change wet compaction only | 74.98 | 122.88 | 139.48 |
| Both changes, level with no drift | 74.98 | 122.88 | 236.16 |

A 50% gradient is a symmetric test input. The wind pair uses the generated
station speed at full ridge exposure, moving loose grains in a fixed direction
between two level columns to isolate transport. Solar exposure and wind both
matter. Assuming all sites accumulate drift or removing heat would bias the
low station. The strongest independently supported change at the high site is
the missing precipitation gradient. It cannot change the summit itself.

### Proposed coefficients and sources

- The engine's generic precipitation interpolation stops at the summit.
  The game now scales the daily total before hourly partition, linearly from
  1 at Schmittenhöhe to 2,148.71 / 1,444.16 at 2,317 m. Hold the high endpoint
  beyond that. Those numbers are sums of twelve calendar-month means from
  252 matching months at stations 82 and 85 ([GeoSphere Austria monthly
  observations](https://doi.org/10.60669/923n-p390), 1961–1990, CC BY 4.0,
  `rr`, missing and negative totals excluded). The same reproduction script
  prints the ratio. This extends measured amounts, separately from the solid
  catch correction. It is a regional proxy, with incomplete coverage and
  different exposures.
- Surface wetting used to drive the entire base toward 370 kg/m³. The
  proposed 320 kg/m³ target represents a partly wetted winter column. It
  lies within the February spread in [Jonas et al., 2009, fig. 3](https://doi.org/10.1016/j.jhydrol.2009.09.021).
  The value is a trial chosen using the three-site density-only comparison,
  not a measured wet density at these stations. See also the
  [Austrian snow density study](https://doi.org/10.1007/s00506-017-0373-4)
  on season and regional variability.

Both adjustments remain EXP-06 proposals. Do not tune away the remaining
summit bias without matched station exposure and ablation data.
