"""KESTREL signposts: finger boards on a larch post where runs part, and the lift's own way out, bare and snowed.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_signpost.py

See README.md beside this file.
"""

import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_slope_kit as slope  # noqa: E402

# (picture, height of its lower edge, which way it points in its own picture, the board's turn about the post)
JUNCTION = [("arrowBlue", 2.34, 1, 16.0), ("arrowRed", 2.10, -1, -14.0), ("arrowBlack", 1.86, 1, -22.0), ("arrowHut", 1.62, -1, 9.0)]
WAY_OUT = [("arrowExit", 1.42, -1, 0.0)]
TO_LIFT = [("arrowLift", 1.86, 1, 8.0)]


def signpost(boards, top: float, radius: float, snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(len(boards))
    slope.round_post(b, 0, 0, top, radius, lean=(0.012, 0.0), sides=10)
    for k, (picture, y, point, turn) in enumerate(boards):
        # A board is let into the post by a flat and screwed on from behind; the screws in front hold its end battens, clear of
        # the lettering: beside the run's number two of them read as a colon.
        front = radius + 0.028
        with b.push((0.012 * y / top, 0, 0), turn):
            slope.arrow(b, -0.16 * point, y, f"TrimSigns:{picture}", point, front=front)
            b.box((0, y + 0.094, radius * 0.72), (0.085, 0.150, radius * 0.62), slope.LARCH)
            blunt = -0.16 * point + 0.026 * point
            for sx, up in ((blunt, 0.030), (blunt, 0.1575), (-0.16 * point + 0.835 * point, 0.09375)):
                b.lathe((sx, y + up, front), (0, 0, 1), [(0.0135, 0.0), (0.0125, 0.004), (0.0, 0.0065)], slope.ZINC, segments=7)
            if snow:
                x0, x1 = sorted((-0.16 * point, -0.16 * point + point * (0.875 - 0.0975)))
                slope.snow_line(b, (x0 + 0.005, y + 0.1935, front - 0.014), (x1 - 0.005, y + 0.1935, front - 0.014), 0.034, min(snow * 0.15 * rng.uniform(0.8, 1.2), 1.0 if k == 0 else 0.024), k + 1.0)  # under another board there are 46 mm of room
    # Stones wedged round the foot, and the year's chalk mark of whoever checked it.
    if snow:
        slope.snow_ball(b, 0.012, top - 0.01, 0, radius * 1.02, snow * 0.28, 3)
        slope.snow_mound(b, 0, 0, 0.52, 0.48, 0.24, 5.0)
    return b


if __name__ == "__main__":
    art.run(
        __file__,
        {
            "Signpost": signpost(JUNCTION, 2.68, 0.068),
            "SignpostSnow": signpost(JUNCTION, 2.68, 0.068, 0.34),
            "SignpostLift": signpost(TO_LIFT, 2.20, 0.055),
            "SignpostLiftSnow": signpost(TO_LIFT, 2.20, 0.055, 0.34),
            "SignpostExit": signpost(WAY_OUT, 1.74, 0.050),
            "SignpostExitSnow": signpost(WAY_OUT, 1.74, 0.050, 0.34),
        },
    )
