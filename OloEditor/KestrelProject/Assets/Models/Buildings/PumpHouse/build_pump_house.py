"""KESTREL 1960s pump house with its reservoir (kestrel.building.reservoir, 10 x 5 x 8 m), plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_pump_house.py

Water for the first snow guns (#2147, from 1963): a small house in grey cement render for the pump, with a steel gate, louvres and
the supply coming in on insulators, and beside it the concrete roof of the reservoir that lies in the ground, its hatch, vents
and valves.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_village_kit as village  # noqa: E402

HX, HZ, W, D = -2.35, -0.25, 4.30, 5.10  # the house: middle and size
ROOF = kit.Roof(ridge=4.86, pitch=26.0, half_width=2.62, z0=-3.02, z1=3.12)  # in the house's frame
TANK = (0.75, -3.82, 4.70, 3.80)  # x0, z0, x1, z1
TOP = 1.05
GREY, CONCRETE = "LimeRenderGrey", "Concrete"
kit.FOUNDATION = kit.foundation(4.8, 3.5)
GATE = (1.30, 0.10, 3.00, 2.45)
WINDOWS = {"right": [(1.0, 2.30, 1.9, 2.85), (3.2, 2.30, 4.1, 2.85)], "left": [(0.9, 1.55, 1.7, 2.45), (3.3, 1.55, 4.1, 2.45)], "back": [(1.7, 1.55, 2.6, 2.45)], "front": []}


def pump_house(snow: bool) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1963)
    walls = {"front": kit.Wall(b, (HX - W / 2, 0, HZ + D / 2), 0, W), "right": kit.Wall(b, (HX + W / 2, 0, HZ + D / 2), 90, D),
             "back": kit.Wall(b, (HX + W / 2, 0, HZ - D / 2), 180, W), "left": kit.Wall(b, (HX - W / 2, 0, HZ - D / 2), 270, D)}
    eave = ROOF.y(W / 2) - 0.02
    for name, wall in walls.items():
        gable = name in ("front", "back")
        with wall as w:
            holes = [*WINDOWS[name], *([GATE] if name == "front" else [])]
            village.plaster_wall(b, w, 0.10, eave, holes, reveal=0.13, uneven=0.008, cell=1.0, foot=0.05, material=GREY)
            if gable:
                b.poly([(0, eave, 0), (w.length, eave, 0), (w.length / 2, ROOF.ridge - 0.02, 0)], GREY)
            # A footing of rough concrete that goes down into the ground.
            over = 0.16 if gable else -0.56  # the side strips end against the front's and the back's
            b.box((w.length / 2, (0.12 - kit.FOUNDATION) / 2, -0.10), (w.length + over, 0.12 + kit.FOUNDATION, 0.36), CONCRETE, bevel=0.02)
            for x0, y0, x1, y1 in WINDOWS[name]:
                if name == "right":
                    louvre(b, x0, y0, x1, y1)
                else:
                    kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassDark", rng, shutters=False, bars=1, casing=False, far=name == "back")
            if name == "front":
                village.gate(b, GATE[0] + 0.16, GATE[1], GATE[2] - GATE[0] - 0.32, GATE[3] - GATE[1] - 0.20, rng, tones=("TrimJoinery:green0", "TrimJoinery:green1"), reveal=0.12)
                b.box((2.15, (0.09 - kit.FOUNDATION) / 2, 0.42), (2.3, 0.09 + kit.FOUNDATION, 0.70), CONCRETE, bevel=0.02)
                b.picture(1.25, 2.82, 1.80, 0.54, 0.036, 0.036, "TrimVillage:signPump", "TrimJoinery:stain", margin=0.036)
                kit.lamp(b, 3.42, 2.55, reach=0.36)
                louvre(b, 1.80, 3.72, 2.50, 4.12, deep=0.0)
            elif name == "left":
                supply(b, 2.5, 3.0)
    with b.push((HX, 0, HZ)):
        kit.roof_frame(b, ROOF, W / 2, -D / 2, D / 2, rng, purlins=(0.0, 0.97), rafter=0.85)
        village.corrugated(b, ROOF, rng, rusty=0.12)
        if not snow:
            village.gutter(b, ROOF, 1, down=2.75, foot=0.12, wall=W / 2)
    reservoir(b, rng)
    if snow:
        under_snow(b, walls)
    return b


def louvre(b, x0, y0, x1, y1, deep=0.10):
    """A ventilation opening with fixed slats, dark behind."""
    b.poly([(x0, y0, -deep + 0.012), (x1, y0, -deep + 0.012), (x1, y1, -deep + 0.012), (x0, y1, -deep + 0.012)], "BlackRubber")
    n = max(4, round((y1 - y0) / 0.085))
    for k in range(n):
        y = y0 + (y1 - y0) * (k + 0.35) / n
        b.plate([(x0 + 0.03, y + 0.045, -deep + 0.018), (x1 - 0.03, y + 0.045, -deep + 0.018), (x1 - 0.03, y - 0.012, -deep + 0.075), (x0 + 0.03, y - 0.012, -deep + 0.075)], (0, 1, 1), 0.006, "TrimJoinery:zinc")
    for a, c, e, f in ((x0 - 0.02, y0 - 0.02, x0 + 0.035, y1 + 0.02), (x1 - 0.035, y0 - 0.02, x1 + 0.02, y1 + 0.02), (x0 + 0.035, y1 - 0.03, x1 - 0.035, y1 + 0.02), (x0 + 0.035, y0 - 0.02, x1 - 0.035, y0 + 0.03)):
        kit.member(b, a, c, e, f, -deep, -deep + 0.095 if deep else 0.095, "TrimJoinery:zinc", 0.005)


def supply(b, x, y):
    """Three-phase supply on porcelain insulators, and the conduit down to the switch box."""
    b.box((x, y - 0.02, 0.05), (1.10, 0.075, 0.075), "TrimJoinery:iron", bevel=0.006)
    for k in (-1, 0, 1):
        px = x + 0.42 * k
        b.tube((px, y + 0.01, 0.07), (px, y + 0.10, 0.07), 0.010, "TrimJoinery:iron", sides=6)
        b.lathe((px, y + 0.09, 0.07), (0, 1, 0), [(0.0, -0.01), (0.042, -0.005), (0.030, 0.03), (0.044, 0.045), (0.028, 0.075), (0.032, 0.095), (0.0, 0.108)], "TrimJoinery:white", segments=10)
    b.pipe([(x, y - 0.05, 0.04), (x, 1.60, 0.04)], 0.018, "TrimJoinery:zinc", sides=7)
    b.box((x, 1.40, 0.09), (0.40, 0.55, 0.17), "TrimJoinery:zinc", bevel=0.012)
    b.box((x, 1.40, 0.182), (0.33, 0.47, 0.012), "TrimJoinery:green0", bevel=0.004)


def reservoir(b, rng):
    """The tank's walls just clear the ground; on its roof the hatch, two vents and a rail, in front the main with its valve."""
    x0, z0, x1, z1 = TANK
    for origin, yaw, length in (((x0, 0, z1), 0, x1 - x0), ((x1, 0, z1), 90, z1 - z0), ((x1, 0, z0), 180, x1 - x0), ((x0, 0, z0), 270, z1 - z0)):
        with kit.Wall(b, origin, yaw, length) as w:
            kit.rendered_wall(b, w, 0.0, TOP, (), foot=-0.05, material=CONCRETE)
            b.box((length / 2, -kit.FOUNDATION / 2, -0.10), (length, kit.FOUNDATION, 0.20), CONCRETE)
            for k in range(1, round(length / 1.25)):  # the joints the shuttering boards left
                x = length * k / round(length / 1.25)
                kit.member(b, x - 0.05, 0.02, x + 0.05, TOP, 0.0, 0.018, CONCRETE, 0.008, edges="lr", sides="lr")
    b.box(((x0 + x1) / 2, TOP + 0.075, (z0 + z1) / 2), (x1 - x0 + 0.24, 0.15, z1 - z0 + 0.24), CONCRETE, bevel=0.025)
    t = TOP + 0.15
    # Hatch: a kerb and a lid of chequered plate on two hinges, with a ring and a lock.
    hx, hz = 3.55, -2.25
    b.box((hx, t + 0.10, hz), (1.02, 0.20, 1.02), CONCRETE, bevel=0.02)
    b.box((hx, t + 0.225, hz), (1.10, 0.045, 1.10), "TrimJoinery:zinc", bevel=0.012)
    for dx in (-0.32, 0.32):
        b.tube((hx + dx - 0.08, t + 0.255, hz - 0.54), (hx + dx + 0.08, t + 0.255, hz - 0.54), 0.022, "TrimJoinery:iron", sides=8)
    b.pipe([(hx - 0.10, t + 0.245, hz + 0.38), (hx - 0.10, t + 0.32, hz + 0.38), (hx + 0.10, t + 0.32, hz + 0.38), (hx + 0.10, t + 0.245, hz + 0.38)], 0.011, "TrimJoinery:iron", sides=6, bend=0.03, steps=2)
    for vx, vz in ((1.55, -2.5), (4.05, 1.9)):
        b.lathe((vx, t, vz), (0, 1, 0), [(0.17, 0.0), (0.15, 0.03), (0.085, 0.05), (0.085, 0.62), (0.0, 0.62)], "TrimJoinery:zinc", segments=12)
        b.lathe((vx, t + 0.60, vz), (0, 1, 0), [(0.0, 0.02), (0.19, 0.0), (0.20, 0.05), (0.12, 0.15), (0.0, 0.18)], "TrimJoinery:zinc", segments=12)
    rail(b, [(x0 + 0.05, z1 - 0.02), (x1 - 0.05, z1 - 0.02), (x1 - 0.05, z0 + 0.05)], t)
    # Suction and pressure mains between tank and house, each with flanges and a valve.
    for z, wheel in ((0.9, "TrimJoinery:red"), (0.15, "TrimJoinery:green0")):
        a, c, y = HX + W / 2 - 0.05, x0 + 0.05, 0.56
        b.tube((a, y, z), (c, y, z), 0.105, "TrimVillage:rust" if z < 0.5 else "TrimJoinery:zinc", sides=14, caps=False)
        for x in (a + 0.09, c - 0.10, (a + c) / 2 - 0.17, (a + c) / 2 + 0.17):
            b.lathe((x - 0.018, y, z), (1, 0, 0), [(0.10, 0.0), (0.165, 0.0), (0.165, 0.036), (0.10, 0.036)], "TrimJoinery:iron", segments=14)
        m = (a + c) / 2
        b.lathe((m, y + 0.06, z), (0, 1, 0), [(0.12, 0.0), (0.12, 0.10), (0.05, 0.16), (0.05, 0.27), (0.018, 0.28), (0.018, 0.42), (0.0, 0.42)], "TrimJoinery:iron", segments=12)
        b.torus((m, y + 0.45, z), (0, 1, 0), 0.135, 0.014, wheel, segments=18, sides=6)
        for k in range(3):
            turn = math.pi * k / 3
            b.tube((m - 0.13 * math.cos(turn), y + 0.45, z - 0.13 * math.sin(turn)), (m + 0.13 * math.cos(turn), y + 0.45, z + 0.13 * math.sin(turn)), 0.008, wheel, sides=5, caps=False)
        b.box((m, y - 0.10 - (y - 0.10 + kit.FOUNDATION) / 2, z), (0.26, y - 0.10 + kit.FOUNDATION, 0.24), CONCRETE, bevel=0.015)


def rail(b, line, y):
    """A pipe rail along `line` (x, z), with posts at its corners and every two metres."""
    for (ax, az), (cx, cz) in zip(line, line[1:]):
        n = max(1, round(math.hypot(cx - ax, cz - az) / 2.0))
        for k in range(n + 1):
            x, z = ax + (cx - ax) * k / n, az + (cz - az) * k / n
            b.tube((x, y, z), (x, y + 0.98, z), 0.021, "TrimJoinery:zinc", sides=8, caps=False)
            b.lathe((x, y, z), (0, 1, 0), [(0.06, 0.0), (0.06, 0.012), (0.022, 0.016)], "TrimJoinery:zinc", segments=8)
        for up in (0.52, 0.98):
            b.tube((ax, y + up, az), (cx, y + up, cz), 0.021 if up > 0.9 else 0.015, "TrimJoinery:zinc", sides=8)


def under_snow(b, walls):
    with b.push((HX, 0, HZ)):
        kit.snow_roof(b, ROOF, 0.28, seed=2.2, nz=20, ns=26, bare=0.55)
        kit.icicles(b, ROOF, random.Random(3), count=22)
    x0, z0, x1, z1 = TANK
    t = TOP + 0.15
    kit.snow_cap(b, x0 - 0.10, x1 + 0.10, z0 - 0.10, z1 + 0.10, t, 0.24, 4.4, n=10)
    kit.snow_cap(b, 3.02, 4.08, -2.78, -1.72, t + 0.246, 0.20, 1.0)
    for vx, vz in ((1.55, -2.5), (4.05, 1.9)):
        kit.snow_cap(b, vx - 0.17, vx + 0.17, vz - 0.17, vz + 0.17, t + 0.70, 0.14, vx)

    def bank(side, x):
        if side == "front":  # trodden to the gate
            return 0.03 + 0.42 * kit.smooth01((0.9 - x) / 0.5) + 0.20 * kit.smooth01((x - W + 0.7) / 0.5)
        return {"right": 0.22, "back": 0.75, "left": 0.55}[side]

    kit.snow_bank(b, (HX - W / 2 - 0.06, HZ - D / 2 - 0.10, HX + W / 2 + 0.06, HZ + D / 2 + 0.08), (-5.0, -4.0, x0 + 0.25, 4.0), bank, 7.7, step=0.50, rows=9)
    kit.snow_bank(b, (x0, z0, x1, z1), (HX + W / 2 - 0.20, -4.0, 5.0, 4.0), lambda side, x: {"front": 0.34, "right": 0.55, "back": 0.70, "left": 0.24}[side], 3.4, step=0.50, rows=9)
    with walls["front"]:
        kit.snow_cap(b, 1.21, 3.09, 0.0, 0.05, 3.396, 0.05, 1.0, n=3)
        kit.snow_film(b, 1.02, 3.28, 0.10, 0.76, 0.088, 9.0, cover=0.55, lanes=((2.15, 0.45),), step=0.085, thick=0.016)
        village.trodden(b, 0.95, 3.6, 0.72, 1.66, 4.2, [((2.1, 0.8), (2.3, 1.6)), ((2.2, 0.8), (3.3, 1.5))])
    with walls["left"]:
        for wx0, y0, wx1, _ in WINDOWS["left"]:
            kit.sill_snow(b, wx0, wx1, y0, wx0)


if __name__ == "__main__":
    art.run(__file__, {"PumpHouse": pump_house(False), "PumpHouseSnow": pump_house(True)})
