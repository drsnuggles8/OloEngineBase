"""Skis and poles of about 1975 (#2380): plastic and metal, straight, printed all over, with a softly bent tip and a binding one steps into. For racks and stands."""

from __future__ import annotations

import math

import kestrel_seventies_ski_sheets as sheets
from kestrel_art import SHEET, Builder, to_blender

DESIGNS = sheets.DESIGNS
SOLE, EDGE, ALLOY, BLACK, RED, YELLOW = (f"TrimSkiSeventies:{n}" for n in ("sole", "edge", "alloy", "black", "red", "yellow"))
STATIONS = (0.0, 0.16, 0.42, 0.70, 0.860, 0.895, 0.922, 0.946, 0.966, 0.983, 0.995, 1.0)  # close together where the tip bends


def section(f: float):
    """(half width, thickness, rise of the sole) at the share `f` of a ski's length from its tail."""
    ease = lambda t: t * t * (3 - 2 * t)  # noqa: E731
    half = 0.0365 + (0.0338 - 0.0365) * ease(min(1.0, f / 0.42)) if f < 0.42 else 0.0338 + (0.0425 - 0.0338) * ease(min(1.0, (f - 0.42) / 0.46))
    if f > 0.90:
        half *= math.sqrt(max(0.0, 1 - ((f - 0.90) / 0.10) ** 2.6)) * 0.97 + 0.03
    thick = 0.0085 + 0.0125 * math.exp(-(((f - 0.46) / 0.20) ** 2)) - 0.0025 * max(0.0, (f - 0.88) / 0.12)
    t = max(0.0, (f - 0.865) / 0.135)
    return half, thick, 0.007 * math.sin(math.pi * min(1.0, f / 0.87)) + 0.066 * t ** 2.1


def ski(b: Builder, length: float, design: str, binding: bool = True):
    """One ski: +Y from its tail at the origin to the tip, +Z its printed side."""
    band, (sheet, name) = f"TrimSkiSeventies:{design}", ("TrimSkiSeventies", design)
    strip = sheets.TRIMS[sheet][name]
    v0, v1 = 1 - (strip.y1 - 2) / SHEET, 1 - (strip.y0 + 2) / SHEET
    rows = []
    for f in STATIONS:
        half, thick, rise = section(f)
        e = 1e-3
        tilt = math.atan2(section(min(1.0, f + e))[2] - section(max(0.0, f - e))[2], (min(1.0, f + e) - max(0.0, f - e)) * length)
        at = lambda x, z, y=f * length, r=rise, c=math.cos(tilt), s=math.sin(tilt): (x, y - z * s, r + z * c)  # noqa: E731
        rows.append(([at(-half, 0.0), at(half, 0.0), at(half - 0.0012, thick), at(-half + 0.0012, thick)], f))
    lines = [[b.bm.verts.new(to_blender(b.world(p))) for p in ring] for ring, _ in rows]
    made = {SOLE: [], EDGE: [], band: []}
    for (a, fa), (c, fc) in zip(zip(lines, (f for _, f in rows)), list(zip(lines, (f for _, f in rows)))[1:]):
        for k, material in enumerate((SOLE, EDGE, band, EDGE)):
            j = (k + 1) % 4
            face = b.bm.faces.new([a[k], c[k], c[j], a[j]])
            made[material].append(face)
            if material == band:
                uv = {a[k]: (fa, 0.0), a[j]: (fa, 1.0), c[j]: (fc, 1.0), c[k]: (fc, 0.0)}
                face[b._explicit] = 1
                for loop in face.loops:
                    u, t = uv[loop.vert]
                    loop[b._uv].uv = (0.001 + 0.998 * u, v0 + (v1 - v0) * t)
    ends = [b.bm.faces.new(lines[0]), b.bm.faces.new(lines[-1][::-1])]
    made[EDGE] += ends
    for material, faces in made.items():
        b._paint(faces, material)
    if binding:
        half, thick, rise = section(0.47)
        top = rise + thick
        toe, heel = 0.535 * length, 0.535 * length - 0.315
        b.box((0, toe + 0.025, top + 0.004), (0.058, 0.110, 0.008), ALLOY)
        b.box((0, toe + 0.030, top + 0.027), (0.052, 0.066, 0.040), RED, bevel=0.008)
        b.box((0, heel - 0.016, top + 0.004), (0.058, 0.140, 0.008), ALLOY)
        b.box((0, heel - 0.026, top + 0.034), (0.048, 0.064, 0.056), BLACK, bevel=0.009)
        b.box((0, heel - 0.060, top + 0.052), (0.036, 0.036, 0.018), YELLOW)


def poles(b: Builder, length: float, colour: str = RED):
    """A pair of poles side by side, standing on their points: tubes of light metal, small plastic baskets, moulded grips with a guard."""
    for x in (-0.012, 0.012):
        b.tube((x, 0, 0), (x, 0.06, 0), 0.0025, ALLOY, sides=3, radius_b=0.0055, caps=False)
        b.tube((x, 0.05, 0), (x * 1.5, length - 0.12, 0), 0.0072, colour, sides=6, radius_b=0.0088, caps=False)
        b.lathe((x, 0.085, 0.004 * (1 if x > 0 else -1)), (0, 1, 0), [(0.009, 0.010), (0.041, 0.0), (0.009, -0.004)], BLACK, segments=9)
        b.lathe((x * 1.5, length - 0.135, 0), (0, 1, 0), [(0.023, 0.0), (0.0145, 0.018), (0.0160, 0.110), (0.0205, 0.128), (0.0, 0.138)], BLACK, segments=7)
