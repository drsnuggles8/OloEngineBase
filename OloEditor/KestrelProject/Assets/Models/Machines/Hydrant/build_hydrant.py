"""KESTREL snowmaking hydrant and hose run: two standpipes with their valves, a numbered post, and hose to lie across the snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_hydrant.py

See README.md beside this file for where a hose run joins a hydrant or a gun.
"""

import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_machine_kit as mk  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

DEEP = slope.PROP_FOUNDATION
RUN = 4.0  # a hose run's length along Z


def hydrant(snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    # Water on the right, air on the left; the air line is the thinner.
    for x, r, wheel in ((0.17, 0.040, 0.085), (-0.17, 0.031, 0.070)):
        b.tube((x, -DEEP, 0), (x, 0.40, 0), r, mk.ZINC, sides=20)
        b.lathe((x, 0.055, 0), (0, 1, 0), [(r, 0.0), (r * 1.9, 0.0), (r * 1.95, 0.004), (r * 1.95, 0.014), (r * 1.85, 0.018), (r, 0.022)], mk.GREY, segments=24)
        for k in range(4):
            a = math.tau * (k + 0.5) / 4
            b.tube((x + math.cos(a) * r * 1.55, 0.070, math.sin(a) * r * 1.55), (x + math.cos(a) * r * 1.55, 0.084, math.sin(a) * r * 1.55), 0.0085, mk.ZINC, sides=6)
        mk.gate_valve(b, (x, 0.50, 0), (0, 1, 0), (0, 0, -1), r, wheel)
        top = 0.50 + r * 2.2
        b.pipe([(x, top - 0.005, 0), (x, top + 0.115, 0), (x, top + 0.115, 0.145)], r * 0.92, mk.ZINC, sides=18, bend=0.075, steps=7)
        mk.hose_coupling(b, (x, top + 0.115, 0.170), (0, 0, 1), r * 0.92)
        # The cap hangs on its chain while a hose is on, or closes the mouth.
        b.lathe((x, top + 0.115, 0.215), (0, 0, 1), [(r * 1.28, 0.0), (r * 1.30, 0.018), (r * 0.7, 0.030), (0.0, 0.032)], mk.BRASS, segments=22)
        slope.hang(b, (x + r * 1.2, top + 0.105, 0.225), (x + r * 1.1, top + 0.02, 0.02), 0.055, 0.0028, mk.STEEL, n=6, sides=4)
    b.box((0, 0.265, 0), (0.46, 0.045, 0.016), mk.GREY, bevel=0.003)  # the clamp that ties the pipes to the post
    for x in (-0.17, 0.17):
        b.box((x, 0.265, 0.030), (0.115, 0.045, 0.010), mk.GREY, bevel=0.003)
    mk.gauge(b, (0.17, 0.845, 0.0), (0.35, 0.0, 1.0), 0.036)
    # The post: seen over a metre of snow, red-topped, with the hydrant's number and a hook for the hose.
    z = -0.155
    b.box((0, (1.98 - DEEP) / 2, z), (0.090, 1.98 + DEEP, 0.090), mk.WOOD, bevel=0.009)
    b.box((0, 1.90, z), (0.094, 0.17, 0.094), mk.RED, bevel=0.009)
    for yaw in (0, 180):
        with b.push((0, 0, z), yaw):
            b.picture(-0.115, 1.48, 0.23, 0.1725, 0.0565, 0.0105, "TrimSigns:hydrant", mk.ZINC, margin=0.004, chamfer=0.001)
    mk.coil(b, (0, 1.236, z - 0.045))  # spare hose
    b.pipe([(0, 1.225, z - 0.030), (0, 1.225, z - 0.275), (0, 1.285, z - 0.290)], 0.0105, mk.STEEL, sides=10, bend=0.03, steps=4)
    if snow:
        slope.snow_pad(b, -0.045, 0.045, z - 0.045, z + 0.045, 1.988, snow * 0.26, 2.0)
        for x, r in ((0.17, 0.040), (-0.17, 0.031)):
            y = 0.50 + r * 2.2 + 0.115 + r * 0.92
            slope.snow_line(b, (x, y - 0.004, 0.050), (x, y + 0.006, 0.228), r * 1.7, snow * 0.15, 3.0 + x)
        slope.snow_mound(b, 0, -0.07, 0.62, 0.58, 0.30, 4.0)
        slope.snow_on(b, -0.105, 0.100, z - 0.205, z - 0.055, 1.226, 0.046, 6.0, bare=0.10, cell=0.022)
    return b


def hose_run(snow: float = 0.0) -> art.Builder:
    """Both hoses over 4 m of snow, from (±0.17, -RUN/2) to (±0.17, +RUN/2), with a coupling at the near end."""
    b = art.Builder(finish=True)
    y, h = mk.HOSE + 0.003, RUN / 2
    lines = (
        (0.17, mk.CANVAS, [(0.17, -h), (0.17, -h + 0.45), (0.36, -0.95), (0.12, -0.10), (0.40, 0.75), (0.17, h - 0.45), (0.17, h)]),
        (-0.17, mk.RUBBER, [(-0.17, -h), (-0.17, -h + 0.40), (-0.05, -1.05), (-0.42, -0.25), (-0.12, 0.62), (-0.17, h - 0.40), (-0.17, h)]),
    )
    for x, material, points in lines:
        mk.hose(b, [(px, y, pz) for px, pz in points], material=material, step=0.095, sides=11, seed=3.0 + x)
        mk.hose_coupling(b, (x, y, -h + 0.03), (0, 0, 1))
        b.tube((x, y, h - 0.004), (x, y, h), mk.HOSE * 0.97, mk.STEEL, sides=8)  # its end, where no other run follows
    if snow:
        for k, (x, z, rx, rz) in enumerate(((0.28, -0.85, 0.34, 0.42), (-0.30, -0.10, 0.36, 0.46), (0.30, 0.95, 0.32, 0.40), (-0.14, 1.35, 0.30, 0.34))):
            slope.snow_mound(b, x, z, rx, rz, 0.090, 3.0 + k, below=0.25)
    return b


if __name__ == "__main__":
    art.run(__file__, {"Hydrant": hydrant(), "HydrantSnow": hydrant(0.34), "HoseRun": hose_run(), "HoseRunSnow": hose_run(0.34)})
