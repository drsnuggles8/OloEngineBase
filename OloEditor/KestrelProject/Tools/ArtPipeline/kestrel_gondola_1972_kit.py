"""The gondola with egg-shaped cabins of 1972 (#2353): a moulded shell in two colours of light, bubble windows round both ends, a door in two halves.

Measures: gondola_1972_numbers.py; photographs and what they show: OloEditor/KestrelProject/docs/content/reference/gondola-1972.md. The design is our own (D-009).
Frames: Assets/Models/Lifts/README.md. The cabin's wall is one curved surface, `BODY`, from which shell, windows and door are cut.
"""

from __future__ import annotations

import math

import gondola_1972_numbers as q
import kestrel_gondola_1954_kit as small  # the grip that passes the wheels before the station
import kestrel_gondola_1986_kit as big  # walls and panes cut from one curved surface
import kestrel_lift_kit as lift
from kestrel_art import Builder, to_blender
from kestrel_materials import LIBRARY, _m
from kestrel_snow import wild

LIBRARY["EggOrange"] = _m("EggOrange", "Gloss polyester of a moulded cabin, orange", color=(0.700, 0.165, 0.012), metallic=0.0, roughness=0.17)
LIBRARY["EggLining"] = _m("EggLining", "Inside of a moulded cabin, warm white", color=(0.560, 0.530, 0.460), metallic=0.0, roughness=0.42)
LIBRARY["SeatShell"] = _m("SeatShell", "Moulded seat, dark brown", color=(0.045, 0.026, 0.017), metallic=0.0, roughness=0.36)
SHELL, LINING, SEAT = "EggOrange", "EggLining", "SeatShell"
ALU, GALV, RUBBER, ZINC, CAST = big.ALU, big.GALV, big.VINYL, lift.ZINC, big.CAST
GLASS = "CarGlass"
DOOR, BACK, FAR, FRONT = big.DOOR, big.BACK, big.FAR, big.FRONT
BODY = big.Shape(q)
FOOT = q.FOOT
GAP = q.LEAF + 0.008  # half the doorway
LOW = (0.015, 0.04, 0.09, 0.18, 0.32, 0.50, q.SILL)
HIGH = tuple(q.SILL + (q.HEAD - q.SILL) * k / 4 for k in range(5))
POST = 0.095  # between the doorway and the bubble; the far side has a pane between two such posts
ROOF = [(1.548, 0.001), (1.562, 0.005), (1.604, 0.044), (1.646, 0.102), (1.680, 0.178), (1.706, 0.300)]
GRID = (-0.22, 0.0, 0.22)


def _cols(a, c):
    return big.columns(a, c, arc=5, body=BODY, grid=GRID)


def _slab(b, cols, rows, name=SHELL, inside=LINING, **kw):
    big.slab(b, cols, rows, name, inside, body=BODY, edge=RUBBER, **kw)


def bubble(b: Builder, a, c, y0: float, y1: float, blown: float, round_: float = 0.085, move=(0.0, 0.0), out: float = -0.004):
    """A window blown from clear acrylic that may run round several sides, its rubber, and the shell's rounded corners behind that. `blown`: how far it stands out."""
    cols, rows = _cols(a, c), 4
    along = [0.0]
    for p, n in zip(cols, cols[1:]):
        along.append(along[-1] + math.dist(BODY.at(p, 0.9), BODY.at(n, 0.9)))
    ys = [y0 + (y1 - y0) * k / rows for k in range(rows + 1)]
    place = lambda p: (p[0] + move[0], p[1], p[2] + move[1])  # noqa: E731

    def at(k: int, j: int, off: float):
        u, v = min(1.0, along[k] / 0.22, (along[-1] - along[k]) / 0.22), math.sin(math.pi * j / rows)
        return place(BODY.at(cols[k], ys[j], out + off + blown * math.sin(math.pi / 2 * u) * v**0.6))

    for off, flip in ((0.0, False), (-0.004, True)):
        grid = [[b.bm.verts.new(to_blender(b.world(at(k, j, off)))) for k in range(len(cols))] for j in range(rows + 1)]
        for j in range(rows):
            for k in range(len(cols) - 1):
                ring = [grid[j][k], grid[j][k + 1], grid[j + 1][k + 1], grid[j + 1][k]]
                b._paint([b.bm.faces.new(ring[::-1] if flip else ring)], GLASS, True)
    leg = 0.034 / 0.048 * round_
    for (side, d), way in ((a, 1), (c, -1)):
        for y, up in ((y0, 1), (y1, -1)):
            ring = [(d, y), (d + way * leg, y), (d, y + up * leg)]
            for off, turn in ((0.007, 1), (-0.007, -1)):
                face = [place(BODY.at((side, m), h, out + off)) for m, h in ring]
                b.poly(face if way * up * turn > 0 else face[::-1], SHELL if turn > 0 else LINING)
    g = 0.004
    ends = [(a[0], a[1] + g), *[p for p in cols[1:-1] if p[1] == "c" or min(abs(p[1] - a[1]) if p[0] == a[0] else 1, abs(p[1] - c[1]) if p[0] == c[0] else 1) > round_], (c[0], c[1] - g)]
    upright = [y for y in ys[1:-1] if y0 + 1.6 * round_ < y < y1 - 1.6 * round_]
    path = [*[(p, y0 + g) for p in ends], *[(ends[-1], y) for y in upright], *[(p, y1 - g) for p in reversed(ends)], *[(ends[0], y) for y in reversed(upright)]]
    k = len(ends) // 2
    path = [*path[k:], *path[: k + 1]] if len(ends) > 2 else path
    if len(ends) == 2:  # begin in the middle of an edge, not at a corner
        m = (a[0], (a[1] + c[1]) / 2)
        path = [(m, y0 + g), *path[1:], path[0], (m, y0 + g)]
    b.pipe([place(BODY.at(p, y, out + 0.009)) for p, y in path], 0.0135, RUBBER, sides=5, bend=round_, steps=4, caps=False)


def shell(b: Builder):
    """The fixed shell: a bowl below, two posts beside the door and two on the far side, the header and the roof; glass in between."""
    around = _cols((DOOR, GAP), (DOOR, -GAP))
    _slab(b, around, LOW)
    e = GAP + POST
    for a, c in (((DOOR, GAP), (DOOR, e)), ((FAR, -0.42), (FAR, -0.33)), ((FAR, 0.33), (FAR, 0.42)), ((DOOR, -e), (DOOR, -GAP))):
        _slab(b, _cols(a, c), HIGH)
    _slab(b, around, (q.HEAD, q.DOOR_HEAD))
    everything = _cols((DOOR, 0.001), (DOOR, 0.0))[:-1]
    _slab(b, everything, (q.DOOR_HEAD, q.EAVE), closed=True)
    bubble(b, (DOOR, e), (FAR, -0.42), q.SILL, q.HEAD, 0.028)
    bubble(b, (FAR, 0.42), (DOOR, -e), q.SILL, q.HEAD, 0.028)
    bubble(b, (FAR, -0.33), (FAR, 0.33), q.SILL, q.HEAD, 0.018)
    # A rib pressed into the shell under the windows, and the seam at which bowl and hood of the mould meet.
    for y, out, wide in ((0.705, 0.007, 0.011),):
        big.slab(b, around, (y - wide, y + wide), RUBBER, RUBBER, out=out, thick=0.016, body=BODY)
    loops = [[b.bm.verts.new(to_blender(b.world(big._drawn_in(k, y, by, body=BODY, eave=q.EAVE)))) for k in everything] for y, by in ROOF]
    for one, two in zip(loops, loops[1:]):
        for k, m in big._steps(len(everything), True):
            b._paint([b.bm.faces.new([one[k], one[m], two[m], two[k]])], SHELL, True)
    b._paint([b.bm.faces.new(loops[-1])], SHELL)
    b.poly([(x, FOOT + 1.53, z) for x, _, z in reversed([BODY.at(k, 1.53, -0.034) for k in everything])], LINING)
    b.poly([(x, FOOT + q.FLOOR, z) for x, _, z in (BODY.at(k, 0.11, -0.020) for k in everything)], "TrimRopeway:linoleum")
    b.poly([(x, FOOT + 0.017, z) for x, _, z in (BODY.at(k, 0.017, -0.002) for k in reversed(everything))], SHELL)
    for z in (-0.30, 0.30):
        b.box((0, FOOT + 0.002, z), (0.62, 0.044, 0.055), RUBBER, bevel=0.010)
    x = BODY.at((DOOR, 0.0), 0.08)[0]
    b.box((x + 0.050, FOOT + 0.070, 0), (0.090, 0.050, 2 * q.LEAF), ALU, bevel=0.005)
    x = BODY.at((DOOR, 0.0), 1.52)[0]
    b.pipe([(x + 0.045, FOOT + 1.530, -0.62), (x - 0.012, FOOT + 1.530, -0.34), (x - 0.014, FOOT + 1.530, 0.34), (x + 0.045, FOOT + 1.530, 0.62)], 0.013, ALU, sides=8, bend=0.2, steps=4)  # the rail both halves hang on


def leaf(b: Builder, way: int, opened: float = 0.0):
    """Half the door: `way` +1 slides towards +Z. It comes out by PUSHED in the first quarter of its way and then slides beside the doorway, over the bubble."""
    move = (-q.PUSHED * min(1.0, opened / 0.25), way * q.OPENED * max(0.0, opened - 0.25) / 0.75)
    a, c = sorted((way * 0.006, way * q.LEAF))
    mid, post = (a + c) / 2, 0.048
    cols = [(DOOR, a), (DOOR, mid), (DOOR, c)]
    kw = dict(out=0.005, thick=0.028, move=move)
    low = (0.105, 0.18, 0.32, 0.50, q.SILL)
    _slab(b, cols, low, **kw)
    for d0, d1 in ((a, a + post), (c - post, c)):
        _slab(b, [(DOOR, d0), (DOOR, d1)], HIGH, **kw)
    _slab(b, cols, (q.HEAD, 1.44, q.DOOR_HEAD + 0.012), **kw)
    bubble(b, (DOOR, a + post), (DOOR, c - post), q.SILL, q.HEAD, 0.010, round_=0.055, move=move, out=0.0)
    for d, way_in, broad in ((a, 1, 0.024 if way > 0 else 0.012), (c, -1, 0.012 if way > 0 else 0.024)):  # a thick lip where the halves meet, a thin one behind
        e0, e1 = sorted((d - way_in * 0.005, d + way_in * broad))
        big.slab(b, [(DOOR, e0), (DOOR, e1)], (*low, *HIGH[1:], 1.44, q.DOOR_HEAD + 0.012), RUBBER, None, out=0.015, body=BODY, move=move)
    y0, y1 = 0.24, 0.62  # the shallow panel pressed into each half
    ring = [((DOOR, d), y) for d, y in ((mid, y0), (c - 0.055, y0), (c - 0.055, y1), (a + 0.055, y1), (a + 0.055, y0), (mid, y0))]
    b.pipe([(x + move[0], y, z + move[1]) for x, y, z in (BODY.at(p, y, 0.006) for p, y in ring)], 0.0075, SHELL, sides=4, bend=0.05, steps=3, caps=False)
    for d in (a + 0.09, c - 0.09):
        x, y, z = BODY.at((DOOR, d), q.DOOR_HEAD + 0.020, 0.006)
        b.box((x + move[0], y + 0.010, z + move[1]), (0.012, 0.048, 0.040), GALV, bevel=0.003)
    ski_box(b, way, move)


def ski_box(b: Builder, way: int, move):
    """An aluminium box on each half, held by a bent tube that runs on as the rack the skis lean on."""
    z = way * 0.265 + move[1]
    x1 = -q.HX - 0.050 + move[0]
    long, deep, y0, y1 = 0.330, 0.150, FOOT + 0.040, FOOT + 0.430
    outer = [(x1, z - long / 2), (x1 - deep * 0.72, z - long / 2), (x1 - deep, z - long / 2 + 0.050), (x1 - deep, z + long / 2 - 0.050), (x1 - deep * 0.72, z + long / 2), (x1, z + long / 2)]
    cx, cz = x1 - deep / 2, z
    inner = [(cx + (x - cx) * 0.90, cz + (zz - cz) * 0.95) for x, zz in outer]
    n = len(outer)
    for k in range(n):
        m = (k + 1) % n
        (xa, za), (xc, zc), (xd, zd), (xe, ze) = outer[k], outer[m], inner[k], inner[m]
        away = ((xa + xc) / 2 - cx, 0, (za + zc) / 2 - cz)
        big.turn_to(b, b.poly([(xa, y0, za), (xc, y0, zc), (xc, y1, zc), (xa, y1, za)], ALU), away)
        big.turn_to(b, b.poly([(xd, y0 + 0.01, zd), (xe, y0 + 0.01, ze), (xe, y1, ze), (xd, y1, zd)], ALU), (-away[0], 0, -away[2]))
        big.turn_to(b, b.poly([(xa, y1, za), (xc, y1, zc), (xe, y1, ze), (xd, y1, zd)], RUBBER), (0, 1, 0))
    for y, up in ((y0 + 0.012, 1), (y0, -1)):
        big.turn_to(b, b.poly([(x, y, zz) for x, zz in outer], ALU), (0, up, 0))
    b.pipe([(x, y1 - 0.004, zz) for x, zz in (*outer, outer[0])], 0.0085, RUBBER, sides=6, bend=0.02, steps=2, caps=False)
    for f in (-0.5, 0.5):  # its wells
        b.box((cx, y1 - 0.012, z + f * long / 2), (deep * 0.90, 0.022, 0.012), RUBBER)
    for k in (-0.10, 0.0, 0.10):
        b.box((x1 - deep - 0.002, (y0 + y1) / 2, z + k), (0.006, y1 - y0 - 0.06, 0.014), GALV)
    near = lambda y, d: BODY.at((DOOR, d), y - FOOT, 0.006)  # noqa: E731
    d = way * 0.16
    px, _, pz = near(FOOT + 0.52, d)
    b.pipe([(px + move[0], FOOT + 0.52, pz + move[1]), (x1 - 0.030, FOOT + 0.545, z), (x1 - deep * 0.55, FOOT + 0.545, z + way * 0.10), (x1 - deep * 0.55, y1 - 0.01, z + way * 0.13)], 0.0125, ALU, sides=8, bend=0.05, steps=3)
    for y in (0.14, 0.34):
        px, _, pz = near(FOOT + y, d)
        b.box(((px + move[0] + x1) / 2, FOOT + y, z - way * 0.06), (abs(px + move[0] - x1) + 0.020, 0.030, 0.045), GALV, bevel=0.004)


def seat(b: Builder, x: float, s: int):
    """A moulded seat with its back to the end of the cabin: dished, its edges rolled over."""
    y = FOOT + q.SEAT
    run = [(0.300, -0.060), (0.318, -0.012), (0.360, 0.008), (0.470, -0.010), (0.590, -0.018), (0.665, 0.010), (0.700, 0.080), (0.722, 0.200), (0.738, 0.300), (0.752, 0.330)]
    half = 0.225

    def point(u: float, v: float, thin: float = 0.0):
        k = min(len(run) - 2, int(v * (len(run) - 1)))
        t = v * (len(run) - 1) - k
        z, up = (run[k][m] + (run[k + 1][m] - run[k][m]) * t for m in (0, 1))
        w = 2 * u - 1
        thin *= (1.0 - w**4) * min(1.0, v / 0.09, (1.0 - v) / 0.09)  # both faces meet at the rim
        back = min(1.0, max(0.0, (v - 0.5) / 0.3))
        rim = 0.030 * abs(w) ** 4
        narrow = 1.0 - 0.10 * back - 0.10 * max(0.0, (v - 0.85) / 0.15) ** 2
        return x + half * narrow * w, y + up + rim * (1 - back) - thin * (1 - back), s * (z - rim * back - 0.028 * back * w * w + thin * back)

    b.sheet(point, 6, 11, SEAT, facing=(0, 1, 0))
    b.sheet(lambda u, v: point(u, v, 0.016), 6, 11, SEAT, facing=(0, -1, 0))
    b.pipe([(x, y - 0.03, s * 0.46), (x, FOOT + q.FLOOR, s * 0.47)], 0.018, ALU, sides=6)
    b.box((x, y - 0.026, s * 0.47), (0.20, 0.016, 0.16), ALU, bevel=0.003)


def numbers(b: Builder):
    """A blank plate at both ends, for the game to write each cabin's own number on."""
    for side in (BACK, FRONT):
        p, up = BODY.at((side, 0.0), 0.55, 0.003), [m - n for m, n in zip(BODY.at((side, 0.0), 0.62), BODY.at((side, 0.0), 0.48))]
        with b.push_axes(p, (1, 0, 0) if side == BACK else (-1, 0, 0), up):
            b.picture(-0.095, -0.095, 0.190, 0.190, 0.012, 0.016, "TrimModern:chairNumber", ALU, margin=0.005, chamfer=0.003)


def hanger(b: Builder):
    """One fork in the middle of the roof with a bolt through it, and one tube bent outwards past the wheels of the towers and back in under the rope."""
    crown = FOOT + 1.706
    b.lathe((0, crown - 0.012, 0), (0, 1, 0), [(0.0, 0.0), (0.150, 0.0), (0.150, 0.012), (0.128, 0.026), (0.070, 0.034), (0.0, 0.036)], CAST, segments=20)
    for k in range(6):
        a = math.tau * (k + 0.5) / 6
        lift.bolt(b, (0.112 * math.cos(a), crown + 0.018, 0.112 * math.sin(a)), (0, 1, 0), 0.012)
    for z in (-0.050, 0.050):
        b.plate([(-0.060, crown + 0.012, z - 0.007), (0.060, crown + 0.012, z - 0.007), (0.040, crown + 0.120, z - 0.007), (0.018, crown + 0.142, z - 0.007), (-0.018, crown + 0.142, z - 0.007), (-0.040, crown + 0.120, z - 0.007)], (0, 0, 1), 0.014, CAST, bevel=0.004)
    pin = crown + 0.105
    b.lathe((0, pin, 0), (0, 0, 1), [(0.0, -0.085), (0.026, -0.085), (0.026, -0.060), (0.018, -0.058), (0.018, 0.058), (0.026, 0.060), (0.026, 0.085), (0.0, 0.085)], GALV, segments=12)
    b.lathe((0, pin, 0), (0, 0, 1), [(0.0, -0.040), (0.042, -0.040), (0.046, -0.030), (0.046, 0.030), (0.042, 0.040), (0.0, 0.040)], GALV, segments=18)
    path = [(0.0, pin + 0.01, 0), *[(x, y, 0) for x, y in big._curve((-0.03, pin + 0.05), (-0.10, pin + 0.20), (q.OUT - 0.02, pin + 0.22), (q.OUT - 0.01, pin + 0.52), 6)], (q.OUT, -0.42, 0), (q.OUT, -0.030, 0), (-0.040, -0.030, 0)]
    b.pipe(path, 0.0300, GALV, sides=10, bend=0.11, steps=3)


def cap_snow(b: Builder, depth: float):
    """A night's snow: one round cushion on the crown."""
    hx, hz = 0.40, 0.62

    def point(u: float, v: float):
        t, v = math.tau * u, 1.0 - (1.0 - v) ** 1.9
        c, s = math.cos(t), math.sin(t)
        k = (abs(c) ** 2.6 + abs(s) ** 2.6) ** (-1 / 2.6)
        x, z = c * k * hx * v, s * k * hz * v
        far = max(abs(x) / (q.HX - q.inset(q.EAVE)), abs(z) / (q.HZ - q.inset(q.EAVE)), math.hypot(x / (q.HX - q.inset(q.EAVE)), z / (q.HZ - q.inset(q.EAVE))) * 0.97)
        by = (1.0 - min(1.0, far)) * (q.HX - q.inset(q.EAVE))
        skin = next((y0 + (y1 - y0) * max(0.0, by - d0) / (d1 - d0) for (y0, d0), (y1, d1) in zip(ROOF, ROOF[1:]) if by <= d1), ROOF[-1][0])
        share = min(1.0, (1.0 - v) * 0.50 / (0.11 + 0.10 * wild(x / 0.18, z / 0.18, 7.0)))
        return x, FOOT + skin - 0.010 + depth * (0.85 + 0.35 * wild(x / 0.5, z / 0.5, 3.0)) * math.sqrt(1.0 - (1.0 - share) ** 2), z

    b.sheet(point, 28, 6, "SnowSettled", facing=(0, 1, 0))


def cabin(b: Builder, opened: float = 0.0, snow: float = 0.0):
    small.grip(b)
    for part in (hanger, shell, numbers):
        part(b)
    for s in (-1, 1):
        for x in q.SEATS_X:
            seat(b, x, s)
    for way in (-1, 1):
        leaf(b, way, opened)
    if snow:
        cap_snow(b, snow)
