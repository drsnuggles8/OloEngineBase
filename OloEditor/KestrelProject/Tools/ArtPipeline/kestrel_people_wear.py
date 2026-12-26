"""What KESTREL's people of the 1950s wear (#1748): the cut of each garment, hat, boot and glove.

Every function returns a `Garment`: a fine mesh in the fitting pose with its skin weights. kestrel_people_bake turns it
into light meshes with maps; kestrel_people_paint gives it its cloth. Runs inside Blender.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field, replace

import bmesh
import bpy
import numpy as np
from mathutils import Matrix
from mathutils.bvhtree import BVHTree

import kestrel_people_body as people
from kestrel_people_body import INDEX, JOINT_NAMES, JOINTS, skin
from kestrel_people_cloth import (
    CUT, FIT, REST, TO_BLENDER, Figure, apply, collider, cut, drape, edges_of, largest_piece, make, normals, place, polygons, positions, read,
    shell, smooth_field, soft_step, to_bind, triangles, turn,
)

ARMS = ("LeftArm", "LeftForeArm", "LeftHand", "RightArm", "RightForeArm", "RightHand")
LEGS = ("LeftUpLeg", "LeftLeg", "LeftFoot", "RightUpLeg", "RightLeg", "RightFoot")


@dataclass
class Garment:
    points: np.ndarray  # fitting pose
    faces: list
    weights: np.ndarray
    bind: np.ndarray
    fields: dict = field(default_factory=dict)

    @property
    def tris(self) -> np.ndarray:
        out = []
        for f in self.faces:
            out += [(f[0], f[k], f[k + 1]) for k in range(1, len(f) - 1)]
        return np.array(out, int)


class Model:
    """One person, undressed, in every pose the workshop needs."""

    def __init__(self, person: people.Person):
        mesh = people.body(person)
        self.person = person
        self.rest, self.cut, self.fit = (Figure(person, pose, mesh) for pose in (REST, CUT, FIT))


def _faces_near(figure: Figure, joints, over: float = 0.5) -> np.ndarray:
    return figure.quads[figure.group(*joints)[figure.quads].min(1) < over]


def _finish(obj, points, weights) -> Garment:
    faces = polygons(obj)
    # The solver leaves a fine tremble on top of the folds: iron that out, not them.
    e = edges_of(Garment(points, faces, weights, points).tris)
    points = smooth_field(points, e, 2)
    bpy.data.objects.remove(obj)
    return Garment(points, faces, weights, to_bind(points, weights))


def trousers(model: Model, ease, grow, waist: float = 1.055, foot: float = 0.235, bend: float = 4.0, frames: int = 46, voxel: float = 0.0115) -> Garment:
    """Ski trousers from the waist down into the boot. `ease` and `grow` are (height, value) tables in the bind pose."""
    b = model.cut
    y = b.bind[:, 1]
    room = np.interp(y, *zip(*ease))
    room = np.where(b.group(*ARMS) > 0.3, -0.004, room)
    obj = shell(b, room, voxel=voxel, smooth=6)
    for side, s in (("Left", 1), ("Right", -1)):
        cut(obj, place(CUT, side + "Leg", (s * 0.1, foot, 0)), turn(CUT, side + "Leg", (0, -1, 0)), lambda c, s=s: c[0] * s > 0 and c[1] < foot + 0.185)
    cut(obj, (0, waist, 0), (0, 1, 0), lambda c: abs(c[0]) < 0.24)
    largest_piece(obj)
    p, t = read(obj)
    w = smooth_field(b.dress(p, normals(p, t)), edges_of(t), 6)
    bind = to_bind(p, w, CUT)
    to = skin(bind, w, FIT)
    h = bind[:, 1]
    hold = np.maximum(soft_step(waist - 0.03, waist - 0.008, h), 1 - soft_step(foot + 0.004, foot + 0.016, h))
    body = collider("body", b.points, _faces_near(b, ("Head", "Neck", "LeftHand", "RightHand", "LeftFoot", "RightFoot", "LeftForeArm", "RightForeArm")), model.fit.points)
    q = drape(obj, hold, to, frames=frames, grow=0.12, grow_at=np.interp(h, *zip(*grow)), stiff=15, bend=bend, quality=5)
    bpy.data.objects.remove(body)
    return _finish(obj, q, w)


def stocking(model: Model, low: float = 0.200, high: float = 0.520, thick: float = 0.0050) -> Garment:
    """The left long wool sock between boot and knickerbockers; both its ends lie hidden."""
    r = model.rest
    y = r.bind[:, 1]
    here = (r.group("LeftLeg", "LeftFoot", "LeftUpLeg") > 0.5) & (y > low - 0.03) & (y < high + 0.03)
    faces = r.quads[here[r.quads].all(1)]
    used = np.unique(faces)
    remap = -np.ones(len(y), int)
    remap[used] = np.arange(len(used))
    p, w = r.bind[used] + r.normal[used] * thick, r.weights[used]
    return Garment(skin(p, w, FIT), [list(dict.fromkeys(q)) for q in remap[faces].tolist()], w, p)


def push_out(points: np.ndarray, normal: np.ndarray, under: list, gap: float) -> np.ndarray:
    """Moves cloth that sank into what is worn below back out by `gap`."""
    out = points.copy()
    for p, t in under:
        tree = BVHTree.FromPolygons(p.tolist(), t.tolist())
        n = normals(p, t)
        for i, q in enumerate(out):
            at, _, f, d = tree.find_nearest(q, 0.05)
            if f is None:
                continue
            m = n[t[f]].mean(0)
            depth = float((q - np.array(at)) @ m)
            if depth < gap and float(m @ normal[i]) > -0.2:
                out[i] = q + m * (gap - depth)
    return out


def over_the_lap(w: np.ndarray, bind: np.ndarray, edge: float = 0.050, top: float = 1.000, full: float = 0.930) -> np.ndarray:
    """A skirt's front is stretched from thigh to thigh: between them it moves as the cloth on both, not as the crotch below."""
    out = w.copy()
    front = (bind[:, 2] > 0.02) & (bind[:, 1] < top + 0.02)
    sides = [np.nonzero(front & (np.abs(bind[:, 0] - s * edge) < 0.016))[0] for s in (-1, 1)]
    for i in np.nonzero(front & (np.abs(bind[:, 0]) < edge))[0]:
        k = (bind[i, 0] + edge) / (2 * edge)
        ends = []
        for side in sides:
            near = np.exp(-(((bind[side, 1] - bind[i, 1]) / 0.012) ** 2)) + 1e-9
            ends.append((w[side] * near[:, None]).sum(0) / near.sum())
        much = 1 - float(soft_step(full, top, bind[i, 1]))
        out[i] = w[i] * (1 - much) + (ends[0] * (1 - k) + ends[1] * k) * much
    return out / out.sum(1, keepdims=True)


def jacket(model: Model, ease, sleeve, grow_body, grow_sleeve: float, under: list, hem: float = 0.86, cuff: float = 0.885, neck: float = 1.478,
           waist: float | None = 1.055, bend: float = 4.0, frames: int = 46, hem_hold: float = 0.0, layer: float = 0.012, voxel: float = 0.0105) -> Garment:
    """A jacket or blouse. `ease` is a table over height for the trunk, `sleeve` one over the arm's height in the bind pose."""
    b = model.cut
    y = b.bind[:, 1]
    arm = b.group(*ARMS)
    room = np.interp(y, *zip(*ease)) * (1 - arm) + np.interp(y, *zip(*sleeve)) * arm
    room = np.where(b.group("LeftHand", "RightHand") > 0.6, 0.002, room)
    obj = shell(b, room, voxel=voxel, smooth=6, above=1.02)
    cut(obj, (0, hem, 0), (0, -1, 0), lambda c: c[1] < hem + 0.2 and abs(c[0]) < 0.36 and c[1] > hem - 0.35)
    for side, s in (("Left", 1), ("Right", -1)):
        at = np.array(JOINTS[side + "Hand"][1]) + np.array([-s * 0.0023, 0.0205, 0]) * (cuff - 0.864) / 0.0205
        cut(obj, place(CUT, side + "ForeArm", at), turn(CUT, side + "ForeArm", (s * 0.108, -0.994, 0)), lambda c, s=s: c[0] * s > 0.33)
    cut(obj, (0, neck, 0.0), (0, 0.97, 0.24), lambda c: abs(c[0]) < 0.13)
    largest_piece(obj)
    p, t = read(obj)
    # Over the thighs its skirt moves exactly as the trousers do, or they would come through it in a deep crouch.
    w = smooth_field(b.dress(p, normals(p, t)), edges_of(t), 6)
    w = smooth_field(over_the_lap(w, to_bind(p, w, CUT)), edges_of(t), 4)
    bind = to_bind(p, w, CUT)
    to = skin(bind, w, FIT)
    h = bind[:, 1]
    on_arm = w[:, [INDEX[j] for j in ARMS]].sum(1)
    hold = soft_step(neck - 0.032, neck - 0.012, h - 0.24 * bind[:, 2]) * (1 - on_arm)
    hold = np.maximum(hold, on_arm * (1 - soft_step(cuff + 0.006, cuff + 0.020, h)))
    if waist is not None:
        hold = np.maximum(hold, (1 - on_arm) * np.exp(-(((h - waist) / 0.010) ** 2)))
    if hem_hold:
        hold = np.maximum(hold, hem_hold * (1 - on_arm) * (1 - soft_step(hem + 0.004, hem + 0.018, h)))
    # What is worn below, moving along: the body, thicker by a layer from the waist down.
    thick = layer * (1 - soft_step(1.05, 1.10, y))[:, None]
    body = collider("body", b.points + b.normal * thick, _faces_near(b, ("Head", "LeftHand", "RightHand", "LeftFoot", "RightFoot", "LeftLeg", "RightLeg")), model.fit.points + model.fit.normal * thick)
    more = np.interp(h, *zip(*grow_body)) * (1 - on_arm) + grow_sleeve * on_arm
    top = max(more.max(), 1e-6)
    q = drape(obj, hold, to, frames=frames, grow=top, grow_at=more / top, stiff=15, bend=bend, quality=5)
    bpy.data.objects.remove(body)
    n = normals(q, t)
    q = push_out(q, n, under + [(model.fit.points, model.fit.tris)], 0.004)
    return _finish(obj, q, w)


def easy(g: Garment, rounds: int = 30) -> Garment:
    """The same jacket, whose cloth follows the limbs little by little where two of them part.

    At the armpit: where one row of it goes with the chest and the next with the arm, it turns inside out behind a raised elbow and
    shows black teeth. At the hem behind: where one half goes with the left thigh and the other with the right, it tears into a step."""
    x, y, z = g.bind.T
    pit = np.exp(-((np.linalg.norm(np.stack([np.abs(x) - 0.165, (y - 1.300) * 0.8, z * 0.55], 1), axis=1) / 0.085) ** 4))
    seat = soft_step(0.02, -0.03, z) * soft_step(1.02, 0.96, y) * np.exp(-((x / 0.095) ** 4))
    e = edges_of(g.tris)
    k = np.maximum(pit, seat)[:, None]
    w = g.weights * (1 - k) + smooth_field(g.weights, e, rounds) * k
    k = seat[:, None]
    w = w * (1 - k) + smooth_field(w, e, 3 * rounds) * k
    w /= w.sum(1, keepdims=True)
    return Garment(g.points, g.faces, w, to_bind(g.points, w), g.fields)


# --- built forms: rings of points joined into a skin ----------------------------------------------------------------
def rings(grid: np.ndarray, around: bool = True, ends: bool = False):
    """Quads over a grid of points (rows, columns, 3); `around` closes the columns, `ends` caps the first and last row."""
    n, m, _ = grid.shape
    faces = []
    for i in range(n - 1):
        for j in range(m if around else m - 1):
            k = (j + 1) % m
            faces.append([i * m + j, i * m + k, (i + 1) * m + k, (i + 1) * m + j])
    points = grid.reshape(-1, 3)
    if ends:
        points = np.concatenate([points, [grid[0].mean(0), grid[-1].mean(0)]])
        a, b = n * m, n * m + 1
        faces += [[a, (j + 1) % m, j] for j in range(m)] + [[b, (n - 1) * m + j, (n - 1) * m + (j + 1) % m] for j in range(m)]
    return points, faces


def outward(points, faces, centre=None):
    """The same faces, all wound to look away from the middle."""
    g = Garment(points, faces, None, points)
    t = g.tris
    n = np.cross(points[t[:, 1]] - points[t[:, 0]], points[t[:, 2]] - points[t[:, 0]])
    mid = points[t].mean(1)
    centre = points.mean(0) if centre is None else np.asarray(centre)
    return [f[::-1] for f in faces] if (n * (mid - centre)).sum() < 0 else faces


def rigid(points, faces, joint: str | dict, fields=None) -> Garment:
    """A part fixed to one joint (or a mix of joints); it is given in the bind pose."""
    w = np.zeros((len(points), len(JOINT_NAMES)))
    for name, share in ({joint: 1.0} if isinstance(joint, str) else joint).items():
        w[:, INDEX[name]] = share
    return Garment(skin(points, w, FIT), faces, w, points, fields or {})


def ripple(p: np.ndarray, seed: int, size: float) -> np.ndarray:
    """Smooth noise in -1..1 at points (value noise on a lattice of `size` metres)."""
    q = p / size
    g = np.floor(q)
    f = q - g
    f = f * f * (3 - 2 * f)

    def lattice(o):
        c = g + o
        v = np.sin(c @ np.array([127.1, 311.7, 74.7]) + seed * 19.19) * 43758.5453
        return (v - np.floor(v)) * 2 - 1

    out = np.zeros(len(p))
    for o in np.ndindex(2, 2, 2):
        k = np.prod([f[:, i] if o[i] else 1 - f[:, i] for i in range(3)], 0)
        out += k * lattice(np.array(o))
    return out


def _ahead(model: Model) -> float:
    """How far this head sits in front of the place the numbers in this file were measured at."""
    return model.person.build["ahead"] - 0.004


class Skull:
    """The head's outline as distances from an axis through it, for hats, hair and scarves."""

    def __init__(self, model: Model, tilt: float = 9.0, centre=(0, 1.672, -0.004), ears: bool = False, tuck: float | None = None):
        r = model.rest
        bind = r.bind if tuck is None else tucked(r.bind, model, tuck)  # `tuck`: with the ears, but pressed flat
        ahead = _ahead(model)
        head = r.group("Head") > 0.5
        keep = head[r.quads].all(1)
        if not ears and tuck is None:  # ears would dent a hat: leave them out and span the gap
            c = r.bind[r.quads].mean(1)
            wide = np.abs(c[:, 0]) > 0.0745 * model.person.head_scale
            keep &= ~(wide & (c[:, 1] < 1.665) & (np.abs(c[:, 2] - ahead) < 0.05))
        self.tree = BVHTree.FromPolygons(bind.tolist(), triangles(r.quads[keep]).tolist())
        a = math.radians(tilt)
        self.centre = np.array(centre, float) + [0, 0, ahead]
        self.up = np.array([0, math.cos(a), -math.sin(a)])
        self.ahead = np.array([0, math.sin(a), math.cos(a)])
        self.top = float(((r.bind[head] - self.centre) @ self.up).max())  # the crown's height above the centre

    def outline(self, height: float, count: int, fallback: float = 0.03) -> np.ndarray:
        """Radii at `count` angles (0 = the person's left, a quarter = ahead) of the slice `height` above the centre."""
        o = self.centre + self.up * height
        out = np.full(count, np.nan)
        for i in range(count):
            a = 2 * math.pi * i / count
            d = np.array([math.cos(a), 0, 0]) + self.ahead * math.sin(a)
            q, _, f, dist = self.tree.ray_cast((o + d * 0.4).tolist(), (-d).tolist(), 0.4)
            if f is not None:
                out[i] = 0.4 - dist
        good = ~np.isnan(out)
        if not good.any():
            return np.full(count, fallback)
        x = np.arange(count)
        return np.interp(x, x[good], out[good], period=count)

    def at(self, angle, height, radius) -> np.ndarray:
        angle, height, radius = np.broadcast_arrays(angle, height, radius)
        return (self.centre + self.up * height[..., None] + np.array([1.0, 0, 0]) * (np.cos(angle) * radius)[..., None]
                + self.ahead * (np.sin(angle) * radius)[..., None])


def _round(values: np.ndarray, rounds: int) -> np.ndarray:
    for _ in range(rounds):
        values = (np.roll(values, 1, -1) + 2 * values + np.roll(values, -1, -1)) / 4
    return values


PRESSED = 0.30  # how much of what an ear stands out is left where a cap lies on it


@dataclass
class Cap:
    """A knitted cap: its parts as they are baked, the light mesh of each, and where its lower edge runs."""

    parts: dict[str, Garment]
    light: dict[str, tuple]
    skull: Skull
    low: float

    def over(self, p: np.ndarray) -> np.ndarray:
        """How far below the cap a point of the head lies, 0 at the edge that shows and 1 from 2 cm further up."""
        return soft_step(self.low - 0.016, self.low + 0.004, (p - self.skull.centre) @ self.skull.up)


def knit_cap(model: Model, seed: int = 1, pompom: float = 0.030, cuff: float = 0.052, tilt: float = 13.0, low: float = -0.047, air: float = 0.046, slouch: float = 0.020) -> Cap:
    """A hand-knitted wool cap with a turned-up rib, with or without a pompom, as people wear one in the cold.

    Measured on photographs of real ones: it reaches down to a finger's width above the brows and over the upper third of the ears, and
    stands about as high above its edge as the face is long below it. The wool rises nearly straight out of the rib, rounds off above
    the skull with `air` below it, and sags backwards by `slouch`. Close to the skull all over, it would be a bathing cap."""
    s = Skull(model, tilt=tilt, tuck=PRESSED)
    full = 72
    turn_ = 2 * math.pi * np.arange(full) / full
    outline = np.array([_round(s.outline(h, full), 5) for h in np.linspace(low, 0.024, 8)]).max(0)
    ring = outline * 0.4 + _round(outline, 40) * 0.6  # wool spans the hollows
    ring = np.maximum(ring, outline - 0.001)
    at = lambda angle: np.interp(angle, turn_, ring, period=2 * math.pi)  # noqa: E731
    # The rib grips the head at its lower edge: behind, where the skull runs in to the nape, it follows. Standing off there, it is a hoop.
    grip = np.minimum(ring, _round(np.maximum(s.outline(low, full), s.outline(low + 0.012, full)), 8) + 0.004)
    close = lambda angle: np.interp(angle, turn_, grip, period=2 * math.pi)  # noqa: E731
    nape = np.minimum(grip, _round(s.outline(low - 0.008, full), 8) + 0.0035)  # what its edge lies on behind, with the hair between
    lies = lambda angle: np.interp(angle, turn_, nape, period=2 * math.pi)  # noqa: E731
    knee, high = low + cuff + 0.010, s.top + air
    full_ = 2.0 if pompom else 2.45  # without a pompom one sees the tip, and that is round

    def crown(angle, h):
        """The body of the cap at a height above the skull's axis point."""
        t = np.clip((h - knee) / (high - knee), 0, 1)
        r = (at(angle) + 0.0070 + 0.0065 * soft_step(low + cuff - 0.012, knee + 0.014, h)) * np.maximum(1 - t**full_, 0) ** (1 / (full_ - 0.25))
        gathers = 0.5 + 0.5 * np.cos(8 * angle + 0.9 * np.sin(2 * angle + seed))  # drawn together at the top
        r = np.maximum(r * (1 - 0.075 * soft_step(0.45, 0.95, t) * gathers), 0.0012)
        p = s.at(angle, h, r)
        p = p - s.ahead * (slouch * t**1.6)[..., None] + np.array([0.35, 0, 0]) * (slouch * t**2)[..., None]
        away = p - s.centre
        away = away / np.linalg.norm(away, axis=-1, keepdims=True)
        q = p.reshape(-1, 3)
        sag = (0.0058 * ripple(q, seed, 0.062) + 0.0024 * ripple(q, seed + 1, 0.030)).reshape(t.shape) - 0.0030 * np.exp(-(((t - 0.42) / 0.10) ** 2)) * (0.5 - 0.5 * np.sin(angle))
        return p + away * (sag * soft_step(0.0, 0.22, t))[..., None]

    def band(angle, k, off):
        wave = 0.0022 * np.sin(3 * angle + seed) + 0.0014 * np.sin(5 * angle + 2 * seed)
        loose = 1 + 0.10 * np.sin(4 * angle + seed)
        # Over the nape the edge hangs lower and lies on, and the rib runs in to it in one long curve: seen from the side it is no corner.
        behind = soft_step(0.10, 0.90, -np.sin(angle))
        edge = close(angle) + (lies(angle) - close(angle)) * behind
        rise = soft_step(-0.15, 0.55, k) * (1 - behind) + np.sin(math.pi / 2 * np.clip(k, 0, 1)) * behind
        off = off * (1 - 0.62 * behind * soft_step(0.8, 0.0, k))
        return s.at(angle, low + cuff * k - 0.006 * behind * soft_step(0.75, 0.0, k) + wave * (0.3 + 0.7 * soft_step(0.3, 0.9, k)), edge + (at(angle) - edge) * rise + off * loose)

    def drawn(surface, rows, m, tip=False):
        """A surface as rings of `m` points; `tip` closes it at the top."""
        angle = 2 * math.pi * np.arange(m) / m
        a, h = np.meshgrid(angle, [r[0] for r in rows])
        grid = surface(a, h, *(np.repeat(np.array(c)[:, None], m, 1) for c in list(zip(*rows))[1:]))
        p, f = rings(grid)
        if tip:
            p = np.concatenate([p, [grid[-1].mean(0) - s.up * 0.0008]])
            f += [[len(p) - 1, (len(rows) - 1) * m + j, (len(rows) - 1) * m + (j + 1) % m] for j in range(m)]
        return p, outward(p, f, s.centre), a.ravel()

    course = lambda n: [(low + cuff - 0.020,), *((knee + (high - knee) * math.sin(math.pi / 2 * float(t)),) for t in np.interp(np.linspace(0, 1, n), [0, 0.5, 1], [0.0, 0.42, 0.985]))]  # noqa: E731
    fold = [(0.05, 0.0030), (0.0, 0.0062), (0.05, 0.0100), (0.35, 0.0138), (0.75, 0.0150), (0.97, 0.0138), (1.0, 0.0108), (0.94, 0.0078)]
    p, f, a = drawn(crown, course(16), full, tip=True)
    parts = {"crown": rigid(p, f, "Head", {"turn": np.append(a, 0.0)})}
    p, f, a = drawn(band, fold, full)
    parts["band"] = rigid(p, f, "Head", {"turn": a})
    light = {"crown": drawn(crown, course(8), 32, tip=True)[:2], "band": drawn(band, [fold[i] for i in (1, 2, 3, 5, 7)], 28)[:2]}
    if pompom:
        c = crown(np.linspace(0, 2 * math.pi, 9)[:-1], np.full(8, high - 0.0005)).mean(0) + s.up * pompom * 0.62 - s.ahead * 0.004

        def ball(n, m, rough=1.0):
            lat, lon = np.linspace(-math.pi / 2 * 0.98, math.pi / 2 * 0.98, n), 2 * math.pi * np.arange(m) / m
            grid = np.array([[c + pompom * np.array([math.cos(x) * math.cos(y), 0.92 * math.sin(x), math.cos(x) * math.sin(y)]) for y in lon] for x in lat])
            p, f = rings(grid, ends=True)
            p = c + (p - c) * (1 + 0.09 * ripple(p, seed + 5, 0.016) + 0.05 * rough * ripple(p, seed + 6, 0.006))[:, None]
            return p, outward(p, f)

        parts["pompom"] = rigid(*ball(15, 24), "Head")
        light["pompom"] = ball(8, 13, 0.0)
    return Cap(parts, light, s, low)


def felt_hat(model: Model, brim: float = 0.050, tall: float = 0.100, tilt: float = 9.0, low: float = -0.010, seed: int = 1) -> Garment:
    """A mountain felt hat: a narrow brim, turned up behind and dipping over the brow, and a crown pinched in front."""
    s = Skull(model, tilt=tilt)
    full, m = 72, 28  # drawn as it is built: thinning a thin brim tears its two faces
    ring = np.stack([_round(s.outline(h, full), 6) for h in (low, low + 0.012, low + 0.024)]).max(0)
    ring = ring * 0.4 + _round(ring, 40) * 0.6 + 0.0095
    angle = 2 * math.pi * np.arange(m) / m
    ring = np.interp(angle, 2 * math.pi * np.arange(full) / full, ring, period=2 * math.pi)
    ahead = np.sin(angle)
    curl = 0.007 * np.cos(2 * angle) - 0.007 * soft_step(0.2, 1.0, ahead) + 0.012 * soft_step(0.1, 1.0, -ahead)
    pinch = sum(np.exp(-(((angle - math.pi / 2 - k * 0.55) / 0.30) ** 2)) for k in (-1, 1))
    top = 0.006 * ahead
    rows = [(0.003, -0.0040, 0, 0), (-0.0040, 0.55 * brim, 0.45, 0), (-0.0052, 0.97 * brim, 1, 0), (-0.0020, brim, 1, 0), (0.0012, 0.95 * brim, 1, 0), (0.0030, 0.45 * brim, 0.35, 0),
            (0.0060, 0.0030, 0, 0), (0.30 * tall, 0.0005, 0, 0), (0.62 * tall, -0.007, 0, 0.35), (0.86 * tall, -0.018, 0, 0.9), (0.98 * tall, -0.032, 0, 1.0), (0.93 * tall, -0.056, 0, 0.8)]
    grid = np.array([s.at(angle, low + h + curl * c + top * d, np.maximum((ring + off) * (1 - 0.16 * d * pinch), 0.004)) for h, off, c, d in rows])
    p, f = rings(grid)
    p = np.concatenate([p, [grid[-1].mean(0)]])
    f += [[len(p) - 1, (len(rows) - 1) * m + j, (len(rows) - 1) * m + (j + 1) % m] for j in range(m)]
    p = p + s.up * (0.0010 * ripple(p, seed, 0.035))[:, None]
    rise, reach = np.repeat([h for h, *_ in rows], m), np.repeat([off for _, off, *_ in rows], m)
    # Its sides are closed, so the winding follows from the middle of the crown; the brim's two faces look down and up.
    n = np.cross(p[[q[1] for q in f]] - p[[q[0] for q in f]], p[[q[2] for q in f]] - p[[q[0] for q in f]])
    want = np.array([p[q].mean(0) - (s.centre + s.up * low) for q in f])
    row = np.array([min(q) // m for q in f])
    want = np.where((row < 3)[:, None], -s.up, np.where(((row >= 3) & (row < 6))[:, None], s.up, want))
    f = [q if float(a @ b) > 0 else q[::-1] for q, a, b in zip(f, n, want)]
    return rigid(p, f, "Head", {"turn": np.concatenate([np.tile(angle, len(rows)), [0]]), "rise": np.append(rise, 0.90 * tall), "reach": np.append(reach, -0.09)})


def goggles(model: Model, bits, cells: dict, detail: int = 0, tilt: float = 13.0, height: float = 0.004, stand: float = 0.0180, over: Garment | None = None) -> None:
    """Round goggles of the period pushed up over the cap: glass in metal rims on a leather pad, an elastic band."""
    s = Skull(model, tilt=tilt)
    full = 72
    turn_ = 2 * math.pi * np.arange(full) / full
    if over is not None:  # they lie on the cap's rib, not at a distance from the skull
        s.tree, stand = BVHTree.FromPolygons(over.bind.tolist(), over.tris.tolist()), 0.0010
    outline = np.stack([_round(s.outline(height + h, full), 6) for h in (-0.012, 0.0, 0.012)]).max(0)
    ring = (outline * 0.5 + _round(outline, 40) * 0.5 if over is None else outline) + stand
    m = (24, 12, 8)[detail]
    angle = 2 * math.pi * np.arange(m) / m
    around = np.interp(angle, turn_, ring, period=2 * math.pi)
    rows = [(-0.0088, 0.0006), (0.0, 0.0024), (0.0088, 0.0006)] if detail == 0 else [(-0.0088, 0.0015), (0.0088, 0.0015)]
    grid = np.array([s.at(angle, height + h - 0.006 * (1 - np.sin(angle)) * 0.5, around + off) for h, off in rows])
    bits.grid(grid, cells["elastic"], "Head", centre=s.centre, turn=False)
    sides = (18, 9, 5)[detail]
    v = 2 * math.pi * np.arange(sides) / sides
    for sign in (1, -1):
        a = math.pi / 2 - sign * 0.365
        c = s.at(a, height, float(np.interp(a, turn_, ring)) + 0.006)
        look = np.array([math.cos(a) * 0.8, 0, 0]) + s.ahead * math.sin(a) + s.up * 0.02
        look /= np.linalg.norm(look)
        x = np.cross(s.up, look)
        x /= np.linalg.norm(x)
        y = np.cross(look, x)
        oval = lambda radius, depth: c + x * (np.cos(v) * radius * 1.10)[:, None] + y * (np.sin(v) * radius * (1 - 0.05 * np.sin(v)))[:, None] + look * depth  # noqa: B023,E731
        bits.disc(np.array([oval(0.0236, 0.0062), oval(0.0140, 0.0084)]) if detail == 0 else np.array([oval(0.0236, 0.0065)]), c + look * 0.0092, x, y, 0.0265, cells["glass"], "Head", look)
        bits.grid(np.array([oval(0.0270, -0.001), oval(0.0262, 0.0076), oval(0.0234, 0.0064)]), cells["rim"], "Head", centre=c)
        if detail < 2:
            bits.grid(np.array([oval(0.0285, -0.011), oval(0.0302, -0.001)]), cells["pad"], "Head", centre=c)
    if detail < 2:
        a, b = (s.at(math.pi / 2 - sg * 0.085, height + 0.003, float(np.interp(math.pi / 2, turn_, ring)) + 0.0115) for sg in (1, -1))
        bits.rod([a, (a + b) / 2 + s.ahead * 0.003 + s.up * 0.002, b], 0.0024, cells["rim"], "Head", sides=5 - detail)


def tube(path: np.ndarray, radius, sides: int = 6, closed: bool = False, flat: float = 1.0):
    """A round (or, with `flat`, oval) rod along a path."""
    n = len(path)
    radius = np.broadcast_to(radius, n)
    grid, x = [], None
    for i in range(n):
        ahead = path[(i + 1) % n] if closed or i + 1 < n else path[i]
        behind = path[i - 1] if closed or i > 0 else path[i]
        d = (ahead - behind) / max(np.linalg.norm(ahead - behind), 1e-9)
        if x is None:
            x = np.cross(d, [0, 1.0, 0] if abs(d[1]) < 0.9 else [1.0, 0, 0])
        x = x - d * (x @ d)
        x /= np.linalg.norm(x)
        y = np.cross(d, x)
        a = 2 * math.pi * np.arange(sides) / sides
        grid.append(path[i] + radius[i] * (np.cos(a)[:, None] * x + np.sin(a)[:, None] * y * flat))
    grid = np.array(grid)
    if closed:
        grid = np.concatenate([grid, grid[:1]])
    p, f = rings(grid, ends=not closed)
    return p, outward(p, f) if not closed else f


def roll_neck(model: Model, low: float = 1.462, high: float = 1.532, out: float = 0.004, lean: float = 0.012, folds: float = 0.0022) -> Garment:
    """A knitted roll collar standing round the neck under the jacket."""
    r = model.rest
    keep = r.group("Neck", "Chest", "Head")[r.quads].min(1) > 0.5
    tree = BVHTree.FromPolygons(r.bind.tolist(), triangles(r.quads[keep]).tolist())
    m = 60
    angle = 2 * math.pi * np.arange(m) / m
    rows, bare = [], None
    # Up the outside, over the roll, and down inside.
    course = [(0.0, 0.0040), (0.30, 0.0100), (0.55, 0.0130), (0.80, 0.0135), (0.94, 0.0105), (1.0, 0.0055), (0.95, 0.0015), (0.70, 0.0005)]
    for k, off in course:
        y = low + (high - low) * k
        radius = np.zeros(m)
        for i, a in enumerate(angle):
            d = np.array([math.cos(a), 0, math.sin(a)])
            o = np.array([0, min(y, 1.525) + 0.014 * -math.sin(a), 0.006])
            q, _, f, dist = tree.ray_cast((o + d * 0.3).tolist(), (-d).tolist(), 0.3)
            radius[i] = 0.3 - dist if f is not None else 0.055
        radius = _round(np.minimum(radius, 0.078), 5)
        if bare is not None:  # it stands straight up from the neck; the chin above does not push it out
            radius = np.minimum(radius, bare + 0.0015)
        bare, radius = radius, radius + out + off
        yy = y - lean * np.sin(angle)
        rows.append(np.stack([np.cos(angle) * radius, yy, 0.006 + np.sin(angle) * radius], 1))
    grid = np.array(rows)
    p, f = rings(grid)
    p[:, 1] += folds * np.sin(3 * np.tile(angle, len(rows)) + 0.6)
    # Its foot stays with the jacket it is tucked into, its roll goes with the neck.
    neck = 0.65 * soft_step(low + 0.15 * (high - low), low + 0.75 * (high - low), p[:, 1])
    w = np.zeros((len(p), len(JOINT_NAMES)))
    w[:, INDEX["Neck"]], w[:, INDEX["Chest"]] = neck, 1 - neck
    return Garment(skin(p, w, FIT), outward(p, f), w, p)


def hood_down(model: Model, under: Garment, seed: int = 3) -> Garment:
    """An anorak's hood hanging down the back: it leaves the neck opening beside the throat, lies round the neck and
    fills out into a soft bag between the shoulders."""
    n, m = 96, 44
    u = np.linspace(-1, 1, n)
    turn_ = u * 2.62
    back = np.exp(-((u / 0.40) ** 2))
    sidewise = np.exp(-(((np.abs(u) - 0.62) / 0.26) ** 2))
    front = soft_step(0.70, 1.0, np.abs(u))
    centre = np.stack([np.sin(turn_) * (0.094 + 0.008 * back - 0.006 * front), 1.474 + 0.020 * back - 0.020 * front, -np.cos(turn_) * (0.080 + 0.014 * back) + 0.004 * front], 1)
    away = np.stack([np.sin(turn_), np.zeros(n), -np.cos(turn_)], 1)
    v = 2 * np.pi * np.arange(m) / m
    c, s = np.cos(v), np.sin(v)
    rows = []
    for i in range(n):
        end = min(1.0, (1 - abs(u[i])) / 0.16) ** 0.6  # thins out where it is sewn into the opening
        thick = (0.0085 + 0.004 * sidewise[i] + 0.017 * back[i]) * (0.35 + 0.65 * end)
        tall = (0.016 + 0.010 * sidewise[i] + 0.060 * back[i]) * (0.30 + 0.70 * end)
        drop = np.where(s < 0, s * tall * (1.0 + 0.75 * back[i]), s * (0.020 * (0.4 + 0.6 * end)))
        fat = c * thick * (1 + 0.35 * back[i] * (s < 0))
        rows.append(centre[i] + away[i] * (fat + 0.008 + 0.014 * back[i] * np.clip(-s, 0, 1))[:, None] + np.array([0, 1.0, 0]) * drop[:, None])
    p, f = rings(np.array(rows), ends=True)
    # Soft creases that run down from the neck and pull towards the middle of the back.
    uu = np.concatenate([np.repeat(u, m), [-1, 1]])
    faces = outward(p, f)
    nrm = normals(p, Garment(p, faces, None, p).tris)
    crease = np.sin(uu * 21 + 2.2 * ripple(p, seed, 0.06)) * 0.0028 + ripple(p, seed + 1, 0.030) * 0.0026 + ripple(p, seed + 2, 0.075) * 0.0055
    p = p + nrm * (crease * np.exp(-((uu / 0.70) ** 2)))[:, None]
    # It lies on the anorak, never in it.
    p = push_out(p, normals(p, Garment(p, faces, None, p).tris), [(under.bind, under.tris)], 0.002)
    r = model.rest
    p = push_out(p, normals(p, Garment(p, faces, None, p).tris), [(r.bind, r.tris)], 0.016)
    return rigid(p, faces, "Chest")


def neck_band(model: Model, under: Garment, high: float = 0.017, wide: float = 0.0045, lean: float = 0.010) -> Garment:
    """The bound edge of an anorak's neck opening, standing up round the collar beneath it. `lean` is how far its top comes in to the neck."""
    loop = max((np.array(l) for l in _rims(under)), key=lambda l: under.bind[l, 1].mean())
    ring = under.bind[loop]
    a = np.arctan2(ring[:, 2] - 0.004, ring[:, 0])
    order = np.argsort(a)
    m = 64
    angle = 2 * math.pi * np.arange(m) / m - math.pi
    radius = _round(np.interp(angle, a[order], np.hypot(ring[:, 0], ring[:, 2] - 0.004)[order], period=2 * math.pi), 8)
    level = _round(np.interp(angle, a[order], ring[:, 1][order], period=2 * math.pi), 10)
    slit = np.exp(-(((angle - math.pi / 2) / 0.10) ** 2))  # it dips where the lacing begins
    rows = []
    r = model.rest
    keep = r.group("Neck", "Head")[r.quads].min(1) > 0.4
    throat = BVHTree.FromPolygons(r.bind.tolist(), triangles(r.quads[keep]).tolist())
    bare = np.zeros(m)  # the neck itself, below which no collar can go
    for i, w in enumerate(angle):
        d = np.array([math.cos(w), 0, math.sin(w)])
        dist = throat.ray_cast((np.array([0, level.mean() + 0.6 * high, 0.004]) + d * 0.3).tolist(), (-d).tolist(), 0.3)[3]
        bare[i] = 0.3 - dist if dist is not None else 0.055
    bare = _round(np.minimum(bare, 0.075), 6) + 0.009
    for up, out in ((-0.55, 0.0035), (-0.10, 0.0048), (0.35, 0.0050), (0.70, 0.0040), (0.92, 0.0022), (1.0, -0.0004), (0.92, -0.0026), (0.60, -0.0032), (-0.4, -0.0030)):
        out += (wide - 0.0045) * (out > 0)
        way = np.maximum(radius - lean * max(up, 0) ** 1.3, np.minimum(bare, radius)) + out
        rows.append(np.stack([np.cos(angle) * way, level + high * up * (1 - 0.55 * slit), 0.004 + np.sin(angle) * way], 1))
    p, f = rings(np.array(rows))
    p[:, 1] += 0.0012 * ripple(p, 8, 0.028)
    return rigid(p, outward(p, f), "Chest")


def _rims(g: Garment) -> list:
    """The open edges of a garment as loops of points."""
    follow = {}
    seen = {}
    for f in g.faces:
        for a, b in zip(f, f[1:] + f[:1]):
            seen[(a, b)] = True
    for a, b in seen:
        if (b, a) not in seen:
            follow[a] = b
    out = []
    while follow:
        start, v = next(iter(follow.items()))
        loop = [start]
        del follow[start]
        while v in follow:
            loop.append(v)
            v = follow.pop(v)
        out.append(loop)
    return out


def anorak_trimmings(bits, cells: dict, under: Garment, detail: int = 0, waist: float = 1.055) -> None:
    """What is sewn on an anorak's front: horn buttons at the neck and on the pocket, the waist cord's knotted ends."""
    if detail > 1:
        return
    tree = BVHTree.FromPolygons(under.bind.tolist(), under.tris.tolist())
    n = normals(under.bind, under.tris)

    def on(x, y, lift):
        """A point on the cloth's front, `lift` above it, with the cloth's own direction there."""
        q, _, f, _ = tree.ray_cast((x, y, 0.5), (0, 0, -1.0), 1.0)
        d = n[under.tris[f]].mean(0)
        d = d / np.linalg.norm(d)
        return np.array(q) + d * lift, d

    cord, sides = cells["cord"], 4 if detail == 0 else 3
    for s, long in ((1, 0.098), (-1, 0.086)):  # the cord round the waist, knotted at its ends
        path = [on(s * 0.011, waist + 0.002, 0.001)[0], on(s * 0.013, waist - 0.010, 0.0050)[0]] + [on(s * (0.013 + 0.012 * k + 0.006 * math.sin(k * 5 + s)), waist - 0.010 - long * k, 0.0062)[0] for k in (0.3, 0.6, 0.85, 1.0)]
        bits.rod(path, 0.0023, cord, "Spine" if s else "Hips", sides=sides)
        if detail == 0:
            end = path[-1]
            bits.rod([end + [0, 0.003, 0], end - [0, 0.004, 0], end - [0, 0.013, 0]], (0.0030, 0.0046, 0.0024), cord, "Spine", sides=5, slide=(0.7, 1.0))
    m = 8 if detail == 0 else 5
    v = 2 * math.pi * np.arange(m) / m
    for x, y in ((-0.085, 1.240), (0.085, 1.240), (0.0, 1.352), (0.0, 1.390), (0.0, 1.428)):  # horn buttons: flap and neck
        q, d = on(x, y, 0.0024)
        right = np.cross([0, 1.0, 0], d)
        right /= np.linalg.norm(right)
        up = np.cross(d, right)
        ring_ = lambda r, h: q + right * (np.cos(v) * r)[:, None] + up * (np.sin(v) * r)[:, None] + d * h  # noqa: B023,E731
        bits.disc(np.array([ring_(0.0088, 0.0), ring_(0.0092, 0.0022), ring_(0.0066, 0.0031)]) if detail == 0 else np.array([ring_(0.0090, 0.0024)]), q + d * 0.0024, right, up, 0.0096, cells["horn"], "Chest", d)


def _closed_part(model: Model, joints, over: float, room, voxel: float, relax: int, side: int = 1, more=None):
    """A limb end of the body as a closed, swollen, even mesh in the bind pose."""
    r = model.rest
    take = (r.group(*joints)[r.quads].max(1) > over) & (r.bind[r.quads].mean(1)[:, 0] * side > 0)
    points = r.bind + r.normal * room[:, None]
    if more is not None:
        points = more(points)
    used = np.unique(r.quads[take])
    remap = -np.ones(len(points), int)
    remap[used] = np.arange(len(used))
    obj = make("part", points[used], remap[r.quads[take]])
    bm = bmesh.new()
    bm.from_mesh(obj.data)
    bmesh.ops.holes_fill(bm, edges=[e for e in bm.edges if e.is_boundary], sides=0)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    bm.to_mesh(obj.data)
    bm.free()
    m = obj.modifiers.new("even", "REMESH")
    m.mode, m.voxel_size = "VOXEL", voxel
    s = obj.modifiers.new("relax", "SMOOTH")
    s.factor, s.iterations = 0.5, relax
    apply(obj)
    return obj


def boot(model: Model, top: float = 0.232) -> dict[str, Garment]:
    """The left leather ski boot: a shaft laced over the instep, a square-ish toe, a thick sole. Mirror it for the right."""
    r = model.rest

    def toes(p):
        # One toe box instead of five toes: level above, square ahead.
        k = soft_step(0.060, 0.135, p[:, 2])
        across = np.clip(np.abs(p[:, 0] - 0.107) / 0.052, 0, 1)
        top = 0.106 - 0.16 * np.maximum(p[:, 2] - 0.085, 0) - 0.014 * across**3.4
        q = p.copy()
        q[:, 1] = np.where(p[:, 1] > 0.060, p[:, 1] * (1 - k) + top * k, p[:, 1])
        q[:, 0] = 0.1 + (p[:, 0] - 0.1) * (1 + 0.05 * k)
        return q

    room = np.interp(r.bind[:, 1], [0.04, 0.10, 0.18, 0.24, 0.30], [0.008, 0.012, 0.016, 0.017, 0.016])
    obj = _closed_part(model, ("LeftFoot", "LeftLeg"), 0.2, room, 0.0062, 14, more=toes)
    cut(obj, (0, top, 0), (0, 0.985, 0.17))
    p, _ = read(obj)
    p[:, 1] = np.maximum(p[:, 1], 0.047 + 0.010 * soft_step(0.12, 0.20, p[:, 2]) * 0)
    faces = polygons(obj)
    bpy.data.objects.remove(obj)
    ankle = soft_step(0.135, 0.215, p[:, 1])
    w = np.zeros((len(p), len(JOINT_NAMES)))
    w[:, INDEX["LeftFoot"]], w[:, INDEX["LeftLeg"]] = 1 - ankle, ankle
    upper = Garment(skin(p, w, FIT), faces, w, p)
    # The sole follows the outline of the upper a little above it, with a welt standing out.
    near = p[(p[:, 1] < 0.066)]
    c = np.array([0.1, 0, 0.055])
    m = 40
    angle = 2 * math.pi * np.arange(m) / m
    d = near - c
    a = np.arctan2(d[:, 2], d[:, 0])
    dist = np.hypot(d[:, 0], d[:, 2])
    radius = np.array([dist[np.abs((a - g + np.pi) % (2 * np.pi) - np.pi) < 0.13].max(initial=0.03) for g in angle])
    radius = _round(radius, 7)
    rows = []
    for y, off in ((0.0225, 0.0010), (0.0235, 0.0040), (0.0420, 0.0050), (0.0500, 0.0062), (0.0525, 0.0046), (0.0530, -0.004)):
        rows.append(np.stack([c[0] + np.cos(angle) * (radius + off), np.full(m, y), c[2] + np.sin(angle) * (radius + off)], 1))
    q, f = rings(np.array(rows), ends=True)
    sole = rigid(q, outward(q, f), "LeftFoot")
    # A wool sock turned down over the top of the shaft.
    ring = p[(np.abs(p[:, 1] - (top - 0.012)) < 0.012)]
    mid = ring.mean(0)
    a = np.arctan2(ring[:, 2] - mid[2], ring[:, 0] - mid[0])
    dist = np.hypot(ring[:, 0] - mid[0], ring[:, 2] - mid[2])
    m = 36
    angle = 2 * math.pi * np.arange(m) / m
    radius = _round(np.array([dist[np.abs((a - g + np.pi) % (2 * np.pi) - np.pi) < 0.25].mean() for g in angle]), 3)
    rows = []
    for y, off in ((0.200, 0.004), (0.203, 0.0105), (0.216, 0.0135), (0.233, 0.0130), (0.246, 0.0105), (0.251, 0.004), (0.247, -0.004)):
        yy = y - 0.030 * (np.sin(angle) * radius) / 0.06 * 0.35
        rows.append(np.stack([mid[0] + np.cos(angle) * (radius + off), yy + 0.0025 * np.sin(5 * angle + 40 * y), mid[2] + np.sin(angle) * (radius + off) + (y - 0.22) * -0.05], 1))
    q, f = rings(np.array(rows))
    sock = rigid(q, outward(q, f), {"LeftLeg": 0.85, "LeftFoot": 0.15})
    return {"upper": upper, "sole": sole, "sock": sock}


def glove(model: Model, thick: float = 0.0034, cuff: float = 0.918) -> Garment:
    """The left leather glove, closed round the pole's grip: the hand itself, a hide's thickness larger, with a short cuff."""
    r = model.rest
    y = r.bind[:, 1]
    near = (r.group("LeftHand", "LeftForeArm") > 0.4) & (y < cuff + 0.03)
    faces = r.quads[near[r.quads].all(1)]
    used = np.unique(faces)
    remap = -np.ones(len(y), int)
    remap[used] = np.arange(len(used))
    faces = remap[faces]
    flare = 0.0035 * soft_step(0.850, 0.892, y)
    n = smooth_field(r.normal, edges_of(r.tris), 2)
    n /= np.linalg.norm(n, axis=1, keepdims=True)
    p = (r.bind + n * (thick + flare)[:, None])[used]
    p = smooth_field(p, edges_of(triangles(faces)), 1)
    p = p + n[used] * 0.0006
    obj = make("glove", p, faces)
    cut(obj, (0.2505, cuff, 0), (0.108, 0.994, 0))
    largest_piece(obj)
    p, _ = read(obj)
    faces = polygons(obj)
    bpy.data.objects.remove(obj)
    to_arm = soft_step(0.862, 0.892, p[:, 1])
    w = np.zeros((len(p), len(JOINT_NAMES)))
    w[:, INDEX["LeftHand"]], w[:, INDEX["LeftForeArm"]] = 1 - to_arm, to_arm
    return Garment(skin(p, w, FIT), faces, w, p)


def mitten(model: Model, cuff: float = 0.916) -> Garment:
    """The left leather mitten closed round the pole: built on the hand's joints, four fingers in one, the thumb apart."""
    hand = model.rest.mesh.marks["fingers"]
    wrist = np.array(JOINTS["LeftHand"][1])
    size = model.person.build["hand"]
    bm = bmesh.new()

    def limb(a, b, ra, rb):
        """A rod with round ends between two points."""
        ra, rb = ra * size, rb * size
        d = np.asarray(b) - np.asarray(a)
        n = max(2, int(np.linalg.norm(d) / 0.004))
        for k in np.linspace(0, 1, n):
            r = ra + (rb - ra) * k
            q = TO_BLENDER @ (np.asarray(a) + d * k)
            bmesh.ops.create_icosphere(bm, subdivisions=2, radius=r, matrix=Matrix.Translation(q))

    for finger, r in (("finger2", 0.0128), ("finger3", 0.0132), ("finger4", 0.0128), ("finger5", 0.0118)):
        j = hand[finger]
        limb(wrist * 0.75 + j[0] * 0.25, j[0], 0.0190, 0.0165)
        limb(j[0], j[1], 0.0160, r + 0.0015)
        limb(j[1], j[2], r + 0.0012, r)
        limb(j[2], j[3], r, r - 0.001)
    for a, b in (("finger2", "finger3"), ("finger3", "finger4"), ("finger4", "finger5")):  # one bag, not four fingers
        for k in range(4):
            limb(hand[a][k], hand[b][k], 0.0122, 0.0122)
    # The thumb leaves the heel of the hand, runs round the shaft and lies on the first finger.
    j, over = hand["finger1"], hand["finger2"]
    tip = over[2] * 0.55 + over[1] * 0.45 + (over[1] - hand["finger3"][1]) * 0.75
    knuckle = (j[1] + j[2]) / 2 * 0.62 + tip * 0.38 + (over[1] - hand["finger3"][1]) * 0.45
    limb(j[0], knuckle, 0.0195, 0.0155)
    limb(knuckle, tip, 0.0155, 0.0135)
    shaft, inside = people.SHAFT / np.linalg.norm(people.SHAFT), np.array(JOINTS["LeftPole"][1])
    limb(inside - shaft * 0.028, inside + shaft * 0.022, 0.0215, 0.0205)  # the fist is shut: no daylight past the grip
    for k in np.linspace(0.15, 1.0, 5):  # and the leather closes between thumb and grip
        limb(j[0] * (1 - k) + knuckle * k, inside + shaft * 0.030 * (k - 0.4), 0.0120, 0.0130)
    limb(tip, inside + shaft * 0.018, 0.0115, 0.0130)
    up = np.array([-0.108, 0.994, 0])
    limb(wrist - up * 0.012, wrist + up * 0.012, 0.0270, 0.0290)
    limb(wrist + up * 0.012, wrist + up * 0.075, 0.0290, 0.0345)
    mesh = bpy.data.meshes.new("mitten")
    bm.to_mesh(mesh)
    bm.free()
    obj = bpy.data.objects.new("mitten", mesh)
    bpy.context.scene.collection.objects.link(obj)
    m = obj.modifiers.new("even", "REMESH")
    m.mode, m.voxel_size = "VOXEL", 0.0040
    s = obj.modifiers.new("relax", "SMOOTH")
    s.factor, s.iterations = 0.5, 12
    apply(obj)
    cut(obj, (0.2505, cuff, 0), (0.108, 0.994, 0))
    largest_piece(obj)
    p, t = read(obj)
    faces = polygons(obj)
    bpy.data.objects.remove(obj)
    p = p + normals(p, t) * (0.0008 + ripple(p, 5, 0.020) * 0.0010)[:, None]
    to_arm = soft_step(0.862, 0.892, p[:, 1])
    w = np.zeros((len(p), len(JOINT_NAMES)))
    w[:, INDEX["LeftHand"]], w[:, INDEX["LeftForeArm"]] = 1 - to_arm, to_arm
    return Garment(skin(p, w, FIT), faces, w, p)


def trimmed(g: Garment, keep, tuck=None) -> Garment:
    """A garment without the faces nobody can see, for example trousers under a jacket. `keep(centres)` in the bind pose.

    `tuck(points)` draws what stays under the other garment in by so many metres, so that it never shows through."""
    if tuck is not None:
        n = normals(g.points, g.tris)
        points = g.points - n * tuck(g.bind)[:, None]
        g = Garment(points, g.faces, g.weights, to_bind(points, g.weights), g.fields)
    faces = [f for f, k in zip(g.faces, keep(np.array([g.bind[f].mean(0) for f in g.faces]))) if k]
    used = np.unique([i for f in faces for i in f])
    remap = dict(zip(used.tolist(), range(len(used))))
    return Garment(g.points[used], [[remap[i] for i in f] for f in faces], g.weights[used], g.bind[used], {k: v[used] for k, v in g.fields.items()})


def wrist_cuff(model: Model, low: float = 0.868, high: float = 0.935, wide: float = 0.0355) -> Garment:
    """A knitted cuff between mitten and sleeve; it runs up inside the sleeve."""
    wrist, elbow = np.array(JOINTS["LeftHand"][1]), np.array(JOINTS["LeftForeArm"][1])
    up = (elbow - wrist) / np.linalg.norm(elbow - wrist)
    e = np.cross(up, [0, 0, 1.0])
    e /= np.linalg.norm(e)
    g = np.cross(up, e)
    v = 2 * math.pi * np.arange(28) / 28
    rows = []
    for k, r in ((0.05, 0.70), (0.0, 0.90), (0.04, 1.0), (0.20, 0.98), (0.33, 0.84), (1.0, 0.76)):  # slim enough to stay inside the sleeve
        c = wrist + up * (low + (high - low) * k - wrist[1])
        rows.append(c + (e * np.cos(v)[:, None] + g * np.sin(v)[:, None] * 0.96) * wide * r)
    p, f = rings(np.array(rows))
    return rigid(p, outward(p, f), {"LeftHand": 0.35, "LeftForeArm": 0.65}, {"turn": np.tile(v, 6)})


def boot_strap(model: Model, under: Garment, level: float = 0.158, wide: float = 0.020) -> Garment:
    """The strap that buckles round the ankle of a ski boot."""
    tree = BVHTree.FromPolygons(under.bind.tolist(), under.tris.tolist())
    m = 28
    v = 2 * math.pi * np.arange(m) / m
    c = np.array([0.1, level, 0.004])
    rows = []
    for k, off in ((-0.5, 0.0006), (-0.42, 0.0042), (0.42, 0.0042), (0.5, 0.0006)):
        ring = []
        for a in v:
            d = np.array([math.cos(a), 0, math.sin(a)])
            o = c + np.array([0, wide * k - 0.020 * math.sin(a), 0])
            q, _, f, dist = tree.ray_cast((o + d * 0.2).tolist(), (-d).tolist(), 0.2)
            ring.append(0.2 - dist if f is not None else 0.05)
        r = _round(np.array(ring), 2) + off
        rows.append(np.stack([c[0] + np.cos(v) * r, c[1] + wide * k - 0.020 * np.sin(v), c[2] + np.sin(v) * r], 1))
    p, f = rings(np.array(rows))
    return rigid(p, outward(p, f), {"LeftFoot": 0.6, "LeftLeg": 0.4})


def mirrored(g: Garment) -> Garment:
    """The other side's twin of a left part."""
    swap = [INDEX[n.replace("Left", "Right") if n.startswith("Left") else n.replace("Right", "Left")] for n in JOINT_NAMES]
    w = np.zeros_like(g.weights)
    w[:, swap] = g.weights
    flip = np.array([-1.0, 1, 1])
    return Garment(g.points * flip, [f[::-1] for f in g.faces], w, g.bind * flip, dict(g.fields))


# --- the head -----------------------------------------------------------------------------------------------------
def whole_regions(centre: np.ndarray, faces: np.ndarray, seen: np.ndarray, mesh) -> np.ndarray:
    """Tidies what is left out of a face: alike on both sides, and only behind the lips, never a patch of skin."""
    far = np.linalg.norm(centre[:, None] - centre[None] * [-1, 1, 1], axis=2)
    seen = seen | seen[far.argmin(1)]
    middle = lambda *parts: np.mean([mesh.points[np.unique(mesh.quads[mesh.parts[p]])].mean(0) for p in parts], 0)  # noqa: E731
    places = [(middle("upper-teeth", "lower-teeth"), 0.040)]  # not the lids: a face behind them that is seen after all leaves a hole
    owner = {}
    for i in np.nonzero(~seen)[0].tolist():
        for k in range(4):
            a, b = int(faces[i][k]), int(faces[i][(k + 1) % 4])
            if a != b:
                owner.setdefault((min(a, b), max(a, b)), []).append(i)
    group = {i: i for i in np.nonzero(~seen)[0].tolist()}

    def root(i):
        while group[i] != i:
            group[i] = group[group[i]]
            i = group[i]
        return i

    for two in owner.values():
        for other in two[1:]:
            group[root(other)] = root(two[0])
    regions = {}
    for i in group:
        regions.setdefault(root(i), []).append(i)
    out = np.ones(len(seen), bool)
    for spot, reach in places:
        near = [r for r in regions.values() if np.linalg.norm(centre[r].mean(0) - spot) < reach]
        if near:
            out[max(near, key=len)] = False
    return out


def closed_lips(bind: np.ndarray, faces: np.ndarray, mesh) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """Sews the open edges of both lips together: a light mesh cannot keep them shut, and one sees through the head.

    Returns the points, the faces, how close each point is to the seam (1 on it), and the seam from corner to corner."""
    import kestrel_people_bake as bake

    teeth = [mesh.points[np.unique(mesh.quads[mesh.parts[part]])].mean(0) for part in ("upper-teeth", "lower-teeth")]
    mouth = (teeth[0] + teeth[1]) / 2
    tris = np.concatenate([faces[:, [0, 1, 2]], faces[:, [0, 2, 3]]])
    tris = tris[(tris[:, 0] != tris[:, 1]) & (tris[:, 1] != tris[:, 2]) & (tris[:, 2] != tris[:, 0])]
    rims = [q for q in bake.loops(tris) if len(q) > 11 and np.linalg.norm((bind[q].mean(0) - mouth)[:2]) < 0.015 and np.ptp(bind[q][:, 2]) < 0.030 and bind[q][:, 2].mean() > 0.05]
    if len(rims) != 1:
        raise RuntimeError(f"expected one open edge at the lips, found {len(rims)}")
    rim = rims[0]
    first, last = int(np.argmin(bind[rim][:, 0])), int(np.argmax(bind[rim][:, 0]))
    rim = rim[first:] + rim[:first]
    last = (last - first) % len(rim)
    one, two = rim[1:last], rim[last + 1 :][::-1]
    if len(one) > len(two):
        one, two = two, one
    old = bind[rim].copy()
    out, into = bind.copy(), np.arange(len(bind))
    middle = {i: [bind[i]] for i in one}
    for k, j in enumerate(two):  # in order, so that no point of the shorter edge stays loose
        i = one[round(k * (len(one) - 1) / max(len(two) - 1, 1))]
        into[j] = i
        middle[i].append(bind[j])
    for i, q in middle.items():
        out[i] = np.mean(q, 0)
    for j in two:
        out[j] = out[into[j]]
    move = out[rim] - old
    near = np.nonzero(np.linalg.norm(bind - mouth, axis=1) < 0.06)[0]
    fixed = set(rim)
    for v in near.tolist():  # the lips follow their edges
        if v not in fixed:
            d = np.linalg.norm(old - bind[v], axis=1)
            k = int(np.argmin(d))
            out[v] = bind[v] + move[k] * math.exp(-((d[k] / 0.0045) ** 2))
    faces = into[faces]
    apart = (faces[:, 0] != faces[:, 2]) & (faces[:, 1] != faces[:, 3])  # a face folded onto itself has no surface left
    faces = faces[apart & (np.array([len(set(q)) for q in faces.tolist()]) > 2)]
    corners = old[[0, last]]
    around = np.min(np.linalg.norm(out[:, None] - corners[None], axis=2), axis=1)
    pull = 0.6 * np.exp(-((around / 0.0060) ** 2))[:, None]
    e = np.concatenate([faces[:, [0, 1]], faces[:, [1, 2]], faces[:, [2, 3]], faces[:, [3, 0]]])
    e = np.unique(np.sort(e[e[:, 0] != e[:, 1]], axis=1), axis=0)
    for _ in range(3):  # no crease where the lips end
        total, count = np.zeros_like(out), np.zeros(len(out))
        for a, b in (e.T, e.T[::-1]):
            np.add.at(total, a, out[b])
            np.add.at(count, a, 1)
        out = out + (total / np.maximum(count, 1)[:, None] - out) * pull * (count > 0)[:, None]
    sewn = np.unique(into[rim])
    # Lips at rest touch along their fullest line. What dips further in between them reads as an open mouth, most of all in profile.
    close = np.nonzero((np.linalg.norm(out - mouth, axis=1) < 0.05) & (out[:, 2] > 0.05))[0]
    for v in sewn.tolist():
        d = np.linalg.norm((out[close] - out[v])[:, :2], axis=1)
        lip = close[(d < 0.0075) & (d > 0)]
        out[v, 2] = max(out[v, 2], np.quantile(out[lip, 2], 0.85) - 0.0012) if len(lip) else out[v, 2]
    rows = np.isin(faces, sewn).any(1)
    for v in np.setdiff1d(np.unique(faces[rows]), sewn).tolist():  # the ring next to it, so that no step is left
        k = sewn[int(np.argmin(np.linalg.norm(out[sewn] - out[v], axis=1)))]
        out[v, 2] = max(out[v, 2], out[k, 2] - 0.0002)
    return out, faces, np.exp(-((np.min(np.linalg.norm(out[:, None] - out[sewn][None], axis=2), axis=1) / 0.0036) ** 2)), out[sewn][np.argsort(out[sewn][:, 0])]


def largest_scrap(faces: np.ndarray) -> np.ndarray:
    """The faces of the largest piece that hangs together."""
    first = np.arange(faces.max() + 1)
    while True:  # every point takes the lowest number among its neighbours until nothing changes
        low = first[faces].min(1)
        new = first.copy()
        np.minimum.at(new, faces.ravel(), np.repeat(low, faces.shape[1]))
        if (new == first).all():
            break
        first = new
    piece = first[faces[:, 0]]
    return faces[piece == np.bincount(piece).argmax()]


_PRESSED = "expression/units/caucasian/mouth-compression"
_PULLED = "expression/units/caucasian/mouth-corner-puller"
SHUT = (("chin/chin-bones-incr", 0.55), ("chin/chin-prominent-incr", 0.35), ("cheek/l-cheek-inner-decr", 0.50), ("cheek/r-cheek-inner-decr", 0.50), (_PULLED, 0.14), (_PRESSED, 0.76))  # a man's face, its lips pressed together


def head(model: Model, hair: float = 0.006, low: float = 1.452, tuck: float = 1.0, under: list | None = None, cap: Cap | None = None) -> dict[str, Garment]:
    """Face, scalp and neck down to the collar, and the two eyes. `hair` is how far cropped hair stands off the scalp;
    `tuck` is how far the ears stand out still, below hair or a scarf that lays them flat, `under` is what hides the scalp: what lies well below it is left out."""
    r = model.rest
    y, z = r.bind[:, 1], r.bind[:, 2]
    near = (r.group("Head", "Neck", "Chest", "Spine") > 0.6) & (y > low)
    faces = r.quads[near[r.quads].all(1)]
    # Leave out what nobody can see: the inside of the mouth, the backs of the lids. The lips' edge is looked for on a face with its
    # lips pressed together; in a mouth that stands a little open it would lie far behind them. For all men that is one and the same
    # face, because every head has the same points: looked for on each face anew, a different smile moves the edge out onto the lip.
    # Women's fuller lips differ too much for that, so theirs is their own.
    man = model.person.sex > 0.5
    shut = Model(people.Person("Shut", 1.0, face=SHUT) if man else replace(model.person, face=(*model.person.face, (_PRESSED, 0.36)))).rest
    tree = shut.tree
    centre = shut.bind[faces].mean(1)
    n = np.cross(shut.bind[faces[:, 1]] - shut.bind[faces[:, 0]], shut.bind[faces[:, 2]] - shut.bind[faces[:, 0]])
    n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-12)
    rng = np.random.default_rng(3)
    dirs = rng.normal(size=(160, 3))
    dirs /= np.linalg.norm(dirs, axis=1, keepdims=True)
    seen = np.zeros(len(faces), bool)
    for i, (c, m) in enumerate(zip(centre, n)):
        for d in dirs:
            if d @ m > 0.12 and tree.ray_cast((c + m * 0.0004).tolist(), d.tolist(), 1.0)[3] is None:
                seen[i] = True
                break
    # A face the few looks missed, among seen ones, stays: only whole hidden regions go.
    for _ in range(3):
        count = np.bincount(faces[seen].ravel(), minlength=len(y))
        seen |= count[faces].min(1) >= 2
    seen = whole_regions(centre, faces, seen, model.rest.mesh)
    # One ring more, so that lips and lids turn inwards before they end.
    rim = np.zeros(len(y), bool)
    rim[faces[seen]] = True
    seen |= rim[faces].any(1)
    faces = faces[seen]
    bind, faces, inner, model.seam = closed_lips(r.bind, faces, model.rest.mesh)
    # The lids are lined where they lie on the eye. Unrolled beside the face, that lining would take most of the sheet.
    middle, out = bind[faces].mean(1), np.cross(bind[faces[:, 2]] - bind[faces[:, 0]], bind[faces[:, 3]] - bind[faces[:, 1]])
    out /= np.maximum(np.linalg.norm(out, axis=1, keepdims=True), 1e-12)
    for part in ("l-eye", "r-eye"):
        ball = model.rest.mesh.points[np.unique(model.rest.mesh.quads[model.rest.mesh.parts[part]])]
        away = middle - (ball.min(0) + ball.max(0)) / 2
        far = np.linalg.norm(away, axis=1)
        lining = (far < 0.56 * np.ptp(ball[:, 0]) + 0.003) & ((away * out).sum(1) < -0.30 * far)
        faces, middle, out = faces[~lining], middle[~lining], out[~lining]
    faces = largest_scrap(faces)  # two pockets behind the corners of the mouth are left over: nobody sees them, and they take half the sheet
    used = np.unique(faces)
    remap = -np.ones(len(y), int)
    remap[used] = np.arange(len(used))
    k = scalp(bind[used] - [0, 0, _ahead(model)], model.person.head_scale)
    # Hair rises from the skin over about two centimetres; stepping up at once, the light mesh gets steep slivers that shade dark.
    e = remap[np.concatenate([faces[:, [0, 1]], faces[:, [1, 2]], faces[:, [2, 3]], faces[:, [3, 0]]])]
    rise = k.copy()
    for a, b in (e.T, e.T[::-1]):
        np.minimum.at(rise, a, k[b])
    if cap is not None:  # pressed flat below a cap, or it comes through at the nape
        rise = rise * (1 - 1.35 * cap.over(bind[used]))
    for _ in range(4):
        total, count = np.zeros(len(rise)), np.zeros(len(rise))
        for a, b in (e.T, e.T[::-1]):
            np.add.at(total, a, rise[b])
            np.add.at(count, a, 1)
        rise = np.minimum((rise + total / np.maximum(count, 1)) / 2, k)
    p = bind[used] + r.normal[used] * (hair * rise)[:, None]
    if tuck < 1:
        p = tucked(p, model, tuck)
    if cap is not None:  # the ears lie flat below its edge and stand out as before below that
        flat = cap.over(p)[:, None]
        p = p * (1 - flat) + tucked(p, model, PRESSED - 0.12) * flat
        under = [*cap.parts.values()]
    w = r.weights[used]
    faces = remap[faces]
    if under:
        cover = [BVHTree.FromPolygons(g.bind.tolist(), g.tris.tolist()) for g in under]
        middle = np.array([0, 1.655, -0.006 + _ahead(model)])
        hidden = np.zeros(len(p), bool)
        for i in np.nonzero(p[:, 1] > 1.56)[0]:
            d = (p[i] - middle) / np.linalg.norm(p[i] - middle)
            hits = [t.ray_cast((p[i] + d * 0.0025).tolist(), d.tolist(), 0.06)[3] for t in cover]
            hidden[i] = any(h is not None for h in hits)
        for _ in range(3):  # three rings stay below the edge of the hair
            open_ = np.zeros(len(p), bool)
            open_[faces[(~hidden)[faces].any(1)]] = True
            hidden &= ~open_
        faces = faces[~hidden[faces].all(1)]
        left = np.unique(faces)
        again = -np.ones(len(p), int)
        again[left] = np.arange(len(left))
        faces, p, w, k, used = again[faces], p[left], w[left], k[left], used[left]
    face = Garment(skin(p, w, FIT), [list(dict.fromkeys(q)) for q in faces.tolist()], w, p, {"hair": k, "inner": inner[used]})
    mesh = model.rest.mesh
    out = {"face": face}
    for side in ("l", "r"):
        q = mesh.quads[mesh.parts[side + "-eye"]]
        used = np.unique(q)
        remap = -np.ones(len(mesh.points), int)
        remap[used] = np.arange(len(used))
        p = mesh.points[used]
        q = [list(dict.fromkeys(i)) for i in remap[q].tolist()]
        c = (p.min(0) + p.max(0)) / 2
        q = [f for f in q if p[f].mean(0)[2] > c[2] - 0.006]  # the front, and round to where the lids meet: one looks past a smaller cap into the head
        p = c + (p - c) * 0.985 - [0, 0, 0.0003]  # behind the lids, which a light mesh cuts short
        eye = rigid(p, outward(p, q, c), "Head", {"side": np.full(len(p), 1.0 if side == "l" else -1.0)})
        eye.fields["pupil"] = p - c
        out[side + "eye"] = eye
    return out


def pearl(model: Model, stand: float = 1.0, size: float = 0.0042) -> Garment:
    """The left one of a pair of pearls on the ear lobes; `stand` is how far the ears stand out (see `tucked`)."""
    r = model.rest
    p = tucked(r.bind, model, stand) if stand < 1 else r.bind
    ear = (np.abs(r.bind[:, 0]) > 0.076 * model.person.head_scale) & (r.bind[:, 0] > 0) & (r.bind[:, 1] > 1.545) & (r.bind[:, 1] < 1.62) & (np.abs(r.bind[:, 2] - _ahead(model)) < 0.045)
    lobe = p[ear][np.argsort(p[ear][:, 1])[:8]]
    c = np.array([lobe[:, 0].max() + 0.55 * size, lobe[:, 1].mean() + 0.35 * size, lobe[:, 2].mean() + 0.001])
    lat, lon = np.linspace(-1.35, 1.35, 5), 2 * math.pi * np.arange(8) / 8
    q, f = rings(np.array([[c + size * np.array([math.cos(a) * math.cos(b), math.sin(a), math.cos(a) * math.sin(b)]) for b in lon] for a in lat]), ends=True)
    return rigid(q, outward(q, f, c), "Head")


def tucked(p: np.ndarray, model: Model, share: float = 0.15) -> np.ndarray:
    """The head with its ears laid flat, as they lie below hair or a scarf. `share` of what they stand out stays."""
    side, edge = np.abs(p[:, 0]), 0.0715 * model.person.head_scale
    ear = (p[:, 1] > 1.560) & (p[:, 1] < 1.660) & (np.abs(p[:, 2] - _ahead(model)) < 0.05)
    out = p.copy()
    out[:, 0] = np.where(ear & (side > edge), np.sign(p[:, 0]) * (edge + share * (side - edge)), p[:, 0])
    return out


def band_line(turn):
    """How far a headband lies above or below its plane, by the angle from the nose in degrees: a knitted band is no hoop, it
    dips over the ears and rises to the brow and the back."""
    return 0.0050 * np.cos(2 * np.radians(turn))


class Dome:
    """The head (and what is on it) as distances from its middle in every direction, for hair, scarves and bonnets."""

    def __init__(self, model: Model, extra: list | None = None, centre=(0, 1.655, -0.006), ears: bool = False, tuck: bool = False):
        r = model.rest
        ears = ears or tuck
        keep = ((r.group("Head", "Neck") > 0.5) & (r.bind[:, 1] > 1.470))[r.quads].all(1)  # with the neck, or hair flares where the head ends
        c = r.bind[r.quads].mean(1)
        out = (np.abs(c[:, 0]) > 0.0745 * model.person.head_scale) & (c[:, 1] < 1.638) & (np.abs(c[:, 2] - _ahead(model)) < 0.05)  # the ears, not the skin above them
        points, tris = [tucked(r.bind, model) if tuck else r.bind], [triangles(r.quads[keep if ears else keep & ~out])]  # hair lies over the ears without a dent
        for g in extra or []:
            tris.append(g.tris + sum(len(p) for p in points))
            points.append(g.bind)
        self.tree = BVHTree.FromPolygons(np.concatenate(points).tolist(), np.concatenate(tris).tolist())
        self.centre = np.array(centre, float) + [0, 0, _ahead(model)]

    def radius(self, d: np.ndarray, fallback: float = 0.085) -> np.ndarray:
        out = np.full(d.shape[:-1], fallback)
        for i in np.ndindex(out.shape):
            q, _, f, dist = self.tree.ray_cast((self.centre + d[i] * 0.45).tolist(), (-d[i]).tolist(), 0.45)
            if f is not None:
                out[i] = 0.45 - dist
        return out


def hairdo(model: Model, length: float = 0.55, volume: float = 0.020, wave: float = 0.0045, part_side: float = 0.35, seed: int = 1, under: float = 1.0, band: tuple | None = None, back: bool = False, curl: float = 0.0) -> Garment:
    """A woman's hair of the 1950s: brushed back from the brow in soft waves, turned under at the nape and over the ears.

    `length` 0 ends at the ears, 1 at the collar. `under` < 1 flattens the crown for a hat or a scarf, `band` (tilt, height, width)
    presses it down where a knitted band runs, `back` combs it tightly back so that the ears stay free,
    `curl` sets it in waves that end in a rolled edge, by so many metres: with volume alone it is a smooth bowl."""
    dome = Dome(model, tuck=not back)  # over the ears, which it presses flat
    n, m = 46, 96
    azimuth = 2 * math.pi * np.arange(m) / m  # 0 the person's left, a quarter ahead
    ahead = np.sin(azimuth)
    # How far down it reaches: to the hairline over the brow, past the ears at the sides, to the nape behind.
    low = np.interp(ahead, [-1.0, -0.4, 0.15, 0.45, 0.68, 0.86, 1.0], [-62 - 16 * length, -58 - 14 * length, -44 - 10 * length, -22, -7, 4, 8])
    if back:
        low = np.interp(ahead, [-1.0, -0.5, -0.27, -0.08, 0.05, 0.20, 0.34, 0.50, 0.68, 0.86, 1.0], [-56, -50, -36, -16, -11, -11, -18, -14, -3, 7, 10])
    low = low + 1.6 * np.sin(7 * azimuth + seed) * soft_step(0.3, 0.7, ahead)  # no ruler was used on this hairline
    rows = np.linspace(0, 1, n)
    polar = np.radians(90 + (low - 90)[None] * rows[:, None] ** 0.94)
    d = np.stack([np.cos(polar) * np.cos(azimuth), np.sin(polar), np.cos(polar) * np.sin(azimuth)], -1)
    r = bare = dome.radius(d)
    r = _round(np.maximum(r, 0.062), 4)
    for _ in range(3):
        r[1:-1] = (r[:-2] + 2 * r[1:-1] + r[2:]) / 4
    edge = 1 - rows[:, None]
    rise = 0.26 + (0.10 if band else 0.26) * soft_step(0.45, 0.85, ahead)[None]  # over the brow it lifts slowly out of the skin
    full = soft_step(0.0, 1.0, edge / rise) ** 0.7
    height = np.sin(polar)
    crown = soft_step(0.2, 0.9, height)
    # Hair is about as thick everywhere, so its outline is the skull's: one curve from the brow over the crown and in at the nape.
    # More of it low down moves the rearmost point from the brow's height to the ears', and the head looks like a helmet.
    thick = volume * full * ((1 - 0.15 * crown) * under ** np.where(height > 0.25, 1.0, 0.3))
    # Waves run across the strands; the parting is a groove from the brow to the crown.
    run = polar * 6.4 + 0.55 * np.sin(2 * azimuth + seed) + 0.35 * np.sin(5 * azimuth)
    thick = thick + wave * full * np.sin(run * 1.9) * (0.12 + 0.88 * soft_step(0.60, 0.05, height)) * under
    groove = np.exp(-(((np.cos(azimuth) - part_side) / 0.10) ** 2)) * (ahead > 0) * crown
    for _ in range(2):  # an ear's thin edge slips between two rays
        bare = np.maximum.reduce([bare, np.roll(bare, 1, 1), np.roll(bare, -1, 1), np.vstack([bare[1:], bare[-1:]]), np.vstack([bare[:1], bare[:-1]])])
    least = np.minimum(bare, 0.120) + 0.0035 * soft_step(0.0, 0.12, edge)  # nothing of the ears comes through
    out = np.maximum(r + 0.0025 + thick, least)
    for _ in range(10):  # one curve, without the ears' or the brow's own bumps
        flow = np.vstack([np.full((1, m), out[0].mean()), out, out[-1:]])
        out = (flow[:-2] + flow[2:] + 2 * out + np.roll(out, 1, 1) + np.roll(out, -1, 1)) / 6
        out = np.maximum(out, least)
    out = out - 0.0035 * groove * full * under
    if band:  # it hardly presses the hair in: a light mesh turns a groove into a dent, and the crown into a dome of its own
        a = math.radians(band[0])
        off = np.abs((d * out[..., None]) @ np.array([0, math.cos(a), -math.sin(a)]) - band[1] - band_line(90 - np.degrees(azimuth))[None]) / (band[2] / 2)
        out = out - 0.0026 * (1 - soft_step(0.70, 1.20, off)) * full + 0.0009 * np.exp(-(((off - 1.40) / 0.28) ** 2)) * full  # and it swells beside it
        out = np.maximum(out, bare + 0.0015)
    if curl:
        lies = soft_step(0.30, 0.05, height) * soft_step(0.80, 0.45, ahead)[None]  # not over the brow
        if band:
            lies = lies * soft_step(1.05, 1.90, off)  # nor below the band, which would show every wave
        swing = 2.6 * np.sin(2 * azimuth + 0.7 * seed) + 0.9 * np.sin(5 * azimuth + seed)
        out = out + curl * 0.62 * lies * np.sin(polar * 11.5 + swing)
        lobes = 0.72 + 0.28 * np.sin(13 * azimuth + 1.6 * np.sin(3 * azimuth))
        out = out + curl * 1.25 * lies * np.exp(-(((edge - 0.13) / 0.085) ** 2)) * lobes
    # At the cheeks and the temples it lies against the skin; standing off, it leaves a dark gap beside the face.
    close = soft_step(-0.10, 0.15, ahead)[None] * (1 - soft_step(0.0, 0.24, edge))
    out = out * (1 - close) + (bare + 0.0010) * close
    out[0] = out[1].mean()
    grid = dome.centre + d * out[..., None]
    # Turned under: the last rows roll back towards the head.
    curl = []
    for k, (inwards, up) in enumerate(((0.006, 0.004), (0.013, 0.010))):
        curl.append(dome.centre + d[-1] * (r[-1] + 0.0015 - 0.35 * inwards)[:, None] + np.array([0, 1.0, 0]) * up * (ahead < 0.45)[:, None])
    grid = np.concatenate([grid, np.array(curl)])
    p, f = rings(grid[1:])
    p = np.concatenate([p, [grid[0].mean(0)]])
    f += [[len(p) - 1, (j + 1) % m, j] for j in range(m)]
    p = p + (p - dome.centre) / np.linalg.norm(p - dome.centre, axis=1, keepdims=True) * (0.0016 * ripple(p, seed + 3, 0.018))[:, None]
    return rigid(p, outward(p, f, dome.centre), "Head", {"across": np.concatenate([np.tile(azimuth, n + 1), [0]])})


def bun(model: Model, over: Garment, size: float = 0.034, rise: float = -31.0, seed: int = 1) -> Garment:
    """A knot of hair at the back of the head: a rope wound round itself."""
    dome = Dome(model, [over], ears=True)
    e = math.radians(rise)
    out = np.array([0, math.sin(e), -math.cos(e)])
    c = dome.centre + out * (float(dome.radius(out[None])[0]) + size * 0.34)  # a third of it lies in the hair it is wound from
    up = np.array([0, math.cos(e), math.sin(e)])
    lat, lon = np.linspace(-math.pi / 2 * 0.97, math.pi / 2 * 0.97, 13), 2 * math.pi * np.arange(26) / 26
    grid = []
    for a in lat:
        # Seen from behind the winding shows as a spiral.
        r = size * (1 + 0.045 * np.sin(2 * lon + 7.5 * a) + 0.012 * np.sin(5 * lon + seed))
        grid.append(c + out * math.sin(a) * size * 0.78 + (np.array([1.0, 0, 0]) * np.cos(lon)[:, None] * 1.08 + up * np.sin(lon)[:, None]) * (math.cos(a) ** 0.8 * r)[:, None])
    p, f = rings(np.array(grid), ends=True)
    return rigid(p, outward(p, f, c), "Head", {"across": np.arctan2((p - c) @ up, (p - c)[:, 0])})


def _behind(model: Model, x: float, y: float) -> float:
    """Where the back of the body is, looked at from behind."""
    hit = model.rest.tree.ray_cast((x, y, -0.5), (0, 0, 1.0), 1.0)[0]
    return hit[2] if hit is not None else -0.05


def plait(model: Model, thick: float = 0.0135, turns: int = 8) -> Garment:
    """The left plait: it comes out from under the scarf's tip at the nape and lies on the back.

    At the sides the scarf fits the neck and leaves no gap a plait could come out of; there it would pierce the cloth. As far as
    the cloth covers it, it moves with the head alone, as the scarf does."""
    back = lambda x, y, lift: np.array([x, y, _behind(model, x, y) - lift])  # noqa: E731
    way = np.array([back(0.017, 1.582, -0.002), back(0.020, 1.552, 0.007), back(0.025, 1.520, 0.023), back(0.029, 1.490, 0.036), back(0.035, 1.450, 0.036), back(0.042, 1.395, 0.032), back(0.046, 1.340, 0.030), back(0.047, 1.285, 0.029)])
    k = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(way, axis=0), axis=1))])
    n, m = 6 * turns + 1, 10
    s = np.linspace(0, k[-1], n)
    mid = np.stack([np.interp(s, k, way[:, i]) for i in range(3)], 1)
    for _ in range(6):
        mid[1:-1] = (mid[:-2] + 2 * mid[1:-1] + mid[2:]) / 4
    along = np.gradient(mid, axis=0)
    along /= np.linalg.norm(along, axis=1, keepdims=True)
    side = np.cross(along, [0.15, 0.0, -1.0])
    side /= np.linalg.norm(side, axis=1, keepdims=True)
    out = np.cross(side, along)
    v = 2 * math.pi * np.arange(m) / m
    rows = []
    for i in range(n):
        beat = 2 * math.pi * turns * i / (n - 1)
        # Three strands take turns: the bulges of the left half lie half a turn behind those of the right.
        r = thick * (0.55 + 0.45 * soft_step(1.545, 1.490, mid[i, 1])) * (1 - 0.30 * (i / (n - 1)) ** 2) * (1 + 0.20 * np.sin(beat + math.pi * (np.cos(v) > 0) + 0.9 * np.sin(v)))
        if i > n - 5:
            r = r * (0.62 if i < n - 2 else 0.80)  # tied off, and the tuft below
        rows.append(mid[i] + side[i] * (np.cos(v) * r * 1.25)[:, None] + out[i] * (np.sin(v) * r * 0.80)[:, None])
    p, f = rings(np.array(rows), ends=True)
    down = soft_step(1.495, 1.410, p[:, 1])
    w = np.zeros((len(p), len(JOINT_NAMES)))
    w[:, INDEX["Head"]] = 1 - down
    # Below the neck it lies on the back and bends as the back does.
    trunk = [INDEX[j] for j in ("Hips", "Spine", "Chest", "Neck")]
    skin_ = model.rest.bind
    for i in np.nonzero(down > 0)[0]:
        near = int(np.argmin(((skin_ - [p[i, 0], p[i, 1], _behind(model, float(np.clip(p[i, 0], 0.0, 0.07)), p[i, 1])]) ** 2).sum(1)))
        share = model.rest.weights[near][trunk]
        w[i, trunk] += down[i] * share / max(share.sum(), 1e-6)
    # For the painter: where on the braid a point lies, across, towards the viewer and along (in turns of the braid).
    ends = lambda a, first, last: np.append(np.tile(a, n), [first, last])  # noqa: E731
    return Garment(skin(p, w, FIT), outward(p, f), w, p, {"across": ends(np.cos(v), 0, 0), "front": ends(np.sin(v), 0, 0), "turn": np.append(np.repeat(turns * np.arange(n) / (n - 1), m), [0, turns])})


def head_band(model: Model, over: Garment | None = None, wide: float = 0.062, tilt: float = 20.0, height: float = 0.012, seed: int = 2) -> Garment:
    """A knitted band round the brow and over the ears."""
    dome = Dome(model, [over] if over else None)
    m = 40  # even steps and no reduction afterwards: reduced, the ring gets corners
    angle = 2 * math.pi * np.arange(m) / m
    a = math.radians(tilt)
    up, ahead = np.array([0, math.cos(a), -math.sin(a)]), np.array([0, math.sin(a), math.cos(a)])
    layers = [(-0.52, -0.0030), (-0.40, 0.0040), (0.0, 0.0054), (0.40, 0.0038), (0.52, -0.0030)]  # its edges sink into the hair
    rows = []
    for k, off in layers:
        h = height + band_line(90 - np.degrees(angle)) + wide * k * (1 + 0.14 * np.sin(angle + math.pi))
        d = np.array([1.0, 0, 0]) * np.cos(angle)[:, None] * 0.095 + ahead * np.sin(angle)[:, None] * 0.095 + up * h[:, None]
        d /= np.linalg.norm(d, axis=1, keepdims=True)
        r = dome.radius(d[None])[0]
        r = np.maximum(_round(r, 2), r)
        rows.append(dome.centre + d * (r + off)[:, None])
    grid = np.array(rows)
    grid = grid + (0.0012 * np.sin(5 * angle + seed))[None, :, None] * up
    p, f = rings(grid)
    return rigid(p, outward(p, f, dome.centre), "Head", {"rise": np.repeat([k for k, _ in layers], m)})


def head_scarf(model: Model, over: Garment, seed: int = 1) -> dict[str, Garment]:
    """A square of wool folded to a triangle over the hair and knotted under the chin."""
    dome = Dome(model, [over], centre=(0, 1.640, 0.0), tuck=True)
    n, m = 40, 88  # from the face backwards; from the chin up over the head and down again
    t = np.linspace(-1, 1, m)
    alpha = math.pi / 2 - t * math.radians(172)  # round the face, in the plane that faces ahead
    # The opening: behind the hairline on top, before the ears at the sides, to the chin below.
    open_at = np.radians(np.interp(np.abs(t), [0, 0.30, 0.55, 0.80, 1.0], [37, 44, 61, 69, 62]))
    # It ends straight behind the head, never beyond: there left and right change places. What covers the nape comes round from the sides.
    close_at = np.radians(np.interp(np.abs(t), [0, 0.76, 0.86, 0.94, 1.0], [179.4, 179.4, 138, 100, 80]))
    s = np.linspace(0, 1, n)[:, None]
    psi = open_at * (1 - s) + close_at * s
    d = np.stack([np.sin(psi) * np.cos(alpha), np.sin(psi) * np.sin(alpha), np.cos(psi)], -1)
    r = dome.radius(d, 0.095)
    low = soft_step(-0.35, -0.80, d[..., 1])
    r = np.minimum(r, 0.165 - 0.010 * low)  # down under the chin
    for _ in range(7):  # cloth spans hollows
        r = np.maximum(r, (np.roll(r, 1, 1) + np.roll(r, -1, 1)) / 2) * 0.5 + r * 0.5
        q = r.copy()
        q[1:-1] = (r[:-2] + 2 * r[1:-1] + r[2:]) / 4
        r = q
    # Folds gather towards the knot and fan out over the crown and behind.
    near = np.abs(t)[None] ** 1.6
    fan = np.sin(psi * 15 + 1.7 * np.sin(3 * t + seed) + 0.8 * np.sin(psi * 5)) * near * (1 - 0.75 * soft_step(math.radians(95), math.radians(140), psi))  # smooth behind
    r = r + 0.0050 + 0.0050 * fan * soft_step(0, 0.12, s) + 0.0018 * np.sin(psi * 9 + t * 4) * (1 - near)
    r = r + 0.0035 * np.exp(-((s / 0.035) ** 2))  # the folded edge round the face
    r = r + 0.0030 * np.exp(-(((np.abs(t)[None] - 0.62) / 0.14) ** 2) - ((np.degrees(psi) - 100) / 26) ** 2)  # over the ears
    r[-1] = np.minimum(r[-1], r[-2])  # its hem lies on the hair, without a barb
    bare = dome.radius(d, 0.0)
    # Over the brow the edge is drawn tight on the hair; what spans the hollow in front of it would stand off like a visor.
    # At the cheeks it lies against the skin, down to where it gathers for the knot.
    tight = (1 - soft_step(0.84, 0.93, np.abs(t)))[None] * (1 - soft_step(0.0, 0.16 + 0.10 * soft_step(0.4, 0.6, np.abs(t))[None], s))
    r = r * (1 - tight) + np.minimum(r, bare + 0.0082) * tight
    r = np.maximum(r, np.minimum(bare + 0.0064, 0.165))  # smoothing wears peaks down, and hair would come through
    grid = dome.centre + d * r[..., None]
    # Both hems run into the knot, gathered; ending beside it they would leave a gap.
    tie = (grid[0, 0] + grid[0, -1]) / 2 + np.array([0, -0.001, -0.002])
    gather = 0.90 * soft_step(0.88, 1.0, np.abs(t))[None, :, None]
    grid = grid * (1 - gather) + (tie + (grid - tie) * [0.30, 0.45, 0.45]) * gather
    # The hem is turned in down to the skin; ending above it, it leaves a dark slit along the cheek.
    lip = grid[0] - d[0] * (np.clip(r[0] - bare[0] - 0.0010, 0.0050, 0.0160)[:, None] * (1 - gather[0]))
    grid = np.concatenate([[lip], grid])
    p, f = rings(grid, around=False)
    f = outward(p, f, dome.centre)
    round_m, back_m = np.tile(t * 0.36, n + 1), np.concatenate([np.zeros(m) - 0.004, np.repeat(s[:, 0] * 0.24, m)])
    # The corner that hangs down behind: it closes the gap between both hems, from behind the head down over the nape.
    hem = [j for j in range(m // 2) if 0.66 <= abs(t[j]) <= 0.90][::-1]
    across = np.linspace(0, 1, 11)
    table = []
    for j in hem:
        one, two = n * m + j, n * m + (m - 1 - j)
        way = (p[one] - dome.centre) * (1 - across[1:-1, None]) + (p[two] - dome.centre) * across[1:-1, None]
        way /= np.linalg.norm(way, axis=1, keepdims=True)
        lie = np.maximum(_round(dome.radius(way), 2) + 0.007, np.linalg.norm(p[one] - dome.centre) * 0.92)
        table.append([one, *range(len(p), len(p) + len(way)), two])
        p = np.concatenate([p, dome.centre + way * lie[:, None]])
        round_m = np.concatenate([round_m, (across[1:-1] - 0.5) * 0.16])
        back_m = np.concatenate([back_m, np.full(len(way), 0.24 + 0.012 * (len(table) - 1))])
    # And from there its tip falls over the nape, the plaits that come out below it and the back of the collar.
    last = p[table[-1]]
    tip = 0.052 * (1 - np.abs(2 * across - 1) ** 3.0) + 0.006
    for step_, lift in ((0.34, 0.024), (0.67, 0.040), (1.0, 0.055)):
        row = last.copy()
        row[:, 0] *= 1 + 0.10 * step_
        row[:, 1] -= tip * step_
        behind = np.array([_behind(model, x, y) for x, y in row[:, :2]]) - lift * (1 - 0.35 * np.abs(2 * across - 1) ** 3)
        row[:, 2] = np.minimum(last[:, 2] * (1 - step_) + behind * step_, behind)
        table.append(list(range(len(p), len(p) + len(row))))
        p = np.concatenate([p, row])
        round_m = np.concatenate([round_m, (across - 0.5) * 0.16])
        back_m = np.concatenate([back_m, np.full(len(row), 0.30 + 0.02 * step_)])
    corner = [[table[i][k], table[i][k + 1], table[i + 1][k + 1], table[i + 1][k]] for i in range(len(table) - 1) for k in range(len(across) - 1)]
    p = p + (p - dome.centre) / np.linalg.norm(p - dome.centre, axis=1, keepdims=True) * (0.0012 * ripple(p, seed, 0.022))[:, None]
    away = p - dome.centre
    f = f + [q if float(np.cross(p[q[1]] - p[q[0]], p[q[3]] - p[q[0]]) @ away[q[0]]) > 0 else q[::-1] for q in corner]
    # The neck does not come through where the cloth fits it closely.
    hem_in = p[:m].copy()
    p = push_out(p, normals(p, Garment(p, f, None, p).tris), [(tucked(model.rest.bind, model), triangles(model.rest.quads[(model.rest.group("Neck", "Head") > 0.5)[model.rest.quads].all(1)]))], 0.0085)
    p[:m] = hem_in
    # Where it lies on the neck it moves as the skin below it; fixed to the head alone, the neck comes through as soon as one stands.
    w = np.zeros((len(p), len(JOINT_NAMES)))
    w[:, INDEX["Head"]] = 1
    lies = soft_step(1.590, 1.550, p[:, 1]) * soft_step(-0.022, 0.008, p[:, 2])  # not behind, where it covers the plaits: they move with the head
    for i in np.nonzero(lies > 0)[0]:
        near = int(np.argmin(((model.rest.bind - p[i]) ** 2).sum(1)))
        w[i] = w[i] * (1 - lies[i]) + model.rest.weights[near] * lies[i]
    cloth = Garment(skin(p, w, FIT), f, w, p, {"round_m": round_m, "back_m": back_m})
    # The knot and its two ends, lying on the collar.
    c = tie
    lat, lon = np.linspace(-1.5, 1.5, 9), 2 * math.pi * np.arange(14) / 14
    ball = np.array([[c + np.array([0.0135 * math.cos(a) * math.cos(b), 0.0100 * math.sin(a), 0.0095 * math.cos(a) * math.sin(b)]) for b in lon] for a in lat])
    p, f = rings(ball, ends=True)
    p = c + (p - c) * (1 + 0.16 * ripple(p, seed + 2, 0.008))[:, None]
    knot = rigid(p, outward(p, f), "Head", {"round_m": p[:, 0], "back_m": p[:, 1]})
    ends = []
    for sign, long, turn_ in ((1, 0.072, 0.50), (-1, 0.060, 0.70)):
        k = np.linspace(0, 1, 12)
        path = c + np.stack([sign * (0.008 + turn_ * long * k), -0.004 - long * k * 0.80, 0.004 + 0.046 * np.sin(np.minimum(k * 2.2, 1.0) * math.pi / 2) - 0.010 * k * k], 1)
        wide = 0.007 + 0.024 * np.sin(np.clip(k * 1.5, 0, math.pi / 2)) * (1 - 0.75 * soft_step(0.55, 1.0, k))
        v = np.linspace(-1, 1, 7)
        side = np.array([0.75, 0.62 * sign, 0.0])
        g = path[:, None] + side * (wide[:, None] * v)[..., None] + np.array([0, 0, 1.0]) * (0.0035 * np.cos(v * 4.2) * (0.4 + k[:, None]))[..., None]
        back = g[:, ::-1] - np.array([0, 0, 0.0022])
        q, h = rings(np.concatenate([g, back], 1))
        ends.append((q, outward(q, h)))
    p = np.concatenate([e[0] for e in ends])
    f = ends[0][1] + [[i + len(ends[0][0]) for i in q] for q in ends[1][1]]
    # They hang from the knot and lie on the chest: the upper end goes with the head, the lower one with the trunk.
    down = soft_step(0.012, 0.085, c[1] - p[:, 1])
    w = np.zeros((len(p), len(JOINT_NAMES)))
    w[:, INDEX["Head"]], w[:, INDEX["Neck"]], w[:, INDEX["Chest"]] = 1 - down, 0.5 * down, 0.5 * down
    tails = Garment(skin(p, w, FIT), f, w, p, {"round_m": p[:, 0], "back_m": p[:, 1]})
    return {"scarf": cloth, "knot": knot, "tails": tails}


def fold_collar(model: Model, under: Garment, low: float = 1.470, stand: float = 0.032, fall: float = 0.050, gap: float = 0.30, point: float = 0.022, off: float = 0.012, roll: Garment | None = None) -> Garment:
    """A shirt-like collar: it stands round the neck, folds over and lies on the shoulders, open at the throat.
    `roll` is a roll collar worn below it."""
    r = model.rest
    keep = r.group("Neck", "Chest")[r.quads].min(1) > 0.4
    neck = BVHTree.FromPolygons(r.bind.tolist(), triangles(r.quads[keep]).tolist())
    m = 64
    a = np.linspace(math.pi / 2 + gap, math.pi / 2 + 2 * math.pi - gap, m)
    ahead = np.sin(a)
    base = np.zeros(m)
    for i, w in enumerate(a):
        d = np.array([math.cos(w), 0, math.sin(w)])
        q, _, f, dist = neck.ray_cast((np.array([0, low + 0.012, 0.004]) + d * 0.3).tolist(), (-d).tolist(), 0.3)
        base[i] = 0.3 - dist if f is not None else 0.06
    base = np.convolve(np.pad(base, 6, mode="edge"), np.ones(13) / 13, "valid")
    base = np.minimum(base, 0.075) + off
    front = np.exp(-(((np.abs(a - 1.5 * math.pi) - (math.pi - gap)) / 0.35) ** 2))
    course = [(0.0, 0.0, 0), (0.45, 0.0015, 0), (0.85, 0.004, 0), (1.0, 0.0085, 0), (0.96, 0.0135, 0), (0.0, 0.019, 0.33), (0.0, 0.0235, 0.55), (0.0, 0.0275, 0.78), (0.0, 0.031, 1.0)]
    rows = []
    for up, out, down in course:
        y = low - 0.010 * ahead + stand * (up if down == 0 else 0.93 - down * (fall + point * front) / stand)
        rows.append(np.stack([np.cos(a) * (base + out), y, 0.004 + np.sin(a) * (base + out) + 0.004 * front * down], 1))
    grid = np.array(rows)
    down = np.array([d for _, _, d in course])
    ways = np.stack([np.cos(a), np.zeros(m), np.sin(a)], 1)
    coat, look = BVHTree.FromPolygons(under.bind.tolist(), under.tris.tolist()), normals(under.bind, under.tris)
    knit = BVHTree.FromPolygons(roll.bind.tolist(), roll.tris.tolist()) if roll else None
    bulge = normals(roll.bind, roll.tris) if roll else None
    for pull in (1.0, 1.0, 0.0, 0.0):
        # The fall lies on the jacket at its edge and stands free at the fold. Moved as one cloth: a point moved alone leaves a crease.
        move = np.zeros_like(grid)
        for i in np.nonzero(down > 0)[0]:
            for j in range(m):
                at, _, k, _ = coat.find_nearest(grid[i, j].tolist(), 0.08)
                if k is None:
                    continue
                n = look[under.tris[k]].mean(0)
                n /= np.linalg.norm(n)
                need = 0.0054 + 0.0056 * math.sin(math.pi * min(down[i], 1.0)) - float((grid[i, j] - np.array(at)) @ n)
                move[i, j] = n * need * (1.0 if need > 0 else pull * down[i] ** 2)
                at, _, k, _ = knit.find_nearest(grid[i, j].tolist(), 0.03) if knit and not pull else (None,) * 4
                if k is not None:
                    n = bulge[roll.tris[k]].mean(0)
                    n /= np.linalg.norm(n)
                    move[i, j] += n * max(0.0045 - float((grid[i, j] + move[i, j] - np.array(at)) @ n), 0.0) * float(n @ (ways[j] + [0, 0.3, 0]) > 0.3)
        for _ in range(5 if pull else 1):
            wide = np.pad(move, ((0, 0), (1, 1), (0, 0)), mode="edge")
            move = (wide[:, :-2] + 2 * move + wide[:, 2:]) / 4
        grid = grid + move
    _, f = rings(grid, around=False)
    # The underside follows the upper one at the thickness of the cloth.
    out = normals(grid.reshape(-1, 3), Garment(grid.reshape(-1, 3), outward(grid.reshape(-1, 3), f), None, grid.reshape(-1, 3)).tris).reshape(grid.shape)
    out *= np.sign((out[-1] * (ways + [0, 1.0, 0])).sum(1).mean())
    # Its edge reaches down into the jacket: a slit below it would show as a black line.
    grid = np.concatenate([grid, [grid[-1] - out[-1] * 0.0072, grid[-3] - out[-3] * 0.0060]])
    p, f = rings(grid, around=False)
    p = p + (0.0012 * ripple(p, 4, 0.030))[:, None] * np.array([0, 1.0, 0])
    # What lies on the jacket moves as the jacket below it does; hung from the chest alone, it would sink in when a shoulder turns.
    w = np.zeros((len(p), len(JOINT_NAMES)))
    w[:, INDEX["Chest"]] = 1
    lies = np.repeat(np.minimum(np.concatenate([down, [1.0, 0.8]]), 1.0) ** 0.7, m)
    for i in np.nonzero(lies > 0)[0]:
        k = coat.find_nearest(p[i].tolist(), 0.10)[2]
        if k is not None:
            w[i] = w[i] * (1 - lies[i]) + under.weights[under.tris[k]].mean(0) * lies[i]
    for _ in range(4):
        g = w.reshape(-1, m, w.shape[1])
        g[:, 1:-1] = (g[:, :-2] + 2 * g[:, 1:-1] + g[:, 2:]) / 4
        w = g.reshape(-1, w.shape[1])
    w /= w.sum(1, keepdims=True)
    return Garment(skin(p, w, FIT), outward(p, f), w, p)


def belt(model: Model, under: Garment, height: float = 1.055, wide: float = 0.034, off: float = 0.0035) -> dict[str, Garment]:
    """A belt drawn in at the waist over the jacket, with a buckle. It moves with the cloth below."""
    arm = under.weights[:, [INDEX[j] for j in ARMS]].sum(1)
    trunk = under.tris[(arm[under.tris] < 0.3).all(1)]  # the sleeves hang beside the waist
    tree = BVHTree.FromPolygons(under.bind.tolist(), trunk.tolist())

    def worn(p, faces, fields=None):
        near = np.array([trunk[tree.find_nearest(q)[2]] for q in p.tolist()])
        w = smooth_field(under.weights[near].mean(1), edges_of(Garment(p, faces, None, p).tris), 4)
        return Garment(skin(p, w, FIT), faces, w, p, fields or {})

    m = 56
    a = 2 * math.pi * np.arange(m) / m
    rows = []
    for k, o in ((-0.5, 0.0), (-0.48, 1.0), (0.48, 1.0), (0.5, 0.0)):
        y = height + wide * k
        r = np.zeros(m)
        for i, w in enumerate(a):
            d = np.array([math.cos(w), 0, math.sin(w)])
            q, _, f, dist = tree.ray_cast((np.array([0, y, 0.004]) + d * 0.4).tolist(), (-d).tolist(), 0.4)
            r[i] = 0.4 - dist if f is not None else 0.14
        r = np.maximum(_round(r, 10), r) + (off + 0.0020) * o
        rows.append(np.stack([np.cos(a) * r, np.full(m, y), 0.004 + np.sin(a) * r], 1))
    grid = np.array(rows)
    p, f = rings(grid)
    band = worn(p, outward(p, f), {"turn": np.tile(a, 4)})
    c = grid[1:3, m // 4].mean(0) + np.array([0, 0, 0.0025])
    w, h, t = 0.024, 0.0215, 0.0045
    loop = [c + np.array([x * w, y * h, 0]) for x, y in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
    p, f = tube(np.array(loop), t * 0.62, 6, closed=True)
    buckle = worn(p, outward(p, f))
    buckle.weights[:] = buckle.weights.mean(0)  # metal does not bend
    buckle = Garment(skin(p, buckle.weights, FIT), buckle.faces, buckle.weights, p)
    return {"belt": band, "buckle": buckle}


def scalp(p: np.ndarray, scale: float = 1.05) -> np.ndarray:
    """1 where hair grows, 0 on the face, neck and ears; soft over the hairline."""
    c = np.array([0, 1.566, 0])
    q = c + (p - c) / scale
    x, y, z = np.abs(q[:, 0]), q[:, 1] - 0.012, q[:, 2]
    # The hairline runs over the brow, down the temple, in front of the ear, behind it, and across the nape.
    front = 1.672 - 0.30 * np.maximum(x - 0.030, 0) - 1.1 * np.maximum(x - 0.052, 0)
    side = np.where(z > 0.022, front, np.where(z > -0.018, 1.612 - 0.012 * (z < 0.004), 1.545 + 0.20 * np.maximum(z + 0.045, 0)))
    side = np.where((z > 0.022) & (z < 0.050) & (x > 0.055), np.minimum(side, 1.575 + (z - 0.022) * 2.6), side)
    ear = soft_step(0.0780, 0.0815, x) * (y < 1.622) * (np.abs(z) < 0.045)  # a skull of real width reaches 78 mm above them
    return soft_step(-0.004, 0.008, y - side) * (1 - ear)  # none on the ears themselves


# --- skis and poles -------------------------------------------------------------------------------------------------
class Bits:
    """Small hard parts drawn with cells of the gear sheet: faces with ready coordinates, in the bind pose."""

    def __init__(self):
        self.points, self.tris, self.uv, self.joints, self.count = [], [], [], [], 0

    def grid(self, grid: np.ndarray, cell, joint: str | dict, around: bool = True, ends: bool = False, centre=None, turn: bool = False, slide=(0.0, 1.0)):
        """A skin over rings of points; the cell's height runs along the rows, its width round the columns."""
        n, m, _ = grid.shape
        p, f = rings(grid, around, ends)
        x0, y0, x1, y1 = cell
        along = np.linspace(slide[0], slide[1], n)
        if n > 1:
            step = np.linalg.norm(np.diff(grid.mean(1), axis=0), axis=1)
            if step.sum() > 1e-6:
                along = slide[0] + (slide[1] - slide[0]) * np.concatenate([[0], np.cumsum(step)]) / step.sum()
        coords = []
        columns = m if around else m - 1
        for i in range(n - 1):
            for j in range(columns):
                a, b = j / columns, (j + 1) / columns
                coords.append([(a, along[i]), (b, along[i]), (b, along[i + 1]), (a, along[i + 1])])
        for cap in range(2 if ends else 0):
            for j in range(m):
                g = [(0.5, 0.5)] + [(0.5 + 0.42 * math.cos(2 * math.pi * k / m), 0.5 + 0.42 * math.sin(2 * math.pi * k / m) * 0.2) for k in ((j + 1, j) if cap == 0 else (j, j + 1))]
                coords.append(g)
        flipped = outward(p, f, centre) is not f
        for face, c in zip(f, coords):
            if flipped:
                face, c = face[::-1], c[::-1]
            c = [(v, u) if turn else (u, v) for u, v in c]
            c = [(x0 + (x1 - x0) * u, y0 + (y1 - y0) * v) for u, v in c]
            for k in range(1, len(face) - 1):
                self.tris.append([face[0] + self.count, face[k] + self.count, face[k + 1] + self.count])
                self.uv.append([c[0], c[k], c[k + 1]])
        self.points.append(p)
        self.joints += [joint] * len(p)
        self.count += len(p)
        return self

    def disc(self, grid: np.ndarray, middle, x, y, reach: float, cell, joint: str, facing):
        """A domed round face, drawn flat on its cell."""
        n, m, _ = grid.shape
        p = np.concatenate([grid.reshape(-1, 3), [middle]])
        f = [[i * m + j, i * m + (j + 1) % m, (i + 1) * m + (j + 1) % m, (i + 1) * m + j] for i in range(n - 1) for j in range(m)]
        f += [[(n - 1) * m + j, (n - 1) * m + (j + 1) % m, n * m] for j in range(m)]
        x0, y0, x1, y1 = cell
        q = p - middle
        at = np.stack([(x0 + x1) / 2 + q @ x / reach * (x1 - x0) / 2, (y0 + y1) / 2 - q @ y / reach * (y1 - y0) / 2], 1)
        a, b, c = (p[f[0][k]] for k in range(3))
        flip = np.cross(b - a, c - a) @ facing < 0
        for face in f:
            face = face[::-1] if flip else face
            for k in range(1, len(face) - 1):
                self.tris.append([face[0] + self.count, face[k] + self.count, face[k + 1] + self.count])
                self.uv.append([tuple(at[face[0]]), tuple(at[face[k]]), tuple(at[face[k + 1]])])
        self.points.append(p)
        self.joints += [joint] * len(p)
        self.count += len(p)
        return self

    def rod(self, path, radius, cell, joint: str, sides: int = 6, closed: bool = False, flat: float = 1.0, turn: bool = False, slide=(0.0, 1.0)):
        path = np.asarray(path, float)
        p, _ = tube(path, radius, sides, closed, flat)
        rows = len(path) + (1 if closed else 0)
        return self.grid(p[: rows * sides].reshape(rows, sides, 3), cell, joint, ends=not closed, centre=None if not closed else None, turn=turn, slide=slide)

    def box(self, centre, size, cell, joint: str, tilt: float = 0.0):
        c, s = np.asarray(centre, float), np.asarray(size, float) / 2
        a = math.radians(tilt)
        r = np.array([[1, 0, 0], [0, math.cos(a), -math.sin(a)], [0, math.sin(a), math.cos(a)]])
        x0, y0, x1, y1 = cell
        for axis in range(3):
            for sign in (-1, 1):
                if axis == 1 and sign < 0:
                    continue  # it stands on something
                u, v = np.eye(3)[(axis + 1) % 3], np.eye(3)[(axis + 2) % 3]
                q = [np.eye(3)[axis] * sign * s[axis] + (u * i + v * j) * s for i, j in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
                q = q if sign > 0 else q[::-1]
                self.points.append(np.array([c + r @ k for k in q]))
                g = [(x0, y0), (x1, y0), (x1, y1), (x0, y1)]
                for t in ((0, 1, 2), (0, 2, 3)):
                    self.tris.append([i + self.count for i in t])
                    self.uv.append([g[i] for i in t])
                self.joints += [joint] * 4
                self.count += 4
        return self

    def light(self, size: int) -> dict:
        p, t = np.concatenate(self.points), np.array(self.tris)
        w = np.zeros((len(p), len(JOINT_NAMES)))
        for i, joint in enumerate(self.joints):
            for name, share in ({joint: 1.0} if isinstance(joint, str) else joint).items():
                w[i, INDEX[name]] = share
        uv = np.array(self.uv, float) / size
        uv[..., 1] = 1 - uv[..., 1]
        q = skin(p, w, FIT)
        return {"p": q, "t": t, "uv": uv, "w": w, "n": facets(q, t)}


def facets(p: np.ndarray, t: np.ndarray, angle: float = 48.0) -> np.ndarray:
    """Per-corner normals: smooth over gentle bends, sharp over edges beyond `angle` degrees. Shape (triangles, 3, 3)."""
    n = np.cross(p[t[:, 1]] - p[t[:, 0]], p[t[:, 2]] - p[t[:, 0]])
    unit = n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-15)
    key = {}
    for i, tri in enumerate(t.tolist()):
        for v in tri:
            key.setdefault(tuple(np.round(p[v], 5)), []).append(i)
    limit = math.cos(math.radians(angle))
    out = np.zeros((len(t), 3, 3))
    for i, tri in enumerate(t.tolist()):
        for k, v in enumerate(tri):
            near = [j for j in key[tuple(np.round(p[v], 5))] if unit[j] @ unit[i] > limit]
            s = n[near].sum(0)
            out[i, k] = s / max(np.linalg.norm(s), 1e-15)
    return out


def skis(bits: Bits, cells: dict, lacquer: str, detail: int = 0) -> None:
    """A pair of 1950s wooden skis on the rig's ski joints: lacquered hickory, steel edges, cable bindings."""
    from skier_motion import SKI_PROFILE  # the clips keep this outline on the snow

    zs, half, mid = (np.array(c) for c in zip(*SKI_PROFILE))
    stations = [np.array([-0.91, -0.86, -0.51, 0.0, 0.48, 0.77, 0.86, 0.92, 0.965, 1.01]),
                np.array([-0.91, -0.86, -0.51, 0.0, 0.48, 0.77, 0.88, 0.95, 1.01]), np.array([-0.91, -0.51, 0.48, 0.88, 1.01])][detail]
    for side, s in (("Left", 1), ("Right", -1)):
        x = JOINTS[side + "Ski"][1][0]
        w = np.interp(stations, zs, half)
        w = np.where(stations > 0.94, np.minimum(w, 0.037 * np.sqrt(np.maximum(1.012 - stations, 0) / 0.072) + 0.004), w)
        y = np.interp(stations, zs, mid) - 0.0095
        # Thick under the boot, thin at the ends.
        thick = 0.0085 + 0.0135 * np.exp(-((stations / 0.42) ** 2))
        lean = np.gradient(y, stations)
        ridge = 0.0022 * np.exp(-((stations / 0.62) ** 2))
        def ring(profile):  # noqa: E306
            return np.array([[[x + u * ww, yy + v * tt + extra * r, z - (v * tt) * l] for u, v, extra in profile] for z, ww, yy, tt, l, r in zip(stations, w, y, thick, lean, ridge)])
        top = ring([(-1.0, 0.72, 0), (-0.86, 1.0, 0), (0.86, 1.0, 0), (1.0, 0.72, 0)])
        bits.grid(top, cells[lacquer], side + "Ski", around=False, centre=(x, -5, 0), slide=(1, 0))
        base = ring([(1.0, 0.72, 0), (1.0, 0.0, 0), (-1.0, 0.0, 0), (-1.0, 0.72, 0)])
        bits.grid(base, cells["base"], side + "Ski", around=False, centre=(x, 5, 0), slide=(1, 0))
        ends = np.concatenate([top[:, ::-1], base[:, ::-1][:, 1:-1]], 1)  # sawn ends: on the shoulder one looks at them
        for i in (0, -1):
            bits.disc(ends[None, i], ends[i].mean(0), np.array([1.0, 0, 0]), np.array([0, 1.0, 0]), 0.045, cells[lacquer], side + "Ski", np.array([0, 0, -1.0 if i == 0 else 1.0]))
        up = float(np.interp(0.13, stations, y + thick))
        steel, leather = cells["steel"], cells["strap"]
        if detail < 2:
            bits.box((x, up + 0.0012, 0.045), (0.066, 0.0030, 0.23), cells["plate"], side + "Ski")
            for e in (-1, 1):  # toe irons that grip the sole's edge
                bits.box((x + e * 0.0520, up + 0.013, 0.118), (0.0030, 0.026, 0.060), steel, side + "Ski")
                bits.box((x + e * 0.0450, up + 0.0265, 0.118), (0.016, 0.0026, 0.050), steel, side + "Ski")
            front = float(np.interp(0.30, stations, y + thick))
            bits.box((x, front + 0.005, 0.300), (0.030, 0.010, 0.040), steel, side + "Ski")
            bits.box((x, front + 0.013, 0.335), (0.011, 0.0045, 0.075), steel, side + "Ski", tilt=-6)
            # The cable: from the front throw past the hooks and round the heel.
            loop = [(0.012, front + 0.010, 0.290), (0.050, up + 0.010, 0.170), (0.053, up + 0.008, 0.050), (0.0505, up + 0.011, -0.030), (0.038, up + 0.022, -0.062), (0.0, up + 0.026, -0.078)]
            path = [(x + a, b, c) for a, b, c in loop] + [(x - a, b, c) for a, b, c in reversed(loop[:-1])]
            bits.rod(path, 0.0026, steel, side + "Ski", sides=4 if detail == 0 else 3)


def poles(bits: Bits, cells: dict, detail: int = 0) -> None:
    """Bamboo poles with leather grips and big cane baskets, held in the gloves: their joint sits inside the fist."""
    sides = (6, 4, 3)[detail]
    for side, s in (("Left", 1), ("Right", -1)):
        o = np.array(JOINTS[side + "Pole"][1])
        d = people.SHAFT / np.linalg.norm(people.SHAFT)
        joint = side + "Pole"
        at = lambda k: o + d * k  # noqa: B023,E731
        bits.rod([at(-1.010), at(-0.955), at(-0.950)], (0.0012, 0.0055, 0.0070), cells["steel"], joint, sides=5 if detail == 0 else 3)
        bits.rod([at(-0.955), at(-0.055)], (0.0070, 0.0092), cells["bamboo"], joint, sides=sides)
        grip = [(-0.070, 0.0140), (-0.020, 0.0145), (0.040, 0.0150), (0.058, 0.0180), (0.068, 0.0120)]
        grip = grip if detail == 0 else grip[::2]
        bits.rod([at(k) for k, _ in grip], [r for _, r in grip], cells["grip"], joint, sides=sides)
        # The basket: a cane ring on crossed thongs.
        x = np.cross(d, [1.0, 0, 0])
        x /= np.linalg.norm(x)
        z = np.cross(d, x)
        c = at(-0.880)
        m = (12, 8, 5)[detail]
        a = 2 * math.pi * np.arange(m) / m
        ring = c + 0.066 * (np.cos(a)[:, None] * x + np.sin(a)[:, None] * z)
        bits.rod(ring, 0.0048 if detail < 2 else 0.006, cells["cane"], joint, sides=3, closed=True)
        if detail < 2:
            for k in range(2):
                e = math.cos(k * math.pi / 2 + 0.4) * x + math.sin(k * math.pi / 2 + 0.4) * z
                f = np.cross(d, e)
                row = lambda t, h: np.array([c + e * t + f * 0.0045 + d * h, c + e * t - f * 0.0045 + d * h])  # noqa: B023,E731
                for lift in (0.0012, -0.0012):
                    g = np.array([row(-0.066, lift), row(-0.012, lift + 0.010), row(0.012, lift + 0.010), row(0.066, lift)])
                    bits.grid(g, cells["strap"], joint, around=False, centre=c - d * np.sign(lift) * 3)
            # The strap: a loop of hide from the top of the grip round the wrist, drawn down over the mitten's cuff.
            wrist, arm = np.array(JOINTS[side + "Hand"][1]), np.array(JOINTS[side + "ForeArm"][1])
            up = (arm - wrist) / np.linalg.norm(arm - wrist)
            q = wrist + up * 0.004
            e = np.cross(up, [0, 0, 1.0])
            e /= np.linalg.norm(e)
            g = np.cross(up, e)
            n = 12 if detail == 0 else 8
            v = 2 * math.pi * np.arange(n) / n
            sag = up * (0.006 * np.cos(v - 0.6))[:, None]
            ring = q + e * (np.cos(v) * 0.0362)[:, None] + g * (np.sin(v) * 0.0348)[:, None] + sag
            bits.grid(np.array([ring - up * 0.0065, ring + (ring - q) * 0.03, ring + up * 0.0065]), cells["strap"], {side + "Hand": 0.35, side + "ForeArm": 0.65}, centre=q)
            nearest = ring[np.argmin(np.linalg.norm(ring - at(0.060), axis=1))]
            bits.rod([at(0.058), (at(0.058) + nearest) / 2 + d * 0.008, nearest], 0.0048, cells["strap"], joint, sides=3, flat=0.45)
