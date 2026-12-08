# Slice Valley weather

The Slice Valley scene authors `KestrelWeatherComponent` to enable daily weather. The clock
delivers the starting day and each midnight to the generator in calendar order, including all
midnights traversed by an advance. The only draws are six uniforms and a spatial seed from
`Kestrel.Weather` in the [RNG domain table](deterministic-core.md#random-number-domains).
The simulated day, station sample, anomaly and spatial seed are saved and digested. Checkpoints
with no weather block still load as worlds without the weather component. The component's first
save block is version 1. Scene YAML authors the lapse rate and starts with no daily sample.

The source is GeoSphere Austria's Zell am See combined station series (station 113, 1991–2020).
The dataset is CC BY 4.0. The game uses these modern observations as a climate proxy for
the 1950 start. See the [attribution and derivation](../../Assets/Content/Climate.NOTICE.txt).
`Climate.olocontent` uses the same loader in the editor, headless server and asset pack.
A new world reads the effective twelve rows on first use and retains them for its run and in
its checkpoints. It also retains an unavailable first lookup across checkpoint restores.
Start a new world to use edited climate data.

## Gameplay and presentation

`Kestrel::Weather::Sample` returns the local mean temperature, precipitation amount, humidity,
wind and cloud at the requested world X/Z in metres and the elevation above sea level. The
terrain's Y origin is 800 m above sea level. The lapse rate defaults to 6.5 °C/km, relative to
the station at 766 m. Terrain queries and weather queries use the same metre scale.

`Kestrel.Weather` publishes zero rows until a scene has weather, then one row at a fixed valley
reference point at 836 m. Columns are `DayStart` (u64, simulated seconds), `Kind` (u32, 0 dry,
1 rain, 2 sleet, 3 snow), `TemperatureC`, `PrecipitationMm`, `RelativeHumidity`,
`WindMetresPerSecond`, `WindDirection` (vec2 in world X/Z, north along −Z), `CloudFraction`, `HasForecast`
(u32), `TomorrowWetProbability`, `TomorrowLowTemperatureC` and `TomorrowHighTemperatureC`.
The forecast uses tomorrow's month and gives an 80% interval for the regional daily mean adjusted
to valley elevation. The interval excludes the local spatial perturbation. Forecasts consume no
draws and do not reveal the next sample.

The existing clock presents the sun at 47.36° N. During Play it reflects the sun and moon
azimuth before applying the authored yaw so the sky follows the same east (+X) and north (−Z)
convention as the valley wind. The weather view and the scene director are
outputs of the daily sample at the valley reference elevation. The scene's rain and snow presets
cap fog opacity so the landscape stays readable over kilometre-scale sight lines.
At speed 5 and maximum-rate advance, the Slice Valley sun and sky show local noon for the
current calendar date. Seasonal sun angles still change. The display eases on and off this
preview at two game hours per real second. The calendar, gameplay weather and clock state view
continue to use the actual simulated time. The cloud deck occupies world Y 1800–2900 m
(2600–3700 m above sea level), with its base 356 m above the summit. The 2.5-second weather
transition keeps openings gradual when the strategy camera zooms into the deck.
Snow accumulation and lift wind thresholds are supplied by their own
systems when implemented. The [engine guide](../../../../docs/guides/climate.md) details the model.

## Verification

`KestrelClimateNormals.ThirtySeededYearsMatchAllTwelveMonthlyNormals` prints the 30-year
comparison for each month and the cost per draw. `KestrelSceneTest` verifies an entire year at
speeds 1 and 5, a multi-day advance, a different winter seed, checkpoints and the altitude
gradient. `KestrelContent.LooseCookedAndHostGiveTheSameFingerprint` generates the same weather
through both asset managers. `ClimateTest.*` verifies the engine rules without KESTREL content.
