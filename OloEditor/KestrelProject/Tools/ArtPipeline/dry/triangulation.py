"""A stand-in for Blender's mathutils.geometry.delaunay_2d_cdt, for dry_run.py only: kestrel_shell cuts car bodies with it (#2353). Needs scipy.

Delaunay's triangles first; then every wanted edge that is missing is put in by emptying the strip it crosses and filling both sides again. Where two wanted edges cross, or one
runs through a point, it says so as Blender's does: by handing back a point without an origin of its own.
"""

from __future__ import annotations

import numpy as np
from scipy.spatial import Delaunay


def _turn(p, a, b, c):
    return (p[b][0] - p[a][0]) * (p[c][1] - p[a][1]) - (p[b][1] - p[a][1]) * (p[c][0] - p[a][0])


def _in_circle(p, a, b, c, d):
    m = [[p[k][0] - p[d][0], p[k][1] - p[d][1]] for k in (a, b, c)]
    s = [x * x + y * y for x, y in m]
    value = s[0] * (m[1][0] * m[2][1] - m[2][0] * m[1][1]) - s[1] * (m[0][0] * m[2][1] - m[2][0] * m[0][1]) + s[2] * (m[0][0] * m[1][1] - m[1][0] * m[0][1])
    return value * (1 if _turn(p, a, b, c) > 0 else -1) > 0


def _fill(p, chain, a, b, out):
    """Triangles between the edge a-b and the points of one side of the strip."""
    if not chain:
        return
    best = 0
    for k in range(1, len(chain)):
        if _in_circle(p, a, b, chain[best], chain[k]):
            best = k
    c = chain[best]
    _fill(p, chain[:best], a, c, out)
    _fill(p, chain[best + 1 :], c, b, out)
    out.append((a, b, c) if _turn(p, a, b, c) > 0 else (a, c, b))


def delaunay_2d_cdt(verts, edges, faces, output_type, epsilon, need_ids=True):
    points = np.array([(v[0], v[1]) for v in verts], float)
    p = [tuple(q) for q in points.tolist()]
    trouble = []
    first = Delaunay(points)
    triangles, beside = {}, {}

    def add(t):
        key = add.count
        add.count += 1
        triangles[key] = t
        for k in range(3):
            beside[t[k], t[(k + 1) % 3]] = key

    def drop(key):
        t = triangles.pop(key)
        for k in range(3):
            if beside.get((t[k], t[(k + 1) % 3])) == key:
                del beside[t[k], t[(k + 1) % 3]]

    add.count = 0
    for t in first.simplices.tolist():
        turn = _turn(p, *t)
        if abs(turn) < 1e-16:
            continue
        add(tuple(t) if turn > 0 else (t[0], t[2], t[1]))
    wanted = {(min(e), max(e)) for e in edges}
    for a, b in sorted(wanted):
        if (a, b) in beside or (b, a) in beside:
            continue
        # The triangle at a through which the edge leaves.
        start = None
        for key, t in triangles.items():
            if a in t:
                k = t.index(a)
                r, l = t[(k + 1) % 3], t[(k + 2) % 3]
                if _turn(p, a, b, r) < 0 < _turn(p, a, b, l):
                    start = (key, r, l)
                    break
        if start is None:
            trouble.append(((p[a][0] + p[b][0]) / 2, (p[a][1] + p[b][1]) / 2))
            continue
        key, r, l = start
        right, left, gone = [r], [l], [key]
        ok = True
        while True:
            if (min(r, l), max(r, l)) in wanted:
                trouble.append(((p[r][0] + p[l][0]) / 2, (p[r][1] + p[l][1]) / 2))
                ok = False
                break
            key = beside.get((l, r))
            if key is None:
                trouble.append(p[r])
                ok = False
                break
            gone.append(key)
            c = next(v for v in triangles[key] if v not in (r, l))
            if c == b:
                break
            side = _turn(p, a, b, c)
            if abs(side) < 1e-14:
                trouble.append(p[c])
                ok = False
                break
            if side < 0:
                right.append(c)
                r = c
            else:
                left.append(c)
                l = c
        if not ok:
            continue
        for key in gone:
            drop(key)
        new = []
        _fill(p, right, a, b, new)
        _fill(p, left, a, b, new)
        for t in new:
            add(t)
    out = [list(q) for q in p] + [list(q) for q in trouble]
    return out, [], [list(t) for t in triangles.values()], [[k] for k in range(len(p))] + [[] for _ in trouble], [], []
