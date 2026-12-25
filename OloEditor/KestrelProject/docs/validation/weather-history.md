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
| **Zell am See, 766 m** | 72 | 12.6 | 10.2 | −19% | 7.0 | 5.3 | 0.70 | 30 / 25 |
| 1950–1959 | 10 | 14.3 | 13.6 | −5% | 6.0 | 1.5 | 0.97 | 43 / 34 |
| 1960–1969 | 10 | 13.0 | 15.5 | +19% | 6.1 | 3.8 | 0.89 | 33 / 44 |
| 1970–1983 | 13 | 11.0 | 14.2 | +29% | 7.6 | 5.6 | 0.82 | 25 / 36 |
| 1984–1999 | 16 | 15.5 | 7.7 | −50% | 8.8 | 8.0 | 0.76 | 37 / 17 |
| 2000–2012 | 11 | 14.1 | 6.7 | −52% | 9.2 | 8.7 | 0.76 | 28 / 18 |
| 2013–2025 | 12 | 7.4 | 5.2 | −30% | 3.6 | 2.9 | 0.90 | 13 / 8 |
| **Schmittenhöhe, 1,964 m** | 52 | 108.2 | 90.6 | −16% | 43.4 | 34.9 | 0.67 | 155 / 128 |
| 1950–1959 | 10 | 128.5 | 73.3 | −43% | 62.2 | 55.2 | 0.78 | 157 / 128 |
| 1960–1969 | 10 | 123.0 | 99.6 | −19% | 45.2 | 27.9 | 0.63 | 158 / 139 |
| 1970–1983 | 11 | 108.2 | 136.9 | +27% | 41.0 | 33.4 | 0.95 | 160 / 151 |
| 1984–1999 | 16 | 95.4 | 74.0 | −22% | 37.6 | 32.0 | 0.82 | 151 / 108 |
| 2000–2012 | 5 | 79.2 | 58.9 | −26% | 25.8 | 21.2 | 0.41 | 142 / 123 |

**In short:** rich and poor winters come out in roughly their real order. The snow is about a sixth
too shallow at both heights over the whole record. Single decades are off by up to half, and single
winters by more: 1989/90 on Schmittenhöhe had 63 cm and gets 11, 1974/75 had 197 and gets 252.

### Where it is off, and why

1. **The mountain's gauge.** The error on Schmittenhöhe follows the jump in catch described
   above: too little snow in the 1950s, too much in the 1970s. Depth gained on cold wet days
   (≤ −3 °C, ≥ 5 mm) confirms it: 1.3 cm per millimetre of gauge water in the 1950s, 0.8 in the
   1970s. The game's constant catch correction cannot follow that. Without it the bias would be
   −39% (66.0 cm against 108.2 cm).
2. **The valley sits at 0 °C.** Its winter mean is −0.2 °C in the 1950s and 1.7 °C in 1984–2025.
   Lowering the valley readings by 0.5 °C raises the simulated snow of 1984–1999 by 42% (from
   7.7 to 11.0 cm). The measured depth is 15.5 cm, so half a degree closes less than half of the
   gap: the change of site explains a part of the error, not all of it.
3. **Wet days near freezing.** On days with 5 mm or more and a mean of 0 to 1 °C (196 days) the
   valley gained 0.30 cm per millimetre, and the simulation 0.03. The game gives a wet, overcast
   day the same temperature range as a clear one, so its afternoon rains and melts.
4. **Fresh snow settles too fast.** A cold storm day (≤ −3 °C, 11 to 15 mm, 234 days) raised the
   measured depth on the mountain by 10 to 20 cm (median 10.0) and the simulated one by 3.1 to
   9.9 cm (median 5.8). On the cold dry day after it (36 days), the simulated snow settled by
   1.6 to 3.0 cm (median 2.5) while the measured depth had a median change of 0.0 cm
   (interquartile range −5.0 to 0.0 cm).

Nothing was tuned here. Points 3 and 4 are properties of the model and can be improved for every
weather source. Points 1 and 2 are properties of the record: a historical mode can only repair them by
correcting the readings against neighbouring stations, and that would be a choice to write down.

## Before a game may use it

- **Save:** the mode, and the source's name in the save and digest. A save that loses its
  mode would carry on with generated weather.
- **Packaging:** the game build copies a loose file only when a scene names its path. Give the weather component
  that path. Then add the daily record to the wording of the *Daily climate calibration* credit.
- **Trend:** the climate that fills gaps is that of 1961–1990. The years after 2025 would turn colder again.
