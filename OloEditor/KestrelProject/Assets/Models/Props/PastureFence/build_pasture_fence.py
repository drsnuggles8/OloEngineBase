"""KESTREL pasture fence of about 1950: slanting split rails held by crossed stakes, without a nail, and its gate.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_pasture_fence.py

Sections of 3 m that run into each other: a rail begins on the ground in one and ends in the next. See README.md.
"""

import math
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import bmesh  # noqa: E402

import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402
from kestrel_alpine_kit import GREY  # noqa: E402
from kestrel_art import to_blender  # noqa: E402

LENGTH, PITCH = 3.0, 0.60  # of a section; of rails and pairs of stakes
CLIMB = math.radians(30)  # of a rail over the ground
STAKE = 0.62  # where in a pitch the stakes stand
REACH = 2.55  # how far a rail goes along the ground
CROSS = 0.86  # where two stakes cross: just under the rail that lies in them
UNDER = 0.40


def split(b, a, c, wide, thick, rng, warp, rings=5, tone=None, splinter=0.0, taper=0.30):
    """A piece split from a trunk, from its thick end at `a` to its thin one at `c`: bent a little as the tree grew, one side a rough
    split face, both ends hewn thinner. `warp` moves every point to its place on the slope."""
    a, c = art.Vector(a), art.Vector(c)
    way = c - a
    along = way.normalized()
    up = art.Vector((0, 1, 0)) if abs(along.y) < 0.9 else art.Vector((0, 0, 1))
    out = along.cross(up).normalized()
    up = out.cross(along)
    shape = [(-0.42, -0.5), (0.40, -0.46), (0.58, -0.04), (0.20, 0.5), (-0.40, 0.42)]
    if rng.random() < 0.5:
        shape = [(-x, y) for x, y in shape[::-1]]
    twist = rng.uniform(-0.30, 0.30)
    bow = (rng.gauss(0, 0.010), rng.gauss(0, 0.016))
    hook = rng.uniform(0.35, 0.65)  # where it bends most
    verts, far = [], []
    at = [0.0] + [(k + rng.uniform(-0.2, 0.2)) / (rings - 1) for k in range(1, rings - 1)] + [1.0]
    for k, t in enumerate(at):
        size = (1.12 - taper * t) * rng.uniform(0.90, 1.10)
        thin = rng.uniform(0.55, 0.80) if k == 0 or (k == rings - 1 and not splinter) else rng.uniform(0.90, 1.12)
        lift = way.length * (1 - ((t - hook) / (1 - hook if t > hook else hook)) ** 2)
        turn = twist * (t - 0.5)
        ring = []
        for x, y in shape:
            qx = x * thick * size * thin * rng.uniform(0.82, 1.18)
            qy = y * wide * size * (0.5 + 0.5 * thin) * rng.uniform(0.92, 1.08)
            torn = along * (rng.uniform(-splinter, splinter) if splinter and k == rings - 1 else rng.uniform(-0.022, 0.022))
            p = a + way * t + torn + out * (qx - turn * qy + bow[0] * lift) + up * (qy + turn * qx + bow[1] * lift)
            ring.append(b.bm.verts.new(to_blender(b.world(warp(p)))))
        verts.append(ring)
        far.append(way.length * t)
    n = len(shape)
    tone = tone or rng.choice(GREY)
    faces = [b.bm.faces.new([m[k], m[(k + 1) % n], o[(k + 1) % n], o[k]]) for m, o in zip(verts, verts[1:]) for k in range(n)]
    b._paint(faces, tone, False)
    b._wrap(faces, verts, far, tone, (wide + thick) / math.pi)
    ends = [b.bm.faces.new(verts[0][::-1]), b.bm.faces.new(verts[-1])]
    b._paint(ends, tone)
    bmesh.ops.recalc_face_normals(b.bm, faces=faces + ends)


def placed(rise=0.0, lean=0.0):
    """Move a point of a level, upright fence onto the slope, and lean the section's middle over."""
    def warp(p):
        inside = max(0.0, 1 - (p.x / 1.15) ** 2) ** 1.5
        y = max(p.y, 0.0)
        return art.Vector((p.x, p.y + p.x * math.tan(rise) - 0.5 * y * (lean * inside) ** 2, p.z + y * math.tan(lean * inside)))
    return warp


def stakes(b, x, rng, warp, one=False):
    """Two split stakes, driven in on either side and crossing under a rail."""
    foot = 0.25 + rng.uniform(-0.03, 0.03)
    for side in (1, -1)[: 1 if one else 2]:
        cross = CROSS + rng.uniform(-0.02, 0.02)
        top = cross + rng.uniform(0.26, 0.46)
        at = lambda y: side * foot * (1 - y / cross)  # noqa: E731
        shift = side * 0.034
        split(b, (x + shift + rng.uniform(-0.04, 0.04), -UNDER, at(-UNDER)), (x + shift, top, at(top)), 0.062, 0.05, rng, warp, rings=3)


def rail(b, k, rng, warp, low=-9.0, high=9.0, rings=5):
    """The rail that begins on the ground at pitch k, cut off at x = low and high."""
    x0 = -LENGTH / 2 + k * PITCH
    climb = CLIMB + rng.uniform(-0.02, 0.02)
    begin, end = max(-0.14, low - x0), min(REACH + rng.uniform(-0.22, 0.12), high - x0 + rng.uniform(-0.05, 0.12))
    height = lambda s: 0.02 + s * math.tan(climb)  # noqa: E731
    z = rng.uniform(-0.008, 0.008)
    split(b, (x0 + begin, height(begin), z), (x0 + end, height(end), -z), rng.uniform(0.095, 0.165), rng.uniform(0.042, 0.064), rng, warp, rings=rings, taper=rng.uniform(0.2, 0.5))


def section(seed, rise=0.0, lean=0.0, broken=False, start=False, finish=False):
    b, rng = art.Builder(finish=True), random.Random(seed)
    warp, half = placed(math.radians(rise), math.radians(lean)), LENGTH / 2
    count = round(LENGTH / PITCH)
    for k in range(count):
        stakes(b, -half + (k + STAKE) * PITCH, rng, warp, one=broken and k == 3)
    if finish:
        stakes(b, half - 0.06, rng, warp)
    for k in range(-3 if start else 0, count):
        if broken and k == 1:
            continue
        rail(b, k, rng, warp, low=-half - 0.10 if start else -9.0, high=half + 0.06 if finish else 9.0, rings=4 if start else 5)
    if broken:
        # One rail has snapped at the stakes that held it: its foot still stands, the rest hangs down on the other side.
        x0 = -half + PITCH
        split(b, (x0 - 0.12, 0.0, 0.0), (x0 + 1.12, 0.60, 0.02), 0.13, 0.048, rng, warp, rings=3, splinter=0.09)
        split(b, (x0 + 2.35, 0.03, 0.62), (x0 + 1.05, 0.40, 0.10), 0.12, 0.046, rng, warp, rings=3, splinter=0.09)
        split(b, (x0 + 0.7, 0.03, 0.40), (x0 + 1.75, 0.02, 0.86), 0.055, 0.05, rng, warp, rings=3)  # the stake that came out
    return b


def gate():
    b, rng, warp = art.Builder(finish=True), random.Random(31), placed()
    post, half = 1.33, 1.17
    for side in (-1, 1):
        slope.round_post(b, side * post, 0.0, 1.38 if side < 0 else 1.24, 0.085, UNDER, lean=(0.012 * side, 0.0), material=GREY[0], sides=8)
    for x, top in ((-half + 0.05, 1.18), (half - 0.05, 1.10)):
        split(b, (x, 0.12, 0.0), (x, top, 0.0), 0.085, 0.055, rng, warp, rings=2)
    for k, y in enumerate((0.24, 0.45, 0.68, 0.94)):  # closer together at the foot, where calves try it
        split(b, (-half - 0.03, y, 0.046), (half + 0.03, y + rng.uniform(-0.012, 0.012), 0.046), 0.095, 0.036, rng, warp, rings=3)
    split(b, (-half + 0.06, 0.20, -0.044), (half - 0.10, 0.98, -0.044), 0.085, 0.034, rng, warp, rings=3)
    for y in (0.24, 0.94):  # two straps of a smith round the hinge post
        b.beam((-post - 0.10, y, 0.088), (-half + 0.22, y, 0.070), 0.045, 0.008, slope.IRON, up=(0, 1, 0))
        b.tube((-post, y - 0.022, 0), (-post, y + 0.022, 0), 0.094, slope.IRON, sides=8, caps=False)
    b.pipe([(half - 0.05, 1.02, 0.07), (post - 0.02, 1.06, 0.10), (post + 0.10, 1.03, 0.0), (post - 0.02, 1.00, -0.10), (half - 0.05, 1.01, -0.06), (half - 0.05, 1.02, 0.07)], 0.011, slope.ROPE, sides=4, caps=False)
    return b


PARTS = {
    "PastureFence": lambda: section(4),
    "PastureFenceLeaning": lambda: section(9, lean=17),
    "PastureFenceBroken": lambda: section(14, broken=True),
    "PastureFenceSlope15": lambda: section(21, rise=15),
    "PastureFenceSlope30": lambda: section(22, rise=30),
    "PastureFenceStart": lambda: section(25, start=True),
    "PastureFenceFinish": lambda: section(27, finish=True),
    "PastureGate": gate,
}

if __name__ == "__main__":
    art.run(__file__, {name: make() for name, make in PARTS.items()})
