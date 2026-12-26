"""Stands in for `mathutils.geometry.delaunay_2d_cdt`, so that bodies cut from a smooth surface (kestrel_shell) are built without Blender too. Needs scipy.

scipy joins the points; an edge that has to be there and is not is brought in by turning the diagonals it crosses (Sloan, 1993). Triangles differ from Blender's where
several are equally good, and nowhere else.
"""

import numpy as np
from scipy.spatial import Delaunay


def _side(p, q, r):
    return (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0])


def delaunay_2d_cdt(points, edges, faces, output_type, epsilon, need_ids):
    at = [(float(p[0]), float(p[1])) for p in points]
    mesh = Delaunay(np.array(at))
    if len(mesh.coplanar):
        k, _, other = (int(v) for v in mesh.coplanar[0])
        return at, [], [], [[i] if i != k else [k, other] for i in range(len(at))], [], []
    corners = [list(map(int, t)) for t in mesh.simplices]
    corners = [t if _side(*(at[i] for i in t)) > 0 else t[::-1] for t in corners]
    of, round_ = {}, [set() for _ in at]  # directed edge -> its triangle; the triangles round a point

    def add(k):
        t = corners[k]
        for i in range(3):
            of[t[i], t[(i + 1) % 3]] = k
            round_[t[i]].add(k)

    def drop(k):
        t = corners[k]
        for i in range(3):
            of.pop((t[i], t[(i + 1) % 3]), None)
            round_[t[i]].discard(k)

    for k in range(len(corners)):
        add(k)
    fixed, crossing = set(), []

    def there(a, b):
        return (a, b) in of or (b, a) in of

    def force(a, b):
        if a == b:
            return
        if there(a, b):
            fixed.add((min(a, b), max(a, b)))
            return
        p, q = at[a], at[b]
        length = ((q[0] - p[0]) ** 2 + (q[1] - p[1]) ** 2) ** 0.5
        near = epsilon * length
        # Out of a's triangles the one the edge leaves through; then from triangle to triangle to b.
        cut = []
        for k in round_[a]:
            t = corners[k]
            i = t.index(a)
            u, v = t[(i + 1) % 3], t[(i + 2) % 3]
            for w in (u, v):  # it runs through a point: two edges then
                s = _side(p, q, at[w])
                if abs(s) <= near and (at[w][0] - p[0]) * (q[0] - p[0]) + (at[w][1] - p[1]) * (q[1] - p[1]) > 0:
                    force(a, w)
                    force(w, b)
                    return
            if _side(p, q, at[u]) < 0 < _side(p, q, at[v]):
                cut.append((u, v))
                break
        else:
            raise RuntimeError("an edge leaves the points' hull")
        while True:
            u, v = cut[-1]
            t = corners[of[v, u]]
            w = next(i for i in t if i not in (u, v))
            if w == b:
                break
            s = _side(p, q, at[w])
            if abs(s) <= near:
                force(a, w)
                force(w, b)
                return
            cut.append((u, w) if s > 0 else (w, v))
        turns = 0
        while cut:
            u, v = cut.pop(0)
            if (min(u, v), max(u, v)) in fixed:
                crossing.append((a, b, u, v))
                return
            k, m = of[u, v], of[v, u]
            x = next(i for i in corners[k] if i not in (u, v))
            y = next(i for i in corners[m] if i not in (u, v))
            turns += 1
            if turns > 20000:
                raise RuntimeError("an edge does not come in")
            if _side(at[x], at[u], at[y]) <= 0 or _side(at[y], at[v], at[x]) <= 0:  # not convex yet: later
                cut.append((u, v))
                continue
            drop(k)
            drop(m)
            corners[k], corners[m] = [x, u, y], [y, v, x]
            add(k)
            add(m)
            sx, sy = _side(p, q, at[x]), _side(p, q, at[y])
            if a not in (x, y) and b not in (x, y) and sx * sy < 0:  # the new diagonal crosses it as well
                cut.append((x, y) if sx < 0 else (y, x))
        fixed.add((min(a, b), max(a, b)))

    for a, b in edges:
        force(int(a), int(b))
    origin = [[i] for i in range(len(at))]
    out = list(at)
    for a, b, u, v in crossing:  # as Blender does: a new point where two of them cross, which kestrel_shell reports with both curves' names
        p, q, r, s = (np.array(at[i]) for i in (a, b, u, v))
        t = _side(r, s, p) / (_side(r, s, p) - _side(r, s, q))
        out.append(tuple(p + t * (q - p)))
        origin.append([])
    return out, [], corners, origin, [], []
