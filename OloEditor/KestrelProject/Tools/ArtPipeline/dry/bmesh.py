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


class Elements(list):

    def __init__(s, make):
        s.make = make
        s.layers = types.SimpleNamespace(int=types.SimpleNamespace(new=lambda n: n), uv=types.SimpleNamespace(new=lambda n: n), float_vector=types.SimpleNamespace(new=lambda n: n))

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

ops = types.SimpleNamespace(recalc_face_normals=recalc, bevel=bevel, remove_doubles=lambda *a, **k: None)
