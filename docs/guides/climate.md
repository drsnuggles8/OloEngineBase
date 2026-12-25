# Regional climate model

Use `OloEngine::Climate` to generate one regional weather sample per simulated day. The caller
owns the calendar, the random stream, the previous sample and the choice of climate-year boundary.
Validate the two station tables with `AreValid`. Pass the actual length of the requested calendar
month, including leap days, and use zero-based month indices.

| Input | Unit or meaning |
|---|---|
| Station altitude | Metres above sea level |
| Mean, mean minimum and mean maximum temperature | °C. Min and max are means of daily extrema |
| Precipitation | mm of liquid-water equivalent per calendar month |
| Wet days | Number of days with measurable precipitation per calendar month |
| Wind and gust factor | Mean wind in m/s and mean gust divided by mean wind |
| Relative humidity | Fraction from 0 to 1 |
| Temperature amplitudes | °C of daily innovation, seasonal offset and wet-day and amount contrasts |
| Shared summit temperature weight | Coefficient `w` from 0 to 1, not a blend fraction: the summit anomaly is `w` × the common anomaly + `sqrt(1 - w²)` × its independent anomaly, so the two coefficients do not sum to one (`w = 0.6` gives 0.6 and 0.8) |

`GenerateDay` consumes a packet of eleven uniforms on [0, 1) supplied at midnight. The two
regional temperature streams retain 56% of yesterday's anomaly. A third temperature term and a
precipitation multiplier persist for the climate year. Within a calendar month, each station
persists its wet or dry state with 25% probability and otherwise draws from the monthly wet-day
frequency. Both stations compare the same roll. Amount and wind multipliers are skewed toward
lower values. Calibrated cold and warm scales adjust how much water falls in each phase.
The wind sector tends to persist and uses different wind
roses for wet and dry fronts. The gust estimate is at least the mean wind.

`CompleteDay` opens a day from measurements instead. Pass an `Observation` with the values a
station reported; an empty one was not measured. Measured values stay as they are, and the model draws
the rest around them from the same packet of uniforms. The returned day has no seasonal anomaly,
so `ForecastNextDay` learns nothing about how the measured season continues. Check that the
measurements are finite before the call.

`SampleLocal` interpolates station conditions by altitude. Temperature extrapolates up to half
a station separation beyond either station. Wind, precipitation and humidity stay within the
station range before local terrain effects. A cold-pool index cools terrain most under clear
skies. Windward slopes and exposed ridges increase local wind. Pass a world-space wind vector
and a local `Microclimate` to apply those effects. A wind sector describes the direction of air
travel, with north along the second coordinate before the caller applies its map frame.

`AtHour` adds a mean-preserving diurnal curve and a precipitation window. Sum the 24 hourly
bins to recover the daily liquid-water total. The ephemeris and surface aspect determine
incident solar radiation, which the cloud fraction attenuates. The hourly API uses the supplied
day and draws no random numbers. `Kind` classifies wet samples as snow at or below −1 °C,
sleet above −1 °C and below 2 °C, and rain at or above 2 °C.

`ForecastNextDay` takes the normals and month length for tomorrow's date and the current sample. It returns
a wet-day probability and an approximate central 80% interval for the regional daily mean.
It evaluates the previous day and calendar inputs without drawing or storing tomorrow's weather.

`SetPresentationTarget` maps a local sample to the weather director's cloud, wind, precipitation
and sunlight targets. It retargets the current blend when the preset changes and preserves the
blend for identical targets. Integrate gameplay accumulation from the hourly precipitation and
phase. The director's transition uses frame time for presentation.
