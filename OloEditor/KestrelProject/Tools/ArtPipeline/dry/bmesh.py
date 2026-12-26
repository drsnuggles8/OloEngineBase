"""A stand-in for Blender's bmesh, for dry_run.py only: vertices, faces, their orientation, and the few operators KESTREL's kits call. `bevel` returns the faces as
they are, so nothing gets a chamfer."""

import types
from mathutils import Vector


class Vertex:

    def __init__(s, co):
        s.co = Vector(co)
        s.link_faces = []
        s.index = 0


class Loop:

    def __init__(s, v):
        s.vert = v
        s.d = {}

    def __getitem__(s, k):
        return s.d.setdefault(k, types.SimpleNamespace(uv=(0, 0)))

    def __setitem__(s, k, a):
        s.d[k] = a


class Edge:

    def __init__(s, a, b, f):
        s.verts = (a, b)
        s.f = f

    def calc_length(s):
        return (s.verts[0].co - s.verts[1].co).length
    link_faces = property(lambda s: [f for f in s.verts[0].link_faces if f in s.verts[1].link_faces])


class Face:

    def __init__(s, vs):
        if len(set(map(id, vs))) != len(vs):
            raise ValueError('face: vertex twice')
        s.verts = list(vs)
        s.loops = [Loop(v) for v in vs]
        s.d = {}
        s.material_index = 0
        s.smooth = False
        s.normal_update()
        for v in vs:
            v.link_faces.append(s)

    def __getitem__(s, k):
        return s.d.get(k, 0)

    def __setitem__(s, k, a):
        s.d[k] = a

    def normal_update(s):
        n = [0, 0, 0]
        p = [v.co for v in s.verts]
        for a, b in zip(p, p[1:] + p[:1]):
            n[0] += (a.y - b.y) * (a.z + b.z)
            n[1] += (a.z - b.z) * (a.x + b.x)
            n[2] += (a.x - b.x) * (a.y + b.y)
        s.area = Vector(n).length / 2
        s.normal = Vector(n).normalized()

    def normal_flip(s):
        s.verts.reverse()
        s.loops.reverse()
        s.normal = -s.normal

    def calc_area(s):
        return s.area

    def calc_center_median(s):
        return sum((v.co for v in s.verts), Vector()) / len(s.verts)
    edges = property(lambda s: [Edge(a, b, s) for a, b in zip(s.verts, s.verts[1:] + s.verts[:1])])


class Layers:

    def new(s, n):
        return n

    def __getitem__(s, n):
        return n


class Elements(list):

    def __init__(s, make):
        s.make = make
        s.layers = types.SimpleNamespace(int=Layers(), uv=Layers(), float_vector=Layers())

    def new(s, a=(0, 0, 0)):
        x = s.make(a)
        s.append(x)
        return x

    def remove(s, x):
        for i in range(len(s) - 1, -1, -1):
            if s[i] is x:
                for v in getattr(x, 'verts', ()):
                    v.link_faces[:] = [f for f in v.link_faces if f is not x]
                del s[i]
                return


class Mesh:

    def __init__(s):
        s.verts = Elements(Vertex)
        s.faces = Elements(Face)
        s.loops = Elements(None)

    def normal_update(s):
        [f.normal_update() for f in s.faces]

    def free(s):
        pass

    def copy(s):
        new = Mesh()
        twin = {id(v): new.verts.new(v.co) for v in s.verts}
        for f in s.faces:
            g = new.faces.new([twin[id(v)] for v in f.verts])
            g.d, g.material_index, g.smooth = dict(f.d), f.material_index, f.smooth
            for a, b in zip(g.loops, f.loops):
                a.d = {k: types.SimpleNamespace(uv=q.uv) if hasattr(q, 'uv') else q for k, q in b.d.items()}
        return new

new = Mesh


def recalc(bm, faces):
    faces = list(faces)
    ids = {id(f) for f in faces}
    at = {}
    for f in faces:
        for a, b in zip(f.verts, f.verts[1:] + f.verts[:1]):
            at.setdefault(frozenset((id(a), id(b))), []).append((f, id(a)))
    seen = set()
    for s in faces:
        if id(s) in seen:
            continue
        seen.add(id(s))
        shell = [s]
        for f in shell:
            for a, b in zip(list(f.verts), f.verts[1:] + f.verts[:1]):
                for g, _ in at[frozenset((id(a), id(b)))]:
                    if g is f or id(g) in seen:
                        continue
                    seen.add(id(g))
                    shell.append(g)
                    vs = g.verts
                    k = next((i for i, v in enumerate(vs) if v is a))
                    if vs[(k + 1) % len(vs)] is b:
                        g.normal_flip()
        m = shell[0].verts[0].co
        vol = 0
        for f in shell:
            p = [v.co - m for v in f.verts]
            for a, b in zip(p[1:], p[2:]):
                vol += p[0].dot(a.cross(b))
        if vol < 0:
            [f.normal_flip() for f in shell]


def bevel(bm, geom, **k):
    fs = []
    seen = set()
    for g in geom:
        for f in g.link_faces if hasattr(g, 'link_faces') else []:
            if id(f) not in seen:
                seen.add(id(f))
                fs.append(f)
    return {'faces': fs}


def delete(bm, geom, context):
    gone = {id(f) for f in geom}
    bm.faces[:] = [f for f in bm.faces if id(f) not in gone]
    for v in bm.verts:
        v.link_faces[:] = [f for f in v.link_faces if id(f) not in gone]
    bm.verts[:] = [v for v in bm.verts if v.link_faces]


def create_icosphere(bm, subdivisions, radius):
    t = (1 + 5 ** 0.5) / 2
    points = [Vector(p).normalized() for p in ((-1, t, 0), (1, t, 0), (-1, -t, 0), (1, -t, 0), (0, -1, t), (0, 1, t), (0, -1, -t), (0, 1, -t), (t, 0, -1), (t, 0, 1), (-t, 0, -1), (-t, 0, 1))]
    faces = [(0, 11, 5), (0, 5, 1), (0, 1, 7), (0, 7, 10), (0, 10, 11), (1, 5, 9), (5, 11, 4), (11, 10, 2), (10, 7, 6), (7, 1, 8), (3, 9, 4), (3, 4, 2), (3, 2, 6), (3, 6, 8), (3, 8, 9), (4, 9, 5), (2, 4, 11),
             (6, 2, 10), (8, 6, 7), (9, 8, 1)]
    for _ in range(subdivisions - 1):
        middle, finer = {}, []

        def between(a, b):
            key = (min(a, b), max(a, b))
            if key not in middle:
                middle[key] = len(points)
                points.append((points[a] + points[b]).normalized())
            return middle[key]

        for a, b, c in faces:
            p, q, r = between(a, b), between(b, c), between(c, a)
            finer += [(a, p, r), (b, q, p), (c, r, q), (p, q, r)]
        faces = finer
    verts = [bm.verts.new(p * radius) for p in points]
    for f in faces:
        bm.faces.new([verts[k] for k in f])
    return {"verts": verts}


ops = types.SimpleNamespace(create_icosphere=create_icosphere, delete=delete, recalc_face_normals=recalc, bevel=bevel, remove_doubles=lambda *a, **k: None)
