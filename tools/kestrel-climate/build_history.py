#!/usr/bin/env python3
"""Pack the measured weather of the Slice Valley, 1950-2025, into one file the game reads.

Source: GeoSphere Austria, daily station data, https://doi.org/10.60669/gs6w-jd70, CC BY 4.0.
See the content NOTICE.txt for attribution and OloEditor/KestrelProject/docs/validation/
weather-history.md for the period, the gaps and the comparison with the simulated snow.

A missing measurement stays missing: the file marks it, and the game fills that value from its
climate model (Climate::GenerateDay with an Observation), so the model exists once.
The raw responses (about 3 MB each) are kept outside the repository. GeoSphere corrects old values
now and then, so --check compares with whatever the cache holds: delete the cache to fetch again.
"""

import argparse
from datetime import date, timedelta
import json
import math
import os
from pathlib import Path
import struct
import sys
import urllib.parse
import urllib.request
import zlib


ROOT = Path(__file__).resolve().parents[2]
CONTENT = ROOT / "OloEditor/KestrelProject/Assets/Content/SliceValleyHistory.bin"
API = "https://dataset.api.hub.geosphere.at/v1/station/historical/klima-v2-1d"
FIRST = date(1950, 1, 1)
LAST = date(2025, 12, 31)
# The two stations of Climate.olocontent, at the same model altitudes, valley first.
STATIONS = (("Zell am See", 113, 766.0), ("Schmittenhöhe", 85, 1964.0))

# The layout is read by Kestrel/Weather/KestrelWeatherHistory.cpp. All values are little-endian:
#   magic, version, first day (days since 1970-01-01), day count, station count,
#   then per station its archive ID, its altitude in metres and one array per field in this order,
#   then the CRC-32 of everything before it.
MAGIC = b"KWEATHER"
VERSION = 1


def tenths(value):
    return math.floor(value * 10 + 0.5)


def whole(value):
    return math.floor(value + 0.5)


def amount(value):
    # -1 is "none" and 0 is "less than 0.1 mm". Both are dry in the climate table too.
    return tenths(max(0.0, value))


def depth(value):
    # -1 is "no snow".
    return whole(max(0.0, value))


def sector(value):
    # 32 sectors the wind comes FROM, 32 = north, 8 = east. 0 is calm and has no direction.
    return None if value == 0 else (int(value) + 2) // 4 % 8


# name, source parameter, struct code, value that marks a missing measurement, conversion, highest stored value
FIELDS = (
    ("temperature", "tl_mittel", "h", -32768, tenths, 450),
    ("precipitation", "rr", "H", 65535, amount, 5000),
    ("wind", "vv_mittel", "H", 65535, tenths, 1000),
    ("gust", "ffx", "H", 65535, tenths, 1000),
    ("snow depth", "sh_manu", "H", 65535, depth, 1500),
    ("humidity", "rf_mittel", "B", 255, whole, 100),
    ("cloud", "bewm_mittel", "B", 255, whole, 100),
    ("wind direction", "dd32_ii", "B", 255, sector, 7),
)


def default_cache():
    local = os.environ.get("LOCALAPPDATA")
    return (Path(local) if local else Path.home() / ".cache") / "kestrel-climate"


def fetch(cache, station):
    path = cache / f"klima-v2-1d-{station}-{FIRST}-{LAST}.json"
    if not path.exists():
        query = urllib.parse.urlencode({
            "station_ids": station,
            "parameters": ",".join(source for _, source, *_ in FIELDS),
            "start": FIRST.isoformat(),
            "end": LAST.isoformat(),
        })
        with urllib.request.urlopen(f"{API}?{query}", timeout=120) as response:
            data = response.read()
        # An interrupted download must not look like a finished one.
        partial = path.with_suffix(".partial")
        partial.write_bytes(data)
        partial.replace(path)
    series = json.loads(path.read_text(encoding="utf-8"))
    properties = series["features"][0]["properties"]
    if str(properties["station"]) != str(station):
        raise ValueError(f"{path}: the response does not identify station {station}")
    days = (LAST - FIRST).days + 1
    expected = [(FIRST + timedelta(day)).isoformat() for day in range(days)]
    if [stamp[:10] for stamp in series["timestamps"]] != expected:
        raise ValueError(f"{path}: the response does not hold every day from {FIRST} to {LAST} once")
    return {name: properties["parameters"][source]["data"] for name, source, *_ in FIELDS}


def pack(cache):
    days = (LAST - FIRST).days + 1
    out = bytearray(MAGIC)
    out += struct.pack("<IiII", VERSION, (FIRST - date(1970, 1, 1)).days, days, len(STATIONS))
    coverage = {}
    for title, station, altitude in STATIONS:
        out += struct.pack("<If", station, altitude)
        raw = fetch(cache, station)
        for name, _, code, missing, convert, highest in FIELDS:
            values = [None if value is None else convert(value) for value in raw[name]]
            lowest = -450 if name == "temperature" else 0
            for day, value in enumerate(values):
                if value is not None and not lowest <= value <= highest:
                    raise ValueError(f"{title}, {FIRST + timedelta(day)}: {name} {raw[name][day]} is not plausible")
            out += struct.pack(f"<{days}{code}", *(missing if value is None else value for value in values))
            coverage[title, name] = [value is not None for value in values]
    out += struct.pack("<I", zlib.crc32(out))
    return bytes(out), coverage


def print_coverage(coverage):
    decades = list(range(FIRST.year // 10 * 10, LAST.year + 1, 10))
    print("Percent of days measured, by decade\n")
    print("| Station | Measurement | " + " | ".join(f"{decade}s" for decade in decades) + " |")
    print("|---|---|" + "---:|" * len(decades))
    for (title, name), present in coverage.items():
        cells = []
        for decade in decades:
            start = (date(decade, 1, 1) - FIRST).days
            end = min(len(present), (date(decade + 10, 1, 1) - FIRST).days)
            cells.append(f"{100 * sum(present[start:end]) / (end - start):.0f}")
        print(f"| {title} | {name} | " + " | ".join(cells) + " |")
    print("\nGaps of 14 days or more")
    for (title, name), present in coverage.items():
        gaps = []
        start = None
        for day, value in enumerate([*present, True]):
            if value:
                if start is not None and day - start >= 14:
                    gaps.append(f"{FIRST + timedelta(start)} to {FIRST + timedelta(day - 1)}")
                start = None
            elif start is None:
                start = day
        if gaps:
            print(f"- {title}, {name}: " + "; ".join(gaps))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cache", type=Path, default=default_cache(), help="folder for the raw responses")
    parser.add_argument("--check", action="store_true", help="compare with the checked-in file instead of writing it")
    parser.add_argument("--coverage", action="store_true", help="print the coverage tables of weather-history.md")
    args = parser.parse_args()
    args.cache.mkdir(parents=True, exist_ok=True)
    sys.stdout.reconfigure(encoding="utf-8")

    packed, coverage = pack(args.cache)
    if args.check:
        stored = CONTENT.read_bytes()
        if stored != packed:
            different = sum(a != b for a, b in zip(stored, packed)) + abs(len(stored) - len(packed))
            raise SystemExit(f"{CONTENT}: {different} bytes differ from the file made from {args.cache}")
        print(f"{CONTENT.name} matches the raw responses in {args.cache}")
    else:
        CONTENT.write_bytes(packed)
        print(f"Wrote {CONTENT} ({len(packed)} bytes)")
    if args.coverage:
        print_coverage(coverage)


if __name__ == "__main__":
    main()
