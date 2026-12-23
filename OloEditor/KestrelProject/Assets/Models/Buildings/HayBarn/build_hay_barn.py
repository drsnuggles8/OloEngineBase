"""KESTREL hay barns for the valley (scenery, #2147): one of logs on corner stones, one of boards, each plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_hay_barn.py

The small barns that stand alone in every meadow: hewn logs laid with gaps so the hay dries, up on stones out of the wet, and the
larger boarded barn with its gate in the gable, as at Igls in 1960. Seen from the piste, so each stays under 5,000 triangles.
"""

import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_village_kit as village  # noqa: E402

OLD = ("TrimTimber:grey0", "TrimTimber:grey1", "TrimTimber:grey0", "TrimTimber:grey1", "TrimTimber:hewn")


def sides(b, w, d):
    return {"front": kit.Wall(b, (-w / 2, 0, d / 2), 0, w), "right": kit.Wall(b, (w / 2, 0, d / 2), 90, d),
            "back": kit.Wall(b, (w / 2, 0, -d / 2), 180, w), "left": kit.Wall(b, (-w / 2, 0, -d / 2), 270, d)}


def leaf(b, x0, y0, x1, y1, rng, z=0.03, hinge=0):
    """A ledged door of rough boards on two long straps; `hinge`: 0 left, 1 right."""
    b.poly([(x0 - 0.10, y0 - 0.10, z - 0.045), (x1 + 0.10, y0 - 0.10, z - 0.045), (x1 + 0.10, y1 + 0.08, z - 0.045), (x0 - 0.10, y1 + 0.08, z - 0.045)], kit.DARK[2])  # behind the joints
    n = max(3, round((x1 - x0) / 0.19))
    w = (x1 - x0) / n
    for k in range(n):
        a = x0 + w * k
        b.plate([(a + 0.004, y0, z), (a + w - 0.004, y0, z), (a + w - 0.004, y1, z), (a + 0.004, y1, z)], (0, 0, 1), 0.03, rng.choice(OLD))
    for y in (y0 + 0.16 * (y1 - y0), y1 - 0.16 * (y1 - y0)):
        kit.member(b, x0 + 0.02, y - 0.055, x1 - 0.02, y + 0.055, z, z + 0.034, "TrimTimber:grey1", 0.006)
        a = x0 if hinge == 0 else x1 - 0.62 * (x1 - x0)
        kit.member(b, a, y - 0.018, a + 0.62 * (x1 - x0), y + 0.018, z + 0.034, z + 0.041, "TrimJoinery:iron", 0.0, sides="tb")


def of_logs(snow: bool) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1840)
    w, d, y0, course, courses = 4.30, 4.00, 0.46, 0.245, 8
    kit.FOUNDATION = kit.foundation(w / 2, d / 2)
    roof = kit.Roof(ridge=3.98, pitch=24.0, half_width=2.86, z0=-2.72, z1=2.72)
    for x in (-w / 2 + 0.14, 0.0, w / 2 - 0.14):  # it stands on piled stones, clear of the wet
        for z in (-d / 2 + 0.14, 0.0, d / 2 - 0.14):
            if x or z:
                b.box((x, (0.24 - kit.FOUNDATION) / 2, z), (0.44, 0.24 + kit.FOUNDATION, 0.44), "RubbleStone", bevel=0.03)
                kit.dressed(b, (x, 0.34, z), (0.58, 0.20, 0.58), round(10 * x + z), bevel=0.03, uneven=0.03)
    b.poly([(-w / 2, y0 - 0.02, -d / 2), (w / 2, y0 - 0.02, -d / 2), (w / 2, y0 - 0.02, d / 2), (-w / 2, y0 - 0.02, d / 2)], "TrimTimber:dark2")
    door = (1.45, y0 + course, 2.75, y0 + 7 * course)
    for name, wall in sides(b, w, d).items():
        gable = name in ("front", "back")
        with wall as frame:
            village.log_wall(b, frame, y0, courses, rng, [door] if name == "front" else [], course * 1.0, thick=0.19, lap=0.24, tones=OLD, offset=not gable)
            if gable:
                top = y0 + course * courses
                village.loose_boards(b, w, top - 0.03, lambda x: roof.y(x - w / 2) - 0.015, rng, board=0.24, tones=OLD)
            else:  # boards, set back, close the gap under the eave
                top = y0 + course * courses
                b.poly([(0, top, -0.10), (d, top, -0.10), (d, roof.y(w / 2 - 0.10), -0.10), (0, roof.y(w / 2 - 0.10), -0.10)], "TrimTimber:dark1")
            if name == "front":
                b.approach("door", (door[0] + 0.1, 0.7, 0.4), (door[2] - 0.1, 2.0, 1.8))
                leaf(b, door[0] + 0.03, door[1] + 0.02, door[2] - 0.03, door[3] - 0.03, rng, z=-0.05)
                b.tube((door[2] - 0.34, door[1] + 0.78, 0.035), (door[2] - 0.06, door[1] + 0.76, 0.03), 0.02, "TrimTimber:brown0", sides=5)
    kit.roof_frame(b, roof, w / 2, -d / 2, d / 2, rng, purlins=(0.0, 0.93), rafter=0.95, bevel=0.0)
    kit.shingles(b, roof, rng, covered=snow, ridge_boards=not snow, piece=1.6)
    if snow:
        under_snow(b, w, d, roof, 5.1, {"front": 0.12, "right": 0.42, "back": 0.52, "left": 0.42})
    else:
        village.stone_weights(b, roof, rng, rows=(0.30, 0.76), size=0.20, spacing=1.05)
    b.settle(0.035, seed=3.0, still=[((-9.0, 2.0, -9.0), (9.0, 9.0, 9.0))])
    return b


def of_boards(snow: bool) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1912)
    w, d = 6.40, 5.20
    kit.FOUNDATION = kit.foundation(w / 2, d / 2)
    roof = kit.Roof(ridge=4.55, pitch=25.0, half_width=3.98, z0=-3.32, z1=3.42)
    gate = (2.05, 0.30, 4.35, 2.52)
    for name, wall in sides(b, w, d).items():
        gable = name in ("front", "back")
        eave = roof.y(w / 2) - 0.02
        with wall as frame:
            village.rubble_wall(b, frame, 0.0, 0.26, (), below=kit.FOUNDATION, rough=0.02, seed=3, cell=0.62)
            b.box((frame.length / 2, 0.33, -0.02), (frame.length + (0.1 if gable else -0.2), 0.16, 0.20), kit.HEWN, bevel=0.012)
            if gable:
                village.loose_boards(b, w, 0.40, lambda x: 2.66, rng, openings=[gate] if name == "front" else [], board=0.25, tones=OLD)
                # The gable's boards hang over the lower ones, with a strip nailed along the edge.
                with b.push((0, 0, 0.045)):
                    village.loose_boards(b, w, 2.60, lambda x: roof.y(x - w / 2) - 0.015, rng, board=0.25, tones=OLD)
                kit.member(b, 0.02, 2.60, w - 0.02, 2.71, 0.05, 0.085, "TrimTimber:dark1", 0.008)
            else:
                village.loose_boards(b, d, 0.40, lambda x: eave, rng, board=0.25, tones=OLD)
            for x in (0.09, frame.length - 0.09):  # the hewn posts at the corners
                b.box((x if gable else (0.12 if x < 1 else frame.length - 0.12), (0.4 + eave) / 2, 0.02), (0.20, eave - 0.4, 0.11), kit.HEWN, bevel=0.010)
            if name == "front":
                x0, y0, x1, y1 = gate
                m = (x0 + x1) / 2
                b.approach("gate", (x0 + 0.1, 0.5, 0.4), (x1 - 0.1, 2.0, 2.2))
                leaf(b, x0 + 0.05, y0 + 0.12, m - 0.008, y1 - 0.02, rng)
                leaf(b, m + 0.008, y0 + 0.12, x1 - 0.05, y1 - 0.02, rng, hinge=1)
                kit.member(b, m - 0.42, 1.36, m + 0.42, 1.46, 0.075, 0.13, "TrimTimber:brown0", 0.010)
                for x in (m - 0.30, m + 0.30):
                    kit.member(b, x - 0.02, 1.33, x + 0.02, 1.49, 0.06, 0.145, "TrimJoinery:iron", 0.0)
                for x in (x0 - 0.05, x1 + 0.05):  # the gate's posts
                    kit.member(b, x - 0.09, y0 + 0.08, x + 0.09, y1, -0.04, 0.072, kit.HEWN, 0.010)
                kit.member(b, x0 - 0.18, y1, x1 + 0.18, y1 + 0.17, -0.02, 0.10, kit.HEWN, 0.012)
                ramp(b, x0, x1)
            elif name == "right":
                village.ladder(b, 0.7, 3.5, 1.86, 0.10, rng)
    kit.roof_frame(b, roof, w / 2, -d / 2, d / 2, rng, purlins=(0.0, 0.93), rafter=0.95, bevel=0.0)
    kit.shingles(b, roof, rng, covered=snow, ridge_boards=not snow, piece=1.8)
    if snow:
        under_snow(b, w, d, roof, 8.8, {"front": 0.14, "right": 0.50, "back": 0.62, "left": 0.50})
    else:
        village.stone_weights(b, roof, rng, rows=(0.55,), size=0.20, spacing=1.2)
    b.settle(0.035, seed=5.0, still=[((-9.0, 2.2, -9.0), (9.0, 9.0, 9.0))])
    return b


def ramp(b, x0, x1):
    """A few flat stones up to the sill, for the cart."""
    for k, (z, y) in enumerate(((0.36, 0.20), (0.82, 0.08))):
        n = 3 + k
        for i in range(n):
            a, c = x0 + (x1 - x0) * i / n, x0 + (x1 - x0) * (i + 1) / n
            kit.dressed(b, ((a + c) / 2, y - 0.14, z), (c - a - 0.02, 0.30, 0.46), 5 * k + i, bevel=0.02, uneven=0.02)


def under_snow(b, w, d, roof, seed, high):
    kit.snow_roof(b, roof, 0.36, seed=seed, nz=12, ns=13)
    kit.icicles(b, roof, random.Random(4), count=5, longest=0.30)
    grow = 0.12
    kit.snow_bank(b, (-w / 2 - 0.02, -d / 2 - 0.02, w / 2 + 0.02, d / 2 + 0.02), (-w / 2 - 0.95 - grow, -d / 2 - 0.95 - grow, w / 2 + 0.95 + grow, d / 2 + 0.95 + grow), lambda side, x: high[side], seed, step=1.25, rows=5)


if __name__ == "__main__":
    art.run(__file__, {"HayBarnLog": of_logs(False), "HayBarnLogSnow": of_logs(True), "HayBarnBoards": of_boards(False), "HayBarnBoardsSnow": of_boards(True)})
