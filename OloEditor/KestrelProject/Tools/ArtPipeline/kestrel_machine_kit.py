"""Pipework, valves, hoses, wheels and tracks for the snow machines of the early 1960s (#2147 part 2).

Everything on a gun or a hydrant draws from TrimLift, with TrimSigns for a gauge face or a number. A hose is a
rubber tube with canvas woven round it; valves are cast with a spoked handwheel. No part copies a maker's.
"""

from __future__ import annotations

import json
import math

import kestrel_art as art
import kestrel_lift_kit as lift
import kestrel_slope_sheets  # noqa: F401  (adds TrimSigns)
from kestrel_art import Builder

GREY, ZINC, STEEL, RUBBER, RED, WOOD = lift.GREY, lift.ZINC, lift.STEEL, lift.RUBBER, lift.RED, lift.SLATS[1]
BRASS, IRON = "TrimLift:brass", "TrimLift:black"
CANVAS = "TrimLift:concrete"  # the woven jacket of a water hose, bleached grey
HOSE = 0.031  # a hose's radius
ALPHA = {"CarGlass": 0.34}  # what one looks through


def _see_through(bind):
    """kestrel_art.bind_library writes opaque materials only; this adds the blend that glass needs."""
    def bound(descriptor, destination):
        bind(descriptor, destination)
        doc = json.loads(descriptor.read_text(encoding="utf-8"))
        glass = [m for m in doc.get("materials", []) if m["name"] in ALPHA]
        for mat in glass:
            mat["alphaMode"] = "BLEND"
            mat["pbrMetallicRoughness"]["baseColorFactor"][3] = ALPHA[mat["name"]]
        if glass:
            descriptor.write_text(json.dumps(doc, indent=1) + "\n", encoding="utf-8", newline="\n")

    bound.see_through = True
    return bound


if not getattr(art.bind_library, "see_through", False):
    art.bind_library = _see_through(art.bind_library)


def headlamp(b: Builder, at, facing=(0, 0, 1), radius: float = 0.092, bowl: str = "TrimMachine:roof", rim: str = "TrimMachine:grouser", dark: str = "TrimMachine:frame", segments: int = 32):
    """A headlamp as it is built: a pressed bowl, a rolled rim with its screw, a domed glass, and behind it the silvered reflector with
    the bulb in its socket. `at` is the middle of the glass's rim."""
    r = radius
    b.push_axes(at, unit((facing[2], 0, -facing[0])), (0, 1, 0))
    b.lathe((0, 0, 0), (0, 0, 1), [(0.0, -1.10 * r), (0.30 * r, -1.07 * r), (0.62 * r, -0.90 * r), (0.86 * r, -0.58 * r), (0.98 * r, -0.16 * r), (1.00 * r, -0.05 * r)], bowl, segments=segments)
    b.lathe((0, 0, 0), (0, 0, 1), [(1.00 * r, -0.09 * r), (1.09 * r, -0.05 * r), (1.13 * r, 0.05 * r), (1.09 * r, 0.16 * r), (1.00 * r, 0.20 * r), (0.955 * r, 0.14 * r), (0.955 * r, 0.02 * r)], rim, segments=segments)
    b.lathe((0, 0, 0), (0, 0, 1), [(0.957 * r, 0.10 * r), (0.90 * r, 0.17 * r), (0.70 * r, 0.27 * r), (0.40 * r, 0.35 * r), (0.0, 0.385 * r)], "CarGlass", segments=segments)
    # The reflector is seen from its open side: its profile runs down the axis, so its inside is its outside.
    b.lathe((0, 0, 0), (0, 0, 1), [(0.95 * r * math.sqrt(1 - q), 0.05 * r - 0.86 * r * q) for q in (0.0, 0.14, 0.32, 0.54, 0.76, 0.92)] + [(0.0, -0.81 * r)], "Reflector", segments=segments * 3 // 4)
    b.lathe((0, 0, 0), (0, 0, 1), [(0.13 * r, -0.80 * r), (0.15 * r, -0.62 * r), (0.11 * r, -0.50 * r), (0.0, -0.46 * r)], dark, segments=12)
    b.lathe((0, 0, 0), (0, 0, 1), [(0.09 * r, -0.50 * r), (0.155 * r, -0.36 * r), (0.150 * r, -0.24 * r), (0.09 * r, -0.14 * r), (0.0, -0.11 * r)], "Reflector", segments=12)
    b.tube((0, -1.10 * r, 0.10 * r), (0, -1.10 * r, 0.24 * r), 0.045 * r, rim, sides=8)
    b.pop()


def unit(v):
    n = math.sqrt(sum(c * c for c in v))
    return tuple(c / n for c in v)


def along(p, v, t: float):
    return tuple(a + b * t for a, b in zip(p, v))


def handwheel(b: Builder, center, axis, radius: float = 0.075, material: str = RED, spokes: int = 4):
    """A cast handwheel on its spindle; `axis` points away from the valve."""
    ax = unit(axis)
    b.torus(center, ax, radius, 0.0085, material, segments=14, sides=5)
    b.push_axes(center, (ax[1], ax[2], ax[0]) if abs(ax[1]) < 0.9 else (1, 0, 0), ax)
    for k in range(spokes):
        a = math.tau * k / spokes
        b.beam((math.cos(a) * 0.010, -0.004, math.sin(a) * 0.010), (math.cos(a) * (radius - 0.004), 0.0, math.sin(a) * (radius - 0.004)), 0.0075, 0.012, material)
    b.lathe((0, 0, 0), (0, 1, 0), [(0.0, -0.016), (0.016, -0.016), (0.016, 0.006), (0.009, 0.012), (0.0, 0.013)], material, segments=10)
    b.pop()


def gate_valve(b: Builder, at, flow, stem, radius: float = 0.040, wheel: float = 0.075, material: str = GREY):
    """A flanged gate valve with its middle at `at`: water runs along `flow`, the spindle stands along `stem`."""
    f, s = unit(flow), unit(stem)
    r = radius
    b.lathe(at, f, [(r * 0.8, -r * 2.2), (r * 1.7, -r * 2.2), (r * 1.7, -r * 1.75), (r * 1.05, -r * 1.7), (r * 1.05, -r * 0.9), (r * 1.35, -r * 0.5), (r * 1.35, r * 0.5), (r * 1.05, r * 0.9), (r * 1.05, r * 1.7), (r * 1.7, r * 1.75), (r * 1.7, r * 2.2), (r * 0.8, r * 2.2)], material, segments=14)
    b.lathe(at, s, [(r * 0.95, 0.0), (r * 0.95, r * 1.35), (r * 1.30, r * 1.42), (r * 1.30, r * 1.80), (r * 0.62, r * 1.95), (r * 0.48, r * 2.9), (r * 0.34, r * 3.0), (0.0, r * 3.0)], material, segments=12)
    top = along(at, s, r * 3.0 + 0.055)
    b.tube(along(at, s, r * 2.8), top, 0.0065, STEEL, sides=7)
    handwheel(b, top, s, wheel)
    for sign in (-1, 1):
        ring = along(at, f, sign * r * 1.98)
        b.push_axes(ring, unit((f[1], f[2], f[0])), f)
        for k in range(4):
            a = math.tau * (k + 0.5) / 4
            b.tube((math.cos(a) * r * 1.42, -r * 0.42, math.sin(a) * r * 1.42), (math.cos(a) * r * 1.42, r * 0.42, math.sin(a) * r * 1.42), 0.0060, ZINC, sides=6)
        b.pop()


def hose_coupling(b: Builder, at, axis, radius: float = HOSE):
    """A pair of brass lug couplings where two hoses meet or a hose meets a pipe."""
    r = radius
    b.lathe(at, axis, [(r * 0.9, -0.055), (r * 1.18, -0.052), (r * 1.18, -0.020), (r * 1.55, -0.017), (r * 1.55, 0.017), (r * 1.18, 0.020), (r * 1.18, 0.052), (r * 0.9, 0.055)], BRASS, segments=14)
    ax = unit(axis)
    b.push_axes(at, unit((ax[1], ax[2], ax[0])), ax)
    for k in range(3):
        a = math.tau * k / 3
        b.box((math.cos(a) * r * 1.62, 0, math.sin(a) * r * 1.62), (0.018, 0.020, 0.018), BRASS, yaw=-math.degrees(a), bevel=0.003)
    b.pop()


def hose(b: Builder, points, radius: float = HOSE, material: str = RUBBER, bend: float = 0.22, sides: int = 7, steps: int = 5):
    """A hose lying where it was dropped."""
    b.pipe(points, radius, material, sides=sides, bend=bend, steps=steps, caps=False)


def gauge(b: Builder, center, facing, radius: float = 0.034):
    """A pressure gauge on its stub, dial towards `facing`."""
    from kestrel_slope_kit import pictured

    f = unit(facing)
    b.push_axes(center, unit((f[2], 0.0, -f[0])), (0, 1, 0))
    b.lathe((0, 0, 0), (0, 0, 1), [(0.0, -0.016), (radius * 0.96, -0.016), (radius * 1.06, -0.012), (radius * 1.06, 0.008), (radius * 0.94, 0.010)], BRASS, segments=16)
    n = 16
    ring = [(math.cos(math.tau * k / n) * radius * 0.95, math.sin(math.tau * k / n) * radius * 0.95, 0.0085) for k in range(n)]
    pictured(b, ring, "TrimSigns:gauge", (-radius * 1.1, -radius * 1.28, radius * 1.1, radius * 1.28))
    b.tube((0, -radius * 1.0, 0), (0, -radius * 1.0 - 0.035, 0), 0.0065, BRASS_TUBE, sides=6)
    b.pop()


BRASS_TUBE = ZINC  # a cell of the sheet cannot wrap a tube, so small stubs are zinc
