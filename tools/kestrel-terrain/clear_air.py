"""The sky and the sun of a clear day, computed from the air itself (#2173).

A proposal, drawn by preview_form.py: the engine's own day sky (Preetham 1999, ProceduralSky.cpp) is pale overhead and
turns pink at the horizon at noon. Light is scattered once along the line of sight, by air, haze and ozone, and what is
scattered more often is added as one even glow for each height of the sun (Hillaire, "A Scalable and Production Ready
Sky and Atmosphere Rendering Technique", 2020). Lengths in kilometres. The sun above the air has the strength 1, in the colour of BALANCE.
"""

import math

import numba as nb
import numpy as np

GROUND, TOP = 6360.0, 6460.0
AIR = np.array([5.802, 13.558, 33.1]) * 1e-3
OZONE = np.array([0.650, 1.881, 0.085]) * 1e-3
# A camera set to daylight (5500 K) shows sunlit snow at noon as white. Its balance is in the sun's colour from the start.
BALANCE = np.array([0.88, 1.01, 1.12])


@nb.njit
def matter(height, haze, out):
    """What the air holds at a height: scattering of the air for three colours, everything lost for three, scattering of haze."""
    thin, low = math.exp(-height / 8.0), haze * math.exp(-height / 1.2)
    ozone = max(0.0, 1 - abs(height - 25) / 15)
    for c in range(3):
        out[c] = AIR[c] * thin
        out[3 + c] = AIR[c] * thin + low * 4.44e-3 + OZONE[c] * ozone
    out[6] = low * 3.996e-3


@nb.njit
def reach(r, up):
    """How far a line runs until it meets the ground or leaves the air, and whether it meets the ground."""
    below = r * r * (up * up - 1) + GROUND * GROUND
    if up < 0 and below >= 0:
        return -r * up - math.sqrt(below), True
    return max(-r * up + math.sqrt(max(r * r * (up * up - 1) + TOP * TOP, 0.0)), 0.0), False


@nb.njit
def sunlight(r, up, haze, out, steps=24):
    """The share of the sun that arrives at a place."""
    length, blocked = reach(r, up)
    out[:] = 0.0
    if blocked:
        return
    here, lost = np.zeros(7), np.zeros(3)
    for i in range(steps):
        start, end = (i / steps) ** 2, ((i + 1) / steps) ** 2
        s = (start + end) / 2 * length
        matter(math.sqrt(r * r + s * s + 2 * r * up * s) - GROUND, haze, here)
        for c in range(3):
            lost[c] += here[3 + c] * (end - start) * length
    for c in range(3):
        out[c] = math.exp(-lost[c])


@nb.njit
def look(r, x, y, z, sun, haze, albedo, glow, out, steps=40, even=False):
    """The light that comes from a direction. `glow`: rows of what is scattered more than once, by the sun's height."""
    length, ground = reach(r, y)
    here, through, arrives = np.zeros(7), np.ones(3), np.zeros(3)
    w = x * sun[0] + y * sun[1] + z * sun[2]
    g = 0.8
    of_air = 1 / (4 * math.pi) if even else 3 / (16 * math.pi) * (1 + w * w)
    of_haze = 1 / (4 * math.pi) if even else 3 / (8 * math.pi) * (1 - g * g) * (1 + w * w) / ((2 + g * g) * (1 + g * g - 2 * g * w) ** 1.5)
    out[:] = 0.0
    for i in range(steps):
        start, end = (i / steps) ** 2, ((i + 1) / steps) ** 2
        s, step = (start + end) / 2 * length, (end - start) * length
        px, py, pz = x * s, r + y * s, z * s
        q = math.sqrt(px * px + py * py + pz * pz)
        up = (px * sun[0] + py * sun[1] + pz * sun[2]) / q
        matter(q - GROUND, haze, here)
        sunlight(q, up, haze, arrives)
        row = min(max((up + 0.2) / 1.2, 0.0), 0.9999) * (glow.shape[0] - 1)
        k = int(row)
        for c in range(3):
            more = glow[k, c] + (glow[k + 1, c] - glow[k, c]) * (row - k)
            light = arrives[c] * (here[c] * of_air + here[6] * of_haze) + more * (here[c] + here[6])
            stays = math.exp(-here[3 + c] * step)
            out[c] += through[c] * light * (1 - stays) / max(here[3 + c], 1e-9)
            through[c] *= stays
    if ground:
        px, py, pz = x * length, r + y * length, z * length
        q = math.sqrt(px * px + py * py + pz * pz)
        up = (px * sun[0] + py * sun[1] + pz * sun[2]) / q
        sunlight(q + 1e-3, up, haze, arrives)
        for c in range(3):
            out[c] += through[c] * (arrives[c] * max(up, 0.0) / math.pi) * albedo


@nb.njit
def share_returned(r, y, haze, out, steps=20):
    length, _ = reach(r, y)
    here, through = np.zeros(7), np.ones(3)
    out[:] = 0.0
    for i in range(steps):
        start, end = (i / steps) ** 2, ((i + 1) / steps) ** 2
        s, step = (start + end) / 2 * length, (end - start) * length
        matter(math.sqrt(r * r + s * s + 2 * r * y * s) - GROUND, haze, here)
        for c in range(3):
            stays = math.exp(-here[3 + c] * step)
            out[c] += through[c] * (here[c] + here[6]) * (1 - stays) / max(here[3 + c], 1e-9)
            through[c] *= stays


def directions(count):
    i = np.arange(count) + 0.5
    y, turn = 1 - 2 * i / count, i * math.pi * (3 - math.sqrt(5))
    level = np.sqrt(1 - y * y)
    return np.stack([level * np.cos(turn), y, level * np.sin(turn)], -1)


def even_glow(r, haze, albedo, rows=24):
    around, one = directions(64), np.zeros(3)
    back = np.zeros(3)
    for d in around:
        share_returned(r, d[1], haze, one)
        back += one / len(around)
    glow, none = np.zeros((rows, 3)), np.zeros((2, 3))
    for k in range(rows):
        up = -0.2 + 1.2 * k / (rows - 1)
        sun = np.array([math.sqrt(max(1 - up * up, 0.0)), up, 0.0])
        for d in around:
            look(r, d[0], d[1], d[2], sun, haze, albedo, none, one, 20, True)
            glow[k] += one / len(around)
        glow[k] /= 1 - back
    return glow


@nb.njit(parallel=True)
def fill(table, r, sun, haze, albedo, glow):
    rows, columns = table.shape[:2]
    for i in nb.prange(rows):
        v = 2 * (i + 0.5) / rows - 1
        height = math.copysign(v * v * math.pi / 2, v)
        for j in range(columns):
            turn = 2 * math.pi * (j + 0.5) / columns
            look(r, math.cos(height) * math.cos(turn), math.sin(height), math.cos(height) * math.sin(turn), sun, haze, albedo, glow, table[i, j])


def slant(x, up):
    """Chapman's function: how many times the vertical column a slanted way out holds. `x`: distance from the earth's middle over
    the height in which the matter thins to a third. The scaled error function is taken by its rational bound."""
    z = up * math.sqrt(x / 2)
    return math.sqrt(2 * x) / (z + math.sqrt(z * z + 4 / math.pi))


def column(height, up, thins):
    x = (GROUND + height) / thins
    if up >= 0:
        return thins * math.exp(-height / thins) * slant(x, up)
    lowest = x * math.sqrt(max(1 - up * up, 0.0))  # down to the lowest point of the way, and out from there on both sides
    return thins * (2 * math.exp(-max(lowest * thins - GROUND, 0.0) / thins) * slant(lowest, 0.0) - math.exp(-height / thins) * slant(x, -up))


def ozone_above(height):
    if height <= 10:
        return 15.0
    return 15 - (height - 10) ** 2 / 30 if height <= 25 else max(40 - height, 0.0) ** 2 / 30


def sunlight_closed(height, up, haze):
    """sunlight() without its loop, for a shader that asks for it at every step."""
    r = GROUND + height
    if reach(r, up)[1]:
        return np.zeros(3)
    across = lambda h, s: 1 / math.sqrt(max(1 - (s / (GROUND + max(25.0, h))) ** 2, 2e-3))  # noqa: E731
    level = r * math.sqrt(max(1 - up * up, 0.0))
    ozone = ozone_above(height) * across(height, level)
    if up < 0:
        lowest = level - GROUND
        ozone = max(2 * ozone_above(max(lowest, 0.0)) * across(lowest, level) - ozone, 0.0)
    return np.exp(-(AIR * column(height, up, 8.0) + 4.44e-3 * haze * column(height, up, 1.2) + OZONE * ozone))


def clear_day(sun, haze, albedo, altitude_km):
    """The sky all round as a table (rows by height, finest at the horizon), and the sunlight that arrives."""
    r = GROUND + altitude_km
    table, arrives = np.zeros((160, 256, 3)), np.zeros(3)
    fill(table, r, sun, haze, albedo, even_glow(r, haze, albedo))
    sunlight(r, sun[1], haze, arrives)
    return table * BALANCE, arrives * BALANCE


def main():
    """The closed form against the summed one, below the ozone where nearly all of the scattering is."""
    summed, worst = np.zeros(3), 0.0
    for height in (0.0, 0.5, 1.5, 3.0, 5.0, 8.0, 12.0):
        for degrees in (-3, -1, 0, 1, 2, 3, 5, 8, 12, 20, 45, 90):
            up = math.sin(math.radians(degrees))
            sunlight(GROUND + height, up, 25.0, summed, 300)
            worst = max(worst, float(np.abs(summed - sunlight_closed(height, up, 25.0)).max()))
    print(f"share of the sun that arrives, closed form against 300 steps: largest difference {worst:.3f}")
    return 0 if worst < 0.03 else 1


if __name__ == "__main__":
    raise SystemExit(main())
