"""KESTREL 1950s groomer depot (kestrel.building.groomer_depot, 10 x 5 x 8 m): plain, with a gate open, and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_groomer_depot.py

Where the snow rollers stand, and later the first tracked groomer (#2147): a machine shed of rubble and boards under roofing
iron, like the ski hut at Truebsee in 1961, with two gates wide enough for a machine. The snow has slid off the ridge.
"""

import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_village_kit as village  # noqa: E402

W, D, BACK = 8.60, 6.30, -0.56
PIER = 0.46  # how far the front's rubble goes round the corner
BASE, HEAD = 1.05, 3.02  # top of the rubble at the sides, top of the gates
ROOF = kit.Roof(ridge=4.86, pitch=17.5, half_width=4.92, z0=-3.90, z1=3.90)
GATES = ((0.66, 0.06, 3.76, 2.90), (4.84, 0.06, 7.94, 2.90))
FLUE = (2.35, -1.9)
kit.FOUNDATION = kit.foundation(W / 2 + 0.2, D / 2 + 0.6)


def depot(snow: bool, open_gate: bool = False) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1952)
    front, rear = BACK + D / 2, BACK - D / 2
    walls = {"front": kit.Wall(b, (-W / 2, 0, front), 0, W), "right": kit.Wall(b, (W / 2, 0, front), 90, D),
             "back": kit.Wall(b, (W / 2, 0, rear), 180, W), "left": kit.Wall(b, (-W / 2, 0, rear), 270, D)}
    windows = {"right": [(1.30, 1.62, 2.20, 2.42), (4.10, 1.62, 5.00, 2.42)], "left": [(1.55, 1.62, 2.45, 2.42)], "back": [(2.1, 1.62, 3.0, 2.42), (5.6, 1.62, 6.5, 2.42)]}
    for name, wall in walls.items():
        gable = name in ("front", "back")
        top = (lambda x: ROOF.y(x - W / 2) - 0.015) if gable else (lambda x: ROOF.y(W / 2) - 0.015)
        with wall as w:
            if name == "front":
                village.rubble_wall(b, w, 0.0, HEAD + 0.04, [(x0, 0.0, x1, y1) for x0, _, x1, y1 in GATES], reveal=0.34, below=kit.FOUNDATION, rough=0.024, seed=3)
                kit.board_wall(b, w, HEAD, top, rng, storey=HEAD - 1.1, board=0.22)
                for k, (x0, y0, x1, y1) in enumerate(GATES):
                    village.gate(b, x0 + 0.17, y0, x1 - x0 - 0.34, y1 - y0 - 0.22, rng, reveal=0.12, swing=(104.0, 97.0) if open_gate and k == 0 else (0.0, 0.0))
                    kit.lamp(b, (x0 + x1) / 2, HEAD + 0.30, reach=0.46)
                # The concrete apron. Under closed gates it goes in to behind the boards, or the wall's foundation shows there in the
                # very plane of the ground; behind an open one lies the floor.
                back = -0.02 if open_gate else -0.30
                b.box((W / 2, (0.05 - kit.FOUNDATION) / 2, (0.74 + back) / 2), (W - 0.5, 0.05 + kit.FOUNDATION, 0.74 - back), "Concrete", bevel=0.02)
            else:
                village.rubble_wall(b, w, 0.0, BASE, (), below=kit.FOUNDATION, rough=0.024, seed={"right": 5, "back": 6, "left": 7}[name])
                # The front's piers go on round the corner to their full height; the boards begin behind them.
                a, c = (0.0, W) if gable else (PIER, D) if name == "right" else (0.0, D - PIER)
                b.box(((a + c) / 2, BASE + 0.05, -0.03), (c - a + (0.06 if gable else 0.0), 0.14, 0.22), kit.HEWN, bevel=0.012)
                with b.push((a, 0, 0)):
                    kit.board_wall(b, kit.Wall(b, (0, 0, 0), 0, c - a), BASE + 0.10, (lambda x, a=a, top=top: top(x + a)), rng, openings=[(x0 - a, y0, x1 - a, y1) for x0, y0, x1, y1 in windows[name]], tip=0.0, storey=0.15, board=0.22)
                if not gable:
                    with b.push((0.0 if name == "right" else D - PIER, 0, 0)):
                        village.rubble_wall(b, kit.Wall(b, (0, 0, 0), 0, PIER), BASE - 0.02, HEAD + 0.04, (), below=0.0, rough=0.02, seed=8)
                        b.box((PIER / 2, (HEAD + 0.03 + ROOF.y(W / 2)) / 2, -0.08), (PIER, ROOF.y(W / 2) - HEAD - 0.05, 0.14), kit.HEWN, bevel=0.012)  # the wall plate on the pier
                for x0, y0, x1, y1 in windows[name]:
                    kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassDark", rng, shutters=False, bars=1, reveal=0.05, far=name == "back")
            if name == "right":
                village.drum(b, 2.75, 0.0, 0.42, "TrimJoinery:green0")
                village.drum(b, 3.40, 0.0, 0.38, "TrimVillage:rust")
                village.ladder(b, 1.0, 5.4, 2.86, 0.13, rng)
            elif name == "left":
                kit.firewood(b, 3.35, 0.02, 0.10, 1.9, 0.85, rng)
                shovels(b, 1.0)
    for x, z, yaw, seed in ((W / 2, front, 0, 1), (W / 2, rear, 90, 2), (-W / 2, rear, 180, 3), (-W / 2, front, 270, 4)):
        village.quoins(b, x, z, -kit.FOUNDATION, HEAD if z == front else BASE - 0.02, yaw, seed)
    kit.roof_frame(b, ROOF, W / 2, rear, front, rng, purlins=(0.0, 0.5, 0.97), rafter=0.95)
    village.corrugated(b, ROOF, rng, rusty=0.38)
    flue(b, *FLUE)
    if open_gate:
        inside(b, front, rear, rng)
    if snow:
        under_snow(b, walls, windows)
    b.settle(0.014, seed=2.5, still=[((-9.0, HEAD - 0.1, -9.0), (9.0, 9.0, 9.0))])
    return b


def shovels(b, x):
    """Two snow shovels leaning by the corner: ash handles, tinned blades."""
    for k, (dx, lean) in enumerate(((0.0, 0.10), (0.42, -0.07))):
        foot, head = (x + dx, 0.03, 0.44), (x + dx + lean, 1.46, 0.10)
        b.tube((foot[0] + lean * 0.22, 0.34, 0.37), head, 0.017, "TrimTimber:brown0", sides=7)
        b.beam((head[0] - 0.07, head[1], head[2]), (head[0] + 0.07, head[1], head[2]), 0.032, 0.032, "TrimTimber:brown0", bevel=0.006)
        with b.push_axes((foot[0] + lean * 0.12, 0.21, 0.405), (1, 0, 0), (lean * 0.3, 1.0, -0.20)):
            b.sheet(lambda u, v: ((u - 0.5) * 0.36, (v - 0.5) * 0.38, 0.05 * (2 * u - 1) ** 2), 6, 1, "TrimJoinery:zinc", facing=(0, 0, 1))
            b.sheet(lambda u, v: ((u - 0.5) * 0.36, (v - 0.5) * 0.38, 0.05 * (2 * u - 1) ** 2 - 0.003), 6, 1, "TrimJoinery:zinc", facing=(0, 0, -1))


def flue(b, x, z):
    """The stove's iron pipe with its cowl and a guy wire."""
    y = ROOF.y(x)
    b.lathe((x, y - 0.05, z), (0, 1, 0), [(0.20, 0.0), (0.17, 0.10), (0.078, 0.17), (0.078, 0.98), (0.086, 0.98), (0.086, 1.02), (0.0, 1.02)], "TrimJoinery:zinc", segments=12)
    b.lathe((x, y + 1.06, z), (0, 1, 0), [(0.15, 0.0), (0.0, 0.09)], "TrimVillage:rust", segments=12)
    b.lathe((x, y + 1.06, z), (0, 1, 0), [(0.0, 0.002), (0.15, 0.0)], "TrimVillage:rust", segments=12)
    for k in range(3):
        a = 2.094 * k
        import math

        b.tube((x + 0.082 * math.cos(a), y + 0.94, z + 0.082 * math.sin(a)), (x + 0.10 * math.cos(a), y + 1.07, z + 0.10 * math.sin(a)), 0.006, "TrimJoinery:iron", sides=4, caps=False)


def inside(b, front, rear, rng):
    """What the open gate shows: a concrete floor, boarded walls in the dark, a workbench, a drum and a rack of tools."""
    x0, x1, z0, z1 = -W / 2 + 0.30, W / 2 - 0.30, rear + 0.30, front - 0.20
    b.poly([(x0, 0.055, z1 + 0.4), (x1, 0.055, z1 + 0.4), (x1, 0.055, z0), (x0, 0.055, z0)], "Concrete")
    for origin, yaw, length in (((x0, 0, z0), 0, x1 - x0), ((x0, 0, z1), 90, z1 - z0), ((x1, 0, z0), 270, z1 - z0)):
        with kit.Wall(b, origin, yaw, length):
            n = round(length / 0.24)
            for k in range(n):
                a, c = length * k / n, length * (k + 1) / n
                # The back wall goes up into the gable, the side walls to the eave.
                ya, yc = (ROOF.y(x0 + a) - 0.02, ROOF.y(x0 + c) - 0.02) if yaw == 0 else (ROOF.y(x1) - 0.02,) * 2
                b.poly([(a, 0.05, 0.0), (c, 0.05, 0.0), (c, yc, 0.0), (a, ya, 0.0)], rng.choice(kit.DARK))
    kit.plank(b, (-2.1, 0.90, z0 + 0.38), (2.9, 0.06, 0.62), "TrimTimber:brown0", rng, bevel=0.01)
    for x in (-3.4, -0.8):
        for z in (z0 + 0.14, z0 + 0.62):
            b.box((x, 0.47, z), (0.09, 0.84, 0.09), kit.HEWN, bevel=0.008)
    b.box((-2.1, 1.75, z0 + 0.16), (2.9, 0.035, 0.24), "TrimTimber:grey1")
    for k in range(5):
        village.drum(b, -3.2 + k * 0.42, 1.77, z0 + 0.17, rng.choice(("TrimJoinery:green1", "TrimVillage:rust", "TrimJoinery:zinc", "TrimJoinery:red")), radius=0.06 + 0.02 * (k % 3), height=0.20 + 0.05 * (k % 2))
    village.drum(b, -3.55, 0.055, z0 + 1.35, "TrimVillage:rust")


def under_snow(b, walls, windows):
    kit.snow_roof(b, ROOF, 0.32, seed=9.4, nz=26, ns=36, bare=1.15)
    kit.icicles(b, ROOF, random.Random(9), count=30, longest=0.42)

    def bank(side, x):
        """The yard is cleared to the gates; what slid off the roof lies along both sides."""
        if side == "front":
            return 0.05
        return {"right": 0.72 if x > 3.9 or x < 1.6 else 0.30, "back": 0.80, "left": 0.70 if 1.8 < x < 3.0 else 0.30}[side]

    kit.snow_bank(b, (-W / 2, BACK - D / 2, W / 2, BACK + D / 2), (-5.0, -4.0, 5.0, 4.0), bank, 6.4)
    for name, wall in walls.items():
        with wall:
            for x0, y0, x1, _ in windows.get(name, []):
                kit.sill_snow(b, x0, x1, y0, x0, reveal=0.05)
            if name == "front":
                # Packed onto the apron by boots and tracks, scraped off in front of each gate.
                kit.snow_film(b, 0.27, W - 0.27, 0.16, 0.72, 0.048, 6.0, cover=0.56, lanes=[((q[0] + q[2]) / 2, 0.75) for q in GATES], step=0.10, thick=0.016)
            if name == "right":
                kit.snow_cap(b, 2.53, 2.97, 0.20, 0.64, 0.865, 0.11, 1.0)
                kit.snow_cap(b, 3.18, 3.62, 0.16, 0.60, 0.865, 0.10, 2.0)
                kit.snow_cap(b, 1.0, 5.4, 0.10, 0.17, 2.86 + 0.40, 0.06, 3.0, n=3)
            elif name == "left":
                kit.snow_cap(b, 3.34, 5.27, 0.10, 0.46, 0.915, 0.12, 2.7)


if __name__ == "__main__":
    art.run(__file__, {"GroomerDepot": depot(False), "GroomerDepotOpen": depot(False, open_gate=True), "GroomerDepotSnow": depot(True)})
