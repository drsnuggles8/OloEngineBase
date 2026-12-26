"""Does a moving part pass through anything? Builds both without Blender and tests their surfaces against each other (#2353).

    python touching.py <build_script.py> "<what stands still>" "<what moves, with {} for its position>" from to step ["<except: an expression in x, y, z>"]

    python touching.py .../FastQuad/build_fast_quad.py "without_hood(99)" "made(fast.hood, {})" 0 100 5 "abs(x) > 1.06 or (y + 2.28) ** 2 + (z - 0.26) ** 2 < 0.007"

Both calls return a Builder. It prints, for every position, how many edges of one go through a face of the other and where, and ends with 1 if any do. `except` leaves out places
where the two are meant to meet: a hinge, a joint.
"""

from __future__ import annotations

import sys

import dry_run  # first: it puts the stand-ins for Blender's modules on the path
import numpy as np


def solid(b):
    points, _, _ = dry_run.triangles(b)
    return points


def crossings(edges_of, faces):
    """Where edges of one set of triangles go through the triangles of the other."""
    a = edges_of.reshape(-1, 3)
    b = np.roll(edges_of, -1, axis=1).reshape(-1, 3)
    # Only what lies in the space both share can touch.
    inside = (np.minimum(a, b) <= faces.max((0, 1))).all(1) & (np.maximum(a, b) >= faces.min((0, 1))).all(1)
    a, b = a[inside], b[inside]
    if not len(a):
        return np.empty((0, 3))
    faces = faces[(faces.min(1) <= np.maximum(a, b).max(0)).all(1) & (faces.max(1) >= np.minimum(a, b).min(0)).all(1)]
    low, high = faces.min(1), faces.max(1)
    found = []
    for start in range(0, len(a), 400):
        p, q = a[start : start + 400], b[start : start + 400]
        near = ((np.minimum(p, q)[:, None] <= high[None]) & (np.maximum(p, q)[:, None] >= low[None])).all(2)
        i, j = np.nonzero(near)
        if not len(i):
            continue
        o, d = p[i], q[i] - p[i]
        v0, e1, e2 = faces[j, 0], faces[j, 1] - faces[j, 0], faces[j, 2] - faces[j, 0]
        h = np.cross(d, e2)
        det = (e1 * h).sum(1)
        ok = np.abs(det) > 1e-12
        o, d, v0, e1, e2, h, det = (part[ok] for part in (o, d, v0, e1, e2, h, det))
        s = o - v0
        u = (s * h).sum(1) / det
        r = np.cross(s, e1)
        v = (d * r).sum(1) / det
        t = (e2 * r).sum(1) / det
        hit = (u >= 0) & (v >= 0) & (u + v <= 1) & (t >= 0) & (t <= 1)
        found.append((o + d * t[:, None])[hit])
    return np.concatenate(found) if found else np.empty((0, 3))


def main() -> int:
    if len(sys.argv) < 7:
        print(__doc__)
        return 2
    script, still, moves, first, last, step = sys.argv[1:7]
    allowed = sys.argv[7] if len(sys.argv) > 7 else "False"
    rest, bad = solid(dry_run.build(script, still)), 0
    for position in np.arange(float(first), float(last) + 1e-6, float(step)):
        part = solid(dry_run.build(script, moves.format(position)))
        at = np.concatenate([crossings(part, rest), crossings(rest, part)])
        keep = np.array([not eval(allowed, {"abs": abs, "x": x, "y": y, "z": z}) for x, y, z in at], bool)  # noqa: S307
        at = at[keep] if len(at) else at
        places = sorted({tuple(np.round(p, 2)) for p in at})
        print(f"{position:6.1f}: " + (f"{len(at)} contacts near {[tuple(float(c) for c in p) for p in places[:6]]}" if len(at) else "free"), flush=True)
        bad += bool(len(at))
    return int(bad > 0)


if __name__ == "__main__":
    sys.exit(main())
