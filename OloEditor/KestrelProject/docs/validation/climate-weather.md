# Slice Valley weather

The terrain entity's geo-reference comes from the Slice Valley import recipe. It supplies
latitude, longitude, the local compass and the altitude of the terrain entity's origin.
Weather samples use a world position. The solar ephemeris and wind share east along +X and
north along −Z. The cloud deck is authored at 2600–3700 m above sea level. The import tool
writes the prior scene preview's latitude, north angle and world-space cloud heights for Edit
and Simulate. Play and save restoration apply the compass reflection and convert the authored
altitudes with the world geo-reference. Both preview and Play enforce the renderer's 100 m
minimum cloud thickness.

## Sources and calibration

| Station | Archive ID | Model altitude | Baseline |
|---|---:|---:|---|
| Zell am See | 113 | 766 m | 1961–1990 |
| Schmittenhöhe | 85 | 1964 m | 1961–1990 |

1961–1990 is the earliest normal period published in GeoSphere Austria's climate portal
and has at least 27 values per month for every input used here. The station API returns
some earlier observations. Coverage in 1931–1960 is incomplete for both stations, including
276 of 360 Zell am See monthly mean temperatures and 288 of 360 summit humidity averages.
Raw records include site and instrumentation changes. The [data notice](../../Assets/Content/NOTICE.txt)
records both CC BY 4.0 sources. Run `python tools/kestrel-climate/build_normals.py --check`
from the repository root to verify the table and regenerate the observational diagnostics.

The 1961–1990 monthly temperature means differ from the 1991–2020 means by 0.13–1.58 °C
at Zell am See and 0.05–2.09 °C at Schmittenhöhe, with the older values cooler throughout.
The October–April statistics use winters with at least 200 observations for the field measured.

| Observation | Zell am See, old / modern | Schmittenhöhe, old / modern |
|---|---:|---:|
| Cold-day precipitation mean, mm SWE | 99.1 / 68.9 | 544.5 / 406.9 |
| Cold-day precipitation SD, mm SWE | 54.5 / 38.1 | 181.4 / 137.4 |
| Winters with enough cold-day precipitation data | 28 / 29 | 25 / 26 |
| Fresh snowfall mean, cm | 195.6 / 229.8 | 727.3 / 607.2 |
| Fresh snowfall SD, cm | 77.8 / 102.2 | 215.5 / 119.2 |
| Winters with enough fresh snowfall data | 8 / 27 | 23 / 14 |

Cold-day precipitation sums the water measured on days with a mean temperature of −1 °C or
lower. It proxies snowfall water equivalent. Fresh snow depth has narrower coverage and uses
different units. Compare relative seasonal spread without assuming a snow density. The model
uses the historical baseline for the 1950 start and generates its own storms and seasons.
The day-by-day measurements of both stations are a second weather source that no game uses yet
([measured winters](weather-history.md)).

## Gameplay and presentation

At each simulated midnight, the clock listener supplies eleven draws from `Kestrel.Weather`.
The starting day and each May 1 set the temperature and precipitation anomalies for the climate
year. The precipitation anomaly ranges from −48% to +48%. The daily temperature streams have
56% persistence. Both station tables fit daily and monthly temperature variance, wet temperature
contrasts and the observed concentration of precipitation on cold versus warm days. The two
stations share fronts. Their temperatures can diverge or invert. Dry and wet wind roses come
from the summit station. The direction persists with a 65% chance while its wet status holds and
25% when that status changes. Gust factors inferred from concurrent mean and gust readings are
4.116 at Zell am See and 2.630 at Schmittenhöhe. Local gust estimates remain at least as large
as the sustained wind.

`Weather::Sample` returns daily temperature, water equivalent, wind, gust, humidity and cloud.
Temperature and wind use the two altitude anchors. For precipitation the game
extends the engine's summit plateau up to 2,317 m using the paired station
ratio in the [snowpack experiment](snowpack-evidence.md). Hourly bins, daily
samples, visible precipitation and the snow grid use the same gradient. A static 65 × 65 grid samples
the authored CPU heightfield on first use and supplies aspect, cold pooling and ridge exposure. Aspect
uses a 120 m radius. The cold-pool and ridge index compare terrain elevations 450 m away, with
160 m of relief saturating the adjustment. The terrain pins its authored origin at world start.
The grid uses those absolute coordinates across floating-origin shifts, and the cloud bounds
refresh when the live origin moves. The world keeps its normals and baked grid in its weather
save block, together with the day, seasonal anomalies and wind. The digest includes the
map frame, climate inputs, grid fingerprint and midnight state. Starting a new world reloads
the inputs and bakes the current terrain.

`Weather::AtHour` adds a 06:00 minimum and 15:00 maximum in local solar time, a cloud-attenuated
solar estimate from the ephemeris, and the precipitation window stored at midnight. The hourly
bins conserve daily water and average to the daily temperature. The public state view reports
the fixed valley reference at 836 m, with a wet probability and an approximate central 80%
interval for tomorrow's regional daily mean. Hourly queries and forecasts consume no draws.
The existing HUD weather indicator reads the valley conditions and tomorrow's forecast. It
only shows a snow depth when one is available from the active resort view.

The Play camera selects precipitation at the terrain under its center ray. The camera can show
rain at the valley and snow at the summit on the same simulated day. The local precipitation
preset also changes cloud and fog appearance. Solar time, the geographic frame, the regional
wind provided to physics and the valley forecast stay fixed while orbiting on that day. The
[snowpack](../gameplay/snowpack.md) uses the same hourly weather, sharing the solar direction
and temperature wave across cells. [Lifts](../gameplay/lifts.md#wind) slow and stop for the
day's gusts, which they let grow and drop over the hours (#1864); the weather shown stays the day's. At every speed the sun shows the
calendar's own solar hour, except while it catches up after an as-fast-as-possible advance, and
the sky and its ambient light change without steps
([simulation clock](simulation-clock.md#presentation)).

`Weather::WindAt` is the one place to read the simulated wind at a point: direction, sustained speed
and the day's gust, with altitude, exposure and aspect applied. The [wind that stops a lift](../gameplay/lifts.md#wind)
(#1864) is the same sample along the lift's line, which the placing tool also takes for days of other winters. The wind that is drawn is the valley floor's: it drives the one
[wind field](../../../../docs/guides/wind-field.md) the trees, the snow and the lifts' cables and chairs move in,
and its gusts peak at that day's gust. The drawn wind does not grow with altitude, so a lift held at
the summit can stand above trees that move less than its own wind would move them.

The strategy camera enters the cloud deck about 2 km from the valley and flies above it up to
17 km. `KestrelStart.olo` sets `CloudGroundFade: 1.0` (#2151), so the clouds between the camera
and the ground fade over the last 55 m below the deck (5% of its height) and are gone when the camera reaches it. The mountain, the buildings and the
map overlays stay visible at every distance. Clouds beyond the edge of the terrain stay, a view
from below the deck does not change, and the deck still shades the ground. The setting is
presentation only: saves do not carry it, and a loaded save takes the scene's value.

The strategy camera has no lens that gets wet: `KestrelStart.olo`, `KestrelShell.olo` and
`KestrelStress.olo` switch the flakes and streaks across the picture off, and a change from rain to
snow keeps them off (#2204). The same scenes keep the snow falling down the picture (`FallsDownTheScreen`, #2308): from a
camera that looks steeply down, pulls back, zooms out or tilts, no flake climbs. Flakes go along with the camera, and up to
3 m/s of its way leads past them. `KestrelSnowfallVisualEvidenceTest.cpp` follows every flake by its position and looks
for it in the picture too.

Snowfall has three strengths to the eye (#2308), by the water that falls in a day where the camera looks. Below about 6 mm
there are a few flakes. Around 11 mm it snows steadily. From about 20 mm it is a storm: larger near flakes, blurred snow
blown past in the middle distance, and haze that closes in with the distance. The far mountains are almost gone; a lift, its
piste and its guests stay readable from 300 m. Wind alone does not make a storm. Weaker snowfall keeps the scene's own haze. `KestrelStart.olo` and `KestrelShell.olo` set it (`StormFlakeSize`, `StormVeil`, `StormHaze`),
and it changes nothing but the picture. `OLO_KESTREL_STORMS=gl` or `vulkan` makes a film strip of each strength.

The mountains shade the valley at their true size. Around midwinter the
base lies in their shadow for much of the day, so its snow is evenly dark then.

## Verification

`KestrelClimateNormals.StationTemperaturePrecipitationAndSnowVariabilityMatchObservations`
compares 360 sampled seasons to the station observations and prints the three-point January
gradient. Its limits are 0.5 °C for monthly means, 15% for daily SD, 25% for monthly-mean SD, 30%
for seasonal snowfall means and SD, 12% for precipitation means and 5% for wind means. It checks
December–February inversions within eight percentage points of the measured fraction and
compares modeled and observed fresh-snow relative spread within 0.20.

`KestrelCloudFadeVisualEvidence` captures the resort from 0.5 to 17 km in clear, overcast and
snowing weather, with and without the fade. Run it with `OLO_KESTREL_CLOUD_FADE_VISUAL=gl` or
`vulkan` in its own process.

`KestrelClearPictureVisualEvidence` captures 3840 × 2160 pictures of the forest near the first lift
from strategy distance, 50 m and 10 m, clear and snowing, on every preset. It also films the trees
from 60 m to past their view distance and follows the shade at the lift's top through a January day. Run it with
`OLO_KESTREL_CLEAR_PICTURE_VISUAL=gl` or `vulkan` in its own process.

The weather scene tests cover speed and advance invariance, save/load, the map frame and a
pinned terrain sample. `ClimateTest` verifies the hourly mass balance and forecast behavior.
The [CP0 weather fixture](../../Fixtures/cp0-weather.json) holds the fixture inputs only. The
per-season snowfall and average temperature for valley and summit come from the generated report
`cp0-weather-30.json`, written by the 30-seed batch in
[Slice Valley weather](headless-fixture.md#slice-valley-weather). The runtime package carries
the [content notice](../../Assets/Content/NOTICE.txt) alongside its assets.
