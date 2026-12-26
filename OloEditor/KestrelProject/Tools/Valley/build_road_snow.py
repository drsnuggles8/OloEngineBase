"""Paints the start valley's road: driven snow, uneven, with the tracks of many coaches (#2209).

    python OloEditor/KestrelProject/Tools/Valley/build_road_snow.py [--check]

Writes a colour and a relief map for each of three sheets into Assets/Materials/ValleyRoad:
  Road    the coaches' road, two lanes: LENGTH metres along it (it repeats) by 2 (3.0 + MARGIN) across
  Lane    the track on to the village, one lane, the same length by 2 (2.1 + MARGIN)
  Circle  the turning circle from above, 2 REACH metres a side, +X to the right and +Z down
  Yard    where the village road ends, 2 YARD_REACH metres a side; the road comes in from above
Each of them twice: driven snow, and "...Bare" as it is without snow: gravel, worn by the same wheels, with grass where no
wheel goes.
Towards its edge every sheet becomes the colour of the snow or the grass beside it. ValleyVisuals.cpp lays them on the
ground and has the same numbers. The same result on every run with the same numpy.
"""

from __future__ import annotations

import argparse
import io
import re
import sys
from pathlib import Path

import numpy as np
from PIL import Image

PROJECT = Path(__file__).resolve().parents[2]
OUT = PROJECT / "Assets/Materials/ValleyRoad"
PLACES = PROJECT / "Source/Kestrel/Arrival/KestrelValleyPlaces.h"
LENGTH, MARGIN, REACH = 24.0, 1.2, 17.0
JOINS = 17.5  # from the middle: where a coach leaves its lane for the circle
YARD, YARD_REACH = 6.5, 10.0  # the small yard at the road's end
LANE, WHEELS, TURN, GROUND = 1.5, 1.0, 11.0, 15.0  # as in ValleyVisuals.cpp

# Reflectance, linear.
SNOW = np.array([.70, .755, .815])  # as the terrain shows its snow, measured in pictures of both under cloud and in the sun
PACKED = np.array([.58, .61, .65])
DRIVEN = np.array([.43, .415, .40])
TYRES = np.array([.235, .225, .215])
GRASS = np.array([.055, .070, .018])  # as the terrain shows its meadow in November, against the snow in the same picture
STRAW = np.array([.092, .088, .034])
GRAVEL = np.array([.190, .152, .103])  # browner and darker than Library/GravelYard, which is a dry yard
WORN = np.array([.270, .222, .160])  # fine and light where the wheels go


def smooth(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


def noise(shape, metres, size, seed):
    """Smooth noise between about -1 and 1 that repeats at the edges; `size` metres is how large its patches are."""
    rng = np.random.default_rng(seed)
    fy = np.fft.fftfreq(shape[0], metres[0] / shape[0])[:, None]
    fx = np.fft.rfftfreq(shape[1], metres[1] / shape[1])[None, :]
    f = np.hypot(fx, fy) * size
    spectrum = np.fft.rfft2(rng.standard_normal(shape)) * np.exp(-.5 * (f / .45) ** 2)
    spectrum[0, 0] = 0
    field = np.fft.irfft2(spectrum, shape)
    return field / (2.2 * field.std())


def layers(shape, metres, seed, sizes=(3.0, 1.1, .4, .14), falls=.62):
    total, weight = 0, 1.0
    for i, size in enumerate(sizes):
        total = total + weight * noise(shape, metres, size, seed + i)
        weight *= falls
    return total / 1.5


class Sheet:
    def __init__(self, shape, metres, seed):
        self.shape, self.metres, self.seed = shape, metres, seed
        self.rough = layers(shape, metres, seed)
        self.fine = noise(shape, metres, .05, seed + 50)
        self.patch = .75 * noise(shape, metres, 3.4, seed + 60) + .45 * noise(shape, metres, 1.3, seed + 61)
        self.free = np.ones(shape)  # what no tyre has darkened
        self.height = .018 * self.rough + .004 * self.fine

    def wheel(self, away, along, width, strength, seed):
        """One wheel's track: `away` metres from its middle, `along` metres on its way."""
        worn = np.clip(.72 + .55 * noise(self.shape, self.metres, 2.6, seed), .12, 1.15)
        ragged = away + .035 * noise(self.shape, self.metres, .22, seed + 1)
        inside = 1 - smooth(width * .62, width * 1.18, np.abs(ragged))
        tread = .5 + .5 * np.sin(2 * np.pi * (along + .6 * np.abs(away)) / .105)
        self.free *= 1 - np.clip(strength * worn * inside * (.86 + .14 * tread), 0, .97)
        ridge = np.exp(-((np.abs(ragged) - width * 1.25) / .05) ** 2)
        self.height += strength * worn * (-.022 * inside + .007 * inside * tread + .010 * ridge)

    def bare(self, name, edge, cover, green):
        """The same place without snow. `green`: 1 where grass grows because nobody drives there. `edge`: metres to the
        gravel's edge, negative beside it. There the sheet has tufts and ends raggedly, or its rim would be seen; on a bank
        it has to reach the ground first."""
        stones = noise(self.shape, self.metres, .09, self.seed + 80)
        worn = np.clip((1 - self.free) * 1.25, 0, 1)
        tufts = .5 * noise(self.shape, self.metres, .5, self.seed + 81) + .45 * noise(self.shape, self.metres, .16, self.seed + 82)
        grown = lambda where: smooth(.36, .64, where + .30 * tufts * (4 * where * (1 - where)) ** .5)
        color = GRAVEL * (1 + .20 * self.rough + .30 * stones)[..., None]
        color = color + (WORN * (1 + .10 * self.rough + .12 * stones)[..., None] - color) * worn[..., None]
        damp = smooth(.25, .95, self.patch - .3 * worn)  # hollows that stay dark
        color = color * (1 - .38 * damp)[..., None]
        blades = GRASS + (STRAW - GRASS) * np.clip(.30 + .30 * self.patch + .22 * stones, 0, .8)[..., None]
        blades = blades * (1 + .22 * stones + .12 * self.fine)[..., None]
        middle = grown(np.clip(green * (1 - worn), 0, 1))[..., None]
        color = color + (blades - color) * middle
        verge = 1 - grown(cover)
        color = color + (blades - color) * verge[..., None]
        height = (-.012 * worn + .007 * stones + .006 * self.rough) * (1 - .5 * middle[..., 0]) * grown(cover)
        ragged = edge + .30 * tufts + .12 * noise(self.shape, self.metres, .07, self.seed + 83)
        return self.maps(f"{name}Bare", np.clip(color, 0, 1), height, smooth(-1.0, -.85, ragged))

    def save(self, name, cover):
        """`cover`: 1 on the driven part, 0 in the snow beside it."""
        clean = smooth(.18, .85, self.patch + .35 * self.rough)  # packed snow with little grit on it
        base = DRIVEN + (PACKED - DRIVEN) * np.clip(.12 + .42 * clean, 0, 1)[..., None]
        base = base * (1 + .16 * self.rough + .05 * self.fine)[..., None]
        dark = (1 - self.free)[..., None]
        color = base + (TYRES - base) * dark
        color = SNOW + (color - SNOW) * cover[..., None]
        height = self.height * cover + .010 * self.rough * (1 - cover)
        return self.maps(name, np.clip(color, 0, 1), height)

    def maps(self, name, color, height, there=None):
        encoded = np.where(color <= .0031308, 12.92 * color, 1.055 * np.maximum(color, 1e-6) ** (1 / 2.4) - .055)
        step = [m / n for m, n in zip(self.metres, self.shape)]
        down = (np.roll(height, -1, 0) - np.roll(height, 1, 0)) / (2 * step[0])
        right = (np.roll(height, -1, 1) - np.roll(height, 1, 1)) / (2 * step[1])
        normal = np.stack([-right, down, np.ones_like(height)], -1)
        normal /= np.linalg.norm(normal, axis=-1, keepdims=True)
        if there is not None:
            encoded = np.concatenate([encoded, there[..., None]], -1)
        return {f"{name}Color.png": encoded, f"{name}Normal.png": .5 + .5 * normal}


def road(name, half, lanes, tracks, seed):
    shape = (512, 1024)
    metres = (2 * (half + MARGIN), LENGTH)
    sheet = Sheet(shape, metres, seed)
    y = ((np.arange(shape[0]) + .5) / shape[0] - .5)[:, None] * metres[0]
    x = ((np.arange(shape[1]) + .5) / shape[1])[None, :] * metres[1]
    rng = np.random.default_rng(seed + 7)
    for i in range(tracks):
        lane = lanes[i % len(lanes)]
        middle = lane + rng.normal(0, .20)
        # Nobody drives straight; each wave closes where the sheet repeats.
        for waves in (1, 2, 3):
            middle = middle + rng.normal(0, .13 / waves) * np.sin(2 * np.pi * waves * x / LENGTH + rng.uniform(0, 6.3))
        strength = [.80, .62, .45, .34, .26, .20, .16, .13][min(i // len(lanes), 7)]
        for side in (-1, 1):
            sheet.wheel(y - middle - side * WHEELS, x, rng.uniform(.13, .21), strength, seed + 100 + 4 * i + side)
    edge = half - .30 - np.abs(y) + .30 * noise(shape, metres, 1.6, seed + 70) + .13 * noise(shape, metres, .35, seed + 71)
    cover = smooth(-.40, .40, edge) * np.ones(shape)
    # Grass between the wheels of the one lane, and between the two of the road.
    green = 1 - smooth(.26 if len(lanes) == 1 else .20, .62 if len(lanes) == 1 else .52, np.abs(y)) * np.ones(shape)
    return {**sheet.save(name, cover), **sheet.bare(name, edge, cover, green)}


def rounded(points, passes=4):
    for _ in range(passes):
        a, b = points[:-1], points[1:]
        points = np.concatenate([points[:1], np.stack([.75 * a + .25 * b, .25 * a + .75 * b], 1).reshape(-1, 2), points[-1:]])
    return points


def to_line(x, z, line):
    """Metres to the nearest point of a line, to its left positive, and how far along that is."""
    best, side, along = np.full(x.shape, 1e9), np.zeros(x.shape), np.zeros(x.shape)
    run = 0.0
    for (ax, az), (bx, bz) in zip(line[:-1], line[1:]):
        dx, dz = bx - ax, bz - az
        length = np.hypot(dx, dz)
        if length < 1e-6:
            continue
        t = np.clip(((x - ax) * dx + (z - az) * dz) / length ** 2, 0, 1)
        px, pz = x - ax - t * dx, z - az - t * dz
        away = np.hypot(px, pz)
        near = away < best
        best = np.where(near, away, best)
        side = np.where(near, np.sign(px * dz - pz * dx), side)
        along = np.where(near, run + t * length, along)
        run += length
    return best * side, along


def circle():
    text = PLACES.read_text(encoding="utf-8")
    pairs = lambda s: np.array([[int(a), int(b)] for a, b in re.findall(r"\{ (-?\d+), (-?\d+) \}", s)], float) / 100
    stop = pairs(re.search(r"kStop(\{.*?\})", text).group(1).replace("{", "{ ", 1).replace("{  ", "{ "))[0]
    way = rounded(pairs(text[text.index("kRoad = "):]), 3) - stop
    n, seed = 1024, 4100
    sheet = Sheet((n, n), (2 * REACH, 2 * REACH), seed)
    at = ((np.arange(n) + .5) / n - .5) * 2 * REACH
    x, z = np.meshgrid(at, at)
    r, angle = np.hypot(x, z), np.arctan2(z, x)
    # The two roads where they come in: their middle lines outside the circle.
    out = np.hypot(*way.T)
    first, last = np.argmax(out < GROUND), len(out) - np.argmax(out[::-1] < GROUND)
    lower, upper = way[max(first - 12, 0):first + 1], way[last - 1:last + 12]
    rng = np.random.default_rng(seed + 7)
    for i in range(9):
        radius = TURN + rng.normal(0, .42)
        for waves in (1, 2, 3):
            radius = radius + rng.normal(0, .22 / waves) * np.sin(waves * angle + rng.uniform(0, 6.3))
        # Not every coach goes all the way round.
        begins, spans = rng.uniform(-np.pi, np.pi), rng.uniform(3.4, 6.2)
        arc = smooth(0, .5, (angle - begins) % (2 * np.pi)) * (1 - smooth(spans - .5, spans, (angle - begins) % (2 * np.pi)))
        for side in (-1, 1):
            sheet.wheel(r - radius - side * WHEELS, angle * TURN, rng.uniform(.13, .21), rng.uniform(.16, .72) * arc, seed + 100 + 4 * i + side)
    driven = np.full((n, n), 1e9)  # metres to the nearest line of a coach that comes or goes
    entering = -lower[0] / np.hypot(*lower[0])
    left = np.array([entering[1], -entering[0]])
    for i in range(6):
        # In on the right of the road and round, or out of the circle on the other side.
        side = 1 if i % 2 else -1
        lane = side * (LANE + rng.normal(0, .22))
        start = (lower + left * lane)[np.hypot(*lower.T) > JOINS]
        touch = np.arctan2(*(-entering)[::-1]) - side * np.radians(rng.uniform(49, 56))
        turn = np.arange(0, 4) * -side * .22 + touch
        line = rounded(np.concatenate([start, np.stack([np.cos(turn), np.sin(turn)], 1) * TURN]), 3)
        away, along = to_line(x, z, line)
        driven = np.minimum(driven, np.abs(away))
        ends = 1 - smooth(along.max() - 2.5, along.max() - .2, along)
        for wheel in (-1, 1):
            sheet.wheel(away - wheel * WHEELS, along, rng.uniform(.13, .20), rng.uniform(.25, .65) * ends, seed + 200 + 4 * i + wheel)
    wobble = .45 * noise((n, n), sheet.metres, 2.4, seed + 70) + .16 * noise((n, n), sheet.metres, .4, seed + 71)
    edge = GROUND - .75 - r + wobble
    for line, half in ((lower, 3.0), (upper, 2.1)):
        away, _ = to_line(x, z, line)
        edge = np.maximum(edge, half - .30 - np.abs(away) + .6 * wobble)
    edge = np.maximum(edge, 2.1 - driven + .6 * wobble)
    cover = smooth(-.45, .45, edge)
    return {**sheet.save("Circle", cover), **sheet.bare("Circle", edge, cover, .80 * (1 - smooth(5.6, 8.6, r)))}


def yard():
    n, seed = 1024, 5100
    sheet = Sheet((n, n), (2 * YARD_REACH, 2 * YARD_REACH), seed)
    at = ((np.arange(n) + .5) / n - .5) * 2 * YARD_REACH
    x, z = np.meshgrid(at, at)
    rng = np.random.default_rng(seed + 7)
    # In, back to one side and out again, or straight to the edge.
    ways = [[(0, -14), (0, -5), (.4, 0), (3.2, 3.6)], [(0, -14), (.2, -5), (-1.0, -1), (-4.6, .8)], [(0, -14), (-.2, -4), (-.3, 1), (-.6, 4.4)],
            [(3.2, 3.6), (1.6, 1.4), (-.4, -4), (0, -14)], [(-4.6, .8), (-1.4, -.6), (.3, -5), (0, -14)]]
    for i, way in enumerate(ways):
        line = rounded(np.array(way, float) + rng.normal(0, .15, (4, 2)) * np.array([1, .3]), 4)
        away, along = to_line(x, z, line)
        ends = smooth(.1, 1.6, along) * (1 - smooth(along.max() - 1.6, along.max() - .1, along))
        for wheel in (-1, 1):
            sheet.wheel(away - wheel * .82, along, rng.uniform(.10, .16), rng.uniform(.22, .62) * ends, seed + 200 + 4 * i + wheel)
    wobble = .55 * noise((n, n), sheet.metres, 2.4, seed + 70) + .16 * noise((n, n), sheet.metres, .4, seed + 71)
    edge = np.maximum(YARD - np.hypot(x / 1.05, z * 1.1) + wobble, np.where(z < 0, 2.1 - .30 - np.abs(x), -9) + .6 * wobble)
    cover = smooth(-.6, .6, edge)
    return {**sheet.save("Yard", cover), **sheet.bare("Yard", edge, cover, .62 * smooth(3.2, 5.2, np.hypot(x, z)) * smooth(0, 1.5, z))}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="change nothing; fail when a file differs")
    args = parser.parse_args()
    files = {**road("Road", 3.0, (-LANE, LANE), 16, 1100), **road("Lane", 2.1, (0.0,), 5, 2100), **circle(), **yard()}
    OUT.mkdir(parents=True, exist_ok=True)
    wrong = []
    for name, data in files.items():
        pixels = np.clip(np.rint(data * 255), 0, 255).astype(np.uint8)
        if args.check:
            path = OUT / name
            if not path.exists() or not np.array_equal(np.asarray(Image.open(path)), pixels):
                wrong.append(name)
            continue
        Image.fromarray(pixels).save(OUT / name, optimize=True)
        print(name, pixels.shape)
    if wrong:
        sys.exit("Out of date: " + ", ".join(wrong))


if __name__ == "__main__":
    main()
