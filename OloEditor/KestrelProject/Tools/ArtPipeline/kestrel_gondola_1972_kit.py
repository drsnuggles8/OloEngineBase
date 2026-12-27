"""The gondola with egg-shaped cabins of 1972 (#2353): a moulded shell in two colours of light, bubble windows round both ends, a door in two halves.

Measures: gondola_1972_numbers.py; photographs and what they show: OloEditor/KestrelProject/docs/content/reference/gondola-1972.md. The design is our own (D-009).
Frames: Assets/Models/Lifts/README.md. The cabin's wall is one curved surface, `BODY`, from which shell, windows and door are cut.
"""

from __future__ import annotations

import math

import bmesh

import gondola_1972_numbers as q
import kestrel_alpine_kit as kit
import kestrel_gondola_1954_kit as small  # the grip that passes the wheels before the station
import kestrel_gondola_1986_kit as big  # walls and panes cut from one curved surface
import kestrel_lift_kit as lift
import kestrel_station_kit as st
import kestrel_tubelift_kit as tube  # the round towers of these years, shared with the chairlifts
from kestrel_art import Builder, to_blender
from kestrel_materials import LIBRARY, _m
from kestrel_snow import wild

LIBRARY["EggOrange"] = _m("EggOrange", "Gloss polyester of a moulded cabin, orange", color=(0.700, 0.165, 0.012), metallic=0.0, roughness=0.17)
LIBRARY["EggLining"] = _m("EggLining", "Inside of a moulded cabin, warm white", color=(0.560, 0.530, 0.460), metallic=0.0, roughness=0.42)
LIBRARY["SeatShell"] = _m("SeatShell", "Moulded seat, warm grey", color=(0.300, 0.270, 0.225), metallic=0.0, roughness=0.36)
LIBRARY["WaitLine"] = _m("WaitLine", "Yellow line paint, worn", color=(0.560, 0.380, 0.030), metallic=0.0, roughness=0.75)
LIBRARY["Frame72"] = _m("Frame72", "Window frames of the seventies, bronze", color=(0.060, 0.042, 0.028), metallic=0.0, roughness=0.38)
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
    b.pipe([place(BODY.at(p, y, out + 0.004)) for p, y in path], 0.0125, RUBBER, sides=4, bend=round_, steps=3, caps=False)


def moulded(b: Builder, rings, material: str):
    """A closed smooth skin over rings of points, for a plain enamel: `lift._loft` lays a sheet's strip along it and needs one."""
    verts = [[b.bm.verts.new(to_blender(b.world(p))) for p in ring] for ring in rings]
    n = len(verts[0])
    faces = [b.bm.faces.new([m[k], m[(k + 1) % n], o[(k + 1) % n], o[k]]) for m, o in zip(verts, verts[1:]) for k in range(n)]
    b._paint(faces, material, True)
    ends = [b.bm.faces.new(list(reversed(verts[0]))), b.bm.faces.new(verts[-1])]
    b._paint(ends, material)
    bmesh.ops.recalc_face_normals(b.bm, faces=faces + ends)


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
    # A cover of the shell's own colour follows the egg over the door; the rail and the rollers of both halves run behind it.
    way = [((FRONT, "c", 0.45), 0.15), ((FRONT, "c", 0.55), 0.70), ((FRONT, "c", 0.66), 1.0), ((FRONT, "c", 0.83), 1.0), *[((DOOR, d), 1.0) for d in (-0.40, -0.22, 0.0, 0.22, 0.40)], ((DOOR, "c", 0.17), 1.0), ((DOOR, "c", 0.34), 1.0), ((DOOR, "c", 0.45), 0.70), ((DOOR, "c", 0.55), 0.15)]
    section = [(-0.006, -0.032), (0.030, -0.034), (0.047, -0.022), (0.052, 0.0), (0.044, 0.020), (0.024, 0.034), (-0.006, 0.040)]
    moulded(b, [[BODY.at(k, 1.536 + y * (0.35 + 0.65 * full), out * full if out > 0 else out) for out, y in section] for k, full in way], SHELL)


def leaf(b: Builder, way: int, opened: float = 0.0):
    """Half the door: `way` +1 slides towards +Z. It comes out by PUSHED in the first quarter of its way and then slides beside the doorway, over the bubble."""
    move = (-q.PUSHED * min(1.0, opened / 0.25), way * q.OPENED * max(0.0, opened - 0.25) / 0.75)
    a, c = sorted((way * 0.006, way * q.LEAF))
    mid, post = (a + c) / 2, 0.048
    cols = [(DOOR, a), (DOOR, mid), (DOOR, c)]
    kw = dict(out=0.005, thick=0.028, move=move)
    low = (0.105, 0.18, 0.28, 0.41, 0.57, q.SILL)
    _slab(b, cols, low, **kw)
    for d0, d1 in ((a, a + post), (c - post, c)):
        _slab(b, [(DOOR, d0), (DOOR, d1)], HIGH, **kw)
    _slab(b, cols, (q.HEAD, 1.44, q.DOOR_HEAD + 0.012), **kw)
    bubble(b, (DOOR, a + post), (DOOR, c - post), q.SILL, q.HEAD, 0.010, round_=0.055, move=move, out=0.0)
    fine = tuple(0.105 + (q.DOOR_HEAD + 0.012 - 0.105) * k / 16 for k in range(17))  # the eye follows these edges: no corner may show
    for d, way_in, broad in ((a, 1, 0.024 if way > 0 else 0.012), (c, -1, 0.012 if way > 0 else 0.024)):  # a thick lip where the halves meet, a thin one behind
        e0, e1 = sorted((d - way_in * 0.005, d + way_in * broad))
        big.slab(b, [(DOOR, e0), (DOOR, e1)], fine, RUBBER, None, out=0.015, body=BODY, move=move)
    y0, y1, side = 0.20, 0.71, 0.046  # the panel pressed into each half: one bead all round, on the curve of the shell
    up = [y0 + (y1 - y0) * k / 7 for k in range(1, 7)]
    ring = [(mid, y0), (c - side, y0), *[(c - side, y) for y in up if y0 + 0.08 < y < y1 - 0.08], (c - side, y1), (a + side, y1), *[(a + side, y) for y in reversed(up) if y0 + 0.08 < y < y1 - 0.08], (a + side, y0), (mid, y0)]
    b.pipe([(x + move[0], y, z + move[1]) for x, y, z in (BODY.at((DOOR, d), y, 0.005) for d, y in ring)], 0.0085, SHELL, sides=4, bend=0.070, steps=3, caps=False)
    for d in (a + 0.09, c - 0.09):  # its hangers, in under the cover
        x, y, z = BODY.at((DOOR, d), q.DOOR_HEAD + 0.012, 0.0)
        b.box((x + move[0] - 0.008, y + 0.004, z + move[1]), (0.030, 0.012, 0.034), CAST)
    ski_box(b, way, move)


def ski_box(b: Builder, way: int, move):
    """An aluminium box on each half, held by a bent tube that runs on as the rack the skis lean on."""
    z = way * 0.255 + move[1]
    x1 = -(q.HX - q.inset(0.43)) - 0.040 + move[0]
    long, deep, y0, y1 = 0.390, 0.110, FOOT + 0.060, FOOT + 0.430
    outer = [(x1, z - long / 2), (x1 - deep * 0.72, z - long / 2), (x1 - deep, z - long / 2 + 0.045), (x1 - deep, z + long / 2 - 0.045), (x1 - deep * 0.72, z + long / 2), (x1, z + long / 2)]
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
    for k in (-0.095, 0.0, 0.095):  # broad ribs pressed into its front
        b.box((x1 - deep - 0.001, (y0 + y1) / 2 - 0.005, z + k), (0.012, y1 - y0 - 0.075, 0.050), ALU, bevel=0.005)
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

    b.sheet(point, 6, 9, SEAT, facing=(0, 1, 0))
    b.sheet(lambda u, v: point(u, v, 0.030), 6, 9, SEAT, facing=(0, -1, 0))
    b.box((x, y - 0.052, s * 0.560), (0.26, 0.050, 0.200), LINING, bevel=0.012)  # on a console from the wall: the floor stays free for boots
    b.box((x, y - 0.085, s * 0.660), (0.22, 0.110, 0.120), LINING, bevel=0.012)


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
    path = [(0.0, pin + 0.01, 0), *[(x, y, 0) for x, y in big._curve((-0.03, pin + 0.05), (-0.10, pin + 0.20), (q.OUT - 0.02, pin + 0.22), (q.OUT - 0.01, pin + 0.52), 9)], (q.OUT, -0.42, 0), (q.OUT, small.NECK - 0.006, 0), (-0.085, small.NECK - 0.006, 0)]
    b.pipe(path, 0.0300, GALV, sides=8, bend=0.11, steps=5)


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


def tower(b: Builder, snow: float = 0.0):
    """The round tower of the chairlifts of these years, taller, its rope catchers low enough for the cabins' hangers."""
    tube.tower(b, q.GAUGE, q.TOWER_ROPE, snow, radius=0.330, narrow=0.235, count=6, drop=0.205)


# --- the station -----------------------------------------------------------------------------------
# No photograph yet. Reasoned from the building of these years: a hall with round corners, concrete below, a ribbon of glass, a broad coloured band round a flat roof.

THICK = 0.24
DARKFRAME, STEELWORK = "TrimModern:brown", big.BLUE


def wall_line(off: float, z1: float, steps: int = 8):
    """The outside of the hall `off` metres out: from the front on the arriving side (-X) round the back to the front on the leaving side, as (point, outward direction)."""
    s, r = q.SIDE, q.ROUND
    line = [((-s - off, z1), (-1.0, 0.0)), ((-s - off, q.BACK + r), (-1.0, 0.0))]
    for cx, a0 in ((-s + r, math.pi), (s - r, 1.5 * math.pi)):
        for k in range(1, steps + 1):
            a = a0 + math.pi / 2 * k / steps
            n = (math.cos(a), math.sin(a))
            line.append(((cx + (r + off) * n[0], q.BACK + r + (r + off) * n[1]), n))
        if cx < 0:
            line.append(((s - r, q.BACK - off), (0.0, -1.0)))
    return line + [((s + off, z1), (1.0, 0.0))]


def cut(line, gaps):
    """The pieces of a line between gaps, given as metres along it."""
    marks = [0.0]
    for (p, _), (n, _) in zip(line, line[1:]):
        marks.append(marks[-1] + math.dist(p, n))
    out, start = [], 0.0
    for a, c in [*sorted(gaps), (marks[-1], marks[-1])]:
        if a - start > 0.03:
            out.append([big.along(line, start + 1e-6), *[line[k] for k in range(len(line)) if start + 0.01 < marks[k] < a - 0.01], big.along(line, a - 1e-6)])
        start = c
    return out


def swept(b: Builder, line, profile, material: str, smooth: bool = True):
    """A profile ((outwards, height), ...) along a line in plan, seen from its left hand as one walks the profile: upwards means seen from outside."""
    rings = [[b.bm.verts.new(to_blender(b.world((x + nx * o, y, z + nz * o)))) for o, y in profile] for (x, z), (nx, nz) in line]
    far = [0.0]
    for (p, _), (n, _) in zip(line, line[1:]):
        far.append(far[-1] + math.dist(p, n))
    for i, (one, two) in enumerate(zip(rings, rings[1:])):
        nx, nz = (line[i][1][m] + line[i + 1][1][m] for m in (0, 1))
        for k in range(len(profile) - 1):
            do, dy = profile[k + 1][0] - profile[k][0], profile[k + 1][1] - profile[k][1]
            f = b.bm.faces.new([one[k], two[k], two[k + 1], one[k + 1]])
            b._paint([f], material, smooth)
            f.normal_update()
            if f.normal.dot(to_blender(b.direction((nx / 2 * dy, -do, nz / 2 * dy)))) < 0:
                f.normal_flip()
            if material == "Concrete":  # by height, so that the splashes at a wall's foot stay there
                v = [kit.lime_v(abs(y)) + o / 1.7 for o, y in (profile[k], profile[k + 1])]
                b._set_uv(f, {one[k]: (far[i] / 2.0, v[0]), two[k]: (far[i + 1] / 2.0, v[0]), two[k + 1]: (far[i + 1] / 2.0, v[1]), one[k + 1]: (far[i] / 2.0, v[1])})


def hall(b: Builder, driven: bool):
    """The walls: concrete, glass between dark posts, a plain band above; doorways in both long walls and, in the valley, one behind."""
    z1 = q.FRONT - THICK  # the front's own pieces make the corners
    line = wall_line(0.0, z1)
    a, c = q.DOORS
    total = big.length(line)
    gaps = [(z1 - c, z1 - a), (total - (z1 - a), total - (z1 - c))]
    if driven:
        gaps.append((total / 2 - 1.10, total / 2 + 1.10))
    t = THICK
    for piece in cut(line, gaps):
        swept(b, piece, [(0.0, -0.45), (0.0, q.SILL_Y - 0.02), (-0.02, q.SILL_Y), (-t + 0.02, q.SILL_Y), (-t, q.SILL_Y - 0.02), (-t, -0.10)], "Concrete", False)
        swept(b, piece, [(-0.115, q.SILL_Y), (-0.115, q.GLASS_Y)], GLASS)
        swept(b, piece, [(-0.123, q.GLASS_Y), (-0.123, q.SILL_Y)], GLASS)
        for y, tall in ((q.SILL_Y + 0.035, 0.07), (q.GLASS_Y - 0.035, 0.07)):
            swept(b, piece, [(-0.16, y - tall / 2), (-0.06, y - tall / 2), (-0.06, y + tall / 2), (-0.16, y + tall / 2), (-0.16, y - tall / 2)], "Frame72", False)
        long = big.length(piece)
        n = max(1, round(long / 1.35))
        for k in range(n + 1):
            (x, z), (nx, nz) = big.along(piece, min(long - 0.03, max(0.03, long * k / n)))
            b.box((x - nx * 0.11, (q.SILL_Y + q.GLASS_Y) / 2, z - nz * 0.11), (0.12, q.GLASS_Y - q.SILL_Y, 0.06), "Frame72", yaw=math.degrees(math.atan2(-nz, nx)))
    for g0, g1 in gaps:  # frames of the doorways, their thresholds, and ramps
        (xa, za), n = big.along(line, g0)
        (xc, zc), _ = big.along(line, g1)
        yaw = math.degrees(math.atan2(-n[1], n[0]))
        for x, z in ((xa, za), (xc, zc)):
            b.box((x - n[0] * 0.12, q.GLASS_Y / 2, z - n[1] * 0.12), (0.26, q.GLASS_Y, 0.09), "Frame72", yaw=yaw, bevel=0.006)
        mx, mz, wide = (xa + xc) / 2, (za + zc) / 2, math.dist((xa, za), (xc, zc))
        b.box((mx - n[0] * 0.12, 2.42, mz - n[1] * 0.12), (0.24, 0.09, wide), "Frame72", yaw=yaw, bevel=0.006)
        for off, turn in ((-0.115, 1), (-0.123, -1)):
            ring = [(xa + n[0] * off, 2.46, za + n[1] * off), (xc + n[0] * off, 2.46, zc + n[1] * off), (xc + n[0] * off, q.GLASS_Y, zc + n[1] * off), (xa + n[0] * off, q.GLASS_Y, za + n[1] * off)]
            big.turn_to(b, b.poly(ring, GLASS), (n[0] * turn, 0, n[1] * turn))
        with b.push((mx, 0, mz), math.degrees(math.atan2(n[0], n[1]))):
            lift.cast(b, (0, (q.PLATFORM - 0.6) / 2, -0.10), (wide - 0.05, q.PLATFORM + 0.6, 0.36), 0.012)
            half = wide / 2 - 0.06
            big.turn_to(b, b.poly([(-half, q.PLATFORM, 0.07), (half, q.PLATFORM, 0.07), (half, 0.012, 1.40), (-half, 0.012, 1.40)], "Concrete"), (0, 1, 0))
            for x, way in ((-half, -1), (half, 1)):
                big.turn_to(b, b.poly([(x, q.PLATFORM, 0.07), (x, 0.012, 1.40), (x, -0.5, 1.40), (x, -0.5, 0.07)], "Concrete"), (way, 0, 0))
    swept(b, line, [(0.0, q.GLASS_Y), (0.0, 3.48), (0.0, q.CEILING)], "Concrete", False)
    long = big.length(line)
    for k in range(1, round(long / 2.45)):  # the joints between the shuttering's panels
        (x, z), (nx, nz) = big.along(line, long * k / round(long / 2.45))
        b.box((x, (q.GLASS_Y + q.CEILING) / 2, z), (0.008, q.CEILING - q.GLASS_Y - 0.04, 0.016), "Frame72", yaw=math.degrees(math.atan2(-nz, nx)))
    swept(b, line, [(-t, q.CEILING), (-t, q.GLASS_Y)], "LimePlaster", False)
    swept(b, line, [(-t, q.GLASS_Y), (0.0, q.GLASS_Y)], "Frame72", False)


def front(b: Builder):
    """Towards the line: open below a beam from corner to corner, glass beside the cabins' way."""
    s, z, head = q.SIDE, q.FRONT, q.ROPE + 0.55
    inner = q.HALF + 1.32
    b.box((0, (head + q.CEILING) / 2, z - THICK / 2), (2 * s, q.CEILING - head + 0.02, THICK), "Concrete", bevel=0.012)
    swept(b, [((-s + 0.012, z + 0.003), (0.0, 1.0)), ((s - 0.012, z + 0.003), (0.0, 1.0))], [(0.0, head + 0.012), (0.0, 4.17), (0.0, q.CEILING)], "Concrete", False)
    big.turn_to(b, b.poly([(-s + THICK, head, z - THICK - 0.004), (s - THICK, head, z - THICK - 0.004), (s - THICK, q.CEILING, z - THICK - 0.004), (-s + THICK, q.CEILING, z - THICK - 0.004)], "LimePlaster"), (0, 0, -1))
    b.box((0, head - 0.03, z - THICK / 2), (2 * s - 0.02, 0.07, THICK + 0.02), "Frame72", bevel=0.006)
    for sx in (-1, 1):
        x0, x1 = sorted((sx * inner, sx * s))
        lift.cast(b, ((x0 + x1) / 2, (q.SILL_Y - 0.9) / 2, z - THICK / 2), (x1 - x0, q.SILL_Y + 0.9, THICK), 0.012)
        for x in (sx * (inner + 0.05), sx * (s - 0.092)):
            b.box((x, head / 2, z - THICK / 2), (0.16, head, THICK + 0.02), "Frame72", bevel=0.010)
        for off, turn in ((z - 0.115, 1), (z - 0.123, -1)):
            b.poly([(x0, q.SILL_Y, off), (x1, q.SILL_Y, off), (x1, head, off), (x0, head, off)][::turn], GLASS)
        b.box(((x0 + x1) / 2, q.GLASS_Y, z - 0.12), (x1 - x0, 0.07, 0.10), "Frame72")


def roof(b: Builder, snow: float):
    """A flat roof behind a broad orange band whose edges are rolled, and a white soffit under its reach."""
    o, c, y = q.OVER, q.CEILING, q.ROOF_Y
    r = 0.16
    line = wall_line(0.0, q.FRONT + 0.0, steps=10)
    f = q.FRONT + 0.95
    s, rr = q.SIDE, 0.9  # the band runs on round the front, with rounder corners of its own
    side = [((-s, f - o - rr + o), (-1.0, 0.0))]
    ring = []
    for cx, cz, a0, rad in ((-s + q.ROUND, q.BACK + q.ROUND, math.pi, q.ROUND), (s - q.ROUND, q.BACK + q.ROUND, 1.5 * math.pi, q.ROUND), (s - rr, f - o - rr, 0.0, rr), (-s + rr, f - o - rr, 0.5 * math.pi, rr)):
        for k in range(9):
            a = a0 + math.pi / 2 * k / 8
            n = (math.cos(a), math.sin(a))
            ring.append(((cx + rad * n[0], cz + rad * n[1]), n))
    ring.append(ring[0])
    edge = [(o - r + r * math.sin(t), c + 0.02 + r - r * math.cos(t)) for t in (math.pi / 2 * k / 4 for k in range(5))] + [(o - r + r * math.cos(t), y - r + r * math.sin(t)) for t in (math.pi / 2 * k / 4 for k in range(5))]
    swept(b, ring, edge, SHELL)
    swept(b, ring, [(o - r, y), (o - r - 0.10, y), (o - r - 0.12, y - 0.16)], ZINC_SHEET, False)
    out = lambda off, yy: [(x + nx * off, yy, z + nz * off) for (x, z), (nx, nz) in ring[:-1]]  # noqa: E731
    big.turn_to(b, b.poly(out(o - r - 0.12, y - 0.16), "GravelYard"), (0, 1, 0))
    big.turn_to(b, b.poly(out(o - r, c + 0.02), "LimePlaster"), (0, -1, 0))
    if snow:
        lo_x, lo_z, hi_z = s + o - 0.02, q.BACK - o + 0.02, f - 0.02

        def point(u: float, v: float):
            t = math.tau * u
            w = 1.0 - (1.0 - v) ** 1.8
            cs, sn = math.cos(t), math.sin(t)
            k = (abs(cs) ** 7 + abs(sn) ** 7) ** (-1 / 7)
            x, z = cs * k * lo_x * w, (lo_z + hi_z) / 2 + sn * k * (hi_z - lo_z) / 2 * w
            share = min(1.0, (1.0 - v) * 5.0 / (0.55 + 0.25 * wild(x / 0.9, z / 0.9, 3.0)))
            return x, y - 0.010 + snow * (0.75 + 0.4 * wild(x / 2.4, z / 2.4, 9.0)) * math.sqrt(1.0 - (1.0 - share) ** 2), z

        b.sheet(point, 56, 14, "SnowSettled", facing=(0, 1, 0))


ZINC_SHEET = "TrimModern:galvanised"


def furnish(b: Builder, driven: bool):
    """What people need: the attendant's desk with its stop button, a railing that leads the queue, the line where one waits, signs, and the chain that moves the cabins."""
    y = q.PLATFORM
    x, z = q.SIDE - THICK - 0.36, 1.2
    b.box((x, y + 0.50, z), (0.48, 1.00, 1.10), LINING, bevel=0.050)
    b.box((x - 0.02, y + 1.02, z), (0.58, 0.05, 1.22), "Frame72", bevel=0.018)
    b.box((x + 0.02, y + 1.13, z + 0.26), (0.24, 0.17, 0.42), SHELL, bevel=0.030)
    b.lathe((x - 0.095, y + 1.14, z + 0.16), (-1, 0, 0), [(0.0, 0.0), (0.034, 0.0), (0.034, 0.016), (0.024, 0.028), (0.0, 0.030)], "TrimLift:red", segments=16)
    for k in (0.30, 0.38):
        b.lathe((x - 0.095, y + 1.14, z + k), (-1, 0, 0), [(0.0, 0.0), (0.016, 0.0), (0.016, 0.012), (0.0, 0.014)], "TrimLift:brass", segments=12)
    rail = [(q.EDGE + 0.95, -0.55), (q.EDGE + 0.95, 3.9), (q.SIDE - THICK - 0.45, 3.9)] if driven else [(q.EDGE + 0.95, 0.10), (q.EDGE + 0.95, 3.9)]
    for high, thick in ((0.98, 0.024), (0.52, 0.018)):
        first, last = rail[0], rail[-1]
        ends = [(first[0], y + 0.02, first[1])] if high > 0.9 else []
        tail = [(last[0], y + 0.02, last[1])] if high > 0.9 else []
        b.pipe([*ends, *[(px, y + high, pz) for px, pz in rail], *tail], thick, SHELL if high > 0.9 else ALU, sides=10, bend=0.16, steps=4)
    for pz in (1.0, 2.5):
        b.tube((q.EDGE + 0.95, y, pz), (q.EDGE + 0.95, y + 0.98, pz), 0.022, ALU, sides=8)
    for sx in (-1, 1):  # the line behind which one waits
        b.box((sx * (q.EDGE + 0.42), y + 0.004, -1.0), (0.10, 0.012, 4.4), "WaitLine")
    for sx, name in ((1, "einstieg"), (-1, "ausstieg")) if driven else ((1, "ausstieg"), (-1, "einstieg")):
        with b.push((sx * (q.SIDE - THICK), 0, -2.1), -90 * sx):
            b.picture(-0.60, 3.10, 1.20, 0.533, 0.050, 0.046, f"TrimRopeway:{name}", "Frame72", margin=0.020, chamfer=0.006)
    # The chain in its housing over the grips, with a finger every 1.2 m, and its drive.
    top = q.ROPE + 0.205
    line = small.loop(small.RAIL_OUT - 0.010, q.FRONT - 0.5, m_=q)
    swept(b, line, [(-0.050, top - 0.045), (0.050, top - 0.045), (0.050, top + 0.045), (-0.050, top + 0.045), (-0.050, top - 0.045)], "TrimLift:green", False)
    total = big.length(line)
    for k in range(int(total / 1.2)):
        (px, pz), (nx, nz) = big.along(line, 0.6 + 1.2 * k)
        b.box((px, top - 0.070, pz), (0.022, 0.056, 0.050), "TrimLift:rubber", yaw=math.degrees(math.atan2(-nz, nx)))
    for z in (-1.0, 2.2):
        for sx in (-1, 1):
            b.box((sx * (q.HALF + small.RAIL_OUT + 0.02), top + 0.10, z), (0.05, 0.14, 0.08), "TrimLift:green")


def station(b: Builder, driven: bool, snow: float = 0.0):
    """The whole station with its line towards +Z. Cabins come in on -X, open, go round behind the wheel and leave shut on +X."""
    hall(b, driven)
    front(b)
    roof(b, snow)
    small.rail(b, q)
    small.drive(b, driven, q)
    small.floors(b, q)
    if driven:
        small.portal(b, q.GUIDE, 0.16, q)
    else:
        st.guide_post(b, q.HALF, q.ROPE, q.GUIDE, 0.16, False, 1, deep=1.2)
    with b.push((0, 0, q.FRONT + 0.95), 0):
        big.lettering(b, "GONDELBAHN", 0.0, q.CEILING + 0.12, 0.004, 0.42, "EggLining")
    for way, yaw in ((1, 90), (-1, 270)):
        with b.push((way * (q.SIDE + q.OVER), 0, -2.1), yaw):
            big.lettering(b, "GONDELBAHN", 0.0, q.CEILING + 0.12, 0.004, 0.42, "EggLining")
    furnish(b, driven)
    for z in (-5.0, -1.0, 3.2):  # round lamps under the ceiling
        for x in (-3.7, 3.7):
            b.lathe((x, q.CEILING + 0.01, z), (0, -1, 0), [(0.0, 0.0), (0.17, 0.0), (0.17, 0.05), (0.14, 0.09), (0.0, 0.11)], ["TrimModern:galvanised", "TrimModern:galvanised", "EggLining", "EggLining"], segments=18)
