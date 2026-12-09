#!/usr/bin/env python3
"""Reproduce the Slice Valley 1961â€“1990 climate content from GeoSphere Austria.

The source is CC BY 4.0. See the content NOTICE.txt for attribution and limits.
Raw responses and calibration diagnostics stay in the git-ignored build tree.
"""

import argparse
import calendar
from collections import defaultdict
from datetime import date
from itertools import accumulate
import json
import math
from pathlib import Path
import random
import statistics
import urllib.parse
import urllib.request


ROOT = Path(__file__).resolve().parents[2]
CONTENT = ROOT / "OloEditor/KestrelProject/Assets/Content/Climate.olocontent"
API = "https://dataset.api.hub.geosphere.at/v1/station/historical/"
MONTH_FIELDS = {
    "MeanTemperatureC": "tl_mittel",
    "MeanMinimumC": "tlmin_mittel",
    "MeanMaximumC": "tlmax_mittel",
    "PrecipitationMm": "rr",
    "WetDays": "tage_rr_01",
    "WindMetresPerSecond": "vv_mittel",
    "RelativeHumidity": "rf_mittel",
}
DAILY_FIELDS = (
    "tl_mittel", "tlmin", "tlmax", "rr", "shneu_manu", "vv_mittel", "ffx", "dd32_ii",
    "tl_mittel_flag", "rr_flag", "shneu_manu_flag", "vv_mittel_flag", "ffx_flag",
)
TEMPERATURE_MEMORY = 0.56


def read_series(cache, name, interval, station, fields, start, end):
    path = cache / f"climate-{name}.json"
    if not path.exists():
        query = urllib.parse.urlencode({
            "station_ids": station,
            "parameters": ",".join(fields),
            "start": f"{start}-01-01",
            "end": f"{end}-12-31",
        })
        with urllib.request.urlopen(f"{API}klima-v2-{interval}?{query}", timeout=60) as response:
            data = response.read()
        path.write_bytes(data)
    series = json.loads(path.read_text(encoding="utf-8-sig"))
    properties = series["features"][0]["properties"]
    if str(properties["station"]) != str(station):
        raise ValueError(f"{path}: response does not identify station {station}")
    columns = {field: properties["parameters"][field]["data"] for field in fields}
    for index, timestamp in enumerate(series["timestamps"]):
        day = date.fromisoformat(timestamp[:10])
        if start <= day.year <= end:
            yield day, {field: column[index] for field, column in columns.items()}


def variance_fraction(days):
    """Variance of a monthly mean divided by the daily variance of a stationary AR(1)."""
    autocovariances = sum((days - lag) * TEMPERATURE_MEMORY ** lag for lag in range(1, days))
    return (days + 2 * autocovariances) / days**2


def monthly_values(months, daily, month):
    old = [row for day, row in months if day.month == month and day.year <= 1990]
    modern = [row for day, row in months if day.month == month and day.year >= 1991]
    values = {}
    coverage = {}
    for label, field in MONTH_FIELDS.items():
        measurements = [row[field] for row in old if row[field] is not None]
        if len(measurements) < 24:
            raise ValueError(f"{field} in month {month}: {len(measurements)} valid years")
        coverage[label] = len(measurements)
        values[label] = statistics.mean(measurements)
    values["RelativeHumidity"] /= 100

    paired = [(row["tl_mittel"], row["rr"]) for day, row in daily.items()
              if day.month == month and row["tl_mittel"] is not None and row["rr"] is not None]
    wet = [(temperature, rain) for temperature, rain in paired if rain > 0]
    dry = [temperature for temperature, rain in paired if rain <= 0]
    wet_mean = statistics.mean(temperature for temperature, _ in wet)
    weighted_mean = sum(temperature * rain for temperature, rain in wet) / sum(rain for _, rain in wet)
    values["WetTemperatureContrastC"] = wet_mean - statistics.mean(dry)
    # E[(0.25 + 2.25*UÂ²)(U - 0.5)] = 0.1875 for the model's amount multiplier.
    values["AmountTemperatureContrastC"] = (weighted_mean - wet_mean) / 0.1875

    daily_t = [row["tl_mittel"] for d, row in daily.items() if d.month == month and row["tl_mittel"] is not None]
    monthly_t = [row["tl_mittel"] for row in old if row["tl_mittel"] is not None]
    daily_sd = statistics.stdev(daily_t)
    monthly_sd = statistics.stdev(monthly_t)
    ratio = variance_fraction(calendar.monthrange(1961, month)[1])
    chance = min(1.0, values["WetDays"] / calendar.monthrange(1961, month)[1])
    wet_variance = chance * (1 - chance) * values["WetTemperatureContrastC"] ** 2
    amount_variance = chance * values["AmountTemperatureContrastC"] ** 2 / 12
    weather_variance = wet_variance + amount_variance
    monthly_weather_variance = wet_variance * (1 + 0.25) / (1 - 0.25) / calendar.monthrange(1961, month)[1]
    monthly_weather_variance += amount_variance / calendar.monthrange(1961, month)[1]
    latent_variance = daily_sd ** 2 - weather_variance
    seasonal_variance = max(0, (monthly_sd ** 2 - monthly_weather_variance - latent_variance * ratio) / (1 - ratio))
    values["DailyTemperatureAmplitudeC"] = math.sqrt(
        3 * (latent_variance - seasonal_variance) * (1 - TEMPERATURE_MEMORY ** 2)
    )
    values["SeasonalTemperatureAmplitudeC"] = math.sqrt(3 * seasonal_variance)
    modern_mean = statistics.mean(row["tl_mittel"] for row in modern if row["tl_mittel"] is not None)
    return values, {
        "daily_sd": round(daily_sd, 3), "monthly_sd": round(monthly_sd, 3),
        "modern_minus_baseline_c": round(modern_mean - values["MeanTemperatureC"], 3),
        "monthly_coverage": coverage,
        "cold_precipitation_fraction": sum(rain for temperature, rain in wet if temperature <= -1) / sum(rain for _, rain in wet),
    }


def fit_precipitation_phase(monthly, report):
    """Match the observed share of water falling on days at or below -1 °C."""
    rng = random.Random(1992)
    total = [0.0] * 12
    cold = [0.0] * 12
    for year in range(1961, 2321):
        memory = independent = 0.0
        seasonal = rng.uniform(-1, 1)
        for offset in range(12):
            month = (offset + 4) % 12
            row = monthly[month]
            days = calendar.monthrange(year + (month < 4), month + 1)[1]
            wet_chance = min(1.0, row["WetDays"] / days)
            weight = row["SharedTemperatureWeight"]
            remainder = math.sqrt(1 - weight * weight)
            wet = False
            for day in range(days):
                memory = TEMPERATURE_MEMORY * memory + rng.uniform(-1, 1)
                independent = TEMPERATURE_MEMORY * independent + rng.uniform(-1, 1)
                probability = wet_chance if day == 0 else wet_chance * 0.75 + wet * 0.25
                wet = rng.random() < probability
                amount_roll = rng.random()
                if not wet:
                    continue
                temperature = (row["MeanTemperatureC"]
                               + row["DailyTemperatureAmplitudeC"] * (weight * memory + remainder * independent)
                               + row["SeasonalTemperatureAmplitudeC"] * seasonal
                               + row["WetTemperatureContrastC"] * (1 - wet_chance)
                               + row["AmountTemperatureContrastC"] * (amount_roll - 0.5))
                amount = 0.25 + 2.25 * amount_roll * amount_roll
                total[month] += amount
                if temperature <= -1:
                    cold[month] += amount
    for month, row in enumerate(monthly):
        simulated = cold[month] / total[month]
        measured = report[month]["cold_precipitation_fraction"]
        row["ColdPrecipitationScale"] = 1.0
        row["WarmPrecipitationScale"] = 1.0
        # A rare or absent phase has too few observations for a stable ratio.
        if 0.03 < simulated < 0.97 and 0.03 < measured < 0.97:
            row["ColdPrecipitationScale"] = measured / simulated
            row["WarmPrecipitationScale"] = (1 - measured) / (1 - simulated)


def winter_snow(daily, first_year, last_year):
    winters = defaultdict(list)
    for day, row in daily.items():
        if day.month >= 10 or day.month <= 4:
            winters[day.year + (day.month >= 10)].append(row)
    snow_water = []
    fresh_depth = []
    for year, rows in winters.items():
        if not first_year < year <= last_year:
            continue
        valid = [row for row in rows if row["tl_mittel"] is not None and row["rr"] is not None]
        if len(valid) >= 200:
            snow_water.append(sum(max(0, row["rr"]) for row in valid if row["tl_mittel"] <= -1))
        observed_depth = [max(0, row["shneu_manu"]) for row in rows if row["shneu_manu"] is not None]
        if len(observed_depth) >= 200:
            fresh_depth.append(sum(observed_depth))

    def summary(samples):
        return {"winters": len(samples), "mean": statistics.mean(samples), "sd": statistics.stdev(samples)}

    return {"cold_precipitation_mm": summary(snow_water), "fresh_snow_cm": summary(fresh_depth)}


def wind_rose(daily, wet):
    sectors = [0] * 8
    for row in daily.values():
        direction, rain = row["dd32_ii"], row["rr"]
        if direction and rain is not None and (rain > 0) == wet:
            sectors[((int(direction) + 2) // 4) % 8] += 1
    total = sum(sectors)
    return [round(100 * count / total) for count in accumulate(sectors)]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, default=ROOT / "build-cached")
    parser.add_argument("--check", action="store_true", help="compare generated content with the checked-in table")
    args = parser.parse_args()
    args.cache.mkdir(parents=True, exist_ok=True)

    stations = (("slice_valley", 113, 766.0), ("slice_summit", 85, 1964.0))
    daily = {
        station: dict(pair for start in (1961, 1971, 1981)
                      for pair in read_series(args.cache, f"day-{station}-{start}", "1d", station,
                                              DAILY_FIELDS, start, start + 9))
        for _, station, _ in stations
    }
    lines = [
        "# GeoSphere Austria station observations, CC BY 4.0.",
        "# https://doi.org/10.60669/923n-p390 | https://doi.org/10.60669/gs6w-jd70",
        "# Generated by tools/kestrel-climate/build_normals.py. See NOTICE.txt.",
        "Definitions:",
    ]
    report = {}
    for name, station, altitude in stations:
        rows = list(read_series(args.cache, f"month-{station}", "1m", station,
                                (*MONTH_FIELDS.values(), "shneu_manu"), 1961, 2020))
        paired_wind = [(row["ffx"], row["vv_mittel"]) for row in daily[station].values()
                       if row["ffx"] is not None and row["vv_mittel"] is not None]
        gust_factor = sum(gust for gust, _ in paired_wind) / sum(wind for _, wind in paired_wind)
        prefix = f"kestrel.climate.{name}"
        lines += [
            "  - Type: ClimateStation", f"    Id: {prefix}", "    SchemaVersion: 1",
            f"    AltitudeMetres: {altitude:.1f}", f"    GustFactor: {gust_factor:.4f}",
        ]
        for label, wet in (("Dry", False), ("Wet", True)):
            lines.extend(f"    {label}Wind{sector}: {percent}"
                         for sector, percent in enumerate(wind_rose(daily[station], wet)))
        monthly_report = []
        monthly = []
        for month in range(1, 13):
            values, diagnostic = monthly_values(rows, daily[station], month)
            if station == 85:
                paired_t = [(row["tl_mittel"], daily[113][day]["tl_mittel"])
                            for day, row in daily[85].items() if day.month == month and day in daily[113]
                            and row["tl_mittel"] is not None and daily[113][day]["tl_mittel"] is not None]
                values["SharedTemperatureWeight"] = max(0, statistics.correlation(*zip(*paired_t)))
                diagnostic["inversion_frequency"] = sum(high > low for high, low in paired_t) / len(paired_t)
            else:
                values["SharedTemperatureWeight"] = 1.0
            monthly.append(values)
            monthly_report.append(diagnostic)
        fit_precipitation_phase(monthly, monthly_report)
        for month, values in enumerate(monthly, start=1):
            lines += ["  - Type: ClimateMonth", f"    Id: {prefix}.month_{month:02}", "    SchemaVersion: 2"]
            lines.extend(f"    {label}: {value:.4f}" for label, value in values.items())
        modern = dict(pair for start in (1991, 2001, 2011)
                      for pair in read_series(args.cache, f"day-{station}-{start}", "1d", station,
                                              DAILY_FIELDS, start, start + 9))
        report[name] = {
            "months": monthly_report,
            "gust_days": len(paired_wind),
            **winter_snow(daily[station], 1961, 1990),
            "modern": winter_snow(modern, 1991, 2020),
        }

    generated = "\n".join(lines) + "\n"
    if args.check:
        if CONTENT.read_text(encoding="utf-8") != generated:
            raise SystemExit(f"{CONTENT}: climate content differs from the generated table")
    else:
        CONTENT.write_text(generated, encoding="utf-8", newline="\n")
    (args.cache / "climate-observations.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
