#!/usr/bin/env python3
"""February base-depth reference for KESTREL, from GeoSphere Austria.

Daily observations, https://doi.org/10.60669/gs6w-jd70, CC BY 4.0.
Adaptation: station February means in cm, years with >=25 observations.
Run from the repository root. Raw responses remain in build-cached.
"""

from collections import defaultdict
from statistics import mean, median

from build_normals import ROOT, read_series


def february_depth(cache, station):
    series = read_series(cache, f"snow{station}", "1d", station,
                         ["sh_manu", "sh_manu_flag"], 1961, 1990)
    years = defaultdict(list)
    for day, record in series:
        depth = record["sh_manu"]
        if day.month == 2 and depth is not None and depth >= -1:
            # The manual measurement at 06 UTC encodes "no snow" as -1.
            years[day.year].append(max(depth, 0))
    return [mean(values) for values in years.values() if len(values) >= 25]


def main():
    cache = ROOT / "build-cached"
    cache.mkdir(exist_ok=True)
    for station in (15300, 85, 82):
        depths = february_depth(cache, station)
        if not depths:
            raise ValueError(f"No usable February at station {station}")
        print(f"{station}: {len(depths)} years, cm, "
              f"min {min(depths):.1f}, median {median(depths):.1f}, max {max(depths):.1f}")


if __name__ == "__main__":
    main()
