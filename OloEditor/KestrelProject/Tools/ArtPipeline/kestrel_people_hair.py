"""Hair as strips of strands with cut-out edges, laid over the closed volume a hairdo is made of (#1748).

A closed surface has no soft hairline and no loose strand: from ten metres it reads as a helmet. So the volume stays, opaque
and casting the shadow, and strips soften its edges: along the brow, at the temples, over the ears and down the nape.

All heads share one small sheet of grey strands (`HairStrands*.png`); the material's base colour factor gives them their
hair colour. The strips are a material of their own, `Hair`, because the crowd casts no shadow for a cut-out one.
"""

from __future__ import annotations

import math
import struct
import zlib
from pathlib import Path

import numpy as np
from kestrel_people_body import INDEX, JOINT_NAMES

SIZE = 256
CUTOFF = 0.42  # alpha from which a texel is drawn; low, because smaller mip levels thin the strands out
# Where each kind of strip lies on the sheet, in U. V runs from the root (1) to the tip (0).
CELLS = {"lock": (0.01, 0.27), "wave": (0.29, 0.55), "wisp": (0.57, 0.73), "short": (0.75, 0.99)}


# --- the sheet ---------------------------------------------------------------------------------------------------------
def _cell(width: int, height: int, seed: int, strands: int, sway: float, thick: float, bare: float, spread: float, late: float = 0.10):
    """Cover, height and tone of one strip. `bare` is the share of its length in which the strands end one after another."""
    rng = np.random.default_rng(seed)
    v = np.linspace(0, 1, height)[:, None]  # 0 at the root
    x = np.linspace(-1, 1, width)[None]
    cover, top, tone = np.zeros((height, width)), np.zeros((height, width)), np.ones((height, width))
    # Strands lie in locks of a few and never at even distances: evenly spaced they look like corduroy.
    locks = np.sort(rng.uniform(-1, 1, max(strands // 7, 2)))
    order = rng.permutation(np.clip(np.where(rng.uniform(size=strands) < 0.55, rng.choice(locks, strands) + rng.normal(0, 0.09, strands), rng.uniform(-1, 1, strands)), -1, 1))
    for i, at in enumerate(order):
        phase, long = rng.uniform(0, 2 * math.pi), 1 - bare * rng.uniform(0, 1) ** 0.8 * (0.35 + 0.65 * abs(at))
        start = late * rng.uniform(0, 1) ** (1.5 if late < 0.2 else 0.8)  # no straight edge at the root either
        middle = at * (0.90 + spread * v**2) + sway * np.sin(v * 4.6 + 0.9 * at) * v + rng.uniform(0.02, 0.07) * np.sin(v * rng.uniform(5, 9) + phase) * v
        half = thick * rng.uniform(0.55, 1.35) * np.clip((long - v) / 0.30, 0, 1) ** 0.6 * np.clip((v - start) / 0.05, 0, 1) ** 0.5
        inside = np.clip(1.25 - np.abs(x - middle) / np.maximum(half, 1e-4), 0, 1) * (v < long) * (v > start)
        round_ = np.sqrt(np.clip(1 - (np.abs(x - middle) / np.maximum(half, 1e-4)) ** 2, 0, 1)) * (v < long) * (v > start)
        lift = round_ * (0.62 + 0.38 * i / strands)
        over = lift > top
        tone = np.where(over & (inside > 0.3), rng.uniform(0.62, 1.16), tone)  # strands one can tell apart: even in tone, a lock is a plate
        top = np.maximum(top, lift)
        cover = np.maximum(cover, inside)
    return cover, top, tone * (0.78 + 0.26 * top)


def _whole_strands(cover: np.ndarray, least: int = 40) -> np.ndarray:
    """The cover without the loose ends of strands: a few drawn texels on their own look like specks on the skin."""
    drawn = cover >= CUTOFF
    for row, column in zip(*np.nonzero(drawn)):
        if not drawn[row, column]:
            continue
        piece, open_ = [], [(row, column)]
        drawn[row, column] = False
        while open_:
            at = open_.pop()
            piece.append(at)
            for near in ((at[0] + i, at[1] + j) for i in (-1, 0, 1) for j in (-1, 0, 1)):
                if 0 <= near[0] < cover.shape[0] and 0 <= near[1] < cover.shape[1] and drawn[near]:
                    drawn[near] = False
                    open_.append(near)
        if len(piece) < least:
            cover[tuple(np.transpose(piece))] = 0.5 * CUTOFF
    return cover


def sheet() -> dict[str, np.ndarray]:
    """Colour with cover in its fourth channel, relief, and occlusion, roughness and metal."""
    fine = 4 * SIZE
    color = np.concatenate([np.full((fine, fine, 3), 0.80), np.zeros((fine, fine, 1))], 2)
    normal, orm = np.zeros((fine, fine, 3)), np.zeros((fine, fine, 3))
    normal[..., 2], orm[...] = 1, (1.0, 0.86, 0.0)
    makes = {"lock": (11, 90, 0.08, 0.042, 0.42, 0.02), "wave": (12, 64, 0.13, 0.066, 0.24, 0.05), "wisp": (13, 15, 0.24, 0.062, 0.75, 0.10), "short": (14, 80, 0.05, 0.030, 0.75, 0.03, 0.55)}  # single hairs that begin and end anywhere
    for kind, (seed, *shape) in makes.items():
        a, b = (round(u * fine) for u in CELLS[kind])
        cover, top, tone = _cell(b - a, fine, seed, *shape)
        color[:, a:b, :3] = np.clip(0.80 * tone * (0.62 + 0.38 * top), 0, 1)[..., None]
        color[:, a:b, 3] = cover
        dx = np.gradient(top, axis=1) * 1.7
        n = np.stack([-dx, np.zeros_like(dx), np.ones_like(dx)], -1)
        normal[:, a:b] = n / np.linalg.norm(n, axis=-1, keepdims=True)
        orm[:, a:b, 0] = 0.55 + 0.45 * top
    for _ in range(2):
        a = color[..., 3:]
        seen = color[..., :3] * np.maximum(a, 0.02)
        four = lambda c: (c[::2, ::2] + c[1::2, ::2] + c[::2, 1::2] + c[1::2, 1::2]) / 4  # noqa: E731
        color = np.concatenate([four(seen) / four(np.maximum(a, 0.02)), four(a)], 2)
        normal, orm = four(normal), four(orm)
    color[..., 3] = _whole_strands(color[..., 3])
    normal = normal / np.linalg.norm(normal, axis=-1, keepdims=True)
    srgb = np.where(color[..., :3] <= 0.0031308, color[..., :3] * 12.92, 1.055 * np.maximum(color[..., :3], 1e-6) ** (1 / 2.4) - 0.055)
    return {"Color": np.concatenate([srgb, color[..., 3:]], 2), "Normal": normal * 0.5 + 0.5, "ORM": orm}


def wear_line(turn: float) -> float:
    from kestrel_people_wear import band_line  # that module needs Blender; the sheet does not

    return float(band_line(turn))


def write_png(path: Path, picture: np.ndarray) -> None:
    """A deterministic 8-bit PNG of three or four channels; the material library's writer knows three."""
    data = (np.clip(picture, 0, 1) * 255 + 0.5).astype(np.uint8)
    high, wide, channels = data.shape
    lines = data.copy()
    lines[:, 1:] = data[:, 1:] - data[:, :-1]
    chunk = lambda tag, load: struct.pack(">I", len(load)) + tag + load + struct.pack(">I", zlib.crc32(tag + load))  # noqa: E731
    head = struct.pack(">IIBBBBB", wide, high, 8, 6 if channels == 4 else 2, 0, 0, 0)
    rows = b"".join(b"\x01" + line.tobytes() for line in lines)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", head) + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


# --- the strips --------------------------------------------------------------------------------------------------------
class Strips:
    """Ribbons over a head. A place on it is an angle from the nose (positive to the person's left) and an elevation, in degrees."""

    def __init__(self, dome, seed: int = 1, hair=None):
        self.dome = dome
        if hair is not None:  # where the closed hair ends, by angle: its locks reach that far and hang over the edge
            d = hair.bind - dome.centre
            turn, rise = np.degrees(np.arctan2(d[:, 0], d[:, 2])) % 360, np.degrees(np.arcsin(d[:, 1] / np.linalg.norm(d, axis=1)))
            self.ends = np.array([rise[np.abs((turn - t + 180) % 360 - 180) < 6].min() for t in np.arange(0, 360, 6.0)])
        self.rng = np.random.default_rng(seed)
        self.turns, self.rises = np.arange(0, 360, 6.0), np.arange(-78, 91, 6.0)
        t, e = np.radians(self.turns)[None], np.radians(self.rises)[:, None]
        d = np.stack(np.broadcast_arrays(np.cos(e) * np.sin(t), np.sin(e), np.cos(e) * np.cos(t)), -1)
        r = dome.radius(d)
        for _ in range(1):
            r = np.maximum(r, (np.roll(r, 1, 1) + np.roll(r, -1, 1)) / 2)
        self.table = r
        self.rows: list[dict] = []
        self.ceiling = None  # function(turn) -> elevation no strip may pass, where a band lies on the hair

    def at(self, turn, rise, lift=0.0) -> np.ndarray:
        turn, rise, lift = np.broadcast_arrays(np.asarray(turn, float) % 360, np.clip(np.asarray(rise, float), -78, 89.9), np.asarray(lift, float))
        i, j = (rise + 78) / 6, turn / 6
        i0, j0 = np.minimum(i.astype(int), len(self.rises) - 2), j.astype(int) % len(self.turns)
        fi, fj, j1 = i - i0, j - np.floor(j), (j0 + 1) % len(self.turns)
        g = self.table
        r = (g[i0, j0] * (1 - fj) + g[i0, j1] * fj) * (1 - fi) + (g[i0 + 1, j0] * (1 - fj) + g[i0 + 1, j1] * fj) * fi
        t, e = np.radians(turn), np.radians(rise)
        return self.dome.centre + np.stack([np.cos(e) * np.sin(t), np.sin(e), np.cos(e) * np.cos(t)], -1) * (r + lift)[..., None]

    def bottom(self, turn: float) -> float:
        """The elevation at which the closed hair ends."""
        return float(np.interp(turn % 360, np.arange(0, 366, 6.0), np.append(self.ends, self.ends[0])))

    def height(self, turn: float, y: float) -> float:
        """The elevation at which the surface has the height `y`."""
        rises = np.linspace(-76, 80, 79)
        ys = self.at(turn, rises)[:, 1]
        return float(np.interp(y, np.maximum.accumulate(ys), rises))

    def below(self, band: tuple, turn: float) -> float:
        """The elevation of the lower edge of a band (tilt, height, width) at this angle."""
        rises = np.linspace(-60, 60, 121)
        tilt = math.radians(band[0])
        high = (self.at(turn, rises) - self.dome.centre) @ np.array([0, math.cos(tilt), -math.sin(tilt)])
        return float(np.interp(band[1] + wear_line(turn) - band[2] / 2, np.maximum.accumulate(high), rises))

    def lock(self, way, wide: float, kind: str = "lock", steps: int = 5, slim: float = 0.55, flip: bool = False, hang: float = 0.0) -> None:
        """A strip along `way`: rows of (turn, rise, lift in metres) from root to tip. Its last `hang` metres fall free of the head."""
        way = np.asarray(way, float)
        k = np.concatenate([[0], np.cumsum(np.hypot(np.diff(way[:, 0]), np.diff(way[:, 1])) + 1e-6)])
        s = np.linspace(0, 1, steps + 1)
        smooth = np.stack([np.interp(np.linspace(0, 1, 41), k / k[-1], way[:, c]) for c in range(3)], 1)
        for _ in range(6):
            smooth[1:-1] = (smooth[:-2] + 2 * smooth[1:-1] + smooth[2:]) / 4
        turn, rise, lift = (np.interp(s, np.linspace(0, 1, 41), smooth[:, c]) for c in range(3))
        mid = self.at(turn, rise, lift)
        out = mid - self.dome.centre
        out /= np.linalg.norm(out, axis=1, keepdims=True)
        ahead = np.gradient(mid, axis=0)
        side = np.cross(out, ahead)
        side /= np.maximum(np.linalg.norm(side, axis=1, keepdims=True), 1e-9)
        half = wide / 2 * (1 - (1 - slim) * s**1.5)[:, None]
        a, b = CELLS[kind]
        left, right = (b, a) if flip else (a, b)
        p = np.stack([mid - side * half, mid + side * half], 1)
        d = p - self.dome.centre  # both edges follow the head; those of a flat strip stand off it and throw a shadow on the next
        flat = np.linalg.norm(d, axis=2, keepdims=True)
        there, high = np.degrees(np.arctan2(d[..., 0], d[..., 2])), np.degrees(np.arcsin(d[..., 1] / flat[..., 0]))
        if self.ceiling:  # the upper corner of a slanting strip would stand out over the band
            high = np.minimum(high, np.vectorize(self.ceiling)(there) - 0.4)
        under = self.at(there, high, lift[:, None] * ([1.0, 1.0] if kind == "short" else [0.75, 1.0]) + (0.0 if kind == "short" else 0.0014))
        if hang:
            on = under[-1] - under[-2]
            on = on / np.linalg.norm(on, axis=1, keepdims=True) * 0.45 + np.array([0, -0.75, 0]) - out[-1] * [0.18, 0, 0.18]
            under = np.concatenate([under, [under[-1] + on * hang]])
            out = np.concatenate([out, [out[-1]]])
            long = np.concatenate([[0], np.cumsum(np.linalg.norm(np.diff(under.mean(1), axis=0), axis=1))])
            s, steps = long / long[-1], steps + 1
        p = under.reshape(-1, 3)
        uv = np.stack([np.stack([np.full(len(s), left), 1 - s], 1), np.stack([np.full(len(s), right), 1 - s], 1)], 1).reshape(-1, 2)
        n = np.repeat(out, 2, 0)
        t = []
        for i in range(steps):
            q = 2 * i
            t += [[q, q + 1, q + 3], [q, q + 3, q + 2]]
        t = np.array(t)
        face = np.cross(p[t[:, 1]] - p[t[:, 0]], p[t[:, 2]] - p[t[:, 0]])
        if (face * n[t[:, 0]]).sum() < 0:
            t, face = t[:, ::-1], -face
        kept = (face * n[t[:, 0]]).sum(1) > 0  # where a strip twists over, its back would shade black
        t, face = t[kept], face[kept]
        own = np.zeros_like(p)  # shaded as the hair below it, except where the strip itself turns away
        for k in range(3):
            np.add.at(own, t[:, k], face)
        own /= np.maximum(np.linalg.norm(own, axis=1, keepdims=True), 1e-12)
        flat = (np.clip((0.55 - (own * n).sum(1)) / 0.35, 0, 1) * (np.linalg.norm(own, axis=1) > 0.5))[:, None]
        n = n * (1 - flat) + own * flat
        n /= np.linalg.norm(n, axis=1, keepdims=True)
        self.rows.append(dict(p=p, n=n, uv=uv, t=t))

    def both(self, way, wide: float, kind: str = "lock", steps: int = 5, slim: float = 0.55, hang: float = 0.0) -> None:
        """The same strip on both sides, a little different on each."""
        for sign in (1, -1):
            w = np.asarray(way, float) * [sign, 1, 1]
            w[1:, :2] += self.rng.normal(0, 1.0, (len(w) - 1, 2))
            self.lock(w, wide * self.rng.uniform(0.92, 1.08), kind, steps, slim, flip=sign < 0, hang=hang * self.rng.uniform(0.45, 1.35))

    def count(self) -> int:
        return sum(len(r["t"]) for r in self.rows)

    def light(self, share: float = 1.0) -> dict | None:
        """Vertices ready for a level: every strip, or only a `share` of them."""
        if not self.rows or share <= 0:
            return None
        rows = self.rows if share >= 1 else self.rows[:: max(int(round(1 / share)), 1)]
        base, tris = 0, []
        for r in rows:
            tris.append(r["t"] + base)
            base += len(r["p"])
        w = np.zeros((base, len(JOINT_NAMES)))
        w[:, INDEX["Head"]] = 1
        return dict(b=np.concatenate([r["p"] for r in rows]), n=np.concatenate([r["n"] for r in rows]), uv=np.concatenate([r["uv"] for r in rows]), w=w, t=np.concatenate(tris))


# --- how it was worn ----------------------------------------------------------------------------------------------------
def waves(s: Strips, band: tuple) -> None:
    """The fifties: brushed off the brow from under the band, over the ears and back to the nape in waves, the ends turned in."""
    s.ceiling = edge = lambda turn: s.below(band, turn)  # noqa: E731
    for k, (start, end) in enumerate(((3, 44), (14, 62), (28, 78))):  # off the brow
        s.both([(start, edge(start) - 0.8, 0.0008), (start + 10, edge(start + 10) - 3.0 - k, 0.0035), ((start + end) / 2 + 6, edge((start + end) / 2) - 9 - 2 * k, 0.0040), (end, edge(end) - 17 - 3 * k, 0.0026)], 0.022, "lock", 5, 0.75)
    for k, turn in enumerate((52, 64, 76, 88, 100, 112, 124)):  # one long lock beside the other, all the same way
        top, low = edge(turn), s.bottom(turn + 27) + 4
        way = lambda q: top + (low - top) * q  # noqa: E731
        s.both([(turn, top - 1.0, 0.0010), (turn + 9, way(0.20), 0.0026), (turn + 9, way(0.38), 0.0032), (turn + 21, way(0.58), 0.0036), (turn + 20, way(0.78), 0.0038), (turn + 28, low, 0.0030)], 0.034, "wave", 8, 0.85, hang=0.007)
    for turn in (140, 154, 168):
        top = edge(turn)
        s.both([(turn, top - 1.0, 0.0010), (turn + 7, top - 11, 0.0028), (turn - 1, top - 22, 0.0034), (turn + 9, -48, 0.0040), (turn + 5, s.bottom(turn + 7) + 5, 0.0030)], 0.036, "wave", 7, 0.88, hang=0.008)
    s.both([(58, edge(58) - 2, 0.001), (62, -14, 0.003), (60, -28, 0.004), (65, -37, 0.006)], 0.011, "wisp", 4, 0.8)
    for turn in (72, 104, 138, 163):  # ends that got away: the lower edge is no line
        low = s.bottom(turn)
        s.both([(turn - 3, low + 13, 0.0030), (turn + 1, low + 4, 0.0060), (turn + 2, low - 1, 0.0070)], 0.016, "wisp", 2, 0.9, hang=0.016)


def swept_back(s: Strips, band: tuple) -> None:
    """Combed back tightly to a bun, the ears free: the hairline fades over the brow and the temples, a few strands get away."""
    s.ceiling = edge = lambda turn: s.below(band, turn)  # noqa: E731
    for turn in np.arange(5, 62, 9.0):
        top = edge(turn)
        s.both([(turn + 8, top - 0.3, 0.0008), (turn + 4, top - 3.0, 0.0018), (turn, top - 7.0, 0.0006)], 0.022, "short", 3, 1.0)
    s.both([(50, edge(50) - 1.0, 0.0010), (58, edge(58) - 9, 0.0035), (63, -16, 0.0045), (59, -30, 0.0050), (52, -41, 0.0060)], 0.010, "wisp", 6, 0.70, hang=0.006)  # a loose strand on either side; a whole lock looks like whiskers
    for turn, low in ((66, -12), (73, -18), (80, -14)):  # before the ear, drawn back
        s.both([(turn + 16, edge(turn + 16) - 0.5, 0.0006), (turn + 7, (edge(turn) + low) / 2 + 3, 0.0032), (turn - 1, low, 0.0012)], 0.020, "short", 4, 1.0)
    s.both([(70, edge(70) - 1, 0.001), (67, -16, 0.003), (71, -28, 0.004), (66, -40, 0.007)], 0.010, "wisp", 5, 0.8)
    for start, rise in ((100, -4), (108, -16), (118, -30)):  # drawn back into the knot
        s.both([(start, rise, 0.0014), ((start + 172) / 2, rise * 0.55 - 14, 0.0040), (164, -28 + 0.1 * rise, 0.0075), (173, -30, 0.0130)], 0.024, "lock", 4, 0.75)
    for turn in (118, 130, 142, 154, 166, 177):  # up from the nape
        s.both([(turn + 5, -30, 0.0035), (turn + 2, -44, 0.0035), (turn, -57, 0.0010)], 0.026, "short", 3, 1.0)


def parted(s: Strips) -> None:
    """Under a scarf: parted in the middle and drawn to both sides."""
    for start, rise in ((2, 30), (3, 24), (4, 18), (6, 13)):  # down to the temples in a bow, not straight across like straw
        s.both([(start, rise, 0.0012), (16, rise - 3, 0.0026), (34, rise - 13, 0.0028), (50, rise - 28, 0.0020)], 0.026, "lock", 5, 0.90)
    for turn in (5, 16, 27, 38, 48):  # the hairline itself
        rise = float(np.interp(turn, [0, 30, 47], [8, 4, -7]))
        s.both([(turn + 9, rise + 9, 0.0016), (turn + 5, rise + 3, 0.0016), (turn + 1, rise - 2, 0.0006)], 0.022, "short", 3, 1.0)
    s.both([(56, 4, 0.002), (60, -10, 0.003), (57, -24, 0.003), (60, -33, 0.005)], 0.010, "wisp", 4, 0.8)


def cropped(s: Strips, ear: float = 1.612) -> None:
    """A man's short hair where it ends: a haze of single hairs before the ear. Across the nape the painted edge is soft enough; strips
    there stand apart from it on the neck."""
    for turn, end in ((58, ear + 0.014), (63, ear + 0.006), (68, ear + 0.002)):
        low = s.height(turn, end)
        s.both([(turn + 3, low + 13, 0.0064), (turn + 1, low + 5, 0.0052), (turn - 1, low - 3, 0.0012)], 0.015, "short", 3, 1.0)
