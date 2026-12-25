"""The day skiers of the 1950s (#1748), one recipe each: a person, clothes and colours. Runs inside Blender."""

from __future__ import annotations

import hashlib
import math
import os
from dataclasses import replace
from functools import partial
from pathlib import Path

import numpy as np

import kestrel_people_bake as bake
import kestrel_people_body as people
import kestrel_people_cloth as cloth
import kestrel_people_hair as strands
import kestrel_people_paint as paint
import kestrel_people_wear as wear
from kestrel_people import CELLS, FINE, SIZE, Figurine, Part, front_back, head_panels, jacket_panels, legs, quarters, sides
from kestrel_people_body import INDEX, JOINT_NAMES
from kestrel_people_paint import srgb, step

DRAPED = people.CACHE / "draped"


def draped(make, model, *args, **kw) -> wear.Garment:
    """A garment from the cloth solver, kept on disk: the same cut on the same body is only draped once.

    The key covers everything the result depends on: the cut, the solver's module, the body and the clothes below."""
    code = Path(wear.__file__).read_text(encoding="utf-8")
    cut = "".join(code[code.index("def " + name) :].split("\n\n\ndef ")[0] for name in (make.__name__, "push_out", "over_the_lap", "_finish"))
    cut += Path(cloth.__file__).read_text(encoding="utf-8")
    plain = [a for a in args]
    text = repr((make.__name__, cut, model.person, plain, sorted((k, v) for k, v in kw.items() if k != "under")))
    below = b"".join(np.round(p, 4).tobytes() for p, _ in kw.get("under", []))
    key = hashlib.sha256(text.encode() + np.round(model.rest.bind, 4).tobytes() + below).hexdigest()[:20]
    file = DRAPED / f"{make.__name__}-{key}.npz"
    if file.is_file():
        d = np.load(file)
        faces = [f[f >= 0].tolist() for f in d["faces"]]
        return wear.Garment(d["points"], faces, d["weights"], d["bind"])
    g = make(model, *args, **kw)
    wide = max(len(f) for f in g.faces)
    file.parent.mkdir(parents=True, exist_ok=True)
    np.savez_compressed(file, points=g.points, faces=np.array([f + [-1] * (wide - len(f)) for f in g.faces]), weights=g.weights, bind=g.bind)
    return g


def collar_sides(c, n, part):
    """A folded collar's outer side, and what faces the neck or lies below. Told by where it looks to, not by whether it looks up:
    a steep fall would change sides in patches, and patches are reduced apart and tear."""
    out = c * [1, 0, 1] - [0, 0, 0.004]
    out /= np.linalg.norm(out, axis=1, keepdims=True)
    return np.where((n * (out + [0, 0.8, 0])).sum(1) > 0.0, 0, 1)


def hat_panels(skull):
    """A hat's crown in quarters, its brim from above and from below."""
    crown = quarters(skull.centre, skull.up)

    def of(c, n, part):
        q = c - skull.centre
        high = q @ skull.up
        out = np.linalg.norm(q - high[:, None] * skull.up, axis=1)
        flat = (high < 0.014) & (np.abs(n @ skull.up) > 0.5) & (out > 0.075)
        return np.where(flat, np.where(n @ skull.up > 0, 4, 5), crown(c, n, part))

    return of


def crotch(b):
    """Fine triangles where the legs part."""
    return 0.80 * np.exp(-((np.hypot(b[:, 0], np.minimum(b[:, 1] - 0.76, 0) * 0.6) / 0.045) ** 2)) * (b[:, 1] < 0.90)


def armpits(b):
    """Fine triangles under the arms, where cloth gathers, and over the shoulders, whose outline shows."""
    under = 0.62 * np.exp(-((np.linalg.norm((np.abs(b[:, [0]]) - 0.155, b[:, [1]] - 1.30, b[:, [2]] * 0.6), axis=0)[:, 0] / 0.070) ** 2))
    return np.maximum(under, 0.45 * np.exp(-((np.linalg.norm((np.abs(b[:, [0]]) - 0.170, b[:, [1]] - 1.43, b[:, [2]] * 0.5), axis=0)[:, 0] / 0.075) ** 2)))


# --- what painters need to know about round things ---------------------------------------------------------------------
def around_head(tilt=13.0, radius=0.095):
    def of(tx, part, figure):
        s = wear.Skull(figure.model, tilt=tilt)
        q = tx.bind - s.centre
        a = np.arctan2(q @ s.ahead, q[:, 0])
        high = np.arctan2(q @ s.up, np.hypot(q @ s.ahead, q[:, 0]))
        return {"turn_m": a * radius, "rise_m": np.where(part.name == "crown", high * radius * 1.1, q @ s.up)}

    return of


def around(joint_x, joint_z, radius):
    def of(tx, part, figure):
        return {"turn_m": np.arctan2(tx.bind[:, 2] - joint_z, tx.bind[:, 0] - joint_x) * radius}

    return of


def wrist(tx, part, figure):
    """The angle round the forearm, 0 where a cuff buttons: on the outer side of the wrist."""
    side = np.sign(tx.bind[:, 0])
    q = tx.bind - np.stack([side * 0.252, tx.bind[:, 1], np.zeros(len(side))], 1)
    return {"wrist_turn": np.abs(np.arctan2(q[:, 2] + 0.4 * np.abs(q[:, 0]), q[:, 0] * side))}


def crest(tx, part, figure):
    """Where hide is rubbed (ridges, +) and where dirt stays (creases, -)."""
    g = part.garment
    t = g.tris
    e = wear.edges_of(t)
    mean = wear.smooth_field(g.bind, e, 3)
    n = wear.normals(g.bind, t)
    c = ((g.bind - mean) * n).sum(1) / 0.0009
    (c,), _ = bake.carry(tx.fields["surface"], g.points, t, c)
    return {"crest": np.clip(c, -1, 1)}


def _png(path: Path) -> np.ndarray:
    """An 8-bit picture through Blender's own reader: rows from the top, values 0..1 as stored."""
    import bpy

    image = bpy.data.images.load(str(path), check_existing=False)
    image.colorspace_settings.name = "Non-Color"
    w, h = image.size
    a = np.empty(w * h * 4, np.float32)
    image.pixels.foreach_get(a)
    bpy.data.images.remove(image)
    return a.reshape(h, w, 4)[::-1].astype(float)


def face_fields(tx, part, figure):
    """Skin photograph, lips, lashes and brows for each texel of the head."""
    from mathutils.bvhtree import BVHTree

    model = figure.model
    mesh, person = model.rest.mesh, model.person
    body = mesh.parts["body"]
    quads = mesh.quads[body]
    tri = np.concatenate([quads[:, [0, 1, 2]], quads[:, [0, 2, 3]]])
    uv = np.concatenate([mesh.uv[body][:, [0, 1, 2]], mesh.uv[body][:, [0, 2, 3]]])
    good = tri[:, 2] != tri[:, 1]
    tri, uv = tri[good], uv[good]
    head = mesh.points[tri].mean(1)[:, 1] > 1.42
    tri, uv = tri[head], uv[head]
    hair = tx.fields["hair"]
    p = tx.bind - tx.fields["bind_normal"] * (hair * part.hair)[:, None]
    tree = BVHTree.FromPolygons(mesh.points.tolist(), tri.tolist())
    face, where = np.empty(len(p), int), np.empty((len(p), 3))
    for i, q in enumerate(p.tolist()):
        a, _, f, _ = tree.find_nearest(q)
        face[i], where[i] = f, a
    k = bake.barycentric(where, mesh.points, tri[face])
    at = np.einsum("ij,ijk->ik", k, uv[face])
    skin = paint.sample(_png(people._src("pack/skins/" + person.skin))[..., :3], at)
    marks = face_marks(model)
    figure.look["marks"] = marks
    for look in getattr(figure, "looks", {}).values():
        look["marks"] = marks
    x, y, z = tx.bind.T
    lin = paint.decode(skin)
    redder = lin[:, 0] / np.maximum(lin[:, 1], 1e-3)
    near = paint.ridge(np.hypot(x * 0.55, y - marks["mouth"]), 0.0145) * step(0.07, 0.09, z)
    usual = np.median(redder[(np.hypot(x, y - marks["mouth"]) < 0.05) & (near < 0.05)])
    lips = np.clip(near * 1.8, 0, 1) * step(usual * 1.16, usual * 1.42, redder)
    # Where the lips meet, and how high they are there. The photograph shows the inner edge of the lips in the colour of the skin.
    seam = model.seam
    middle, half = (seam[0, 0] + seam[-1, 0]) / 2, (seam[-1, 0] - seam[0, 0]) / 2
    off = y - np.interp(x, seam[:, 0], seam[:, 1])
    slim = np.clip(1 - ((x - middle) / half) ** 2, 0, 1) ** 0.8 * step(0.05, 0.07, z)
    full = getattr(figure, "lips", 0.55)
    up, down = (0.0010 + 0.0072 * full * slim) * (1 - 0.16 * np.exp(-((x / 0.0030) ** 2))), 0.0010 + 0.0092 * full * slim
    lips = np.maximum(lips, np.where(off > 0, step(up + 0.0018, up - 0.0016, off), step(down + 0.0024, down - 0.0020, -off)) * step(0.05, 0.45, slim))
    out = {"skin": skin, "lips": lips, "seam": np.exp(-((off / 0.0009) ** 2)) * step(0.0, 0.25, slim), "shade": np.exp(-((off / 0.0030) ** 2)) * step(0.05, 0.5, slim)}
    lash = np.zeros(len(p))
    for side in ("l", "r"):
        for k in ("1", "2"):
            q = mesh.quads[mesh.parts[f"{side}-eyelashes-{k}"]]
            t = BVHTree.FromPolygons(mesh.points.tolist(), q.tolist())
            box = np.nonzero((np.abs(y - marks["eye"]) < 0.02) & (z > 0.05) & (x * (1 if side == "l" else -1) > 0))[0]
            for i in box:
                d = t.find_nearest(tx.bind[i].tolist(), 0.004)[3]
                if d is not None:
                    lash[i] = max(lash[i], math.exp(-((d / (0.0013 if k == "2" else 0.0008)) ** 2)) * (1.0 if k == "2" else 0.32))
    out["lash"] = lash
    return out


def face_marks(model) -> dict:
    mesh = model.rest.mesh
    middle = lambda part: mesh.points[np.unique(mesh.quads[mesh.parts[part]])].mean(0)  # noqa: E731
    r = model.rest
    front = (np.abs(r.bind[:, 0]) < 0.012) & (r.bind[:, 1] > middle("l-eye")[1] - 0.06) & (r.bind[:, 1] < middle("l-eye")[1] - 0.012)
    nose = r.bind[front][np.argmax(r.bind[front][:, 2])]
    eye = float(middle("l-eye")[1])
    mouth = float((middle("upper-teeth")[1] + middle("lower-teeth")[1]) / 2)
    # Where the lips meet: the deepest points of the face between nose and chin, from the middle to the corners.
    lip = []
    for at in np.linspace(0.0, 0.018, 7):
        near = (np.abs(np.abs(r.bind[:, 0]) - at) < 0.0035) & (np.abs(r.bind[:, 1] - mouth) < 0.012) & (r.bind[:, 2] > 0.075)
        q = r.bind[near]
        inner = q[q[:, 2] < np.quantile(q[:, 2], 0.5)] if len(q) > 4 else q
        lip.append((at, float(np.median(inner[:, 1])) if len(inner) else mouth))
    lip = np.array(lip)
    curve, line = np.polyfit(lip[:, 0] ** 2, lip[:, 1], 1)
    return {"eye": eye, "eye_x": float(abs(middle("l-eye")[0])), "nose": float(nose[1]), "mouth": mouth, "cheek": eye - 0.030, "nose_z": float(nose[2]), "lip_line": float(line), "lip_curve": float(np.clip(curve, -8, 12)), "lip_wide": 0.0195}


# --- shared parts -----------------------------------------------------------------------------------------------------
def above(height: float):
    """What a roll collar leaves to be seen of the neck. Below its edge the light meshes of neck and wool would cut through each other."""
    return lambda c: c[:, 1] > height - 0.014 * c[:, 2] / np.maximum(np.hypot(c[:, 0], c[:, 2]), 1e-6)


def dress_head(f: Figurine, hair: float = 0.006, counts=(1760, 740, 350), tuck: float = 1.0, under: list | None = None, collar=None, cap=None) -> None:
    """Head, neck and eyes. `collar(centres)` says which faces a high collar leaves to be seen."""
    h = wear.head(f.model, hair, tuck=tuck, under=under, cap=cap)
    if collar is not None:
        h["face"] = wear.trimmed(h["face"], collar)
    marks = face_marks(f.model)
    face = h["face"]
    b = face.bind
    keep = np.zeros(len(b))
    for side in (-1, 1):
        keep = np.maximum(keep, np.exp(-(np.hypot(b[:, 0] - side * 0.031, (b[:, 1] - marks["eye"]) * 1.3) / 0.021) ** 4) * (b[:, 2] > 0.05))
    keep = np.maximum(keep, 0.9 * np.exp(-(np.hypot(b[:, 0], b[:, 1] - marks["nose"]) / 0.020) ** 4) * (b[:, 2] > 0.08))
    keep = np.maximum(keep, 0.9 * np.exp(-(np.hypot(b[:, 0] * 0.6, b[:, 1] - marks["mouth"]) / 0.017) ** 4) * (b[:, 2] > 0.07))
    keep = np.maximum(keep, 0.45 * (np.abs(b[:, 0]) < 0.075) * (b[:, 2] > 0.05))
    ear = (np.abs(b[:, 0]) > 0.070) & (np.abs(b[:, 1] - marks["eye"] + 0.004) < 0.042) & (b[:, 2] < 0.035) & (b[:, 2] > -0.045)
    keep = np.maximum(keep, 0.95 * ear)
    lids = np.max([np.exp(-(np.hypot(b[:, 0] - side * marks["eye_x"], (b[:, 1] - marks["eye"]) * 1.5) / 0.0195) ** 8) for side in (-1, 1)], 0) * (b[:, 2] > 0.05)
    part = Part("face", "Head", face, counts, head_panels, paint.skin_and_hair, share={0: 1.0, 1: 0.42, 2: 0.42}, keep=np.maximum(keep * 0.85, 0.985 * lids), fields=face_fields, reach=0.0045)  # shorter than a lip is thick: from further out, the skin above the lip is found between the lips
    part.hair = hair
    f.add(part)
    for side in ("leye", "reye"):
        f.add(Part(side, "Head", h[side], (40, 14, 8), lambda c, n, p: np.zeros(len(c), int), paint.eyeball, share={0: 1.3}, reach=0.006))


def _triangles(mesh: tuple) -> int:
    return sum(len(q) - 2 for q in mesh[1])


def knitted(f: Figurine, **cut) -> wear.Cap:
    """Adds a knitted cap. Dress the head with it afterwards, and hang the goggles on it."""
    cap = wear.knit_cap(f.model, **cut)
    s = cap.skull
    ways = quarters(s.centre, s.up)
    f.add(Part("crown", "Outfit", cap.parts["crown"], (_triangles(cap.light["crown"]), 150, 54), ways, paint.knit_crown, fields=around_head(), drawn=cap.light["crown"], crisp=None))
    f.add(Part("band", "Outfit", cap.parts["band"], (_triangles(cap.light["band"]), 90, 36), ways, paint.knit_band, fields=around_head(), drawn=cap.light["band"]))
    if "pompom" in cap.parts:
        f.add(Part("pompom", "Outfit", cap.parts["pompom"], (_triangles(cap.light["pompom"]), 64, 20), lambda c, n, p: (n @ s.up < 0).astype(int), paint.pompom, share={0: 1.5, 1: 1.0}, drawn=cap.light["pompom"], crisp=None))
    return cap


_GEAR: dict[str, Figurine] = {}

KITS = {
    # What several outfits wear on feet and hands. Every kit is one more shared sheet of 1 MiB, however many wear it.
    "": dict(boot=srgb("#4a2a18"), scuff=srgb("#7d5a3e"), lace=srgb("#b7a07a"), sock=srgb("#c9c2b2"), ring=srgb("#8f3a32"), glove=srgb("#4e3320"), cuff=srgb("#4a4238")),
    "Wool": dict(boot=srgb("#241d1a"), scuff=srgb("#5a4c42"), lace=srgb("#8a2f28"), sock=srgb("#77766c"), ring=srgb("#d8d0bd"), glove=srgb("#7a7468"), cuff=srgb("#5c574d"), dash=srgb("#e0d8c4")),
    "Sixties": dict(boot=srgb("#17181b"), scuff=srgb("#4a4a4c"), lace=srgb("#d9d5ca"), sock=srgb("#d9d5ca"), ring=srgb("#26282c"), glove=srgb("#1f1d1d"), cuff=srgb("#1f1d1d"), piping=srgb("#a62a26")),
}


def gear_set(kit: str = "") -> Figurine:
    """Boots, socks and gloves of a kit laid out on its gear sheet, once: everyone in the same kit shares its maps."""
    if kit not in _GEAR:
        f = Figurine("Gear" + kit, people.Person("Gear", 1.0, muscle=0.55), KITS[kit])
        boot = wear.boot(f.model)
        bottom = lambda c, n, p: np.where(n[:, 1] < -0.6, 0, np.where(n[:, 1] > 0.75, 1, 2 + (c[:, 0] < 0.105)))  # noqa: E731
        f.add(Part("boot", "Gear", boot["upper"], (196, 104, 56), sides, paint.boot_upper, mirror=True, reach=0.012, subdivide=0))
        f.add(Part("sole", "Gear", boot["sole"], (92, 48, 28), bottom, paint.boot_sole, mirror=True, share={0: 0.35, 1: 0.25}, reach=0.006, subdivide=0))
        f.add(Part("sock", "Gear", boot["sock"], (72, 36, 20), front_back, paint.sock, mirror=True, reach=0.012, fields=around(0.102, -0.012, 0.052), subdivide=0))
        f.add(Part("strap", "Gear", wear.boot_strap(f.model, boot["upper"]), (64, 32, 14), sides, paint.ankle_strap, mirror=True, reach=0.008, subdivide=0))
        f.add(Part("cuff", "Gear", wear.wrist_cuff(f.model), (56, 30, 16), front_back, paint.hand_cuff, mirror=True, reach=0.006, subdivide=0))
        if kit == "Sixties":  # leather gloves with fingers
            f.add(Part("glove", "Gear", wear.glove(f.model), (430, 150, 64), hand_sides(f.model), paint.leather_glove, mirror=True, reach=0.008, fields=crest))
        else:
            f.add(Part("glove", "Gear", wear.mitten(f.model), (350, 130, 60), hand_sides(f.model), paint.knitted_mitten if kit == "Wool" else paint.leather_glove, mirror=True, reach=0.010, fields=crest))
        f.lay("Gear")
        _GEAR[kit] = f
    return _GEAR[kit]


def gear(f: Figurine, lacquer: str = "hickory", goggles: bool = True, tilt: float = 13.0, kit: str = "", cap=None) -> None:
    """Dresses a skier's feet and hands from a shared kit, and adds skis, poles and goggles on the cap."""
    f.shared, f.kit = gear_set(kit).parts, kit
    hand = f.model.person.build["hand"] / people.Person("Gear", 1.0).build["hand"]
    if hand < 0.99:  # a smaller size: gloves shrink towards the pole, boots towards the plate they stand on
        pole, plate = np.array(people.JOINTS["LeftPole"][1]), np.array([0.1, 0.0225, 0.0])
        f.fitted = {"glove": (pole, hand), "cuff": (pole, hand), **{n: (plate, np.array([0.92, 1.0, 0.94])) for n in ("boot", "sole", "strap", "sock")}}  # narrower, not lower
    for k in range(3):
        wear.skis(f.bits[k], CELLS, lacquer, k)
        wear.poles(f.bits[k], CELLS, k)
        if goggles:
            wear.goggles(f.model, f.bits[k], CELLS, k, tilt=tilt, height=cap.low + 0.035, over=cap.parts["band"])


def hand_sides(model):
    """Back of the hand and palm, by the sheet the body itself uses for them."""
    from mathutils.bvhtree import BVHTree

    mesh = model.rest.mesh
    body = mesh.parts["body"]
    q = mesh.quads[body]
    hand = (mesh.points[q].mean(1)[:, 1] < 0.96) & (mesh.points[q].mean(1)[:, 0] > 0.18)
    q, uv = q[hand], mesh.uv[body][hand]
    group = np.arange(len(q))
    seen = {}

    def root(i):
        while group[i] != i:
            group[i] = group[group[i]]
            i = group[i]
        return i

    for i, (f, u) in enumerate(zip(q.tolist(), np.round(uv, 5).tolist())):
        for v, w in zip(f, u):
            k = (v, tuple(w))
            if k in seen:
                group[root(i)] = root(seen[k])
            seen[k] = i
    roots = np.array([root(i) for i in range(len(q))])
    kinds = {r: j for j, r in enumerate(sorted(set(roots.tolist()), key=lambda r: -(roots == r).sum()))}
    tree = BVHTree.FromPolygons(mesh.points.tolist(), q.tolist())
    return lambda c, n, part: np.array([min(kinds[roots[tree.find_nearest(p)[2]]], 3) for p in c.tolist()])


def gear_cells(colors, normal, orm, covered) -> None:
    """Paints the gear sheet's ready strips: lacquered hickory, bamboo, steel, hide, cane, glass."""
    k = FINE // SIZE
    metre = 520.0 * k  # texels a metre, near enough for grain and wear

    def cell(name, coat):
        x0, y0, x1, y1 = (v * k for v in CELLS[name])
        gy, gx = np.mgrid[y0:y1, x0:x1]
        u, v = (gx.ravel() - x0 + 0.5) / (x1 - x0), (gy.ravel() - y0 + 0.5) / (y1 - y0)
        c = np.stack([(gx.ravel() - x0) / metre, (gy.ravel() - y0) / metre], 1)
        color, rough, metal, height = coat(u, v, c)
        shape = (y1 - y0, x1 - x0)
        h = np.broadcast_to(height, len(u)).reshape(shape)
        dx = np.gradient(h, axis=1) * metre
        dy = np.gradient(h, axis=0) * metre
        n = np.stack([-dx, dy, np.ones(shape)], -1)
        pad = 3 * k
        ys, xs = slice(max(y0 - pad, 0), y1 + pad), slice(max(x0 - pad, 0), x1 + pad)
        grow = lambda a: np.pad(a, ((y0 - ys.start, pad), (x0 - xs.start, pad)) + ((0, 0),) * (a.ndim - 2), mode="edge")  # noqa: E731
        for picture in colors.values():
            picture[ys, xs] = grow(np.clip(np.broadcast_to(color, (len(u), 3)), 0.0015, 0.92).reshape(*shape, 3))
        normal[ys, xs] = grow(n / np.linalg.norm(n, axis=-1, keepdims=True))
        packed = np.stack([np.ones(len(u)), np.broadcast_to(rough, len(u)), np.broadcast_to(metal, len(u))], 1)
        orm[ys, xs] = grow(packed.reshape(*shape, 3))
        covered[ys, xs] = True

    def ski(base, dark, line, seed, clear):
        def coat(u, v, c):
            # V runs from tip (0) to tail (1): 1.92 m of ski on one strip.
            z = v * 1.92
            g = np.stack([u * 0.085, z * 0.05], 1)
            wood = paint.noise(g, 0.0040, seed) * 0.6 + paint.noise(g, 0.0095, seed + 1) * 0.5
            color = base + (dark - base) * np.clip(0.5 + 0.5 * wood, 0, 1)[:, None] * clear
            color = color * (1 + 0.10 * paint.noise(np.stack([u * 0.085, z * 0.3], 1), 0.02, seed + 2))[:, None]
            stripe = (paint.ridge(np.abs(u - 0.5) - 0.17, 0.018) * step(0.06, 0.075, v) * step(0.50, 0.485, v))[:, None]
            color = color * (1 - stripe) + line * stripe
            band = (paint.ridge(v - 0.105, 0.0016) + paint.ridge(v - 0.112, 0.0010))[:, None]
            color = color * (1 - band) + line * band
            groove = paint.ridge(np.abs(u - 0.5) - 0.115, 0.022)
            # Knocks and scratches: bare wood at the edges, on the shovel and where the boots stand.
            worn = np.clip(1.5 * np.maximum(paint.ridge(u, 0.045), paint.ridge(1 - u, 0.045)) + 0.8 * paint.ridge(v - 0.47, 0.05) * 0.6 + 0.35, 0, 1.6)
            chip = step(0.62, 0.80, worn * (0.5 + 0.5 * paint.grain(np.stack([u * 0.085, z * 0.22], 1), 0.0055, seed + 3)))
            scratch = step(0.80, 0.94, paint.noise(np.stack([u * 0.085 + z * 0.012, z * 0.045], 1), 0.0016, seed + 4)) * 0.5
            wear_ = np.clip(chip + scratch, 0, 1)[:, None]
            bare = srgb("#8f7450") * (0.9 + 0.3 * wood)[:, None]
            color = color * (1 - 0.8 * wear_) + bare * 0.8 * wear_
            snow = step(0.55, 0.85, paint.grain(np.stack([u * 0.085, z], 1), 0.030, seed + 5) + 0.25 * paint.ridge(v - 0.47, 0.10))[:, None]
            color = color * (1 - 0.65 * snow) + srgb("#e6ebf2") * 0.65 * snow
            return color, 0.46 + 0.25 * wear_[:, 0] + 0.28 * snow[:, 0], 0.0, 0.00008 * wood - 0.0009 * groove - 0.0002 * wear_[:, 0]

        return coat

    ivory = srgb("#d8caa2")
    cell("hickory", ski(srgb("#8a5a2f"), srgb("#5d3819"), srgb("#2b2018"), 101, 1.0))
    cell("red", ski(srgb("#8c1f1c"), srgb("#731714"), ivory, 111, 0.6))
    cell("blue", ski(srgb("#1f3a63"), srgb("#182e50"), ivory, 121, 0.6))
    cell("honey", ski(srgb("#b98a4c"), srgb("#94652f"), srgb("#6f1c1a"), 131, 1.0))

    def base(u, v, c):
        g = np.stack([u * 0.085, v * 0.10], 1)
        edge = np.maximum(step(0.16, 0.12, u), step(0.84, 0.88, u))
        wood = paint.noise(g, 0.004, 141)
        color = srgb("#3a2413") * (1 + 0.25 * wood)[:, None] * (1 - edge)[:, None] + srgb("#8d9092") * (edge * (1 + 0.2 * wood))[:, None]
        return color, 0.40 - 0.05 * edge, 0.9 * edge, -0.0008 * paint.ridge(u - 0.5, 0.06)

    cell("base", base)

    def bamboo(u, v, c):
        z = v * 0.90
        node = sum(paint.ridge(z - at, 0.0035) for at in np.arange(0.06, 0.95, 0.128))
        g = np.stack([u * 0.05, z * 0.06], 1)
        fibre = paint.noise(g, 0.0022, 151)
        color = srgb("#b8935a") * (1 + 0.12 * fibre + 0.12 * paint.noise(np.stack([u * 0.05, z], 1), 0.05, 152))[:, None]
        color = color * (1 - 0.45 * np.clip(node, 0, 1))[:, None]
        return color, 0.42, 0.0, 0.0011 * node

    cell("bamboo", bamboo)

    def steel(u, v, c):
        n = paint.grain(c, 0.006, 161)
        rust = step(0.35, 0.75, paint.grain(c, 0.009, 162))
        color = srgb("#9ea1a3") * (1 + 0.12 * n)[:, None] * (1 - 0.5 * rust)[:, None] + srgb("#6b3f22") * (0.5 * rust)[:, None]
        return color, 0.36 + 0.3 * rust, 0.95 - 0.6 * rust, 0.00004 * n

    cell("steel", steel)
    cell("plate", lambda u, v, c: (srgb("#3b3a38") * (1 + 0.15 * paint.grain(c, 0.006, 165))[:, None], 0.55, 0.6, 0.0004 * np.sin(v * 60)))
    cell("spring", lambda u, v, c: (srgb("#8f9294") * (0.55 + 0.45 * np.sin(v * 2 * np.pi * 14))[:, None] + 0.02, 0.35, 0.9, 0.0010 * np.sin(v * 2 * np.pi * 14)))

    def hide(tone, seed, stitched):
        def coat(u, v, c):
            h, t, r = paint.leather(np.stack([c[:, 0], c[:, 1], c[:, 0] * 0], 1), seed, 0.004)
            edge = np.maximum(paint.ridge(u, 0.07), paint.ridge(1 - u, 0.07))
            row = paint.ridge(np.abs(u - 0.5) - 0.33, 0.035) * step(0.2, 0.5, np.sin(v * 2 * np.pi * 15)) if stitched else 0 * u
            color = tone * (t * (1 + 0.35 * edge))[:, None] + 0.16 * row[:, None]
            return color, r + 0.05, 0.0, h + 0.0004 * row

        return coat

    cell("strap", hide(srgb("#5a3a22"), 171, True))
    cell("grip", hide(srgb("#3c2416"), 173, False))
    cell("pad", hide(srgb("#4a2c1b"), 175, False))
    cell("cane", lambda u, v, c: (srgb("#c0a068") * (0.72 + 0.32 * np.abs(np.sin(u * 2 * np.pi * 1.5 + v * 2 * np.pi * 9)))[:, None], 0.6, 0.0, 0.0008 * np.abs(np.sin(u * 2 * np.pi * 1.5 + v * 2 * np.pi * 9))))

    def glass(u, v, c):
        r = np.hypot(u - 0.5, v - 0.5) * 2
        sky = step(0.65, 0.30, v)
        color = srgb("#5b3a12") * (0.45 + 0.75 * sky)[:, None] + srgb("#b9c6d6") * (0.22 * sky * step(0.95, 0.5, r))[:, None]
        band = paint.ridge((u - 0.38) + (v - 0.35) * 0.8, 0.05) * step(0.8, 0.6, r)
        return color + 0.20 * band[:, None], 0.07, 0.0, 0 * u

    cell("glass", glass)
    cell("rim", lambda u, v, c: (srgb("#b4b2ab") * (1 + 0.15 * paint.grain(c, 0.005, 181))[:, None], 0.28, 0.95, 0.00003 * paint.grain(c, 0.004, 182)))
    cell("cord", lambda u, v, c: (srgb("#cfc3a2") * (0.62 + 0.42 * np.abs(np.sin(u * 2 * np.pi * 1.0 + v * 2 * np.pi * 14)))[:, None], 0.9, 0.0, 0.0006 * np.abs(np.sin(u * 2 * np.pi * 1.0 + v * 2 * np.pi * 14))))

    def horn(u, v, c):
        x, y = (u - 0.5) * 0.0192, (v - 0.5) * 0.0192
        r = np.hypot(x, y)
        holes = sum(paint.ridge(np.hypot(x - a, y - b), 0.0010) for a in (-0.0019, 0.0019) for b in (-0.0019, 0.0019))
        cloud = paint.noise(np.stack([x * 1.6, y * 0.7], 1), 0.0035, 191)
        color = srgb("#4b3323") + (srgb("#94703f") - srgb("#4b3323")) * np.clip(0.35 + 0.5 * cloud, 0, 1)[:, None]
        thread = paint.ridge(np.abs(x) - 0.0019, 0.0006) * step(0.0021, 0.0017, np.abs(y))
        color = color * (1 - 0.8 * np.clip(holes, 0, 1))[:, None] * (1 - thread)[:, None] + srgb("#b5a77e") * thread[:, None]
        return color, 0.30 + 0.4 * thread, 0.0, -0.0006 * holes + 0.0005 * paint.ridge(r - 0.0076, 0.0010) + 0.0003 * thread

    cell("horn", horn)
    cell("elastic", lambda u, v, c: (srgb("#26282b") * (0.8 + 0.35 * np.abs(np.sin(u * 2 * np.pi * 60)) + 0.5 * paint.ridge(v - 0.5, 0.10))[:, None], 0.85, 0.0, 0.0003 * np.abs(np.sin(u * 2 * np.pi * 60))))


# --- the outfits ------------------------------------------------------------------------------------------------------
def neck_axis(tx, part, figure):
    return {"turn_m": np.arctan2(tx.bind[:, 2] - 0.006, tx.bind[:, 0]) * 0.062}


def both(name: str, weight: float) -> tuple:
    """A morph target on both sides of the face: '#' stands for the side."""
    return tuple((name.replace("#", s), weight) for s in ("l", "r"))


# The jaw tapers from below the ears to the chin, and the eyes are open: a heavy jaw and slits for eyes make a shop-window dummy.
JAW = (("forehead/forehead-temple-decr", 0.65), ("chin/chin-bones-incr", 0.15), ("chin/chin-prominent-incr", 0.35), *both("cheek/#-cheek-inner-decr", 0.20))
EASE = (("expression/units/caucasian/mouth-corner-puller", 0.18), ("expression/units/caucasian/mouth-compression", 0.40), ("expression/units/caucasian/eye-left-slit", 0.15), ("expression/units/caucasian/eye-right-slit", 0.15))

GRIN = (("expression/units/caucasian/mouth-corner-puller", 0.42), ("expression/units/caucasian/mouth-compression", 0.42), ("expression/units/caucasian/eye-left-slit", 0.24), ("expression/units/caucasian/eye-right-slit", 0.24))  # a young man in a good mood

# Women: a face widest at the cheekbones that tapers to a small chin, a slim neck, a light smile that reaches the eyes. JAW and
# EASE are for men; on a woman they make a man's jaw and brow.
GRACE = (("chin/chin-width-decr", 0.55), ("chin/chin-bones-decr", 0.55), ("chin/chin-prominent-decr", 0.15), ("head/head-fat-decr", 0.35), ("neck/neck-scale-horiz-decr", 0.60), ("neck/neck-scale-depth-decr", 0.45),
         ("nose/nose-width1-decr", 0.35), ("nose/nose-nostrils-width-decr", 0.35), *both("cheek/#-cheek-bones-incr", 0.35), *both("eyes/#-eye-scale-incr", 0.25))
WARMTH = (("expression/units/caucasian/mouth-corner-puller", 0.24), ("expression/units/caucasian/mouth-compression", 0.42), ("expression/units/caucasian/eye-left-slit", 0.16), ("expression/units/caucasian/eye-right-slit", 0.16))

LODEN = {
    # name: jacket, cap, band, pompom, trousers
    "": ("#4d563b", "#8c2b26", "#d9cfb8", "#d9cfb8", "#252a35"),
    "Rust": ("#94492a", "#d8cdb4", "#2c3c55", "#2c3c55", "#33291f"),
    "Sand": ("#b09a70", "#2f4a39", "#cfc3a6", "#2f4a39", "#23262d"),
    "Gentian": ("#2d4c7c", "#c59a3c", "#e0d6bf", "#c59a3c", "#3f4145"),
    "Claret": ("#672230", "#59606a", "#c9c2b2", "#c9c2b2", "#1f2733"),
    "Ivory": ("#c9bea4", "#8f2f28", "#8f2f28", "#e3dac6", "#26303f"),
}


def calmed(g: wear.Garment, rounds: int = 9) -> wear.Garment:
    """Wide trousers without their finest folds below the knee: a light mesh turns those into kinks in the outline."""
    k = step(0.62, 0.48, g.bind[:, 1])[:, None]
    points = g.points * (1 - k) + wear.smooth_field(g.points, wear.edges_of(g.tris), rounds) * k
    return wear.Garment(points, g.faces, g.weights, wear.to_bind(points, g.weights), g.fields)


# The cloth solver falls differently after any change to a person, their face included, and one fall in three turns the anorak inside out at
# the armpit. So Loden's clothes stay cut on the face he had when they fell well (2026-12-23); from the neck down it is the same body.
LODEN_CUT = (("head/head-rectangular", 0.35), ("chin/chin-width-incr", 0.40), ("nose/nose-scale-depth-incr", 0.28), ("nose/nose-hump-incr", 0.12), ("mouth/mouth-scale-horiz-incr", 0.30), *both("cheek/#-cheek-bones-incr", 0.4),
             ("forehead/forehead-temple-decr", 0.65), ("chin/chin-bones-incr", 0.55), ("chin/chin-prominent-incr", 0.35), *both("cheek/#-cheek-inner-decr", 0.50), *both("cheek/#-cheek-bones-incr", 0.25),
             ("expression/units/caucasian/mouth-corner-puller", 0.14), ("expression/units/caucasian/mouth-compression", 0.40), ("expression/units/caucasian/eye-left-slit", 0.45), ("expression/units/caucasian/eye-right-slit", 0.45),
             ("expression/units/caucasian/eyebrows-left-down", 0.20), ("expression/units/caucasian/eyebrows-right-down", 0.20))


def loden() -> Figurine:
    """A man in a roomy gabardine anorak over a roll-neck, wool cap and goggles."""
    man = people.Person("Loden", 1.0, muscle=0.55, weight=0.5, head_scale=1.02, face=(("head/head-oval", 0.30), ("head/head-rectangular", 0.10), ("nose/nose-scale-depth-incr", 0.28), ("nose/nose-hump-incr", 0.12), ("mouth/mouth-scale-horiz-incr", 0.30), *both("cheek/#-cheek-bones-incr", 0.4), *JAW, *EASE),
                        skin="young_caucasian_male/young_lightskinned_male_diffuse.png", brow="eyebrow001", eye="blue")
    base = dict(eyes=srgb("#465b69"), hair=srgb("#3b2a1c"), stubble=0.32, skin_tint=np.array([0.75, 0.61, 0.48]), cold=0.75, brow_lift=-0.0034, brow_arch=0.0026, brow_width=0.0056, sweater=srgb("#d9cfb8"))
    looks = {}
    for name, (coat, cap, band, pom, legs_) in LODEN.items():
        looks[name] = {**base, "jacket": srgb(coat), "cap": srgb(cap), "band": srgb(band), "pompom": srgb(pom), "trousers": srgb(legs_)}
    f = Figurine("Loden", man, looks[""])
    f.looks = looks
    m = f.model
    cut_on = wear.Model(replace(man, face=LODEN_CUT))
    tr = draped(wear.trousers, cut_on, [(0.10, 0.004), (0.24, 0.012), (0.34, 0.030), (0.55, 0.037), (0.75, 0.042), (0.92, 0.030), (1.02, 0.014), (1.10, 0.008)], [(0.24, 1), (0.40, 0.9), (0.55, 1), (0.70, 0.75), (0.85, 0.5), (1.0, 0.1)], bend=0.9)
    f.say("trousers draped")
    ja = draped(wear.jacket, cut_on, [(0.84, 0.040), (0.95, 0.036), (1.02, 0.026), (1.055, 0.016), (1.09, 0.030), (1.18, 0.040), (1.32, 0.036), (1.42, 0.020), (1.48, 0.012)], [(0.87, 0.007), (0.90, 0.009), (0.93, 0.020), (1.12, 0.030), (1.35, 0.030), (1.42, 0.022)],
                [(0.86, 0.10), (1.0, 0.09), (1.08, 0.17), (1.2, 0.15), (1.4, 0.07)], 0.21, bend=0.45, under=[(tr.points, tr.tris)])
    ja = wear.easy(ja)
    f.say("jacket draped")
    folds = dict(bend=1.45, fold=0.20, seams=0.022)
    f.add(Part("jacket", "Outfit", ja, (1370, 740, 388), jacket_panels, paint.anorak, cut_side={2: (-1, -0.35, -0.1)}, fields=wrist, both_sides=(2,), reach=0.045, keep=armpits, **folds))
    f.add(Part("hood", "Outfit", wear.hood_down(m, ja), (262, 112, 44), lambda c, n, p: (n[:, 1] < -0.15).astype(int), paint.anorak_hood, share={1: 0.5}, **folds))
    f.add(Part("neckband", "Outfit", wear.neck_band(m, ja), (96, 48, 24), front_back, paint.anorak_hood, share={"all": 0.8}))
    for k in range(3):
        wear.anorak_trimmings(f.bits[k], CELLS, ja, k)
    cap = knitted(f)
    f.add(Part("collar", "Outfit", wear.roll_neck(m), (112, 56, 30), front_back, paint.roll_collar, fields=neck_axis))
    f.add(Part("trousers", "Outfit", wear.trimmed(calmed(tr), lambda c: c[:, 1] < 0.900, lambda p: 0.032 * step(0.826, 0.868, p[:, 1])), (760, 410, 212), legs, paint.ski_trousers, both_sides=(0, 1), keep=crotch, **folds))
    dress_head(f, cap=cap, collar=above(1.506))
    f.strips = HAIR["loden"](m)[1]
    gear(f, "hickory", cap=cap)
    return f


BAND = (17.0, 0.021, 0.050)  # a knitted band over hairline and ears: tilt, height, width

def waved(m):
    hair = wear.hairdo(m, length=0.72, volume=0.0230, wave=0.0040, band=BAND, curl=0.0105)
    s = strands.Strips(wear.Dome(m, [hair], tuck=True), 1, hair)
    strands.waves(s, BAND)
    return [("hair", hair), ("knit", wear.head_band(m, hair, tilt=BAND[0], height=BAND[1], wide=BAND[2]))], s


def knotted(m):
    band = (BAND[0], BAND[1], 0.058)
    hair = wear.hairdo(m, volume=0.0150, wave=0.0010, part_side=-0.2, seed=4, band=band, back=True)
    s = strands.Strips(wear.Dome(m, [hair]), 4, hair)
    strands.swept_back(s, band)
    return [("hair", hair), ("hair", wear.bun(m, hair)), ("knit", wear.head_band(m, hair, tilt=band[0], height=band[1], wide=band[2]))], s


def plaited(m):
    hair = wear.hairdo(m, length=0.0, volume=0.018, under=0.80, part_side=0.0)
    s = strands.Strips(wear.Dome(m, [hair], tuck=True), 7)
    strands.parted(s)
    scarf = wear.head_scarf(m, hair)
    plait = wear.plait(m)
    return [("hair", hair), ("hair", plait), ("hair", wear.mirrored(plait)), *(("cloth", g) for g in scarf.values())], s


def short(m):
    s = strands.Strips(wear.Dome(m), 9)
    strands.cropped(s)
    return [], s


# What is on a head, by outfit: closed shapes with what they are made of, and the strips that soften their edges.
HAIR = {"garnet": waved, "alpine": knotted, "fjord": plaited, "loden": short, "harrow": short, "comet": short}

GARNET = {
    # name: jacket, headband, its stripe, roll-neck, trousers
    "": ("#6d1f2b", "#e2d8c2", "#6d1f2b", "#e2d8c2", "#20242d"),
    "Marine": ("#24324f", "#b5342b", "#e6dcc6", "#e6dcc6", "#2b2d31"),
    "Moss": ("#4c5a3a", "#c9973f", "#e6dcc6", "#c9973f", "#2e2721"),
    "Camel": ("#a98153", "#3a2c24", "#d9c8a6", "#3a2c24", "#2a241f"),
    "Ink": ("#26282c", "#a52d3a", "#26282c", "#a52d3a", "#26282c"),
    "Sky": ("#6f93ad", "#f0e8d6", "#38556f", "#f0e8d6", "#25303c"),
}


def garnet() -> Figurine:
    """A woman in a belted jacket of milled wool over a roll-neck, slim trousers, waved hair under a knitted headband."""
    woman = people.Person("Garnet", 0.0, muscle=0.3, weight=0.42, cup=0.45, stature=1.70,
                          head_scale=0.98, face=(("head/head-oval", 0.55), ("nose/nose-point-up", 0.45), ("nose/nose-scale-vert-decr", 0.20), ("mouth/mouth-lowerlip-volume-incr", 0.55), ("mouth/mouth-upperlip-volume-incr", 0.60), ("mouth/mouth-cupidsbow-incr", 0.40), *GRACE, *WARMTH),
                          skin="young_caucasian_female/young_lightskinned_female_diffuse.png")
    base = dict(eyes=srgb("#5d6a4c"), hair=srgb("#6b3f22"), stubble=0.0, lines=0.12, freckles=0.45, tan_line=0.15, cold=0.85, skin_tint=np.array([0.76, 0.61, 0.50]),
                lips=np.array([0.84, 0.50, 0.49]), lip_calm=0.22, brow=0.96, brow_width=0.0044, brow_lift=0.0)
    looks = {n: {**base, "jacket": srgb(j), "band": srgb(b), "stripe": srgb(s), "sweater": srgb(r), "trousers": srgb(t)} for n, (j, b, s, r, t) in GARNET.items()}
    f = Figurine("Garnet", woman, looks[""])
    f.looks = looks
    m = f.model
    tr = draped(wear.trousers, m, [(0.10, 0.004), (0.24, 0.008), (0.34, 0.014), (0.55, 0.016), (0.75, 0.017), (0.92, 0.014), (1.02, 0.010), (1.10, 0.008)], [(0.24, 0.8), (0.40, 0.5), (0.55, 0.8), (0.70, 0.45), (0.85, 0.35), (1.0, 0.1)], bend=1.2)
    f.say("trousers draped")
    ja = draped(wear.jacket, m, [(0.88, 0.026), (0.95, 0.026), (1.03, 0.020), (1.10, 0.009), (1.14, 0.015), (1.20, 0.021), (1.32, 0.022), (1.42, 0.016), (1.48, 0.012)], [(0.87, 0.008), (0.90, 0.010), (0.93, 0.017), (1.12, 0.022), (1.35, 0.022), (1.42, 0.018)],
                [(0.90, 0.05), (1.05, 0.05), (1.13, 0.10), (1.22, 0.07), (1.4, 0.04)], 0.13, hem=0.90, waist=1.10, bend=1.6, under=[(tr.points, tr.tris)])
    ja = wear.easy(ja)
    f.say("jacket draped")
    folds = dict(bend=1.30, fold=0.18, seams=0.022)
    f.add(Part("jacket", "Outfit", ja, (1380, 740, 380), jacket_panels, partial(paint.wool_jacket, waist=1.10), cut_side={2: (-1, -0.35, -0.1)}, both_sides=(2,), reach=0.045, keep=armpits, **folds))
    roll = wear.roll_neck(m, low=1.440, high=1.522)
    f.add(Part("collar", "Outfit", wear.fold_collar(m, ja, roll=roll), (430, 130, 50), collar_sides, paint.wool_collar, share={0: 1.0, 1: 0.6}, reach=0.012))
    waist = wear.belt(m, ja, height=1.10)
    f.add(Part("belt", "Outfit", waist["belt"], (150, 70, 36), front_back, paint.wool_collar, share={"all": 0.8}, reach=0.010))
    f.add(Part("buckle", "Outfit", waist["buckle"], (40, 20, 12), lambda c, n, p: np.zeros(len(c), int), paint.brass, share={"all": 1.2}, reach=0.006, subdivide=0))
    f.add(Part("roll", "Outfit", roll, (128, 60, 32), front_back, paint.roll_collar, fields=neck_axis))
    f.add(Part("trousers", "Outfit", wear.trimmed(tr, lambda c: c[:, 1] < 0.945, lambda p: 0.024 * step(0.868, 0.908, p[:, 1])), (780, 410, 220), legs, paint.ski_trousers, both_sides=(0, 1), keep=crotch, **folds))
    ((_, hair), (_, band)), f.strips = HAIR["garnet"](m)
    f.add(Part("hairband", "Outfit", band, (320, 110, 44), quarters((0, 1.66, 0), (0, 0.95, -0.31)), paint.headband, fields=around_head(BAND[0])))
    f.add(Part("hair", "Head", hair, (1010, 420, 170), quarters((0, 1.655, -0.006)), paint.hair_piece, share={"all": 0.66}, reach=0.012, fold=0.35))
    f.lips = 0.80
    dress_head(f, hair=0.0, counts=(1480, 660, 320), tuck=0.15, under=[hair, band], collar=above(1.496))
    gear(f, "red", goggles=False)
    return f


FJORD = {
    # name: sweater, pattern, headscarf, its dots, trousers
    "": ("#e6dcc6", "#2b3f63", "#a8322e", "#efe6d2", "#2a2e38"),
    "Pine": ("#2e4a3c", "#e6dcc6", "#d2a548", "#2e4a3c", "#2a2622"),
    "Berry": ("#8e2b35", "#eadfca", "#eadfca", "#8e2b35", "#23262e"),
    "Smoke": ("#6d747c", "#ece4d2", "#2f5a78", "#ece4d2", "#26282c"),
    "Amber": ("#c08a35", "#3a2a20", "#4a5a3a", "#eadfca", "#33291f"),
    "Night": ("#23293a", "#d9dfe4", "#c4676a", "#f0e8d8", "#4a4d52"),
}

HARROW = {
    # name: jacket, hat, its band, socks, knickerbockers
    "": ("#6b5a45", "#4a4b3a", "#8c3a2c", "#c8bda4", "#5a4a38"),
    "Heath": ("#5f6350", "#3c3a34", "#c0a060", "#8c4a36", "#4c4a3e"),
    "Slate": ("#5a6068", "#2e3238", "#a33b35", "#b9b4a6", "#44484e"),
    "Peat": ("#4a3b30", "#5c4634", "#b9a070", "#5c6a4a", "#3a3029"),
    "Oat": ("#a3906c", "#5e5040", "#3c5a48", "#4a5a6c", "#6a5c46"),
}

COMET = {
    # name: jacket, stripes, cap, cap's band, trousers
    "": ("#2456a0", "#ece8dc", "#ece8dc", "#b8322c", "#1f2228"),
    "Scarlet": ("#b52b2a", "#f0ece2", "#22262e", "#f0ece2", "#22262e"),
    "Lemon": ("#d9b23a", "#23252b", "#23252b", "#d9b23a", "#2a2d33"),
    "Mint": ("#6fae9c", "#f0ece2", "#f0ece2", "#3f7f70", "#2b3a44"),
    "Coal": ("#2a2d33", "#d8622e", "#d8622e", "#2a2d33", "#3a3e45"),
    "Snow": ("#e4e0d6", "#2a4f8c", "#b8322c", "#e4e0d6", "#1f2a40"),
}

ALPINE = {
    # name: jacket, its knitted edges, headband, its stripe, trousers
    "": ("#b23c5a", "#ece6d8", "#ece6d8", "#b23c5a", "#24262c"),
    "Glacier": ("#8fc0d2", "#f2eee4", "#f2eee4", "#5a93aa", "#2c3f56"),
    "Tangerine": ("#d0662c", "#3a2a22", "#3a2a22", "#d0662c", "#3a2f2a"),
    "Fir": ("#2f6a50", "#e8dfc8", "#e8dfc8", "#2f6a50", "#23282a"),
    "Violet": ("#6a4f8c", "#e6e0ea", "#2b2a38", "#6a4f8c", "#2b2a38"),
    "Chalk": ("#e2ddd0", "#a8322e", "#a8322e", "#e2ddd0", "#23262e"),
}


def dressed(name: str, person, base: dict, colours: dict, keys: tuple) -> Figurine:
    looks = {n: {**base, **{k: srgb(c) for k, c in zip(keys, row)}} for n, row in colours.items()}
    for look in looks.values():
        look.setdefault("sweater", look["jacket"])  # a sweater's own collar
    f = Figurine(name, person, looks[""])
    f.looks = looks
    return f


def slim_trousers(f: Figurine):
    """Stretch trousers of the sixties: close to the leg, a strap under the foot holds them taut."""
    return draped(wear.trousers, f.model, [(0.10, 0.004), (0.24, 0.007), (0.34, 0.008), (0.55, 0.009), (0.75, 0.010), (0.92, 0.010), (1.02, 0.009), (1.10, 0.008)],
                  [(0.24, 0.2), (0.40, 0.15), (0.55, 0.45), (0.70, 0.15), (0.85, 0.20), (1.0, 0.1)], bend=1.6)


def fjord() -> Figurine:
    """A woman in a hand-knitted patterned sweater, a printed scarf tied under the chin, wool trousers."""
    woman = people.Person("Fjord", 0.0, age=0.24, muscle=0.3, weight=0.52, cup=0.5, stature=1.695,
                          head_scale=0.98, face=(("head/head-round", 0.60), ("nose/nose-point-up", 0.45), ("nose/nose-volume-incr", 0.55), ("mouth/mouth-scale-horiz-incr", 0.45), ("mouth/mouth-dimples-in", 0.50),
                                ("mouth/mouth-lowerlip-volume-incr", 0.45), ("mouth/mouth-upperlip-volume-incr", 0.40), *both("cheek/#-cheek-volume-incr", 0.35), *GRACE, *WARMTH),
                          skin="young_caucasian_female/young_lightskinned_female_diffuse.png")
    base = dict(eyes=srgb("#4a5f70"), hair=srgb("#a07a46"), stubble=0.0, lines=0.34, freckles=0.30, tan_line=0.15, cold=1.10, skin_tint=np.array([0.76, 0.61, 0.49]),
                lips=np.array([0.88, 0.62, 0.60]), lip_calm=0.28, brow=0.94, brow_width=0.0044, brow_lift=0.0)
    f = dressed("Fjord", woman, base, FJORD, ("jacket", "pattern", "scarf", "dots", "trousers"))
    m = f.model
    tr = draped(wear.trousers, m, [(0.10, 0.004), (0.24, 0.010), (0.34, 0.022), (0.55, 0.026), (0.75, 0.028), (0.92, 0.020), (1.02, 0.012), (1.10, 0.008)], [(0.24, 0.9), (0.40, 0.8), (0.55, 0.9), (0.70, 0.6), (0.85, 0.4), (1.0, 0.1)], bend=1.0)
    f.say("trousers draped")
    ja = draped(wear.jacket, m, [(0.88, 0.020), (0.95, 0.024), (1.02, 0.022), (1.09, 0.022), (1.18, 0.024), (1.32, 0.022), (1.42, 0.014), (1.48, 0.010)], [(0.87, 0.007), (0.90, 0.010), (0.93, 0.022), (1.12, 0.024), (1.35, 0.022), (1.42, 0.016)],
                [(0.90, 0.02), (1.0, 0.08), (1.2, 0.06), (1.4, 0.03)], 0.10, hem=0.90, neck=1.492, waist=None, hem_hold=0.6, bend=1.9, under=[(tr.points, tr.tris)])
    ja = wear.easy(ja)
    f.say("sweater draped")
    folds = dict(bend=1.25, fold=0.16, seams=0.022)
    f.add(Part("jacket", "Outfit", ja, (1650, 800, 390), jacket_panels, paint.sweater, cut_side={2: (-1, -0.35, -0.1)}, both_sides=(2,), reach=0.045, keep=armpits, **folds))
    f.add(Part("collar", "Outfit", wear.roll_neck(m, low=1.448, high=1.506, out=0.010), (170, 64, 32), front_back, paint.roll_collar, fields=neck_axis))
    f.add(Part("trousers", "Outfit", wear.trimmed(tr, lambda c: c[:, 1] < 0.945, lambda p: 0.026 * step(0.868, 0.908, p[:, 1])), (760, 410, 220), legs, paint.ski_trousers, both_sides=(0, 1), keep=crotch, **folds))
    made, f.strips = HAIR["fjord"](m)
    hair, plait = made[0][1], made[1][1]
    cloth_ = dict(zip(("scarf", "knot", "tails"), (g for _, g in made[3:])))
    f.add(Part("plait", "Head", plait, (250, 96, 36), front_back, paint.plaited_hair, share={"all": 0.55}, reach=0.008, fold=0.3, mirror=True))
    ways = quarters((0, 1.655, -0.006))
    f.add(Part("scarf", "Outfit", cloth_["scarf"], (720, 300, 120), ways, paint.scarf, share={"all": 0.9}, reach=0.012, fold=0.2))
    f.add(Part("knot", "Outfit", cloth_["knot"], (80, 32, 12), front_back, paint.scarf, reach=0.008))
    f.add(Part("tails", "Outfit", cloth_["tails"], (110, 48, 20), front_back, paint.scarf, reach=0.006))
    f.add(Part("hair", "Head", hair, (340, 150, 60), ways, paint.hair_piece, share={"all": 0.60}, reach=0.012, fold=0.35))
    f.lips = 0.80
    dress_head(f, hair=0.0, counts=(1480, 660, 320), tuck=0.15, under=[hair, cloth_["scarf"]], collar=above(1.482))
    gear(f, "honey", goggles=False, kit="Wool")
    return f


def harrow() -> Figurine:
    """An older man in a tweed jacket, knickerbockers and knee socks, with a felt hat: he has skied since before the lifts."""
    man = people.Person("Harrow", 1.0, age=0.72, muscle=0.45, weight=0.62, stature=1.705,
                        head_scale=1.0, face=(("head/head-rectangular", 0.30), ("nose/nose-scale-depth-incr", 0.18), ("nose/nose-point-down", 0.08), ("nose/nose-point-width-incr", 0.45), ("nose/nose-flaring-incr", 0.35), ("nose/nose-volume-incr", 0.35), ("chin/chin-prominent-incr", 0.30), *both("cheek/#-cheek-volume-decr", 0.45), *both("eyes/#-eye-bag-incr", 0.15), *JAW, *EASE),
                        skin="old_caucasian_male/old_lightskinned_male_diffuse.png")
    base = dict(eyes=srgb("#5b5a4c"), hair=srgb("#8d8a84"), stubble=0.22, lash=0.30, lines=0.85, tan_line=0.10, cold=0.85, skin_tint=np.array([0.72, 0.58, 0.46]), brow_lift=-0.0030, brow_arch=0.0022, brow_width=0.0062, sweater=srgb("#8a8272"))
    f = dressed("Harrow", man, base, HARROW, ("jacket", "hat", "hatband", "sock", "trousers"))
    m = f.model
    tr = draped(wear.trousers, m, [(0.40, 0.009), (0.46, 0.016), (0.50, 0.038), (0.60, 0.042), (0.75, 0.042), (0.92, 0.030), (1.02, 0.014), (1.10, 0.008)], [(0.46, 0.8), (0.52, 1.0), (0.60, 0.9), (0.70, 0.6), (0.85, 0.4), (1.0, 0.1)], foot=0.455, bend=1.1)
    f.say("knickerbockers draped")
    ja = draped(wear.jacket, m, [(0.84, 0.034), (0.95, 0.034), (1.02, 0.030), (1.09, 0.030), (1.18, 0.034), (1.32, 0.030), (1.42, 0.018), (1.48, 0.012)], [(0.87, 0.012), (0.90, 0.015), (0.93, 0.022), (1.12, 0.027), (1.35, 0.027), (1.42, 0.020)],
                [(0.86, 0.05), (1.0, 0.06), (1.2, 0.07), (1.4, 0.04)], 0.12, hem=0.845, waist=None, bend=2.0, under=[(tr.points, tr.tris)])
    ja = wear.easy(ja)
    f.say("jacket draped")
    folds = dict(bend=1.25, fold=0.18, seams=0.022)
    coat = partial(paint.wool_jacket, hem=0.845, cloth=paint.tweed, belted=False)
    f.add(Part("jacket", "Outfit", ja, (1560, 760, 380), jacket_panels, coat, cut_side={2: (-1, -0.35, -0.1)}, both_sides=(2,), reach=0.045, keep=armpits, **folds))
    roll = wear.roll_neck(m, high=1.522)
    f.add(Part("collar", "Outfit", wear.fold_collar(m, ja, roll=roll), (430, 130, 50), collar_sides, paint.wool_collar, share={0: 1.0, 1: 0.6}, reach=0.012))
    f.add(Part("roll", "Outfit", roll, (128, 60, 32), front_back, paint.roll_collar, fields=neck_axis))
    f.add(Part("trousers", "Outfit", wear.trimmed(tr, lambda c: c[:, 1] < 0.890, lambda p: 0.032 * step(0.812, 0.853, p[:, 1])), (720, 380, 200), legs, partial(paint.ski_trousers, cloth=paint.tweed, foot=0.455), both_sides=(0, 1), keep=crotch, **folds))
    f.add(Part("sock", "Outfit", wear.stocking(m, high=0.445), (150, 70, 36), front_back, paint.long_sock, mirror=True, reach=0.010, fields=around(0.102, -0.012, 0.055), share={"all": 0.8}))
    s = wear.Skull(m, tilt=9)
    hat = wear.felt_hat(m)
    f.add(Part("hat", "Outfit", hat, (680, 230, 90), hat_panels(s), paint.felt, reach=0.010, subdivide=1, share={"all": 0.9}))
    dress_head(f, hair=0.008, under=[hat], collar=above(1.496))
    f.strips = HAIR["harrow"](m)[1]
    gear(f, "honey", goggles=False, kit="Wool")
    return f


def comet() -> Figurine:
    """A young man of the sixties: a sleek zipped jacket with racing stripes, stretch trousers, a plain knitted cap and goggles."""
    man = people.Person("Comet", 1.0, muscle=0.62, weight=0.42, stature=1.725,
                        head_scale=1.0, face=(("head/head-round", 0.25), ("head/head-invertedtriangular", 0.35), ("nose/nose-point-up", 0.55), ("nose/nose-scale-vert-decr", 0.40), ("nose/nose-volume-incr", 0.35), ("mouth/mouth-scale-horiz-incr", 0.50),
                                              ("mouth/mouth-lowerlip-volume-incr", 0.35), ("forehead/forehead-temple-decr", 0.35), ("chin/chin-width-decr", 0.25), *both("cheek/#-cheek-volume-incr", 0.30), *both("eyes/#-eye-scale-incr", 0.30), *GRIN),
                        skin="young_caucasian_male/young_lightskinned_male_diffuse.png", eye="blue")
    base = dict(eyes=srgb("#6b7f86"), hair=srgb("#a5804e"), stubble=0.10, cold=1.05, freckles=0.45, skin_tint=np.array([0.78, 0.63, 0.51]), brow_lift=-0.0006, brow_arch=0.0044, brow_width=0.0050)
    f = dressed("Comet", man, base, COMET, ("jacket", "pattern", "cap", "band", "trousers"))
    m = f.model
    tr = slim_trousers(f)
    f.say("trousers draped")
    ja = draped(wear.jacket, m, [(0.88, 0.016), (0.95, 0.018), (1.02, 0.018), (1.09, 0.018), (1.18, 0.022), (1.32, 0.022), (1.42, 0.014), (1.48, 0.010)], [(0.87, 0.007), (0.90, 0.008), (0.93, 0.014), (1.12, 0.018), (1.35, 0.020), (1.42, 0.016)],
                [(0.90, 0.02), (1.0, 0.06), (1.2, 0.05), (1.4, 0.03)], 0.10, hem=0.90, waist=None, hem_hold=0.5, bend=1.3, under=[(tr.points, tr.tris)])
    ja = wear.easy(ja)
    f.say("jacket draped")
    folds = dict(bend=1.30, fold=0.16, seams=0.022)
    f.add(Part("jacket", "Outfit", ja, (1620, 780, 390), jacket_panels, paint.racing_jacket, cut_side={2: (-1, -0.35, -0.1)}, both_sides=(2,), reach=0.045, keep=armpits, **folds))
    f.add(Part("collar", "Outfit", wear.neck_band(m, ja, high=0.040, wide=0.0045, lean=0.018), (330, 90, 32), front_back, paint.stand_collar, reach=0.010))
    cap = knitted(f, seed=2, pompom=0.0, cuff=0.048, air=0.040, slouch=0.026)
    f.add(Part("trousers", "Outfit", wear.trimmed(tr, lambda c: c[:, 1] < 0.945, lambda p: 0.022 * step(0.868, 0.908, p[:, 1])), (760, 410, 220), legs, paint.ski_trousers, both_sides=(0, 1), keep=crotch, **folds))
    dress_head(f, cap=cap)
    f.strips = HAIR["comet"](m)[1]
    gear(f, "blue", kit="Sixties", cap=cap)
    return f


def alpine() -> Figurine:
    """A woman of the sixties in a short quilted jacket and stretch trousers, short waved hair under a wide knitted band."""
    woman = people.Person("Alpine", 0.0, muscle=0.32, weight=0.36, cup=0.45, stature=1.71,
                          head_scale=0.98, face=(("head/head-invertedtriangular", 0.65), ("head/head-scale-vert-incr", 0.15), ("nose/nose-scale-vert-incr", 0.55), ("nose/nose-scale-depth-incr", 0.20), ("mouth/mouth-lowerlip-volume-incr", 0.75), ("mouth/mouth-upperlip-volume-incr", 0.70),
                                ("mouth/mouth-cupidsbow-incr", 0.35),
                                *both("cheek/#-cheek-bones-incr", 0.35), *both("cheek/#-cheek-volume-decr", 0.30), *both("eyes/#-eye-corner2-up", 0.75), *both("eyes/#-eye-scale-incr", 0.45), *GRACE, *WARMTH),
                          skin="young_caucasian_female/young_lightskinned_female_diffuse.png", eye="brown")
    base = dict(eyes=srgb("#5a4632"), hair=srgb("#2c1d14"), stubble=0.0, lines=0.10, freckles=0.15, tan_line=0.12, cold=0.55, skin_tint=np.array([0.66, 0.50, 0.38]),
                lips=np.array([0.82, 0.44, 0.45]), lip_calm=0.18, lash=1.15, brow=0.96, brow_width=0.0036, brow_lift=0.0004)
    f = dressed("Alpine", woman, base, ALPINE, ("jacket", "trim", "band", "stripe", "trousers"))
    m = f.model
    tr = slim_trousers(f)
    f.say("trousers draped")
    ja = draped(wear.jacket, m, [(0.88, 0.018), (0.95, 0.030), (1.02, 0.030), (1.09, 0.028), (1.18, 0.030), (1.32, 0.028), (1.42, 0.018), (1.48, 0.012)], [(0.87, 0.007), (0.90, 0.011), (0.93, 0.024), (1.12, 0.027), (1.35, 0.026), (1.42, 0.020)],
                [(0.90, 0.02), (1.0, 0.05), (1.2, 0.05), (1.4, 0.03)], 0.08, hem=0.90, waist=None, hem_hold=0.6, bend=2.6, under=[(tr.points, tr.tris)])
    ja = wear.easy(ja)
    f.say("jacket draped")
    folds = dict(bend=1.20, fold=0.12, seams=0.022)
    f.add(Part("jacket", "Outfit", ja, (1590, 780, 390), jacket_panels, paint.quilted_jacket, cut_side={2: (-1, -0.35, -0.1)}, both_sides=(2,), reach=0.045, keep=armpits, **folds))
    f.add(Part("collar", "Outfit", wear.neck_band(m, ja, high=0.040, wide=0.0075, lean=0.024), (330, 90, 32), front_back, partial(paint.stand_collar, key="trim"), reach=0.012))
    f.add(Part("trousers", "Outfit", wear.trimmed(tr, lambda c: c[:, 1] < 0.945, lambda p: 0.022 * step(0.868, 0.908, p[:, 1])), (760, 410, 220), legs, paint.ski_trousers, both_sides=(0, 1), keep=crotch, **folds))
    ((_, hair), (_, bun), (_, band)), f.strips = HAIR["alpine"](m)
    f.add(Part("bun", "Head", bun, (220, 96, 40), lambda c, n, p: (n[:, 2] < 0).astype(int), paint.twisted_hair, share={"all": 0.55}, reach=0.010, fold=0.3))
    f.add(Part("pearl", "Head", wear.pearl(m, 0.55), (72, 30, 12), lambda c, n, p: np.zeros(len(c), int), paint.pearl, share={"all": 0.9}, mirror=True, reach=0.004, subdivide=0))
    f.add(Part("hairband", "Outfit", band, (320, 110, 44), quarters((0, 1.66, 0), (0, 0.95, -0.31)), paint.headband, fields=around_head(BAND[0])))
    f.add(Part("hair", "Head", hair, (840, 380, 160), quarters((0, 1.655, -0.006)), paint.hair_piece, share={"all": 0.66}, reach=0.012, fold=0.35))
    f.lips = 0.80
    dress_head(f, hair=0.0, counts=(1480, 660, 320), tuck=0.55, under=[hair, band])
    gear(f, "red", goggles=False, kit="Sixties")
    return f


OUTFITS = {"Loden": loden, "Garnet": garnet, "Fjord": fjord, "Harrow": harrow, "Comet": comet, "Alpine": alpine}
