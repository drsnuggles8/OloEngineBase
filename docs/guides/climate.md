# Daily climate model

Use `OloEngine::Climate` to turn monthly station normals into one sample per simulated day. The
caller owns the calendar, the random stream and the storage for the previous sample. Validate the
input with `AreValid` and supply the actual number of days in the month, including leap days.

| Input | Unit or meaning |
|---|---|
| Mean, mean minimum and mean maximum temperature | °C. Min and max are means of daily extrema |
| Precipitation | mm of liquid-water equivalent per calendar month |
| Wet days | Number of days with measurable precipitation per calendar month |
| Wind | Mean speed in m/s |
| Relative humidity | Fraction from 0 to 1 |

`GenerateDay` takes six independent uniforms on [0, 1) and a 32-bit spatial seed from the caller.
Call it on each midnight and pass the previous result. The temperature anomaly retains 55% of
yesterday’s anomaly and takes a fresh symmetric perturbation scaled by the month's min–max
spread. Within the month, a wet or dry day has a 25% chance of persisting and otherwise has the
month's baseline chance of precipitation. At a month change the wet chance starts from the new
baseline. The average wet-day amount is the month's precipitation divided by its wet-day count.
The wet-day multiplier is skewed toward lighter amounts and has mean one. One wet front covers the
region. The wind has a right-skewed distribution with occasional strong days and an expected
speed equal to the monthly input. Humidity and cloud cover respond to the front, while the altitude and local temperature
determine its phase. Dry conditions have no precipitation, wet conditions below or at −1 °C have
snow, between −1 and 2 °C have sleet, and at or above 2 °C have rain.

`ForecastNextDay` uses the same conditional wet-day chance and reports the 10th and 90th
percentiles of tomorrow's daily mean temperature at the station. It needs the next day's month
and length and the current sample. It has no random input or stored lookahead.

`SampleLocal` receives horizontal offsets in metres, elevation relative to the station and a lapse
rate in °C/km. Smooth interpolation on a 1 km lattice provides correlated variation in temperature,
humidity and wind speed. Wind speed also increases with elevation. All samples retain the same
regional precipitation amount and wind direction. Wind directions are travel vectors in eight
compass sectors with north along the second coordinate. Rotate the vector if the game's north
differs. Position queries have no RNG input and do not mutate the sample.

`SetPresentationTarget` maps a local sample to the existing weather director's cloud, wind,
precipitation and sunlight targets. It retargets the current blend when the preset values change,
including on consecutive days of the same kind. Repeating an equal target leaves the blend in
progress. Show the visual transition with `WeatherSystem`. Integrate
gameplay accumulation from the daily liquid-water amount, calendar and local phase. The visual
transition's seconds use the engine's frame clock.
