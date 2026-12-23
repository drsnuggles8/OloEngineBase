"""Pipework, valves, hoses, wheels and tracks for the snow machines of the early 1960s (#2147 part 2).

Everything on a gun or a hydrant draws from TrimLift, with TrimSigns for a gauge face or a number. A hose is a
rubber tube with canvas woven round it; valves are cast with a spoked handwheel. No part copies a maker's.
"""

from __future__ import annotations

import json
import math

import kestrel_art as art
import kestrel_lift_kit as lift
import kestrel_slope_sheets  # noqa: F401  (adds TrimSigns)
from kestrel_art import Builder

GREY, ZINC, STEEL, RUBBER, RED, WOOD = lift.GREY, lift.ZINC, lift.STEEL, lift.RUBBER, lift.RED, lift.SLATS[1]
BRASS, IRON = "TrimLift:brass", "TrimLift:black"
CANVAS = "TrimLift:concrete"  # the woven jacket of a water hose, bleached grey
HOSE = 0.031  # a hose's radius
ALPHA = {"CarGlass": 0.34, "PaneFrost": 0.13}  # what one looks through


def _see_through(bind):
    """kestrel_art.bind_library writes opaque materials only; this adds the blend that glass needs."""
    def bound(descriptor, destination):
        bind(descriptor, destination)
        doc = json.loads(descriptor.read_text(encoding="utf-8"))
        glass = [m for m in doc.get("materials", []) if m["name"] in ALPHA]
        for mat in glass:
            mat["alphaMode"] = "BLEND"
            mat["pbrMetallicRoughness"].setdefault("baseColorFactor", [1.0, 1.0, 1.0, 1.0])[3] = ALPHA[mat["name"]]
        if glass:
            descriptor.write_text(json.dumps(doc, indent=1) + "\n", encoding="utf-8", newline="\n")

    bound.see_through = True
    return bound


if not getattr(art.bind_library, "see_through", False):
    art.bind_library = _see_through(art.bind_library)


def headlamp(b: Builder, at, facing=(0, 0, 1), radius: float = 0.092, bowl: str = "TrimMachine:roof", rim: str = "TrimMachine:grouser", dark: str = "TrimMachine:frame", segments: int = 32):
    """A headlamp as it is built: a pressed bowl, a rolled rim with its screw, a domed glass, and behind it the silvered reflector with
    the bulb in its socket. `at` is the middle of the glass's rim."""
    r = radius
    b.push_axes(at, unit((facing[2], 0, -facing[0])), (0, 1, 0))
    b.lathe((0, 0, 0), (0, 0, 1), [(0.0, -1.10 * r), (0.30 * r, -1.07 * r), (0.62 * r, -0.90 * r), (0.86 * r, -0.58 * r), (0.98 * r, -0.16 * r), (1.00 * r, -0.05 * r)], bowl, segments=segments)
    b.lathe((0, 0, 0), (0, 0, 1), [(1.00 * r, -0.09 * r), (1.09 * r, -0.05 * r), (1.13 * r, 0.05 * r), (1.09 * r, 0.16 * r), (1.00 * r, 0.20 * r), (0.955 * r, 0.14 * r), (0.955 * r, 0.02 * r)], rim, segments=segments)
    b.lathe((0, 0, 0), (0, 0, 1), [(0.957 * r, 0.10 * r), (0.90 * r, 0.17 * r), (0.70 * r, 0.27 * r), (0.40 * r, 0.35 * r), (0.0, 0.385 * r)], "CarGlass", segments=segments)
    # The reflector is seen from its open side: its profile runs down the axis, so its inside is its outside.
    b.lathe((0, 0, 0), (0, 0, 1), [(0.95 * r * math.sqrt(1 - q), 0.05 * r - 0.86 * r * q) for q in (0.0, 0.14, 0.32, 0.54, 0.76, 0.92)] + [(0.0, -0.81 * r)], "Reflector", segments=segments * 3 // 4)
    b.lathe((0, 0, 0), (0, 0, 1), [(0.13 * r, -0.80 * r), (0.15 * r, -0.62 * r), (0.11 * r, -0.50 * r), (0.0, -0.46 * r)], dark, segments=12)
    b.lathe((0, 0, 0), (0, 0, 1), [(0.09 * r, -0.50 * r), (0.155 * r, -0.36 * r), (0.150 * r, -0.24 * r), (0.09 * r, -0.14 * r), (0.0, -0.11 * r)], "Reflector", segments=12)
    b.tube((0, -1.10 * r, 0.10 * r), (0, -1.10 * r, 0.24 * r), 0.045 * r, rim, sides=8)
    b.pop()


def frost(b: Builder, place, cover, nu: int, nv: int, facing, material: str = "PaneFrost"):
    """A film on a pane: `place(u, v)` is a point just outside the glass, `cover(u, v)` is above 0 where frost or salt sits. Its outline is cut along
    cover = 0 inside every cell, because one looks through a pane and would see a sheet that merely dips behind it. One layer is a faint veil; lay several,
    each smaller than the one before, where it should thicken."""
    from kestrel_art import from_blender, to_blender

    value = {(i, j): cover(i / nu, j / nv) for i in range(nu + 1) for j in range(nv + 1)}
    made, faces = {}, []

    def vertex(u: float, v: float):
        key = (round(u, 5), round(v, 5))
        if key not in made:
            made[key] = b.bm.verts.new(to_blender(b.world(place(u, v))))
        return made[key]

    for i in range(nu):
        for j in range(nv):
            ring = [(i, j), (i + 1, j), (i + 1, j + 1), (i, j + 1)]
            if max(value[c] for c in ring) <= 0:
                continue
            out = []
            for p, q in zip(ring, ring[1:] + ring[:1]):
                a, c = value[p], value[q]
                if a > 0:
                    out.append((p[0] / nu, p[1] / nv))
                if (a > 0) != (c > 0):
                    t = a / (a - c)
                    out.append(((p[0] + (q[0] - p[0]) * t) / nu, (p[1] + (q[1] - p[1]) * t) / nv))
            corners = []
            for u, v in out:
                w = vertex(u, v)
                if w not in corners:
                    corners.append(w)
            if len(corners) < 3:
                continue
            f = b.bm.faces.new(corners)
            f.normal_update()
            if from_blender(f.normal).dot(b.direction(facing)) < 0:
                f.normal_flip()
            faces.append(f)
    b._paint(faces, material, True)
    return faces


def unit(v):
    n = math.sqrt(sum(c * c for c in v))
    return tuple(c / n for c in v)


def along(p, v, t: float):
    return tuple(a + b * t for a, b in zip(p, v))


def handwheel(b: Builder, center, axis, radius: float = 0.075, material: str = RED, spokes: int = 4):
    """A cast handwheel on its spindle; `axis` points away from the valve."""
    ax = unit(axis)
    b.torus(center, ax, radius, 0.0085, material, segments=26, sides=8)
    b.push_axes(center, (ax[1], ax[2], ax[0]) if abs(ax[1]) < 0.9 else (1, 0, 0), ax)
    for k in range(spokes):
        a = math.tau * k / spokes
        # cast spokes: broad at the hub, dished towards the rim
        at = lambda r, y, turn=0.0: (math.cos(a + turn) * r, y, math.sin(a + turn) * r)  # noqa: E731, B023
        b.beam(at(0.010, -0.007), at(radius * 0.55, -0.005), 0.0115, 0.0085, material, bevel=0.002)
        b.beam(at(radius * 0.52, -0.005), at(radius - 0.004, 0.0), 0.0090, 0.0075, material, bevel=0.002)
    b.lathe((0, 0, 0), (0, 1, 0), [(0.0, -0.016), (0.016, -0.016), (0.017, 0.004), (0.014, 0.008)], material, segments=16)
    b.tube((0, 0.008, 0), (0, 0.017, 0), 0.0085, STEEL, sides=6)  # the nut
    b.pop()


def gate_valve(b: Builder, at, flow, stem, radius: float = 0.040, wheel: float = 0.075, material: str = GREY):
    """A flanged gate valve with its middle at `at`: water runs along `flow`, the spindle stands along `stem`."""
    f, s = unit(flow), unit(stem)
    r = radius
    b.lathe(at, f, [(r * 0.8, -r * 2.2), (r * 1.7, -r * 2.2), (r * 1.7, -r * 1.75), (r * 1.05, -r * 1.7), (r * 1.05, -r * 0.9), (r * 1.35, -r * 0.5), (r * 1.35, r * 0.5), (r * 1.05, r * 0.9), (r * 1.05, r * 1.7), (r * 1.7, r * 1.75), (r * 1.7, r * 2.2), (r * 0.8, r * 2.2)], material, segments=26)
    b.lathe(at, s, [(r * 0.95, 0.0), (r * 0.95, r * 1.35), (r * 1.30, r * 1.42), (r * 1.30, r * 1.80), (r * 0.62, r * 1.95), (r * 0.48, r * 2.9), (r * 0.34, r * 3.0), (0.0, r * 3.0)], material, segments=22)
    b.push_axes(along(at, s, r * 1.61), unit((s[1], s[2], s[0])), s)  # the bonnet's bolts
    for k in range(6):
        a = math.tau * (k + 0.5) / 6
        b.tube((math.cos(a) * r * 1.13, r * 0.16, math.sin(a) * r * 1.13), (math.cos(a) * r * 1.13, r * 0.36, math.sin(a) * r * 1.13), 0.0048, ZINC, sides=6)
    b.pop()
    top = along(at, s, r * 3.0 + 0.055)
    b.tube(along(at, s, r * 2.8), top, 0.0065, STEEL, sides=7)
    handwheel(b, top, s, wheel)
    for sign in (-1, 1):
        ring = along(at, f, sign * r * 1.98)
        b.push_axes(ring, unit((f[1], f[2], f[0])), f)
        for k in range(4):
            a = math.tau * (k + 0.5) / 4
            b.tube((math.cos(a) * r * 1.42, -r * 0.42, math.sin(a) * r * 1.42), (math.cos(a) * r * 1.42, r * 0.42, math.sin(a) * r * 1.42), 0.0060, ZINC, sides=6)
        b.pop()


def hose_coupling(b: Builder, at, axis, radius: float = HOSE):
    """A pair of brass lug couplings where two hoses meet or a hose meets a pipe."""
    r = radius
    b.lathe(at, axis, [(r * 0.9, -0.055), (r * 1.18, -0.052), (r * 1.18, -0.020), (r * 1.55, -0.017), (r * 1.55, 0.017), (r * 1.18, 0.020), (r * 1.18, 0.052), (r * 0.9, 0.055)], BRASS, segments=24)
    ax = unit(axis)
    b.push_axes(at, unit((ax[1], ax[2], ax[0])), ax)
    for k in range(3):
        a = math.tau * k / 3
        b.box((math.cos(a) * r * 1.62, 0, math.sin(a) * r * 1.62), (0.018, 0.020, 0.018), BRASS, yaw=-math.degrees(a), bevel=0.003)
    b.pop()


def limp(points, step: float = 0.080, sway: float = 0.0, seed: float = 1.0):
    """A path as a stiff, cold hose takes it through `points`: one long curve without corners, that also sways a little between them."""
    from kestrel_snow import wild

    pts = [tuple(p) for p in points]
    ext = [tuple(2 * a - c for a, c in zip(pts[0], pts[1])), *pts, tuple(2 * a - c for a, c in zip(pts[-1], pts[-2]))]
    out, walked = [pts[0]], 0.0
    for p0, p1, p2, p3 in zip(ext, ext[1:], ext[2:], ext[3:]):  # centripetal Catmull-Rom: it does not loop where points lie close together
        t0 = 0.0
        t1 = t0 + math.dist(p0, p1) ** 0.5
        t2 = t1 + math.dist(p1, p2) ** 0.5
        t3 = t2 + math.dist(p2, p3) ** 0.5
        n = max(2, round(math.dist(p1, p2) / step))
        mix = lambda a, c, ta, tc, t: tuple((q * (tc - t) + w * (t - ta)) / (tc - ta) for q, w in zip(a, c))  # noqa: E731
        for i in range(1, n + 1):
            t = t1 + (t2 - t1) * i / n
            a1, a2, a3 = mix(p0, p1, t0, t1, t), mix(p1, p2, t1, t2, t), mix(p2, p3, t2, t3, t)
            q = mix(mix(a1, a2, t0, t2, t), mix(a2, a3, t1, t3, t), t1, t2, t)
            walked += math.dist(out[-1], q)
            out.append(q)
    if sway:
        end = len(out) - 1
        out = [(x + sway * wild(i * step / 0.55, 1.0, seed) * min(1, i / 4, (end - i) / 4), y, z + sway * wild(i * step / 0.55, 7.0, seed) * min(1, i / 4, (end - i) / 4)) for i, (x, y, z) in enumerate(out)]
    return out


def hose(b: Builder, points, radius: float = HOSE, material: str = RUBBER, sway: float = 0.03, sides: int = 12, step: float = 0.080, seed: float = 1.0):
    """A hose lying where it was dropped."""
    b.pipe(limp(points, step, sway, seed), radius, material, sides=sides, caps=False)


def coil(b: Builder, hook, turns: float = 2.868, radius: float = 0.225, thick: float = 0.0245, material: str = RUBBER, seed: float = 5.0):
    """Spare hose over a hook at `hook`, hanging towards -Z: one length in uneven loops, drawn long by its own weight, tied with a cord."""
    from kestrel_snow import wild

    n = round(turns * 26)
    path = []
    for i in range(n + 1):
        a = math.tau * (i / 26) + 2.4
        r = radius * (1 + 0.16 * wild(i / 19, 0.0, seed) + 0.05 * wild(i / 6, 2.0, seed))
        path.append((hook[0] + r * 0.90 * math.sin(a) + 0.02 * wild(i / 13, 4.0, seed), hook[1] - thick - r * 1.13 * (1 - math.cos(a)), hook[2] - 0.038 - (i / 26) * 0.047 + 0.012 * wild(i / 9, 6.0, seed)))
    tail = path[-1]  # its end leaves the last loop where that runs straight down
    path += [(tail[0] - 0.004, tail[1] - 0.09, tail[2] - 0.004), (tail[0] - 0.012, tail[1] - 0.19, tail[2] - 0.002)]
    b.pipe(limp(path, 0.060), thick, material, sides=10, caps=True)
    hose_coupling(b, (path[-1][0], path[-1][1] - 0.045, path[-1][2]), (0, 1, 0), thick)


def gauge(b: Builder, center, facing, radius: float = 0.034):
    """A pressure gauge on its stub, dial towards `facing`."""
    from kestrel_slope_kit import pictured

    f = unit(facing)
    b.push_axes(center, unit((f[2], 0.0, -f[0])), (0, 1, 0))
    b.lathe((0, 0, 0), (0, 0, 1), [(0.0, -0.016), (radius * 0.96, -0.016), (radius * 1.06, -0.012), (radius * 1.06, 0.008), (radius * 0.94, 0.010)], BRASS, segments=16)
    n = 16
    ring = [(math.cos(math.tau * k / n) * radius * 0.95, math.sin(math.tau * k / n) * radius * 0.95, 0.0085) for k in range(n)]
    pictured(b, ring, "TrimSigns:gauge", (-radius * 1.1, -radius * 1.28, radius * 1.1, radius * 1.28))
    b.tube((0, -radius * 1.0, 0), (0, -radius * 1.0 - 0.035, 0), 0.0065, BRASS_TUBE, sides=6)
    b.pop()


BRASS_TUBE = ZINC  # a cell of the sheet cannot wrap a tube, so small stubs are zinc
