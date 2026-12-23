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
`OLO_KESTREL_SNOW_HISTORY=1` to print every winter.

> **Provisional numbers.** They come from a Python replica of the game's column, written before
> this branch could be built. The first run of the test replaces them.

| Mean depth, cm | Winters | Measured | Simulated | Error | A day is off by | A winter is off by | Correlation of winters | Days with 30 cm, measured / simulated |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| **Zell am See, 766 m** | 72 | 12.6 | 10.4 | −18% | 7.0 | 5.4 | 0.69 | 30 / 26 |
| 1950–1959 | 10 | 14.3 | 13.6 | −5% | 5.8 | 1.5 | 0.96 | 43 / 36 |
| 1960–1969 | 10 | 13.0 | 15.8 | +21% | 6.4 | 4.2 | 0.90 | 33 / 48 |
| 1970–1983 | 13 | 11.0 | 14.3 | +30% | 7.3 | 5.2 | 0.83 | 25 / 35 |
| 1984–1999 | 16 | 15.5 | 8.0 | −49% | 8.7 | 8.0 | 0.75 | 37 / 16 |
| 2000–2012 | 11 | 14.1 | 6.9 | −51% | 9.3 | 8.8 | 0.72 | 28 / 19 |
| 2013–2025 | 12 | 7.4 | 5.2 | −30% | 4.0 | 3.2 | 0.82 | 13 / 6 |
| **Schmittenhöhe, 1,964 m** | 52 | 108.2 | 89.8 | −17% | 43.6 | 35.3 | 0.67 | 155 / 129 |
| 1950–1959 | 10 | 128.5 | 73.0 | −43% | 62.5 | 55.5 | 0.78 | 157 / 130 |
| 1960–1969 | 10 | 123.0 | 99.3 | −19% | 46.4 | 30.4 | 0.60 | 158 / 138 |
| 1970–1983 | 11 | 108.2 | 134.8 | +25% | 39.8 | 31.3 | 0.95 | 160 / 150 |
| 1984–1999 | 16 | 95.4 | 72.9 | −24% | 38.1 | 33.0 | 0.81 | 151 / 110 |
| 2000–2012 | 5 | 79.2 | 59.2 | −25% | 25.7 | 21.1 | 0.52 | 142 / 121 |

**In short:** rich and poor winters come out in roughly their real order. The snow is about a sixth
too shallow at both heights over the whole record. Single decades are off by up to half, and single
winters by more: 1989/90 on Schmittenhöhe had 63 cm and gets 11, 1974/75 had 196 and gets 251.

### Where it is off, and why

1. **The mountain's gauge.** The error on Schmittenhöhe follows the jump in catch described
   above: too little snow in the 1950s, too much in the 1970s. Fresh snow measured on cold days
   confirms it: 1.7 cm per millimetre of gauge water in the 1950s, 0.9 in the 1970s. The game's
   constant catch correction cannot follow that. Without it the bias would be −40%.
2. **The valley sits at 0 °C.** Its winter mean is −0.2 °C in the 1950s and 1.1 °C after 1984.
   Lowering the readings by 0.5 °C raises the simulated snow of 1984–1999 by 45%, so the
   change of site alone moves the result from one side to the other.
3. **Wet days near freezing.** On days with 5 mm or more and a mean of 0 to 1 °C the valley gained about
   0.3 cm per millimetre, and the simulation 0.02. The game gives a wet, overcast day the same
   temperature range as a clear one, so its afternoon rains and melts.
4. **Fresh snow settles too fast.** A cold storm day of 11 to 15 mm raised the measured depth on
   the mountain by 11 to 15 cm and the simulated one by 6 to 8. On the cold dry days after it the
   measured snow sank 2 to 4 cm a day and the simulated snow did not move.

Nothing was tuned here. Points 3 and 4 are properties of the model and can be improved for every
weather source. Points 1 and 2 are properties of the record: a historical mode can only repair them by
correcting the readings against neighbouring stations, and that would be a choice to write down.

## Before a game may use it

- **Save:** the mode, and the source's name in the save and digest. A save that loses its
  mode would carry on with generated weather.
- **Packaging:** the game build copies a loose file only when a scene names its path. Give the weather component
  that path. Then add the daily record to the wording of the *Daily climate calibration* credit.
- **Trend:** the climate that fills gaps is that of 1961–1990. The years after 2025 would turn colder again.
