"""KESTREL's valley road, coach stop and village (#2209): where they are on the start valley's real terrain.

Writes Source/Kestrel/Arrival/KestrelValleyPlaces.h from Assets/Terrain/SliceValley/SliceValley_Height.png.
The game starts on a shelf high above the valley floor (D-28). The road comes over the map's edge at that height,
follows the flattest ground to the stop beside the shelf and goes on below the first run to the village, where it ends.

    python build_valley.py          writes the header
    python build_valley.py --check  fails when the committed header is not what this script writes
"""

import heapq
import math
import pathlib
import sys

import numpy as np
from PIL import Image

PROJECT = pathlib.Path(__file__).resolve().parents[2]
HEIGHT_MAP = PROJECT / "Assets/Terrain/SliceValley/SliceValley_Height.png"
HEADER = PROJECT / "Source/Kestrel/Arrival/KestrelValleyPlaces.h"

# As Scenes/KestrelStart.olo places the terrain: 10 km a side around the origin, 1,500 m high.
SIDE, RISE, NODES = 10_000.0, 1_500.0, 1025
CELL = SIDE / (NODES - 1)
EDGE = (4995.0, -3300.0)  # where the way to the shelf climbs least
FIRST_LIFT = (3545.0, -2805.0)  # FirstDescent::kBase
FIRST_RUN = [FIRST_LIFT, (3545.0, -3059.0), (3495.0, -3060.0), (3483.0, -2804.0)]  # FirstDescent::kRun
VILLAGE = (3240.0, -2745.0)  # gentle ground at the shelf's height, near the road
ROAD_END = (3130.0, -2730.0)
STEEPEST_ROAD = 0.11
HOUSES = 16

NEIGHBOURS = [(i, j, math.hypot(i, j) * CELL) for i in range(-2, 3) for j in range(-2, 3) if (i, j) != (0, 0) and math.gcd(i, j) == 1]
FIRST_ROW, LAST_ROW = 80, 420  # the shelf's part of the map


def read_heights():
    return np.asarray(Image.open(HEIGHT_MAP)).astype(np.float64) / 65535.0 * RISE


def ground(heights, x, z):
    u, v = (np.asarray(x, float) + SIDE / 2) / CELL, (np.asarray(z, float) + SIDE / 2) / CELL
    i, j = (np.clip(np.floor(w).astype(int), 0, NODES - 2) for w in (u, v))
    f, g = u - i, v - j
    low = heights[j, i] * (1 - f) + heights[j, i + 1] * f
    high = heights[j + 1, i] * (1 - f) + heights[j + 1, i + 1] * f
    return low * (1 - g) + high * g


def cell_of(point):
    return int(round((point[1] + SIDE / 2) / CELL)) - FIRST_ROW, int(round((point[0] + SIDE / 2) / CELL))


def from_first_run(x, z):
    """Metres to the ground the first lift and its run need."""
    line = resample(np.array(FIRST_RUN + FIRST_RUN[:1]), 5)
    return np.hypot(line[:, 0] - x, line[:, 1] - z).min()


def in_queue(x, z):
    """Whether the people waiting for the first lift stand there on a busy day: a file straight down from it."""
    return abs(x - FIRST_LIFT[0]) < 14 and FIRST_LIFT[1] < z < FIRST_LIFT[1] + 115


def flattest_way(heights, start, end):
    dz, dx = np.gradient(heights, CELL)
    rows = heights[FIRST_ROW:LAST_ROW].tolist()
    price = (1 + 14 * np.hypot(dx, dz)[FIRST_ROW:LAST_ROW]).tolist()
    for row in range(FIRST_ROW, LAST_ROW):
        for column in range(NODES):
            x, z = column * CELL - SIDE / 2, row * CELL - SIDE / 2
            if abs(x - FIRST_LIFT[0]) < 130 and abs(z - FIRST_LIFT[1] + 130) < 260 and (from_first_run(x, z) < 42 or in_queue(x, z)):
                price[row - FIRST_ROW][column] = math.inf
    height, width = len(rows), NODES
    best, before = {start: 0.0}, {}
    pending = [(0.0, start)]
    while pending:
        spent, here = heapq.heappop(pending)
        if here == end:
            break
        if spent > best[here]:
            continue
        for i, j, length in NEIGHBOURS:
            row, column = here[0] + i, here[1] + j
            if not (0 <= row < height and 0 <= column < width):
                continue
            climb = abs(rows[row][column] - rows[here[0]][here[1]])
            if climb > STEEPEST_ROAD * length:
                continue
            total = spent + length * price[row][column] + 5 * climb
            if total < best.get((row, column), math.inf):
                best[(row, column)] = total
                before[(row, column)] = here
                heapq.heappush(pending, (total, (row, column)))
    way = [end]
    while way[-1] in before:
        way.append(before[way[-1]])
    return np.array([(column * CELL - SIDE / 2, (row + FIRST_ROW) * CELL - SIDE / 2) for row, column in reversed(way)])


def resample(line, step):
    along = np.r_[0, np.cumsum(np.hypot(*np.diff(line, axis=0).T))]
    at = np.linspace(0, along[-1], max(2, int(round(along[-1] / step)) + 1))
    return np.c_[np.interp(at, along, line[:, 0]), np.interp(at, along, line[:, 1])]


def smoothed(line, passes):
    for _ in range(passes):
        line[1:-1] = 0.25 * line[:-2] + 0.5 * line[1:-1] + 0.25 * line[2:]
    return line


def simplified(line, tolerance):
    keep, pending = [0, len(line) - 1], [(0, len(line) - 1)]
    while pending:
        first, last = pending.pop()
        if last - first < 2:
            continue
        a, b = line[first], line[last]
        across = np.array([-(b - a)[1], (b - a)[0]])
        away = np.abs((line[first + 1 : last] - a) @ across) / max(np.hypot(*across), 1e-9)
        worst = int(away.argmax())
        if away[worst] > tolerance:
            middle = first + 1 + worst
            keep.append(middle)
            pending += [(first, middle), (middle, last)]
    return line[sorted(keep)]


def find_stop(heights):
    """The flattest circle of 18 m within 90 to 180 m of the first lift, clear of its run and beside its queue."""
    turn = np.linspace(0, 2 * np.pi, 24, endpoint=False)
    best = None
    for x in range(3365, 3730, 5):
        for z in range(-2985, -2620, 5):
            if not 90 < math.hypot(x - FIRST_LIFT[0], z - FIRST_LIFT[1]) < 180 or from_first_run(x, z) < 60 or x < FIRST_LIFT[0] + 50:
                continue
            rings = [ground(heights, x + r * np.cos(turn), z + r * np.sin(turn)) for r in (9, 18)]
            level = np.r_[rings[0], rings[1], ground(heights, x, z)]
            found = (round(float(level.max() - level.min()), 3), x, z)
            best = found if best is None or found < best else best
    return best


def find_houses(heights, road, tangent):
    middle = int(np.hypot(road[:, 0] - VILLAGE[0], road[:, 1] - VILLAGE[1]).argmin())
    corners = np.array([[-7, -7], [7, -7], [7, 7], [-7, 7], [0, 0]])
    sites = []
    for k in range(max(middle - 16, 0), min(middle + 17, len(tangent))):
        for side in (-1, 1):
            for away in (17, 40, 63):
                across = np.array([-tangent[k][1], tangent[k][0]]) * side
                at = road[k] + across * away
                level = ground(heights, *(at + corners).T)
                sites.append((round(float(level.max() - level.min()), 3), *np.round(at, 1), math.atan2(-across[0], -across[1])))
    chosen = []
    for site in sorted(sites):
        clear = all(math.hypot(site[1] - other[1], site[2] - other[2]) > 24 for other in chosen)
        if site[0] < 3.6 and clear and np.hypot(road[:, 0] - site[1], road[:, 1] - site[2]).min() > 13:
            chosen.append(site)
    return chosen[:HOUSES], road[middle]


def find_church(heights, road, houses, gate):
    """The flattest 14 by 24 m near the village's middle, clear of the road and the houses, its door towards the gate."""
    best = None
    for x in range(int(gate[0]) - 90, int(gate[0]) + 91, 4):
        for z in range(int(gate[1]) - 90, int(gate[1]) + 91, 4):
            if np.hypot(road[:, 0] - x, road[:, 1] - z).min() < 20 or min(math.hypot(h[1] - x, h[2] - z) for h in houses) < 26:
                continue
            yaw = math.atan2(gate[0] - x, gate[1] - z)
            across, along = np.meshgrid([-7, 0, 7], [-12, -6, 0, 6, 12])
            level = ground(heights, x + along * math.sin(yaw) + across * math.cos(yaw), z + along * math.cos(yaw) - across * math.sin(yaw))
            site = (round(float(level.max() - level.min()) + 0.01 * math.hypot(gate[0] - x, gate[1] - z), 3), x, z, yaw)
            best = site if best is None or site < best else best
    return best


def build():
    heights = read_heights()
    _, x, z = find_stop(heights)
    lower = smoothed(resample(flattest_way(heights, cell_of(EDGE), cell_of((x, z))), 10), 3)
    upper = smoothed(resample(flattest_way(heights, cell_of((x, z)), cell_of(ROAD_END)), 10), 3)
    knots = np.round(simplified(smoothed(np.vstack([[(SIDE / 2, lower[0][1])], lower, upper[1:]]), 3), 0.8), 1)
    road = resample(knots, 10)
    tangent = np.diff(road, axis=0)
    tangent /= np.hypot(*tangent.T)[:, None]
    houses, gate = find_houses(heights, road, tangent)
    church = find_church(heights, road, houses, gate)

    def cm(value):
        return int(round(float(value) * 100))

    lines = [
        "#pragma once",
        "",
        "// Written by Tools/Valley/build_valley.py from the start valley's height map (#2209). Do not edit:",
        "// change the script and run it again.",
        "//",
        "// Absolute world centimetres. The road runs from the map's edge, where the coaches come from, past the",
        "// coach stop to the village.",
        "",
        '#include "Kestrel/Network/KestrelPisteNetwork.h"',
        "",
        "#include <array>",
        "",
        "namespace Kestrel::Arrival::Places",
        "{",
        "    // The middle of the coaches' turning circle.",
        f"    inline constexpr PisteNetwork::Point kStop{{ {cm(x)}, {cm(z)} }};",
        "    // Where the road passes through the village.",
        f"    inline constexpr PisteNetwork::Point kGate{{ {cm(gate[0])}, {cm(gate[1])} }};",
        "",
        "    // A village house: its middle and the heading of its door, milliradians from +Z towards +X.",
        "    struct House",
        "    {",
        "        PisteNetwork::Point At;",
        "        i32 Yaw = 0;",
        "    };",
        f"    inline constexpr std::array<House, {len(houses)}> kHouses = {{ {{",
        *[f"        {{ {{ {cm(h[1])}, {cm(h[2])} }}, {int(round(h[3] * 1000))} }}," for h in houses],
        "    } };",
        "    // Nobody lives in the church.",
        f"    inline constexpr House kChurch{{ {{ {cm(church[1])}, {cm(church[2])} }}, {int(round(church[3] * 1000))} }};",
        "",
        "    // clang-format off",
        f"    inline constexpr std::array<PisteNetwork::Point, {len(knots)}> kRoad = {{ {{",
    ]
    for i in range(0, len(knots), 6):
        lines.append("        " + " ".join(f"{{ {cm(px)}, {cm(pz)} }}," for px, pz in knots[i : i + 6]))
    lines += ["    } };", "    // clang-format on", "} // namespace Kestrel::Arrival::Places", ""]
    return "\n".join(lines)


def main():
    text = build()
    if "--check" in sys.argv[1:]:
        if not HEADER.exists() or HEADER.read_text(encoding="utf-8") != text:
            sys.exit(f"{HEADER.name} is not what this script writes: run it without --check")
        print(f"{HEADER.name} is current")
        return
    HEADER.write_text(text, encoding="utf-8", newline="\n")
    print(f"wrote {HEADER}")


if __name__ == "__main__":
    main()
