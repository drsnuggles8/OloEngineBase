"""KESTREL farmhouses for the valley (scenery, #2147): of logs, rendered, and house and barn under one roof; plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_farmhouse.py

Three farms so a village is not one house repeated: the dark log house of the Kleinwalsertal with its rows of small white windows
(Riezlern 1956), the rendered house with a boarded gable, a small balcony and a garden fence (Sistrans 1960), and the farm whose
barn goes on behind the living rooms under the same iron roof (Riezlern 1952). Each stays under 15,000 triangles.
"""

import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_village_kit as village  # noqa: E402


class House:
    """What the three share: four wall frames, windows with their snow, chimneys and the bank round the foot."""

    def __init__(self, seed, w, d, back, roof, chimneys, snow):
        self.b, self.rng = art.Builder(finish=True), random.Random(seed)
        self.w, self.d, self.back, self.roof, self.chimneys, self.snow = w, d, back, roof, chimneys, snow
        self.front, self.rear = back + d / 2, back - d / 2
        self.sills, self.seed = [], seed
        b = self.b
        self.walls = {"front": kit.Wall(b, (-w / 2, 0, self.front), 0, w), "right": kit.Wall(b, (w / 2, 0, self.front), 90, d),
                      "back": kit.Wall(b, (w / 2, 0, self.rear), 180, w), "left": kit.Wall(b, (-w / 2, 0, self.rear), 270, d)}

    def gable(self, x):
        return self.roof.y(x - self.w / 2) - 0.015

    def window(self, box, reveal=0.13, shutter=None, glass="glassLace", casing=None, near=False):
        x0, y0, x1, y1 = box
        if near:  # one stands before it
            kit.casement(self.b, x0, y0, x1 - x0, y1 - y0, glass, self.rng, shutters=shutter is not None, shutter=shutter or "TrimJoinery:green", bars=1, reveal=reveal, casing=casing is not None)
            if self.snow:
                kit.sill_snow(self.b, x0, x1, y0, x0 + y0, reveal=reveal)
            return
        village.plain_window(self.b, x0, y0, x1 - x0, y1 - y0, glass, reveal, shutter, casing, self.snow)

    def finish(self, limit, bank, depth=0.36, bare=0.0, step=0.95, rows=7, nz=14, ns=18):
        b = self.b
        eave = self.roof.y(self.w / 2) - 0.55
        self.still = [((-20.0, eave, -20.0), (20.0, 30.0, 20.0))]
        for x, z in self.chimneys:
            y = self.roof.y(x)
            kit.chimney(b, x, z, y - 0.12, y + 1.10, size=0.56)
            if self.snow:
                h = 0.28 + 0.10
                kit.snow_cap(b, x - h, x + h, z - h, z + h, y + 1.065, 0.15, 1.1 + x, n=5)
        if self.snow:
            kit.snow_roof(b, self.roof, depth, seed=self.seed * 0.37 % 9, holes=[(x, z, 0.44) for x, z in self.chimneys], nz=nz, ns=ns, bare=bare)
            kit.icicles(b, self.roof, random.Random(4), count=12, longest=0.4)
            kit.snow_bank(b, (-self.w / 2, self.rear, self.w / 2, self.front), limit, bank, self.seed * 0.13, step=step, rows=rows)
        b.settle(0.030, seed=self.seed % 13, still=self.still)
        return b


def of_logs(snow: bool) -> art.Builder:
    w, d, base, course = 8.20, 7.60, 0.80, 0.26
    kit.FOUNDATION = kit.foundation(w / 2, d / 2 + 0.6)
    h = House(1789, w, d, -0.10, kit.Roof(ridge=7.24, pitch=22.0, half_width=5.02, z0=-4.62, z1=4.72), ((1.5, -1.3),), snow)
    b, rng = h.b, h.rng
    with b.push((0, 0, h.back)):
        village.plain_foot(b, w, d, base - 0.03, seed=21)

    def row(low, high, xs, wide=0.70, half=False):
        o = course / 2 if half else 0.0
        return [(x, base + course * low + o, x + wide, base + course * high + o) for x in xs]

    log = {"front": row(4, 8, (0.85, 2.65, 4.85, 6.65)) + row(13, 17, (1.55, 2.47, 4.60, 5.52)), "right": row(4, 8, (3.70, 5.60), half=True) + row(13, 17, (1.30, 3.70, 5.60), half=True),
           "back": row(5, 8, (1.8, 5.4)) + row(13, 16, (3.75,)), "left": row(4, 8, (1.30, 3.30, 5.30), half=True) + row(13, 17, (1.30, 3.30, 5.30), half=True)}
    door = (1.05, base, 1.97, base + 8.5 * course)
    attic = {"front": [(2.45, 5.78, 3.05, 6.50), (3.80, 5.78, 4.40, 6.50), (5.15, 5.78, 5.75, 6.50)], "back": [(3.80, 5.78, 4.40, 6.40)]}
    for name, wall in h.walls.items():
        gable = name in ("front", "back")
        with wall as frame:
            village.log_wall(b, frame, base, 18, rng, [*log[name], *([door] if name == "right" else [])], course, thick=0.18, lap=0.20, tones=("TrimTimber:dark0", "TrimTimber:dark1", "TrimTimber:hewn"), offset=not gable, bevel=0.0)
            if gable:
                kit.board_wall(b, frame, base + 18 * course - 0.04, h.gable, rng, openings=attic[name], storey=4.6)
                for box in attic[name]:
                    h.window(box, reveal=0.05, casing="TrimJoinery:stain")
            for box in log[name]:
                low = box[1] < 3
                h.window(box, reveal=0.11, shutter="TrimVillage:red" if low and name in ("front", "right") else None, casing="TrimJoinery:stain", near=low and name in ("front", "right"))
            if name == "right":
                kit.plank_door(b, door[0], door[1], door[2] - door[0], door[3] - door[1], rng, reveal=0.11, paint="TrimVillage:red")
                village.steps(b, (door[0] + door[2]) / 2, 1.30, base - 0.01, 0.05, 4, rng, going=0.29, rail=1)
                kit.lean_to(b, 0.45, 3.05, 3.72, 1.10, 0.42, rng, snow=0.20 if snow else 0.0, seed=4.0)
                kit.bench(b, 4.35, 0.0, 0.12, 2.0, rng)
                if snow:
                    kit.snow_cap(b, 4.35, 6.35, 0.11, 0.45, 0.466, 0.10, 2.0)
                    kit.snow_film(b, 0.90, 2.12, 0.08, 0.34, base - 0.012, 3.0, cover=0.45, step=0.07, thick=0.014)
                    village.trodden(b, 0.4, 3.0, 1.30, 3.0, 6.3, [((1.5, 1.3), (1.9, 2.9)), ((1.4, 1.3), (2.7, 2.4))])
                for x, z, size in ((3.25, 0.42, 1.0), (3.62, 0.36, 0.9)):
                    village.milk_can(b, x, 0.0, z, size, 0.05 if snow else 0.0)
            elif name == "left":
                kit.firewood(b, 0.6, 0.02, 0.10, 1.5, 1.05, rng, r=0.11)
                if snow:
                    kit.snow_cap(b, 0.59, 2.12, 0.10, 0.46, 1.115, 0.13, 2.7)
    kit.roof_frame(b, h.roof, w / 2, h.rear, h.front, rng, purlins=(0.0, 0.5, 0.97), rafter=1.0, bevel=0.0)
    kit.shingles(b, h.roof, rng, covered=snow, piece=2.2)
    if not snow:
        village.stone_weights(b, h.roof, rng, rows=(0.34, 0.80), size=0.20, spacing=1.3, clear=[(1, 1.5 / 0.927, -1.3, 0.7)])

    def bank(side, x):
        """Trodden from the road to the door and the bench; as it fell everywhere else."""
        if side == "right":
            return 0.05 + 0.5 * kit.smooth01((x - 6.5) / 0.6) + 0.35 * kit.smooth01((0.5 - x) / 0.5)
        return {"front": 0.48, "back": 0.72, "left": 0.55 if x > 3.3 or x < 0.3 else 0.22}[side]

    return h.finish((-5.3, -5.0, 5.3, 5.0), bank)


def rendered(snow: bool) -> art.Builder:
    w, d, floor, eave = 9.00, 10.20, 2.98, 5.62
    kit.FOUNDATION = kit.foundation(w / 2, d / 2 + 0.8)
    h = House(1807, w, d, -0.70, kit.Roof(ridge=7.52, pitch=22.0, half_width=5.52, z0=-6.55, z1=5.55), ((-1.6, 0.4), (1.9, -3.4)), snow)
    b, rng, coat = h.b, h.rng, "LimeRenderOchre"
    door, up = (1.15, 0.32, 2.17, 2.52), (5.55, floor + 0.14, 6.47, floor + 2.12)
    low = {"front": [(3.35, 1.20, 4.25, 2.35), (5.20, 1.20, 6.10, 2.35), (7.20, 1.20, 8.10, 2.35)], "right": [(1.2, 1.20, 2.1, 2.35), (3.7, 1.20, 4.6, 2.35), (6.6, 1.20, 7.5, 2.35)],
           "back": [(1.6, 1.40, 2.3, 2.25), (6.2, 1.40, 6.9, 2.25)], "left": [(1.2, 1.20, 2.1, 2.35), (4.2, 1.20, 5.1, 2.35), (7.4, 1.20, 8.3, 2.35)]}
    high = {"front": [(1.25, 3.78, 2.15, 4.88), (3.35, 3.78, 4.25, 4.88), (7.20, 3.78, 8.10, 4.88)], "right": [(1.2, 3.78, 2.1, 4.88), (3.7, 3.78, 4.6, 4.88), (6.6, 3.78, 7.5, 4.88)],
            "back": [(4.1, 3.90, 4.9, 4.80)], "left": [(1.2, 3.78, 2.1, 4.88), (4.2, 3.78, 5.1, 4.88), (7.4, 3.78, 8.3, 4.88)]}
    attic = {"front": [(3.10, 5.95, 3.75, 6.70), (5.25, 5.95, 5.90, 6.70)], "back": [(4.15, 5.95, 4.85, 6.65)]}
    with b.push((0, 0, h.back)):
        village.plain_foot(b, w, d, 0.30, seed=22)
    for name, wall in h.walls.items():
        gable = name in ("front", "back")
        with wall as frame:
            top = eave + 0.05 if gable else h.roof.y(w / 2) - 0.02
            village.plaster_wall(b, frame, 0.32, top, [*low[name], *high[name], *([door, up] if name == "front" else [])], reveal=0.13, foot=0.32, material=coat, cell=0.85 if name == "front" else 1.6)
            if gable:
                kit.board_wall(b, frame, eave, h.gable, rng, openings=attic[name], storey=4.6)
                for box in attic[name]:
                    h.window(box, reveal=0.05, casing="TrimJoinery:stain")
            for box in low[name]:
                h.window(box, shutter="TrimJoinery:green" if name != "back" else None, near=name == "front")
            for box in high[name]:
                h.window(box, shutter="TrimJoinery:green" if name == "front" else None, near=name == "front")
            if name == "front":
                kit.plank_door(b, door[0], door[1], door[2] - door[0], door[3] - door[1], rng, paint="TrimJoinery:green")
                village.steps(b, (door[0] + door[2]) / 2, 1.5, 0.31, 0.06, 2, rng, going=0.32)
                kit.plank_door(b, up[0], up[1], up[2] - up[0], up[3] - up[1], rng, way=0.8)
                village.balcony(b, 4.70, 8.55, floor + 0.12, 1.05, rng, brackets=1.75)
                kit.lamp(b, 2.62, 2.45, reach=0.34)
                kit.bench(b, 2.72, 0.0, 0.12, 1.75, rng)
                if snow:
                    kit.snow_cap(b, 2.72, 4.47, 0.11, 0.45, 0.466, 0.10, 2.0)
                    kit.snow_cap(b, 4.75, 8.50, 0.05, 0.90, floor + 0.14, 0.10, 7.0, n=5)
                    kit.snow_cap(b, 4.80, 8.45, 0.95, 1.06, floor + 0.12 + 0.985, 0.07, 3.0)
                    kit.snow_film(b, 0.95, 2.37, 0.10, 0.70, 0.305, 5.0, cover=0.42, lanes=((1.66, 0.3),), step=0.08, thick=0.014)
                    village.trodden(b, 0.35, 3.0, 0.75, 2.9, 7.7, [((1.6, 0.8), (1.9, 2.8)), ((1.7, 0.8), (2.8, 2.2))])
                    village.windrow(b, -0.5, 0.75, 0.55, 1.45, 0.30, 8.0)
                village.broom(b, (2.42, 0.02, 0.32), (2.36, 1.36, 0.05), rng)
            elif name == "left":
                kit.firewood(b, 5.4, 0.02, 0.10, 1.4, 0.95, rng, r=0.11)
                if snow:
                    kit.snow_cap(b, 5.39, 6.82, 0.10, 0.46, 1.015, 0.13, 2.7)
    kit.roof_frame(b, h.roof, w / 2, h.rear, h.front, rng, purlins=(0.0, 0.45, 0.97), rafter=1.05, bevel=0.0)
    kit.shingles(b, h.roof, rng, covered=snow, piece=2.2)
    if not snow:
        for side in (-1, 1):
            village.gutter(b, h.roof, side, down=h.rear + 0.2, foot=0.05, wall=w / 2)
    # The garden in front of the right half, behind its fence.
    z = h.front + 1.85
    village.picket_fence(b, 0.45, w / 2 + 0.25, z, rng)
    with b.push((0.45, 0, z), yaw=90):
        village.picket_fence(b, 0.06, 1.70, 0.0, rng)
    if snow:
        kit.snow_cap(b, 0.45, w / 2 + 0.25, z - 0.02, z + 0.05, 0.90, 0.05, 1.0, n=3)

    def bank(side, x):
        """The way to the door is swept; the garden lies deep."""
        if side == "front":
            return 0.05 + 0.46 * kit.smooth01((x - 4.9) / 0.5)
        return {"right": 0.52, "back": 0.75, "left": 0.52 if x < 5.0 else 0.18}[side]

    return h.finish((-5.75, -7.0, 5.75, 6.4), bank)


def with_barn(snow: bool) -> art.Builder:
    w, d, part, floor = 8.60, 13.60, 5.80, 2.82
    kit.FOUNDATION = kit.foundation(w / 2 + 0.1, d / 2 + 0.5)
    h = House(1795, w, d, -0.35, kit.Roof(ridge=6.66, pitch=20.0, half_width=5.25, z0=-7.72, z1=7.55), ((-1.4, 3.6),), snow)
    b, rng = h.b, h.rng
    low = {"front": [(0.75, 1.10, 1.60, 2.20), (4.15, 1.10, 5.00, 2.20), (6.35, 1.10, 7.20, 2.20)], "right": [(1.2, 1.10, 2.05, 2.20), (3.7, 1.10, 4.55, 2.20)], "left": [(9.2, 1.10, 10.05, 2.20), (11.6, 1.10, 12.45, 2.20)]}
    high = [(1.45, 3.62, 2.25, 4.62), (3.30, 3.62, 4.10, 4.62), (4.55, 3.62, 5.35, 4.62), (6.40, 3.62, 7.20, 4.62)]
    door = (2.35, 0.30, 3.33, 2.42)
    eave = h.roof.y(w / 2) - 0.02
    gate = (3.2, 0.42, 5.6, 3.05)  # in the barn's own frame, right side
    for name, wall in h.walls.items():
        with wall as frame:
            if name == "front":
                living(h, frame, low[name], [door], h.gable, high, floor, rng)
                kit.plank_door(b, door[0], door[1], door[2] - door[0], door[3] - door[1], rng, paint="TrimVillage:red")
                village.steps(b, (door[0] + door[2]) / 2, 1.45, 0.29, 0.06, 2, rng, going=0.32)
                kit.lamp(b, 3.72, 2.35, reach=0.34)
                kit.bench(b, 4.0, 0.0, 0.12, 2.0, rng)
                if snow:
                    kit.snow_cap(b, 4.0, 6.0, 0.11, 0.45, 0.466, 0.10, 2.0)
                    kit.snow_film(b, 2.12, 3.56, 0.10, 0.70, 0.285, 5.0, cover=0.42, lanes=((2.84, 0.3),), step=0.08, thick=0.014)
                    village.trodden(b, 1.5, 4.2, 0.75, 2.9, 9.7, [((2.8, 0.8), (3.0, 2.8)), ((2.9, 0.8), (4.0, 2.2))])
                    village.windrow(b, 0.35, 1.85, 0.55, 1.50, 0.32, 8.0)
                for x, z, size in ((6.35, 0.42, 1.0), (6.72, 0.40, 1.0), (6.55, 0.74, 0.85)):
                    village.milk_can(b, x, 0.0, z, size, 0.05 if snow else 0.0)
            elif name == "back":
                barn_wall(b, frame, h.gable, rng, [(3.3, 3.2, 5.3, 4.9)])
                leafs(b, 3.3, 3.2, 5.3, 4.9, rng, gap=0.0)
            else:
                start = 0.0 if name == "right" else d - part
                with b.push((start, 0, 0)):
                    own = [(x0 - start, y0, x1 - start, y1) for x0, y0, x1, y1 in low[name]]
                    living(h, kit.Wall(b, (0, 0, 0), 0, part), own, [], lambda x: eave, [], floor, rng)
                other = part if name == "right" else 0.0
                with b.push((other, 0, 0)):
                    side = kit.Wall(b, (0, 0, 0), 0, d - part)
                    if name == "right":
                        barn_wall(b, side, lambda x: eave, rng, [gate])
                        leafs(b, *gate, rng)
                        b.approach("gate", (gate[0] + 0.1, 0.6, 0.5), (gate[2] - 0.1, 2.2, 2.2))
                        for k, (z, y) in enumerate(((0.50, 0.34), (1.20, 0.18), (1.90, 0.05))):  # a ramp of big stones for the hay cart
                            for i in range(3):
                                kit.dressed(b, (gate[0] + 0.40 + 0.80 * i, y - 0.32, z), (0.78, 0.64, 0.68), 7 * k + i, bevel=0.03, uneven=0.03)
                        village.cart_wheel(b, 1.6, 0.0, 0.12)
                    else:
                        stalls = [(1.3, 1.30, 1.9, 1.85), (3.3, 1.30, 3.9, 1.85), (6.2, 1.30, 6.8, 1.85)]
                        barn_wall(b, side, lambda x: eave, rng, stalls, stable=True)
                        for box in stalls:
                            h.window(box, reveal=0.06, glass="glassDark")
                        kit.firewood(b, 4.25, 0.02, 0.12, 1.4, 0.85, rng, r=0.11)
                        if snow:
                            kit.snow_cap(b, 4.24, 5.67, 0.12, 0.48, 0.915, 0.13, 2.7)
    kit.roof_frame(b, h.roof, w / 2, h.rear, h.front, rng, purlins=(0.0, 0.5, 0.97), rafter=1.15, bevel=0.0)
    village.corrugated(b, h.roof, rng, wave=0.19, rows=2, rusty=0.55)

    def bank(side, x):
        """The yard before the door and the gate is trodden, the rest lies."""
        if side == "front":
            return 0.05 + 0.42 * kit.smooth01((x - 6.2) / 0.5) + 0.36 * kit.smooth01((1.6 - x) / 0.5)
        if side == "right":
            return 0.50 - 0.45 * kit.smooth01((x - 6.6) / 0.6) + 0.45 * kit.smooth01((x - 11.7) / 0.6)
        return {"back": 0.75, "left": 0.55 if x < 3.9 or x > 6.2 else 0.18}[side]

    return h.finish((-5.55, -8.0, 5.55, 7.8), bank, bare=0.9, step=0.95)


def living(h, frame, low, doors, top, high, floor, rng):
    """The rooms: rendered below, boarded above."""
    b = h.b
    village.rubble_wall(b, frame, 0.0, 0.32, (), below=kit.FOUNDATION, rough=0.016, seed=5, cell=0.5)
    village.plaster_wall(b, frame, 0.30, floor + 0.05, [*low, *doors], reveal=0.13, foot=0.30, cell=0.85 if doors else 1.6)
    kit.board_wall(b, frame, floor, top, rng, openings=high, storey=floor - 0.4)
    for box in low:
        h.window(box, shutter="TrimVillage:red", near=bool(doors))
    for box in high:
        h.window(box, reveal=0.05, casing="TrimJoinery:stain")


def barn_wall(b, frame, top, rng, openings, stable=False):
    foot = 1.15 if stable else 0.42
    if stable:
        kit.rendered_wall(b, frame, 0.0, 2.10, openings, foot=0.0, material="LimeRenderGrey")
        b.box((frame.length / 2, -kit.FOUNDATION / 2, -0.12), (frame.length, kit.FOUNDATION, 0.22), "RubbleStone")
        foot, openings = 2.06, []
    else:
        village.rubble_wall(b, frame, 0.0, foot, (), below=kit.FOUNDATION, rough=0.02, seed=9, cell=0.5)
    b.box((frame.length / 2, foot + 0.05, -0.02), (frame.length - 0.04, 0.17, 0.20), kit.HEWN, bevel=0.012)
    village.loose_boards(b, frame.length, foot + 0.10, top, rng, openings=openings, board=0.27, tones=("TrimTimber:dark0", "TrimTimber:dark1", "TrimTimber:hewn", "TrimTimber:grey1"))


def leafs(b, x0, y0, x1, y1, rng, gap=0.13):
    """A pair of ledged barn doors of the wall's own boards."""
    m = (x0 + x1) / 2
    b.poly([(x0 - 0.15, y0 - 0.05, -0.032), (x1 + 0.15, y0 - 0.05, -0.032), (x1 + 0.15, y1 + 0.12, -0.032), (x0 - 0.15, y1 + 0.12, -0.032)], kit.DARK[2])  # behind the joints
    for a, c, hinge in ((x0 + 0.03, m - 0.01, 0), (m + 0.01, x1 - 0.03, 1)):
        n = round((c - a) / 0.22)
        for k in range(n):
            p, q = a + (c - a) * k / n + 0.004, a + (c - a) * (k + 1) / n - 0.004
            b.plate([(p, y0 + gap, 0.02), (q, y0 + gap, 0.02), (q, y1 - 0.03, 0.02), (p, y1 - 0.03, 0.02)], (0, 0, 1), 0.03, rng.choice(("TrimTimber:hewn", "TrimTimber:grey0", "TrimTimber:grey1")))
        for y in (y0 + 0.42, y1 - 0.34):
            kit.member(b, a + 0.02, y - 0.06, c - 0.02, y + 0.06, 0.05, 0.084, "TrimTimber:grey1", 0.006)
            s = a if hinge == 0 else c - 0.7 * (c - a)
            kit.member(b, s, y - 0.02, s + 0.7 * (c - a), y + 0.02, 0.084, 0.092, "TrimJoinery:iron", 0.0, sides="tb")
    for x in (x0 - 0.08, x1 + 0.08):
        kit.member(b, x - 0.09, y0 + 0.08, x + 0.09, y1, -0.02, 0.07, kit.HEWN, 0.010)
    kit.member(b, x0 - 0.26, y1, x1 + 0.26, y1 + 0.18, -0.02, 0.09, kit.HEWN, 0.012)


if __name__ == "__main__":
    parts = {}
    for name, make in (("FarmhouseLog", of_logs), ("FarmhouseRendered", rendered), ("FarmhouseBarn", with_barn)):
        parts[name], parts[name + "Snow"] = make(False), make(True)
    art.run(__file__, parts)
