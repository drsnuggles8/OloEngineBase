# Measured winters of the start valley

Read the real weather of 1950–2025 with `Weather::WeatherHistory`, and use it for a day through
`Weather::HistorySource`. This is the first part of #2184: data, import, comparison and reader.
**No game uses it yet.** The choice at the start of a game, its place in the save and the packaging
are the second part.

## Source and licence

| | |
|---|---|
| Data | GeoSphere Austria, *Stationsdaten-v2 (1 d)*, [doi.org/10.60669/gs6w-jd70](https://doi.org/10.60669/gs6w-jd70) |
| Licence | [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/legalcode.en), stated on the dataset page and on the interface's [licence page](https://dataset.api.hub.geosphere.at/v1/docs/user-guide/license.html) |
| What it asks for | Name GeoSphere Austria, link the data and the licence, say what was changed. Selling a game with the data is allowed. The game's own terms may not forbid others to use this data. |
| Attribution line | "Datenquelle: GeoSphere Austria - https://data.hub.geosphere.at", from the [legal page](https://data.hub.geosphere.at/legal), which also excludes criminal, discriminatory and similar uses |
| Period | 1 January 1950 to 31 December 2025, 27,759 days. Both stations have data from before 1950. |
| Read | 23 December 2026 |

The [content notice](../../Assets/Content/NOTICE.txt) and the licence register carry the entry.
This is the source and licence the climate table already uses ([D-11](../gameplay/snow-and-weather.md#d-11)).

Two other sources were looked at. HISTALP is monthly and its terms name no licence. The daily
snow depths of the Austrian Hydrographic Service (eHYD) are published without terms that could be
read, so nothing of either is used.

## Stations and gaps

Zell am See (archive ID 113, 766 m) and Schmittenhöhe (ID 85, 1,964 m) are the two stations the
climate table was fitted to, 5 km apart. Percent of days measured:

| Station | Measurement | 1950s | 1960s | 1970s | 1980s | 1990s | 2000s | 2010s | 2020s |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Zell am See | temperature | 100 | 100 | 100 | 94 | 100 | 100 | 100 | 100 |
| Zell am See | precipitation | 100 | 100 | 100 | 95 | 100 | 100 | 100 | 100 |
| Zell am See | mean wind | 100 | 99 | 100 | 94 | 100 | 100 | 95 | 99 |
| Zell am See | strongest gust | 0 | 0 | 0 | 54 | 100 | 100 | 95 | 99 |
| Zell am See | snow depth | 100 | 100 | 100 | 95 | 100 | 100 | 84 | 100 |
| Zell am See | humidity | 100 | 100 | 100 | 94 | 100 | 100 | 100 | 100 |
| Zell am See | cloud | 100 | 99 | 100 | 94 | 100 | 99 | 84 | 99 |
| Schmittenhöhe | temperature | 100 | 98 | 100 | 85 | 100 | 100 | 91 | 100 |
| Schmittenhöhe | precipitation | 100 | 100 | 100 | 85 | 97 | 100 | 90 | 95 |
| Schmittenhöhe | mean wind | 100 | 100 | 96 | 83 | 98 | 97 | 91 | 100 |
| Schmittenhöhe | strongest gust | 0 | 0 | 0 | 60 | 97 | 95 | 91 | 100 |
| Schmittenhöhe | snow depth | 100 | 100 | 100 | 81 | 100 | 77 | 2 | 0 |
| Schmittenhöhe | humidity | 98 | 99 | 100 | 85 | 100 | 99 | 95 | 100 |
| Schmittenhöhe | cloud | 100 | 99 | 100 | 27 | 1 | 0 | 0 | 0 |
| Schmittenhöhe | wind direction | 86 | 90 | 81 | 79 | 97 | 95 | 90 | 99 |

The long gaps in temperature and precipitation are January to July 1984 in the valley, and April
1982 to September 1983 and May 2011 to April 2012 on the mountain. Calm days have no wind
direction. `build_history.py --check --coverage` prints this table and every gap of two weeks or more.

**The stations themselves changed**, and the file does not correct for it:

- The valley record before July 1984 comes from an earlier site the archive does not describe.
  Against Rauris, 19 km away, the winters of 1984–2012 read about 0.7 °C warmer than those before
  (Rauris itself moved in 1989).
- The gauge on Schmittenhöhe caught much more in the 1970s than before or after. Its winter
  precipitation was 1.2 times the valley's in the 1950s, 2.1 times in the 1970s and 1.3 times in
  1984–1993. Set against Rauris, Mooserboden and Sonnblick it
  rises in the 1970s too.
- The mean wind on Schmittenhöhe is 2.2 to 2.6 m/s before 1980 and about 4 m/s after 1984.

## Import

    python tools/kestrel-climate/build_history.py             # write the file
    python tools/kestrel-climate/build_history.py --check     # compare instead of writing

The script fetches the raw responses once into `%LOCALAPPDATA%/kestrel-climate` (or `~/.cache`),
outside the repository, and packs them into
`Assets/Content/SliceValleyHistory.bin` (722 kB). Two fetches gave the same bytes.
GeoSphere corrects old values now and then, so a later fetch may differ.

A value nobody measured is **marked in the file and not filled there**. The game fills it from its
climate model when it opens the day, so the model exists only once. Its layout is at the top of
the script and in `KestrelWeatherHistory.cpp`. A damaged file, another version or an impossible
value is refused with a reason.

## Reader

Both sources answer `DaySource::OpenDay` and take the same eleven draws. `ClimateSource` is the
generated weather every world has today. `HistorySource`:

- keeps every measured value of the date;
- draws the missing ones with `Climate::CompleteDay`, given what was measured: rain in the valley
  makes rain on the mountain likely, and a cold day before a gap makes the gap start cold;
- returns what was measured beside the day (`OpenedDay::Measured`). An empty value there came
  from the climate. After 2025 every value does;
- **leaves the forecast ignorant.** The forecast is worked out from today and the climate. The
  day carries no seasonal anomaly, so not even "this will be a rich winter" can leak.

The archive's day of precipitation runs from 06 UTC to 06 UTC the next morning, about 07:00 here.
The game puts it into its calendar day. The hour and length of a storm and the daily temperature
range are still the model's.

## Simulated against measured snow depth

`KestrelWeatherHistory.SimulatedSnowDepthFollowsTheMeasuredWinters` runs the game's snow column
on level ground at both station heights through the whole record, without skiers or drift, and reads
it when the observer read, after 06:00. A winter is November to April. It counts when at least 165
days have a measured depth and 172 have measured temperature and precipitation. Set
`OLO_KESTREL_SNOW_HISTORY=1` to print every winter and the error breakdown below.

| Mean depth, cm | Winters | Measured | Simulated | Error | A day is off by | A winter is off by | Correlation of winters | Days with 30 cm, measured / simulated |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| **Zell am See, 766 m** | 72 | 12.6 | 15.1 | +20% | 8.0 | 6.0 | 0.68 | 30 / 40 |
| 1950–1959 | 10 | 14.3 | 18.3 | +28% | 7.5 | 4.0 | 0.97 | 43 / 54 |
| 1960–1969 | 10 | 13.0 | 19.8 | +52% | 8.9 | 7.1 | 0.85 | 33 / 58 |
| 1970–1983 | 13 | 11.0 | 21.4 | +95% | 12.5 | 11.0 | 0.70 | 25 / 57 |
| 1984–1999 | 16 | 15.5 | 12.7 | −18% | 7.4 | 5.0 | 0.81 | 37 / 32 |
| 2000–2012 | 11 | 14.1 | 11.5 | −18% | 8.3 | 6.4 | 0.70 | 28 / 26 |
| 2013–2025 | 12 | 7.4 | 8.2 | +10% | 3.6 | 2.6 | 0.92 | 13 / 17 |
| **Schmittenhöhe, 1,964 m** | 52 | 108.2 | 103.8 | −4% | 41.6 | 33.0 | 0.68 | 155 / 137 |
| 1950–1959 | 10 | 128.5 | 83.4 | −35% | 54.9 | 45.1 | 0.85 | 157 / 140 |
| 1960–1969 | 10 | 123.0 | 110.9 | −10% | 41.5 | 26.7 | 0.66 | 158 / 142 |
| 1970–1983 | 11 | 108.2 | 151.0 | +40% | 50.8 | 46.3 | 0.96 | 160 / 154 |
| 1984–1999 | 16 | 95.4 | 88.8 | −7% | 33.4 | 26.7 | 0.84 | 151 / 122 |
| 2000–2012 | 5 | 79.2 | 74.1 | −6% | 21.4 | 12.1 | 0.66 | 142 / 132 |

**In short:** rich and poor winters come out in roughly their real order. The mountain is right on average, the valley a
fifth too deep. Single decades are off by up to a third on the mountain and single winters by more: 1989/90 on
Schmittenhöhe had 63 cm and gets 15, 1974/75 had 197 and gets 283.

### What was wrong until 2027, and what is left

The owner's pistes opened in January for want of snow, so the record was searched for where the snow goes (2027-01-01).
Before, the two stations came out 19% and 16% too shallow. The days with new snow were never the cause: the weather a game
draws has the right number of them in every month.

| | Measured | Before | Now |
|---|---|---|---|
| Water that falls as snow at a daily mean of 0 to 1 °C, valley / mountain | 66% / 84% | 50% | about 60% |
| The same at 1 to 2 °C | 52% / 80% | 31 to 37% | 50% |
| Melt in three dry days of October to December at 1,964 m, daily mean 2 to 4 / 4 to 6 °C | at most 5 / 15 mm | 19 / 39 mm | 13 / 32 mm |
| Depth gained in a cold storm of 11 to 15 mm, median | 10.0 cm | 5.8 cm | 7.0 cm |

So the limit between rain and snow moved from −1…2 °C to 0…3 °C, warm air melts 100 g/m² an hour for each degree instead of 120,
and dry snow settles three times as slowly. The melt of the sun stayed. More sun and even less warmth fits level ground as well,
but on a sunny slope it opened the owner's runs later than before.

Middle depth in cm. Enzingerboden (ID 15300, 1,480 m) is the station nearest to the pistes in height. Its February is the
only month the model was ever compared with before. It is measured in 1961–1990, the years the climate stands for, and
simulated with the climate's own weather:

| | 15 Nov | 1 Dec | 15 Dec | 15 Jan | 15 Feb | 15 Mar | 15 Apr |
|---|---:|---:|---:|---:|---:|---:|---:|
| Enzingerboden, measured | 14 | 30 | 40 | 49 | 74 | 80 | 45 |
| before | 3 | 5 | 16 | 43 | 67 | 76 | 58 |
| now | 4 | 8 | 22 | 52 | 79 | 91 | 76 |
| Schmittenhöhe, measured | 19 | 40 | 60 | 101 | 155 | 163 | 115 |
| before | 8 | 21 | 31 | 66 | 107 | 128 | 123 |
| now | 12 | 25 | 35 | 79 | 120 | 149 | 157 |

**November and December are still too poor, and April too rich.** Why is not known. Less melt alone does not repair it:
with half of it the valley gets almost twice its snow. The last snow on the mountain lies until 23 June, measured
10 June. These two tables besides the rain and storm rows come from a port of the snow column outside the
repository, which gives the same winter means as the game to 3%.

What else is off:

1. **The mountain's gauge.** The error on Schmittenhöhe follows the jump in catch described
   above: too little snow in the 1950s, too much in the 1970s. Depth gained on cold wet days
   (≤ −3 °C, ≥ 5 mm) confirms it: 1.3 cm per millimetre of gauge water in the 1950s, 0.8 in the
   1970s. The game's constant catch correction cannot follow that. Without it the bias would be
   −30% (75.8 cm against 108.2 cm).
2. **The valley sits at 0 °C.** Its winter mean is −0.2 °C in the 1950s and 1.7 °C in 1984–2025.
   Lowering the valley readings by 0.5 °C raises the simulated snow of 1984–1999 by 32% (from
   12.7 to 16.8 cm; measured 15.5). So the change of site explains why the valley is too white before 1984 and too bare after.
3. **Wet days near freezing in the valley.** On days with 5 mm or more and a mean of 0 to 1 °C (196 days) it
   gained 0.30 cm per millimetre, and the simulation 0.06. The daily range of the temperature, which the game does not
   lower on a wet day, is not the reason on the mountain: there a wet day swings 0.99 times as much as the average.
4. **Fresh snow settles on the second day.** On the cold dry day after a storm (36 days) the simulated snow settled by
   2.9 to 5.2 cm (median 3.7) while the measured depth had a median change of 0.0 cm (interquartile range −5.0 to 0.0 cm).

Points 1 and 2 are properties of the record: a historical mode can only repair them by
correcting the readings against neighbouring stations, and that would be a choice to write down.

`WaterFallsAsSnowWhereTheObserversSawSnow` and `MildAutumnDaysMeltNoMoreThanTheStationLost` hold the two causes in place.

### The owner's resort

His autosave of September 1952, run on for four winters with nobody building, making snow or topping up. The day the middle
one of his runs holds 20 cm of packed snow at its thinnest place:

| Winter | Before | Now |
|---|---|---|
| 1952/53 | 12 January | 1 January |
| 1953/54 | 13 December | 13 December |
| 1954/55 | 15 December | 14 December |
| 1955/56 | 8 January | 23 December |

In no winter was it one thin place: all places of a run were within 3 cm of each other. There was too little snow.

## Before a game may use it

- **Save:** the mode, and the source's name in the save and digest. A save that loses its
  mode would carry on with generated weather.
- **Packaging:** the game build copies a loose file only when a scene names its path. Give the weather component
  that path. Then add the daily record to the wording of the *Daily climate calibration* credit.
- **Trend:** the climate that fills gaps is that of 1961–1990. The years after 2025 would turn colder again.
