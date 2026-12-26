"""Station machinery and houses of the T-bar, the double chair and the rope tow (#2147 part 2).

Portals, hung and standing wheels, motors, gearboxes, tension weights, switch cabinets and an attendant's hut,
on top of the shared lift and Alpine kits. The T-bar drive follows the photograph from Igls, January 1960
(OloEditor/KestrelProject/docs/content/reference/t-bar-drive-igls-1960.jpg): a plate girder on two splayed
legs, the wheel hung under it, the motor boarded in below, a switch cabinet on its conduit.

Conventions: Assets/Models/Lifts/README.md. Whatever stands on the ground reaches `DEEP` below it.
"""

from __future__ import annotations

import json
import math
import random
from pathlib import Path

import kestrel_alpine_kit as kit
import kestrel_lift_kit as lift
from kestrel_art import Builder
from kestrel_slope_kit import hang, plank_fence, snow_bank, snow_line, snow_mound, snow_pad
from kestrel_snow import smooth01, wild

DEEP = lift.STATION_FOUNDATION
GREEN, GREY, ZINC, STEEL, RUBBER, CONCRETE, WHITE = lift.GREEN, lift.GREY, lift.ZINC, lift.STEEL, lift.RUBBER, lift.CONCRETE, lift.WHITE
WORN = lift.WORN
CABLE = "TrimLift:rubber"
PLANKS = kit.GREY  # a station takes its boards from the sheet its walls use


def block(b: Builder, x: float, z: float, top: float, width: float, depth: float, bevel: float = 0.035):
    """A concrete foundation from `top` down to wherever sloping ground may lie."""
    lift.cast(b, (x, (top - DEEP) / 2, z), (width, top + DEEP, depth), bevel)


def fence(b: Builder, points, rng: random.Random, side: int = 1, snow: float = 0.0):
    """The queue's plank fence, on posts that reach as deep as the station does."""
    plank_fence(b, points, rng, below=DEEP, side=side, snow=snow, planks=PLANKS, post=kit.GREY[0], iron="TrimJoinery:iron")


def anchor_bolts(b: Builder, x: float, y: float, z: float, wide: float, deep: float, size: float = 0.016):
    for sx in (-1, 1):
        for sz in (-1, 1):
            b.tube((x + sx * wide / 2, y, z + sz * deep / 2), (x + sx * wide / 2, y + 0.045, z + sz * deep / 2), size, ZINC, sides=6)


def girder(b: Builder, x0: float, x1: float, y: float, z: float, height: float, width: float, material: str = GREEN, stiffeners=(), splices=(), web: float = 0.016, flange: float = 0.022):
    """A welded plate girder along X with its middle at (y, z): stiffeners at `stiffeners`, bolted splices at `splices`."""
    b.section((x0, y, z), (x1, y, z), lift.i_beam(height, width, web, flange), material)
    inner = height - 2 * flange
    for x in stiffeners:
        for sz in (-1, 1):
            b.box((x, y, z + sz * (web + width) / 4), (0.012, inner - 0.004, (width - web) / 2 - 0.006), material)
    for x in splices:
        for sz in (-1, 1):
            b.box((x, y, z + sz * (web / 2 + 0.006)), (0.34, inner - 0.07, 0.012), material, bevel=0.002)
            for bx in (-0.125, -0.055, 0.055, 0.125):
                for by in (-0.33, 0.0, 0.33):
                    lift.bolt(b, (x + bx, y + by * inner, z + sz * (web / 2 + 0.012)), (0, 0, sz), 0.013)
        b.box((x, y + height / 2 + 0.006, z), (0.42, 0.012, width - 0.02), material, bevel=0.002)


def splayed_leg(b: Builder, x: float, foot_y: float, top_y: float, foot_z: float, top_z: float, material: str = GREEN, lean: float = 0.0, depth: float = 0.16, base: float = 0.0):
    """A portal leg: two channels that spread along the line, joined by a gusset at the head and flats between.

    `lean` moves the foot outwards along X; `base` is the ground its footing stands in.
    """
    out = math.copysign(1.0, x)
    block(b, x + out * lean, 0.0, base + 0.16, 0.62, 2 * foot_z + 0.56)
    at = lambda t: (x + out * lean * (1 - t), foot_y + (top_y - foot_y) * t, foot_z + (top_z - foot_z) * t)  # noqa: E731
    for sz in (-1, 1):
        (xa, ya, za), (xc, yc, zc) = at(0.0), at(1.0)
        b.section((xa, ya, sz * za), (xc, yc, sz * zc), lift.channel(depth, 0.065, 0.010, flip=sz > 0), material, up=(1, 0, 0))
        b.box((xa, foot_y + 0.010, sz * za), (0.34, 0.020, 0.30), material, bevel=0.003)
        anchor_bolts(b, xa, foot_y + 0.02, sz * za, 0.25, 0.20)
        b.plate([(xa - 0.006, foot_y + 0.02, sz * (za - 0.12)), (xa - 0.006, foot_y + 0.02, sz * (za + 0.12)), (xa - 0.006, foot_y + 0.26, sz * (za - 0.01))], (1, 0, 0), 0.012, material)
    for t in (0.20, 0.42, 0.62):
        xx, yy, zz = at(t)
        for face in (-1, 1):
            b.box((xx + face * (depth / 2 + 0.005), yy, 0), (0.010, 0.10, 2 * zz + 0.05), material, bevel=0.002)
            for sz in (-1, 1):
                lift.bolt(b, (xx + face * (depth / 2 + 0.010), yy, sz * zz), (face, 0, 0), 0.012)
    xa, ya, za = at(0.76)
    xc, yc, zc = at(1.0)
    for face in (-1, 1):
        fx = face * (depth / 2 + 0.002)
        b.plate([(xa + fx, ya, -za - 0.02), (xa + fx, ya, za + 0.02), (xc + fx, yc, zc + 0.05), (xc + fx, yc, -zc - 0.05)], (face, 0, 0), 0.010, material)
        for t in (0.80, 0.88, 0.95):
            px, py, pz = at(t)
            for sz in (-1, 1):
                lift.bolt(b, (px + face * (depth / 2 + 0.012), py, sz * pz), (face, 0, 0), 0.012)
    b.box((xc, top_y + 0.010, 0), (0.30, 0.022, 2 * top_z + 0.24), material, bevel=0.003)


def spoked_wheel(b: Builder, height: float, radius: float, spokes: int = 10, hub: float = 0.17, rise: float = 0.17, material: str = GREY):
    """A riveted bullwheel: a lined channel rim held by two dished layers of angle spokes, as on the drives of 1960."""
    r = radius
    b.lathe((0, height, 0), (0, 1, 0), [(r + 0.040, -0.052), (r + 0.040, -0.040), (r + 0.008, -0.017), (r - 0.0128, -0.011), (r - 0.0128, 0.011), (r + 0.008, 0.017), (r + 0.040, 0.040), (r + 0.040, 0.052), (r - 0.055, 0.052), (r - 0.036, 0.036), (r - 0.036, -0.036), (r - 0.055, -0.052), (r + 0.040, -0.052)],
            [material, material, RUBBER, RUBBER, RUBBER, material, material, material, material, material, material, material], segments=80)
    for layer in (-1, 1):
        for k in range(spokes):
            a = math.tau * (k + (0.25 if layer > 0 else 0.0)) / spokes
            c, s = math.cos(a), math.sin(a)
            b.section((c * (hub - 0.03), height + layer * rise, s * (hub - 0.03)), (c * (r - 0.05), height + layer * 0.040, s * (r - 0.05)), lift.angle(0.052, 0.007), material, up=(0, layer, 0))
            b.box((c * (r - 0.045), height + layer * 0.046, s * (r - 0.045)), (0.10, 0.008, 0.11), material, yaw=-math.degrees(a))
        b.lathe((0, height + layer * rise, 0), (0, layer, 0), [(0.0, -0.018), (hub + 0.10, -0.018), (hub + 0.10, 0.0), (hub - 0.05, 0.004), (0.11, 0.035), (0.0, 0.035)], material, segments=32)
        for k in range(spokes):
            a = math.tau * (k + 0.5 + (0.25 if layer > 0 else 0.0)) / spokes
            b.tube((math.cos(a) * (hub + 0.055), height + layer * rise, math.sin(a) * (hub + 0.055)), (math.cos(a) * (hub + 0.055), height + layer * (rise + 0.020), math.sin(a) * (hub + 0.055)), 0.013, ZINC, sides=6)
    b.lathe((0, height, 0), (0, 1, 0), [(0.115, -rise), (0.095, -0.05), (0.095, 0.05), (0.115, rise)], material, segments=24)


def rime(b: Builder, y: float, radius: float, top: float = 0.060, wide: float = 0.095, seed: float = 1.0):
    """What a wheel out in the snow carries: a crust blown on the rim's upper face, scraped off in places. `top` is that face above the wheel's plane."""
    r0, r1 = radius + 0.028 - wide, radius + 0.028
    for part in range(4):
        a0 = math.tau * (part / 4 + 0.02 + 0.03 * wild(part, seed, 1.0))
        a1 = a0 + math.tau * (0.12 + 0.09 * abs(wild(part * 3.1, seed, 4.0)) * 2)

        def crust(u: float, v: float, a0=a0, a1=a1, part=part):
            a, c = a0 + (a1 - a0) * u, 2 * v - 1
            end = smooth01(u * 7) * smooth01((1 - u) * 7)
            high = 0.013 * end * (1 - abs(c) ** 3) * (0.55 + 1.3 * wild(u * 9 + part, c * 0.8, seed + 5)) - 0.0012
            r = (r0 + r1) / 2 + c * wide / 2 * (0.80 + 0.32 * wild(u * 14, c + part, seed + 6))
            return (math.cos(a) * r, y + top + high, math.sin(a) * r)

        b.sheet(crust, 22, 4, kit.SNOW, facing=(0, 1, 0))


# Where people walk and ski at every station: the game's own ways, in a file of their own so that a test of the game can compare them.
WAYS = json.loads(Path(__file__).with_name("station_ways.json").read_text(encoding="utf-8"))["stations"]
# Metres kept free of raised snow to either side: one person walks in, two ski out side by side.
ROOM = {"in": 0.45, "track": 1.0, "out": 1.0}
ROOM_AT_END = 1.3  # round the last point of a way out, where the next riders arrive
RAISED, KNEE = 0.06, 0.55  # what a ski or a boot does not notice, and above which snow lies on a rail, a sill or an eave that stands there anyway


def queue_room(seats: int):
    """(metres along the queue, room to either side): LiftBoarding::QueuePlace waits one or two abreast at the head and widens to four files 0.95 m apart
    between the second and the tenth place. 0.42 m is half a person and how untidily they stand."""
    head, tail, spread = 1.6 / seats, 0.4, 0.35 if seats > 1 else 0.0
    along, across = [], []
    for ahead in range(0, 41):
        x = min(1.0, max(0.0, (ahead - 2) / 8))
        along.append(head * ahead + (tail - head) * (8 * (x**3 - 0.5 * x**4) + max(ahead - 10, 0)))
        ease = x * x * (3 - 2 * x)
        across.append(spread + (1.425 - spread) * ease + 0.42)
    return along, across


def blocked(b: Builder, station: str) -> list[str]:
    """What lies in the ways of `station`: snow between RAISED and KNEE over what people stand on there."""
    import numpy as np
    from kestrel_art import from_blender

    snowy = {i for i, name in enumerate(b.materials) if "Snow" in name}
    faces = [np.array([tuple(from_blender(v.co)) for v in f.verts]) for f in b.bm.faces if f.material_index in snowy]
    found = []
    way_in = WAYS[station].get("in", [])
    ramp = heights_of(way_in) if any(y > 0 for _, y, _ in way_in) else None
    for kind, way in WAYS[station].items():
        worst, wide = None, queue_room(2 if station.startswith(("TBar", "Double")) else 1) if kind == "queue" else ([0.0], [ROOM[kind]])
        reach = max(*wide[1], ROOM_AT_END if kind == "out" else 0.0)
        w = np.array(way, float)
        for ring in faces:
            if (ring[:, 0].max() < w[:, 0].min() - reach or ring[:, 0].min() > w[:, 0].max() + reach or ring[:, 2].max() < w[:, 2].min() - reach or ring[:, 2].min() > w[:, 2].max() + reach
                    or ring[:, 1].max() < RAISED or ring[:, 1].min() > 2.0):
                continue
            n = max(1, math.ceil(max(np.linalg.norm(ring - ring[k], axis=1).max() for k in range(len(ring))) / 0.05))
            points = np.concatenate([[ring[0] + (ring[k] - ring[0]) * i / n + (ring[k + 1] - ring[0]) * j / n for i in range(n + 1) for j in range(n + 1 - i)] for k in range(1, len(ring) - 1)])
            near, floor, gone, before = np.full(len(points), 99.0), np.zeros(len(points)), np.zeros(len(points)), 0.0
            for a, c in zip(w, w[1:]):
                run = (c - a)[[0, 2]]
                s = np.clip((points[:, [0, 2]] - a[[0, 2]]) @ run / (run @ run), 0, 1)
                d = np.linalg.norm(points[:, [0, 2]] - a[[0, 2]] - s[:, None] * run, axis=1)
                closer = d < near
                near[closer], floor[closer], gone[closer] = d[closer], (a[1] + (c[1] - a[1]) * s)[closer], (before + s * np.linalg.norm(run))[closer]
                before += np.linalg.norm(run)
            inside = near < np.interp(gone, *wide)
            if kind == "out":
                inside |= np.linalg.norm(points[:, [0, 2]] - w[-1][[0, 2]], axis=1) < ROOM_AT_END
            if kind != "track" and ramp:  # the ramp under the way in: its inner bend stands above the nearest point of the line, its foot beside the queue's head
                inside &= ~np.array([d < 1.4 and y < h + RAISED for (h, d), y in ((ramp(x, z), y) for x, y, z in points)])
            up = np.where(inside & (points[:, 1] - floor < KNEE), points[:, 1] - floor, -1.0)
            k = int(up.argmax())
            if up[k] > RAISED and (worst is None or up[k] > worst[0]):
                worst = (up[k], points[k], near[k])
        if worst:
            (x, y, z) = worst[1]
            found.append(f"{station}, {kind}: snow {worst[0]:.2f} m high at x {x:.2f}, z {z:.2f}, {worst[2]:.2f} m from the line")
    return found


def heights_of(way):
    """The height of a way's snow at any (x, z), and the distance from its line. Away from the line the heights of all its parts run into each other, so that
    no edge lies across the inner side of a bend."""
    dense = [tuple(p + (q - p) * i / 24 for p, q in zip(a, c)) for a, c in zip(way, way[1:]) for i in range(24)] + [tuple(way[-1])]

    def height(x: float, z: float) -> tuple[float, float]:
        near, total, level = 99.0, 0.0, 0.0
        for px, py, pz in dense:
            d2 = (x - px) ** 2 + (z - pz) ** 2
            w = 1.0 / (d2 + 0.006) ** 3
            near, total, level = min(near, d2), total + w, level + w * py
        return level / total, math.sqrt(near)

    return height


def _snow_field(b: Builder, x0: float, x1: float, z0: float, z1: float, surface, step: float):
    """A sheet of trodden snow over a rectangle; `surface(x, z)` is its height, or None where there is none."""
    from kestrel_art import to_blender

    nx, nz = max(2, round((x1 - x0) / step)), max(2, round((z1 - z0) / step))
    grid = {}
    for i in range(nx + 1):
        for j in range(nz + 1):
            x, z = x0 + (x1 - x0) * i / nx, z0 + (z1 - z0) * j / nz
            y = surface(x, z)
            if y is not None:
                grid[i, j] = b.bm.verts.new(to_blender(b.world((x, y, z))))
    faces = []
    for i in range(nx):
        for j in range(nz):
            ring = [grid.get(k) for k in ((i, j), (i, j + 1), (i + 1, j + 1), (i + 1, j))]
            if None not in ring:
                faces.append(b.bm.faces.new(ring))
    b._paint(faces, TRODDEN, True)
    for v in grid.values():
        if not v.link_faces:
            b.bm.verts.remove(v)


TRODDEN = "SnowPacked"


def _lumps(x: float, z: float, seed: float) -> float:
    """What skis and boots leave: a few millimetres up and down."""
    return 0.012 * wild(x / 0.55, z / 0.45, seed) + 0.007 * wild(x / 0.19, z / 0.17, seed + 1)


def lane_of(queue, half: float):
    """0 where the skis of a queue lie, up to a ski's length before its head, 1 beside them: thrown-up snow keeps out of there."""
    (ax, _, az), (bx, _, bz) = queue[0], queue[1]
    run = math.dist((ax, az), (bx, bz))
    points = [(ax + (ax - bx) / run * 0.80, az + (az - bz) / run * 0.80), *((x, z) for x, _, z in queue)]

    def free(x: float, z: float) -> float:
        near = 99.0
        for (px, pz), (qx, qz) in zip(points, points[1:]):
            dx, dz = qx - px, qz - pz
            s = min(1.0, max(0.0, ((x - px) * dx + (z - pz) * dz) / (dx * dx + dz * dz)))
            near = min(near, math.dist((x, z), (px + dx * s, pz + dz * s)))
        return smooth01((near - half) / 0.30)

    return free


def snow_ramp(b: Builder, way, rect, half: float, seed: float, below: float = 1.2, step: float = 0.115, lane=None, sunk: float = 0.0):
    """A ramp of packed snow out of doors, under a way whose heights rise: level across for `half` to either side, then a bank down to the ground.
    `rect` (x0, z0, x1, z1) cuts it off where a wall or a deck takes over. Guests come on their skis, so there are no steps.
    `lane` (lane_of) is the queue beside it, which keeps the level snow.
    `sunk` metres the snow lies under the way, up to 0.45 m high: a stiff ski dips into a ramp that bends."""
    height = heights_of(way)

    def surface(x: float, z: float):
        h, d = height(x, z)
        d *= 1 + 0.10 * wild(x / 0.7, z / 0.7, seed + 3)
        reach = 0.30 + 1.45 * h
        q = (d - half) / reach
        if q <= 0:
            return max(h + _lumps(x, z, seed) - 0.004, 0.009)
        if q <= 1:
            return h * (1 - q**3 * (10 - 15 * q + 6 * q * q)) * (1 + 0.16 * wild(x / 0.4, z / 0.4, seed + 5) * min(1.0, 3 * q)) - 0.007 * q + 0.009 * (1 - q) * (h < 0.05) + _lumps(x, z, seed) * (1 - q) * (h > 0.05)
        past = (q - 1) * reach
        return None if past > 1.0 else -0.007 - 0.12 * past - (below - 0.13) * past**3

    def beside(x: float, z: float):
        y = surface(x, z)
        if y is None:
            return y
        # Where it is hardly higher than the ground it goes under it: a sheet that lies almost flat on the snow shows as a jagged, darker patch.
        h, d = height(x, z)
        y -= 0.045 * (1 - smooth01(h / 0.10)) + 0.03 * smooth01((d - half) / (0.30 + 1.45 * h)) + sunk * (1 - smooth01((h - 0.45) / 0.13))
        if lane is None:
            return y
        free = lane(x, z)
        return y * free - 0.05 * (1 - free) if y > -0.05 else y

    _snow_field(b, rect[0], rect[2], rect[1], rect[3], beside, step)


def snow_seam(b: Builder, rect, high, low, seed: float):
    """Trodden snow from the edge of a floor (`high`, a trodden_floor of that seed) down onto a ramp (`low`) outside it, along x. Two sheets that only lie
    side by side show a dark crack and a step."""
    x0, x1 = rect[0], rect[2]

    def surface(x: float, z: float):
        f = smooth01((x - x0 - 0.03) / (x1 - x0 - 0.03))
        return (high(x0 + 0.03, z) + _lumps(x, z, seed) - 0.007) * (1 - f) + (low(x, z) - 0.025) * f

    _snow_field(b, x0, x1, rect[1], rect[3], surface, 0.055)


def trodden_floor(b: Builder, rect, height, seed: float, rims=(1, 1, 1, 1), step: float = 0.115, thick: float = 0.05):
    """Packed snow on boards, `height(x, z)` high, so that nobody stands on wood with skis on. `rims` (x0, z0, x1, z1): 1 where it thins out before the
    boards' edge and lets them show, 0 where a board, a wall or more snow holds it."""
    x0, z0, x1, z1 = rect

    def surface(x: float, z: float):
        rim = min(d for d, open_ in zip((x - x0, z - z0, x1 - x, z1 - z), rims) if open_) if any(rims) else 9.0
        ragged = 0.05 + 0.16 * max(0.0, 0.5 + wild(x / 0.33, z / 0.33, seed + 4))
        return height(x, z) + _lumps(x, z, seed) - 0.004 - (thick + 0.012) * (1 - smooth01(rim / ragged))

    _snow_field(b, x0, x1, z0, z1, surface, step)


def keep_clear(b: Builder, station: str) -> Builder:
    """Refuses a station whose snow lies where people walk or ski: a heap once lay across the way off the T-bar, and skis went through it."""
    found = blocked(b, station)
    if found:
        raise ValueError("; ".join(found))
    return b


def snow_shovel(b: Builder, foot, head):
    """A sheet-iron shovel leaning where it was left: an ash shaft with a crosspiece, a dished blade held by a socket."""
    length = math.dist(foot, head)
    up = tuple((q - p) / length for p, q in zip(foot, head))
    side = (1.0, 0.0, 0.0)
    b.push_axes(foot, tuple(v - up[0] * w for v, w in zip(side, up)), up)
    b.tube((0, 0.34, 0.012), (0, length - 0.03, 0), 0.0165, PLANKS[0], sides=12, radius_b=0.0150)
    b.lathe((0, length - 0.02, 0), (1, 0, 0), [(0.0, -0.070), (0.013, -0.066), (0.016, -0.03), (0.0165, 0.0), (0.016, 0.03), (0.013, 0.066), (0.0, 0.070)], PLANKS[0], segments=12)
    dish = lambda u, v: ((u - 0.5) * (0.30 - 0.03 * v), 0.40 * v, 0.030 - 0.055 * math.sin(math.pi * u) ** 0.8 * (0.35 + 0.65 * v) + 0.05 * v * v)  # noqa: E731
    b.sheet(dish, 12, 8, STEEL, facing=(0, 0, 1))
    b.sheet(lambda u, v: (dish(u, v)[0], dish(u, v)[1], dish(u, v)[2] - 0.0022), 12, 8, STEEL, facing=(0, 0, -1))
    b.lathe((0, 0.30, 0.016), (0, 1, 0), [(0.004, 0.0), (0.017, 0.05), (0.0205, 0.10), (0.0205, 0.20), (0.018, 0.202)], STEEL, segments=12)
    b.tube((-0.024, 0.45, 0.010), (0.024, 0.45, 0.010), 0.004, lift.ZINC, sides=6)
    b.pop()


PIN_OFF = 0.36  # from the rope to the pin of a guide train


def guide_train(b: Builder, x: float, rope: float, z: float, above: bool):
    """Two small wheels on one rocker, on the rope's back (`above`) or under it: they bend the rope so that it runs level into the big wheel."""
    if above:  # the same train as on a tower, turned over
        b.push_axes((0, 2 * rope, z), (1, 0, 0), (0, -1, 0))
    else:
        b.push((0, 0, z))
    lift.two_sheave_train(b, x, rope, rope - PIN_OFF)
    b.pop()


def guide_post(b: Builder, half: float, rope: float, z: float, foot: float, above: bool, way: int, rake: float = 0.95, deep: float = 0.0):
    """The post with a cross arm that carries the guide trains of a chairlift, after the Hoadl lift's top station (1963): one before the
    big wheel in a valley station, with its wheels on the ropes; the same at the top with its wheels under them.

    `way` is the side the line runs to (+1 or -1 along Z), `half` half the gauge, `deep` how far its own footing reaches below the ground (0: it
    stands on a floor)."""
    arm = rope + (PIN_OFF if above else -PIN_OFF)
    if deep:
        lift.cast(b, (0, (foot - deep) / 2, z), (0.80, foot + deep, 0.80), 0.035)
        lift.cast(b, (0, (foot - deep) / 2, z + way * rake), (0.60, foot + deep, 0.60), 0.035)
    b.section((0, foot, z), (0, arm + 0.12, z), lift.i_beam(0.20, 0.18, 0.010, 0.014), GREEN, up=(0, 0, 1))
    b.box((0, foot + 0.011, z), (0.42, 0.022, 0.42), GREEN, bevel=0.003)
    anchor_bolts(b, 0, foot + 0.022, z, 0.33, 0.33, 0.014)
    for sx in (-1, 1):  # gussets at the foot
        b.plate([(sx * 0.092, foot + 0.02, z - 0.006), (sx * 0.200, foot + 0.02, z - 0.006), (sx * 0.105, foot + 0.30, z - 0.006), (sx * 0.092, foot + 0.30, z - 0.006)][:: sx], (0, 0, 1), 0.012, GREEN, bevel=0.002)
    # The rake takes the ropes' pull.
    b.section((0, foot + 0.01, z + way * rake), (0, arm - 0.30, z + way * 0.10), lift.i_beam(0.13, 0.12, 0.008, 0.010), GREEN, up=(0, 0, 1))
    b.box((0, foot + 0.010, z + way * rake), (0.30, 0.020, 0.30), GREEN, bevel=0.003)
    anchor_bolts(b, 0, foot + 0.02, z + way * rake, 0.22, 0.22, 0.012)
    b.box((0, arm - 0.30, z + way * 0.104), (0.17, 0.30, 0.012), GREEN, bevel=0.002)
    for y in (-0.10, 0.10):
        for sx in (-0.055, 0.055):
            lift.bolt(b, (sx, arm - 0.30 + y, z + way * 0.110), (0, 0, way), 0.011)
    # The arm: two channels, deep over the post, with stiffeners and the pins of the trains at their ends.
    for sz in (-1, 1):
        b.section((-half - 0.11, arm, z + sz * 0.112), (half + 0.11, arm, z + sz * 0.112), lift.channel(0.16, 0.055, 0.009, flip=sz < 0), GREEN)
        b.plate([(-0.30, arm - 0.075, z + sz * 0.112), (0.30, arm - 0.075, z + sz * 0.112), (0.11, arm - 0.34, z + sz * 0.112), (-0.11, arm - 0.34, z + sz * 0.112)][:: -sz], (0, 0, sz), 0.010, GREEN, bevel=0.002)
        for x in (-0.085, 0.085):
            for y in (-0.04, 0.04):
                lift.bolt(b, (x, arm + y, z + sz * 0.121), (0, 0, sz), 0.012)
    for sx in (-1, 1):
        for x in (half * 0.42, half * 0.72):
            b.box((sx * x, arm, z), (0.010, 0.142, 0.212), GREEN)
        b.box((sx * (half + 0.10), arm, z), (0.012, 0.16, 0.224), GREEN, bevel=0.002)
        guide_train(b, sx * half, rope, z, above)


def hung_bearing(b: Builder, beam: float, wheel: float, spread: float = 0.58, material: str = GREEN):
    """The frame that hangs a wheel's shaft from a girder: raking channels, side plates, the bearing housing."""
    low = wheel + 0.30
    for sz in (-1, 1):
        for sx in (-1, 1):
            b.section((sx * spread, beam, sz * 0.13), (sx * 0.24, low + 0.06, sz * 0.16), lift.channel(0.10, 0.05, 0.009, flip=sx * sz < 0), material, up=(0, 0, sz))
        b.plate([(-spread * 0.90, beam - 0.03, sz * 0.175), (spread * 0.90, beam - 0.03, sz * 0.175), (0.24, low + 0.05, sz * 0.205), (-0.24, low + 0.05, sz * 0.205)][:: sz], (0, 0, sz), 0.010, material, bevel=0.002)
        for x, y in ((-0.40, beam - 0.09), (0.40, beam - 0.09), (-0.24, low + 0.13), (0.24, low + 0.13), (0.0, beam - 0.09)):
            lift.bolt(b, (x, y, sz * (0.19 + 0.02 * (beam - y) / (beam - low))), (0, 0, sz), 0.013)
    b.box((0, beam - 0.012, 0), (2 * spread + 0.20, 0.024, 0.36), material, bevel=0.003)
    b.box((0, low + 0.045, 0), (0.60, 0.035, 0.46), material, bevel=0.004)
    b.lathe((0, low + 0.03, 0), (0, -1, 0), [(0.0, 0.0), (0.21, 0.0), (0.21, 0.025), (0.155, 0.045), (0.145, 0.105), (0.10, 0.115), (0.085, 0.16), (0.0, 0.16)], GREY, segments=18)


def motor(b: Builder, base, length: float = 0.62, radius: float = 0.20, axis=(0, 1, 0), box_side=(0, 0, 1)):
    """An electric motor: ribbed frame between two bell ends, a terminal box and the fan cowl."""
    x, y, z = base
    b.push_axes((x, y, z), box_side, axis)
    r, n = radius, 18
    b.lathe((0, 0, 0), (0, 1, 0), [(0.0, 0.0), (r * 0.62, 0.0), (r * 0.86, 0.035), (r * 0.92, 0.09), (r * 0.92, length - 0.12), (r * 0.80, length - 0.055), (r * 0.42, length - 0.02), (r * 0.30, length), (0.0, length)], GREY, segments=20)
    for k in range(n):
        a = math.tau * (k + 0.5) / n
        with b.push((0, 0, 0), math.degrees(-a)):
            b.box((r * 0.95, length * 0.47, 0), (r * 0.16, length - 0.24, 0.010), GREY)
    for y0 in (0.085, length - 0.125):
        b.lathe((0, y0, 0), (0, 1, 0), [(r * 0.90, 0.0), (r * 1.06, 0.0), (r * 1.06, 0.022), (r * 0.90, 0.022)], GREY, segments=20)
    b.box((r * 1.10, length * 0.50, 0), (0.11, 0.17, 0.15), GREY, bevel=0.012)
    b.tube((r * 1.10, length * 0.50 - 0.08, 0), (r * 1.10, length * 0.50 - 0.13, 0), 0.020, ZINC, sides=8)
    b.pop()


def gearbox(b: Builder, center, size, flange_top: bool = True):
    """A cast worm or bevel gearbox: split case with a bolted joint, ribs, an oil gauge and its filler."""
    x, y, z = center
    w, h, d = size
    b.box((x, y, z), (w, h, d), GREY, bevel=0.028)
    b.box((x, y + 0.01, z), (w + 0.07, 0.030, d + 0.07), GREY, bevel=0.006)
    for sx in (-1, 1):
        for k in range(4):
            b.tube((x + sx * (w / 2 + 0.018), y - 0.02, z + d * (k - 1.5) / 3.4), (x + sx * (w / 2 + 0.018), y + 0.045, z + d * (k - 1.5) / 3.4), 0.011, ZINC, sides=6)
    for sz in (-1, 1):
        for k in range(3):
            b.box((x + w * (k - 1) * 0.30, y - h * 0.26, z + sz * d / 2), (0.018, h * 0.42, 0.045), GREY)
    b.lathe((x - w * 0.28, y + h / 2 - 0.01, z), (0, 1, 0), [(0.024, 0.0), (0.024, 0.055), (0.030, 0.056), (0.030, 0.070), (0.0, 0.072)], "TrimLift:brass", segments=8)
    if flange_top:
        b.lathe((x, y + h / 2 - 0.01, z), (0, 1, 0), [(0.150, 0.0), (0.150, 0.022), (0.105, 0.030), (0.095, 0.10), (0.062, 0.105)], GREY, segments=16)


def coupling(b: Builder, a, axis, radius: float = 0.085):
    b.lathe(a, axis, [(0.040, -0.075), (radius * 0.7, -0.070), (radius * 0.7, -0.018), (radius, -0.016), (radius, 0.016), (radius * 0.7, 0.018), (radius * 0.7, 0.070), (0.040, 0.075)], GREY, segments=14)


def switch_cabinet(b: Builder, x: float, z: float, ground: float = 0.0, height: float = 3.35, faces: float = 0.0, cable_to=None, drop: float = 0.35, snow: float = 0.0):
    """The drive's switch cabinet on its conduit pole, with the heavy cable that swings over to the portal."""
    with b.push((x, ground, z), faces):
        b.tube((0, -DEEP, 0), (0, height, 0), 0.052, ZINC, sides=10)
        b.pipe([(0, height - 0.02, 0), (0, height + 0.16, 0), (0.24, height + 0.16, 0)], 0.052, ZINC, sides=10, bend=0.14, steps=4)
        b.lathe((0.22, height + 0.16, 0), (1, 0, 0), [(0.052, 0.0), (0.068, 0.0), (0.068, 0.045), (0.028, 0.055)], ZINC, segments=10)
        y0, y1, w, d = 1.05, 1.86, 0.46, 0.25
        f = 0.055 + d / 2
        b.box((0, (y0 + y1) / 2, f), (w, y1 - y0, d), GREY, bevel=0.010)
        b.box((0.012, (y0 + y1) / 2 - 0.005, f + d / 2 + 0.006), (w - 0.05, y1 - y0 - 0.06, 0.012), GREY, bevel=0.004)
        for y in (y0 + 0.14, y1 - 0.14):  # hinges
            b.tube((-w / 2 - 0.004, y - 0.035, f + d / 2 + 0.004), (-w / 2 - 0.004, y + 0.035, f + d / 2 + 0.004), 0.010, ZINC, sides=6)
        roof = [(-w / 2 - 0.035, y1 + 0.075, f - d / 2 - 0.03), (w / 2 + 0.035, y1 + 0.075, f - d / 2 - 0.03), (w / 2 + 0.035, y1 + 0.012, f + d / 2 + 0.075), (-w / 2 - 0.035, y1 + 0.012, f + d / 2 + 0.075)]
        b.plate(roof, (0, 1, 0), 0.010, ZINC, bevel=0.002)
        for sx in (-w / 2 + 0.02, w / 2 - 0.02):
            b.plate([(sx - 0.004, y1 - 0.02, f - d / 2 + 0.01), (sx - 0.004, y1 - 0.02, f + d / 2 - 0.01), (sx - 0.004, y1 + 0.022, f + d / 2 - 0.01), (sx - 0.004, y1 + 0.065, f - d / 2 + 0.01)], (1, 0, 0), 0.008, ZINC)
        if snow > 0:
            snow_pad(b, -w / 2 - 0.03, w / 2 + 0.03, f - d / 2 - 0.02, f + d / 2 + 0.065, y1 + 0.082, snow, x + z, tilt=-0.17)
        front = f + d / 2 + 0.012
        b.box((0.05, 1.42, front + 0.018), (0.17, 0.085, 0.040), "TrimLift:black", bevel=0.010)
        for sx, colour in ((0.005, "TrimLift:red"), (0.095, WHITE)):
            b.lathe((sx, 1.42, front + 0.038), (0, 0, 1), [(0.025, 0.0), (0.025, 0.012), (0.017, 0.020), (0.0, 0.020)], colour, segments=10)
        b.box((w / 2 - 0.055, 1.45, front + 0.006), (0.030, 0.13, 0.014), ZINC, bevel=0.003)
        b.lathe((w / 2 - 0.055, 1.355, front + 0.016), (0, 0, 1), [(0.0, -0.012), (0.022, -0.010), (0.022, 0.010), (0.0, 0.012)], "TrimLift:brass", segments=8)
        b.picture(-0.155, 1.60, 0.25, 0.125, front + 0.0115, 0.0105, "TrimLift:danger", ZINC, margin=0.004, chamfer=0.001)
        for sx in (-0.10, 0.02):  # the cables that leave it below and go back up the pole
            b.pipe([(sx, y0 + 0.01, f), (sx, y0 - 0.17, f), (sx * 0.3, y0 - 0.23, 0.10), (sx * 0.2, y0 - 0.05, 0.066), (sx * 0.2, y0 + 0.3, 0.066)], 0.016, CABLE, sides=6, bend=0.08, steps=2, caps=False)
        end = b.world((0.27, height + 0.16, 0))
    if cable_to is not None:
        hang(b, tuple(end), cable_to[0], drop, 0.022, CABLE, n=11, sides=5)
        for a, c in zip(cable_to, cable_to[1:]):
            hang(b, a, c, 0.10 * math.dist(a, c) ** 0.8, 0.022, CABLE, n=5, sides=5)
        for p in cable_to:
            b.lathe((p[0], p[1], p[2]), (0, 1, 0), [(0.0, -0.035), (0.034, -0.030), (0.034, 0.030), (0.0, 0.035)], ZINC, segments=8)


def snow_blanket(b: Builder, roof: kit.Roof, depth: float, seed: float, holes=()):
    """kestrel_alpine_kit.snow_roof at a small roof's resolution, once the kit takes one (asked for in #2147)."""
    fine = {"nz": min(24, max(12, round((roof.z1 - roof.z0) / 0.19))), "ns": min(28, 2 * max(9, round(roof.length / 0.17)))}
    known = kit.snow_roof.__code__.co_varnames[: kit.snow_roof.__code__.co_argcount]
    kit.snow_roof(b, roof, depth, seed, holes=holes, **(fine if "nz" in known else {}))


def hut(b: Builder, rng: random.Random, width: float, depth: float, wall: float, ridge: float, over: float, windows, door, storey: float | None = None, plinth: float = 0.30, stovepipe=None, snow: float = 0.0, limit=None, trodden: bool = False, step: bool = True, guard: bool = False, seed: float = 3.0):
    """An attendant's boarded hut centred on the frame, ridge along Z.

    `windows` are (wall, x, y, width, height) and `door` (wall, x, y, width, height), each in its wall's frame.
    `storey` is board_wall's: the level where the boards' weathering starts. `snow` is the depth on the roof; `limit` (x0, z0, x1, z1) is how far the drift round the hut may reach.
    """
    pitch = math.degrees(math.atan2(ridge - wall, width / 2))
    roof = kit.Roof(ridge=ridge, pitch=pitch, half_width=width / 2 + over, z0=-depth / 2 - over, z1=depth / 2 + over)
    kit.plinth(b, width + 0.08, depth + 0.08, plinth, below=DEEP, seed=round(width * 10))
    walls = {
        "front": kit.Wall(b, (-width / 2, 0, depth / 2), 0, width),
        "right": kit.Wall(b, (width / 2, 0, depth / 2), 90, depth),
        "back": kit.Wall(b, (width / 2, 0, -depth / 2), 180, width),
        "left": kit.Wall(b, (-width / 2, 0, -depth / 2), 270, depth),
    }
    for name, w in walls.items():
        holes = [(x, y, x + ww, y + hh) for where, x, y, ww, hh in windows if where == name]
        if door and door[0] == name:
            holes.append((door[1], door[2], door[1] + door[3], door[2] + door[4]))
        top = (lambda x: roof.y(x - width / 2) - 0.015) if name in ("front", "back") else (lambda x: roof.y(width / 2) - 0.015)
        with w:
            kit.board_wall(b, w, plinth - 0.06, top, rng, openings=holes, tip=0.03, storey=storey)
            for where, x, y, ww, hh in windows:
                if where == name:
                    kit.casement(b, x, y, ww, hh, "glassDark", rng, shutters=False, reveal=0.05, bars=1)
                    if snow > 0:
                        snow_pad(b, x - 0.10, x + ww + 0.10, -0.02, 0.10, y - 0.045, snow * 0.30, x + y)
            if door and door[0] == name:
                kit.plank_door(b, door[1], door[2], door[3], door[4], rng, reveal=0.07)
                if step:
                    kit.dressed(b, (door[1] + door[3] / 2, (plinth - 0.01 - DEEP) / 2, 0.24), (door[3] + 0.3, plinth - 0.01 + DEEP, 0.42), 3, uneven=0.008)
    kit.roof_frame(b, roof, width / 2, -depth / 2, depth / 2, rng, purlins=(0.0, 0.96), rafter=0.72)
    if snow > 0:  # the blanket hides the courses: one sheathed slope under it is enough
        for side in (-1, 1):
            edge = [roof.at(side, roof.length + 0.04, roof.z0, 0.035), roof.at(side, roof.length + 0.04, roof.z1, 0.035), roof.at(side, 0.0, roof.z1, 0.035), roof.at(side, 0.0, roof.z0, 0.035)]
            b.roof_plane(*(edge if side > 0 else [edge[1], edge[0], edge[3], edge[2]]), 0.034, "ShingleRoof")
    else:
        kit.shingles(b, roof, rng)
    holes = ()
    if stovepipe:
        px, pz = stovepipe
        y = roof.y(px)
        b.tube((px, y - 0.05, pz), (px, ridge + 0.52, pz), 0.060, "TrimJoinery:iron", sides=10)
        b.lathe((px, ridge + 0.52, pz), (0, 1, 0), [(0.060, 0.0), (0.060, 0.03), (0.135, 0.055), (0.0, 0.14)], "TrimJoinery:iron", segments=10)
        b.box((px, y + 0.03, pz), (0.30, 0.05, 0.30), "TrimJoinery:zinc", bevel=0.018)
        holes = ((px, pz, 0.20),)
    if snow > 0:
        snow_blanket(b, roof, snow, seed, holes)
        kit.icicles(b, roof, rng, count=round(8.0 * (roof.z1 - roof.z0)), longest=0.13)
        if limit:
            half_w, half_d = width / 2 + 0.05, depth / 2 + 0.05

            def height(side: str, x: float) -> float:
                if trodden and side == "right":  # the queue passes here, and round both corners
                    return 0.04
                if trodden and side in ("front", "back"):
                    return 0.04 + 0.36 * kit.smooth01(((width - x) if side == "front" else x) / 1.5 - 0.15)
                if door and side == door[0]:
                    clear = min(1.0, max(0.0, (abs(x - door[1] - door[3] / 2) - door[3] * 0.55) / 0.35))
                    return 0.05 + 0.34 * kit.smooth01(clear)
                return 0.40

            snow_bank(b, (-half_w, -half_d, half_w, half_d), limit, height, seed + 5, step=0.36, rows=9)
    return walls, roof


def weight_stack(b: Builder, x: float, z: float, bottom: float, blocks: int, width: float = 0.96, depth: float = 0.60, tall: float = 0.28):
    """The tension weight: concrete blocks threaded on two rods under a lifting beam. Returns the eye's height."""
    for k in range(blocks):
        lift.cast(b, (x, bottom + tall * (k + 0.5), z), (width, tall - 0.014, depth), 0.020)
    top = bottom + blocks * tall
    for sx in (-1, 1):
        b.tube((x + sx * width * 0.32, bottom - 0.05, z), (x + sx * width * 0.32, top + 0.17, z), 0.022, ZINC, sides=8)
        for y in (bottom - 0.03, top + 0.13):
            b.tube((x + sx * width * 0.32, y, z), (x + sx * width * 0.32, y + 0.03, z), 0.038, ZINC, sides=6)
    b.section((x - width * 0.42, top + 0.06, z), (x + width * 0.42, top + 0.06, z), lift.channel(0.10, 0.055, 0.010), GREEN, up=(0, 1, 0))
    b.box((x, top + 0.17, z), (0.030, 0.16, 0.10), GREEN, bevel=0.006)
    return top + 0.22


def rope_run(b: Builder, points, radius: float = 0.013):
    """A taut wire rope through `points`."""
    for a, c in zip(points, points[1:]):
        b.tube(a, c, radius, "TrimLift:rope", sides=6, caps=False)


def snow_on_girder(b: Builder, x0: float, x1: float, y: float, z: float, width: float, depth: float, seed: float, gaps=()):
    """Snow along a girder's top flange, broken where a rope, a bearing or a man's boot keeps it off."""
    cuts = [x0, *[v for g in sorted(gaps) for v in g], x1]
    for k in range(0, len(cuts), 2):
        if cuts[k + 1] - cuts[k] > 0.1:
            snow_line(b, (cuts[k], y, z), (cuts[k + 1], y, z), width, depth, seed + k)


def shelter(b: Builder, rng: random.Random, width: float = 1.25, depth: float = 0.90, height: float = 2.05, snow: float = 0.0):
    """The attendant's windbreak, open to +Z: three boarded sides, a bench across the back and a lean-to roof."""
    w, d = width / 2, depth / 2
    for sx in (-1, 1):
        for z, top in ((-d, height), (d, height + 0.22)):
            b.box((sx * w, (top - DEEP) / 2, z), (0.075, top + DEEP, 0.075), kit.GREY[0], bevel=0.007)
    n = 6
    for k in range(n):  # the back wall
        x = -w + width * (k + 0.5) / n
        b.box((x, height / 2 + 0.03, -d - 0.048 + rng.uniform(-0.003, 0.003)), (width / n - 0.006, height - 0.14 + rng.uniform(-0.02, 0.02), 0.021), rng.choice(PLANKS), bevel=0.003)
    for sx in (-1, 1):  # the sides
        m = 4
        for k in range(m):
            z = -d + depth * (k + 0.5) / m
            top = height + 0.22 * (z + d) / depth - 0.02
            b.box((sx * (w + 0.048 + rng.uniform(-0.003, 0.003)), (top + 0.10) / 2, z), (0.021, top - 0.10, depth / m - 0.006), rng.choice(PLANKS), bevel=0.003)
        for y in (0.55, 1.75):
            b.box((sx * (w - 0.005), y, 0), (0.045, 0.075, depth - 0.08), kit.GREY[1], bevel=0.005)
    for y in (0.55, 1.75):
        b.box((0, y, -d + 0.005), (width - 0.08, 0.075, 0.045), kit.GREY[1], bevel=0.005)
    b.box((0, 0.46, -d + 0.21), (width - 0.02, 0.038, 0.30), kit.GREY[0], bevel=0.007)
    b.box((0, 0.36, -d + 0.31), (width - 0.06, 0.10, 0.030), kit.GREY[1], bevel=0.005)
    roof = lambda z: height + 0.03 + 0.22 * (z + d) / depth  # noqa: E731
    m = 5
    for k in range(m):
        z0, z1 = -d - 0.20 + (depth + 0.42) * k / m, -d - 0.20 + (depth + 0.42) * (k + 1) / m + 0.03
        b.beam((-w - 0.17, (roof(z0) + roof(z1)) / 2 + 0.012 * (k % 2 + 1), (z0 + z1) / 2), (w + 0.17, (roof(z0) + roof(z1)) / 2 + 0.012 * (k % 2 + 1), (z0 + z1) / 2), 0.022, z1 - z0, rng.choice(kit.GREY), up=(0, 1, -0.24), bevel=0.004)
    # What an attendant keeps there: a snow shovel, a broom and a coat hook's worth of rope.
    x = w + 0.10
    b.tube((x, 0.24, d + 0.16), (x + 0.02, 1.42, d + 0.02), 0.016, "TrimTimber:brown0", sides=7)
    b.plate([(x - 0.15, -0.06, d + 0.19), (x + 0.15, -0.06, d + 0.19), (x + 0.15, 0.30, d + 0.155), (x + 0.05, 0.36, d + 0.15), (x - 0.05, 0.36, d + 0.15), (x - 0.15, 0.30, d + 0.155)], (0, 0.1, 1), 0.005, ZINC, bevel=0.001)
    b.beam((x - 0.045, 1.44, d + 0.02), (x + 0.085, 1.44, d + 0.02), 0.026, 0.024, "TrimTimber:brown0", bevel=0.005)
    for k in range(3):
        r = 0.125 - 0.012 * k
        b.torus((-w + 0.22 + 0.01 * k, 1.42 - 0.03 * k, -d + 0.045 + 0.022 * k), (0.12 * (k - 1), 0.05, 1), r, 0.009, "BlackRubber", segments=16, sides=5)
    if snow > 0:
        snow_pad(b, -w - 0.16, w + 0.16, -d - 0.18, d + 0.20, roof(-d - 0.18) + 0.03, snow, 5.0, tilt=0.22 / depth)
        snow_mound(b, 0, -d - 0.05, w + 0.45, 0.55, 0.42, 6.0, below=DEEP * 0.4)


# --- chairlift halls ------------------------------------------------------------------------------


def lining(b: Builder, width: float, foot: float, top, windows, rng: random.Random, tones, board: float = 0.335):
    """A boarded wall's inside, in the wall's frame: the outer boards' backs and the windows as a guest in the hall sees them.

    A single face shows its back as a mirror in the engine, so an open hall needs faces that look inwards.
    """
    n = max(1, round(width / board))
    edges = sorted({*(width * k / n for k in range(n + 1)), *(v for x, _, w, _ in windows for v in (x, x + w))})
    z = -0.012
    for xa, xb in zip(edges, edges[1:]):
        if xb - xa < 0.01:
            continue
        spans, start = [], foot
        for x, y, w, h in windows:
            if x < (xa + xb) / 2 < x + w:
                spans.append((start, start, y, y))
                start = y + h
        spans.append((start, start, top(xa), top(xb)))
        tone = rng.choice(tones)
        for y0, y1, ya, yb in spans:
            if min(ya, yb) - y0 > 0.02:
                b.poly([(xb, y1, z), (xa, y0, z), (xa, ya, z), (xb, yb, z)], tone)
    for x, y, w, h in windows:
        zz = -0.075
        b.card([(x + w, y, zz), (x, y, zz), (x, y + h, zz), (x + w, y + h, zz)], "TrimJoinery:glassLace")
        for bx, by, bw, bh in ((x + w / 2, y + 0.02, w + 0.06, 0.06), (x + w / 2, y + h - 0.02, w + 0.06, 0.06), (x + 0.0, y + h / 2, 0.06, h), (x + w, y + h / 2, 0.06, h), (x + w / 2, y + h / 2, 0.07, h), (x + w / 2, y + h / 3, w, 0.024), (x + w / 2, y + 2 * h / 3, w, 0.024)):
            b.box((bx, by, zz - 0.012), (bw, bh, 0.034), "TrimJoinery:cream")


def hall(b: Builder, rng: random.Random, half: float, z0: float, z1: float, plate: float, pitch: float, sides, storey: float | None = None, over: float = 0.55, floor: float = 0.46, snow: float = 0.0, seed: float = 5.0):
    """A timber hall round a bullwheel: posts, plates and king-post trusses, boarded where `sides` says.

    The posts stand at x = +/-`half` from `z0` to `z1` under plates at height `plate`; the ridge runs along Z. `sides` maps
    "front", "right", "back", "left" to a list of boarded fields (x0, x1, y0, y1 or None for the roof, windows), in that
    wall's frame; what no field covers is open. Returns the walls' frames and the roof.
    """
    width, depth = 2 * half, z1 - z0
    mid = (z0 + z1) / 2
    slope = math.tan(math.radians(pitch))
    roof = kit.Roof(ridge=plate + 0.36 + half * slope, pitch=pitch, half_width=half + over, z0=z0 - over, z1=z1 + over)
    with b.push((0, 0, mid)):
        kit.plinth(b, width + 0.34, depth + 0.34, floor, below=DEEP, seed=round(width * 10))
        # Floor boards over the foundation, along the line, each a strip of its own.
        n = round((width + 0.16) / 0.29)
        w = (width + 0.16) / n
        for k in range(n):
            x = -width / 2 - 0.08 + w * (k + 0.5)
            b.poly([(x - w / 2 + 0.003, floor + 0.03, depth / 2 + 0.10), (x + w / 2 - 0.003, floor + 0.03, depth / 2 + 0.10), (x + w / 2 - 0.003, floor + 0.03, -depth / 2 - 0.10), (x - w / 2 + 0.003, floor + 0.03, -depth / 2 - 0.10)], kit.GREY[(k * 5 + k // 3) % 2])
        for sz in (-1, 1):
            b.box((0, floor + 0.004, sz * (depth / 2 + 0.115)), (width + 0.20, 0.052, 0.07), kit.HEWN, bevel=0.006)
        b.poly([(-width / 2 - 0.1, floor - 0.02, depth / 2 + 0.1), (width / 2 + 0.1, floor - 0.02, depth / 2 + 0.1), (width / 2 + 0.1, floor - 0.02, -depth / 2 - 0.1), (-width / 2 - 0.1, floor - 0.02, -depth / 2 - 0.1)], "BlackRubber")
    walls = {
        "front": kit.Wall(b, (-half - 0.11, 0, z1 + 0.11), 0, width + 0.22),
        "right": kit.Wall(b, (half + 0.11, 0, z1 + 0.11), 90, depth + 0.22),
        "back": kit.Wall(b, (half + 0.11, 0, z0 - 0.11), 180, width + 0.22),
        "left": kit.Wall(b, (-half - 0.11, 0, z0 - 0.11), 270, depth + 0.22),
    }
    timber = kit.HEWN
    posts = [z0, mid, z1]
    for sx in (-1, 1):
        for z in posts:
            kit.dressed(b, (sx * half, floor + 0.06, z), (0.34, 0.14, 0.34), 5 + sx + round(z), uneven=0.006)
            b.box((sx * half, (floor + 0.10 + plate - 0.11) / 2, z), (0.20, plate - 0.21 - floor, 0.20), timber, bevel=0.012)
            for sz in (-1, 1):
                if z0 <= z + sz * 0.9 <= z1:
                    b.beam((sx * half, plate - 0.92, z + sz * 0.06), (sx * half, plate - 0.14, z + sz * 0.84), 0.13, 0.11, timber, up=(1, 0, 0), bevel=0.008)
        b.box((sx * half, plate, mid), (0.20, 0.22, depth + 2 * over - 0.24), timber, bevel=0.012)
    for z in posts:
        b.box((0, plate + 0.17, z), (width + 0.46, 0.22, 0.17), timber, bevel=0.012)
        top = roof.y(0) - 0.32
        b.box((0, (plate + 0.28 + top) / 2, z), (0.17, top - plate - 0.28, 0.17), timber)
        for sx in (-1, 1):
            foot = half * 0.62
            b.beam((sx * 0.07, plate + 0.40, z), (sx * foot, roof.y(foot) - 0.36, z), 0.12, 0.11, timber, up=(0, 0, 1))
            b.beam((sx * (half - 0.05), plate - 0.95, z), (sx * (half - 0.86), plate + 0.10, z), 0.13, 0.11, timber, up=(0, 0, 1), bevel=0.008)
    for name, fields in sides.items():
        wall = walls[name]
        with wall:
            for x0, x1, y0, y1, windows in fields:
                if name in ("left", "right"):  # a post in the middle of a window: no carpenter builds that
                    for post in (0.11, wall.length / 2, wall.length - 0.11):
                        for x, _, w, _ in windows:
                            if x0 + x - 0.16 < post < x0 + x + w + 0.16:
                                raise ValueError(f"{name} wall: the window at {x:.2f} to {x + w:.2f} m stands behind the post at {post - x0:.2f} m")
                b.push((x0, 0, 0))
                gable = name in ("front", "back")
                top = (lambda x, x0=x0: roof.y(x + x0 - wall.length / 2) - 0.02) if y1 is None and gable else (lambda x, y1=y1: roof.y(half + 0.11) - 0.02 if y1 is None else y1)
                kit.board_wall(b, kit.Wall(b, (0, 0, 0), 0, x1 - x0), y0, top, rng, tip=0.05, board=0.235, openings=[(x, y, x + w, y + h) for x, y, w, h in windows], storey=storey)
                lining(b, x1 - x0, y0 + 0.08, top, windows, rng, kit.DARK)
                for x, y, w, h in windows:
                    kit.casement(b, x, y, w, h, "glassDark", rng, shutters=False, reveal=0.05, bars=2)
                    if snow > 0:
                        snow_pad(b, x - 0.10, x + w + 0.10, -0.02, 0.10, y - 0.045, snow * 0.25, x + y)
                b.pop()
    kit.roof_frame(b, roof, half, mid, mid, rng, purlins=(0.0, 0.5), rafter=0.98)
    if snow > 0:
        for side in (-1, 1):
            edge = [roof.at(side, roof.length + 0.04, roof.z0, 0.035), roof.at(side, roof.length + 0.04, roof.z1, 0.035), roof.at(side, 0.0, roof.z1, 0.035), roof.at(side, 0.0, roof.z0, 0.035)]
            b.roof_plane(*(edge if side > 0 else [edge[1], edge[0], edge[3], edge[2]]), 0.034, "ShingleRoof")
        snow_blanket(b, roof, snow, seed)
        kit.icicles(b, roof, rng, count=round(8.0 * (roof.z1 - roof.z0)), longest=0.30)
    else:
        kit.shingles(b, roof, rng)
    return walls, roof


def tension_carriage(b: Builder, half: float, z0: float, z1: float, floor: float):
    """Two rails on concrete sills and the four-wheeled frame the return wheel stands on. Returns the frame's top."""
    for sx in (-1, 1):
        lift.cast(b, (sx * half, floor + 0.09, (z0 + z1) / 2), (0.42, 0.18, z1 - z0 + 0.15), 0.03)
        rail = floor + 0.18
        b.section((sx * half, rail + 0.09, z0), (sx * half, rail + 0.09, z1), lift.i_beam(0.18, 0.12, 0.016, 0.018), WORN)
        for z in (z0 + 0.04, z1 - 0.04):
            b.box((sx * half, rail + 0.24, z), (0.13, 0.13, 0.06), "TrimLift:red", bevel=0.006)
        for z in (-0.95, 0.95):
            b.lathe((sx * half, rail + 0.285, z), (1, 0, 0), [(0.0, -0.05), (0.105, -0.05), (0.105, 0.03), (0.125, 0.032), (0.125, 0.05), (0.0, 0.05)], STEEL, segments=14)
            b.box((sx * half, rail + 0.32, z), (0.17, 0.13, 0.30), GREEN, bevel=0.012)
        b.section((sx * half, rail + 0.45, -1.15), (sx * half, rail + 0.45, 1.15), lift.i_beam(0.16, 0.12, 0.014, 0.016), GREEN)
    for z in (-0.95, 0.95):
        b.section((-half - 0.06, rail + 0.45, z), (half + 0.06, rail + 0.45, z), lift.i_beam(0.16, 0.12, 0.014, 0.016), GREEN)
    return rail + 0.53


def weight_tower(b: Builder, z: float, height: float, rope_y: float, anchor_z: float, blocks: int, lowest: float, half: float = 0.62, deep: float = 0.44):
    """The guide tower of the tension weight behind a return wheel; the rope comes in low at `rope_y` from `anchor_z`."""
    block(b, 0, z, 0.20, 2 * half + 0.50, 2 * deep + 0.46, 0.05)
    for sx in (-1, 1):
        for sz in (-1, 1):
            b.section((sx * half, 0.20, z + sz * deep), (sx * half, height, z + sz * deep), lift.angle(0.09, 0.010, flip=sx * sz > 0), GREEN, up=(0, 0, -sz))
        n = max(2, round((height - 0.35) / 1.35))
        step = (height - 0.45) / n
        for k in range(n):
            y0, y1 = 0.35 + k * step, 0.35 + (k + 1) * step
            b.section((sx * (half + 0.005), y0, z - deep + 0.02), (sx * (half + 0.005), y1, z + deep - 0.02), lift.angle(0.05, 0.007), GREEN, up=(sx, 0, 0))
            b.section((sx * (half + 0.005), y1, z - deep + 0.02), (sx * (half + 0.005), y1, z + deep - 0.02), lift.angle(0.05, 0.007), GREEN, up=(sx, 0, 0))
    for sz in (-1, 1):
        b.section((-half - 0.08, height + 0.05, z + sz * (deep - 0.04)), (half + 0.08, height + 0.05, z + sz * (deep - 0.04)), lift.channel(0.16, 0.06, 0.010, flip=sz < 0), GREEN)
    r = 0.24
    lift.sheave(b, (0, height + 0.21, z - r), r, spokes=6, segments=22)
    for sx in (-0.09, 0.09):
        b.box((sx, height + 0.19, z - r), (0.02, 0.26, 0.30), GREEN, bevel=0.004)
    eye = weight_stack(b, 0.0, z, lowest, blocks, width=2 * half - 0.26, depth=2 * deep - 0.26, tall=0.29)
    rope_run(b, [(0, eye, z), (0, height + 0.21, z)])
    low = 0.17
    lift.sheave(b, (0, rope_y - low, anchor_z + 0.02), low, spokes=4, segments=16)
    rope_run(b, [(0, rope_y, 0.95), (0, rope_y, anchor_z)])
    rope_run(b, [(0, rope_y - low + 0.03, anchor_z + 0.19), (0, height + 0.21, z - 2 * r)])
