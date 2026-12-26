"""A stand-in for Blender's mathutils: the vectors, matrices and the noise that KESTREL's kits use, for dry_run.py only. The noise is another one than Blender's,
so snow and wear lie differently."""

import math
import types
import sys


class Vector:
    __slots__ = ('v',)

    def __init__(s, v=(0, 0, 0)):
        s.v = [float(a) for a in v]
    x = property(lambda s: s.v[0], lambda s, a: s.v.__setitem__(0, a))
    y = property(lambda s: s.v[1], lambda s, a: s.v.__setitem__(1, a))
    z = property(lambda s: s.v[2], lambda s, a: s.v.__setitem__(2, a))

    def __iter__(s):
        return iter(s.v)

    def __getitem__(s, k):
        return s.v[k]

    def __setitem__(s, k, a):
        s.v[k] = a

    def __len__(s):
        return len(s.v)

    def __add__(s, o):
        return Vector([a + b for a, b in zip(s.v, o)])
    __radd__ = __add__

    def __sub__(s, o):
        return Vector([a - b for a, b in zip(s.v, o)])

    def __neg__(s):
        return Vector([-a for a in s.v])

    def __mul__(s, k):
        return Vector([a * k for a in s.v])
    __rmul__ = __mul__

    def __truediv__(s, k):
        return Vector([a / k for a in s.v])

    def __lt__(s, o):
        return s.v < list(o)

    def dot(s, o):
        return sum((a * b for a, b in zip(s.v, o)))

    def cross(s, o):
        a, b, c = s.v
        d, e, f = o
        return Vector((b * f - c * e, c * d - a * f, a * e - b * d))
    length = property(lambda s: math.sqrt(sum((a * a for a in s.v))))

    def normalized(s):
        n = s.length
        return Vector([a / n for a in s.v]) if n > 1e-12 else Vector((0, 0, 0))

    def angle(s, o):
        return math.acos(max(-1, min(1, s.dot(o) / (s.length * Vector(o).length))))

    def copy(s):
        return Vector(s.v)

    def __repr__(s):
        return 'V(%.3f %.3f %.3f)' % tuple(s.v)


class Matrix:

    def __init__(s, r):
        s.r = [list(map(float, a)) for a in r]

    @staticmethod
    def Identity(n):
        return Matrix([[float(i == j) for j in range(n)] for i in range(n)])

    def __matmul__(s, o):
        if isinstance(o, Vector):
            return Vector([sum((a * b for a, b in zip(r, o))) for r in s.r])
        t = list(zip(*o.r))
        return Matrix([[sum((a * b for a, b in zip(r, c))) for c in t] for r in s.r])

    def transposed(s):
        return Matrix(list(zip(*s.r)))

    def copy(s):
        return Matrix(s.r)


def _hash(i, j, k):
    n = math.sin(i * 127.1 + j * 311.7 + k * 74.7) * 43758.5453
    return 2 * (n - math.floor(n)) - 1


def _noise(p):
    x, y, z = p
    i, j, k = map(math.floor, (x, y, z))
    f = [a - b for a, b in zip((x, y, z), (i, j, k))]
    u, v, w = [t * t * (3 - 2 * t) for t in f]
    l = lambda a, b, t: a + (b - a) * t
    return 0.7 * l(l(l(_hash(i, j, k), _hash(i + 1, j, k), u), l(_hash(i, j + 1, k), _hash(i + 1, j + 1, k), u), v), l(l(_hash(i, j, k + 1), _hash(i + 1, j, k + 1), u), l(_hash(i, j + 1, k + 1), _hash(i + 1, j + 1, k + 1), u), v), w)

noise = types.ModuleType('mathutils.noise')
noise.noise = _noise
noise.random = lambda: 0.5
sys.modules['mathutils.noise'] = noise


def _geometry():
    """mathutils.geometry, made when somebody asks for it: only car bodies do, and it needs scipy."""
    import sys
    import types

    module = types.ModuleType('mathutils.geometry')

    def later(*a, **k):
        from triangulation import delaunay_2d_cdt
        return delaunay_2d_cdt(*a, **k)

    module.delaunay_2d_cdt = later
    sys.modules['mathutils.geometry'] = module
    return module


geometry = _geometry()
