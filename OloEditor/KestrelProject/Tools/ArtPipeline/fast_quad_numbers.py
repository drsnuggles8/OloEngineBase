"""The measures of the fast chairlift for four (#2353), in one place and without Blender: the kit builds from them, `draw_fast_quad.py` draws the sheet of
proportions from them, and Assets/Models/Lifts/FastQuad/README.md tells the game about them. Metres, seconds; sources in
OloEditor/KestrelProject/docs/content/reference/fast-chairlift-1981.md.
"""

import math

GAUGE = 4.80  # rope to rope: 4.70 m and 4.90 m on two lifts of 1985 to 1988
HALF = GAUGE / 2
ROPE_SPEED, SLOW = 5.0, 1.0  # on the line; past the boarding place
HOURLY = 2400
EVERY = 4 * 3600 / HOURLY  # seconds from chair to chair
SPACING = ROPE_SPEED * EVERY  # on the rope: 30 m

# The station, in its own frame: the wheel's axis at z = 0, the line towards +Z (at the top: -Z, every z below changes its sign).
ROPE = 3.42  # the rope and the wheel over the ground
SLOW_TO = 5.0  # the chain's part: round the wheel and this far along both sides
TYRES_TO = 15.0  # the tyres' part: from SLOW_TO to here
COUPLE_TO = 16.4  # here the grip opens or closes
GUIDE = 17.0  # the rope's guide wheels before the station
BACK = -4.70  # the hood's end behind the wheel
COLUMNS = (-4.12, 3.3, 9.1, 14.9)
SIDE = 3.42  # the hood's walls
SKIRT, SHOULDER, RIDGE = ROPE + 0.02, ROPE + 1.12, ROPE + 1.86
PITCH = 0.50  # tyre to tyre

# The chair, in its own frame: the rope in the grip is the origin, it travels towards -Z and hangs on -X.
SEAT = -2.95  # what the guests sit on; 0.47 m over the ground in the station
PLACES = (-0.735, -0.245, 0.245, 0.735)  # 0.49 m apart: the outer guests' hands stay 1 cm inside a hood in every frame of the sitting clip
FRAME = 1.08  # the side tubes
TOP = -1.12  # the frame's upper tube
BAR_PIVOT = (-2.16, 0.36)  # (y, z)
# The weather hood: one deep shell with closed sides, inside the frame, on a hinge at each side at elbow height. An angle is measured at the hinge from straight
# ahead (0) over the top (90) to the back (180). Shut, the shell reaches from HOOD_FROM to HOOD_TO; open, both are HOOD_TURN further back.
HOOD_PIVOT = (-2.28, 0.26)
HOOD_HALF = 1.015  # half its width at the hinge; the frame's tubes begin at 1.058
HOOD_FROM, HOOD_TO, HOOD_TURN = -37.5, 120.0, 121.0
# Its outline, low and flat (the owner, 26 December): (angle, distance from the hinge). The tallest head in the sitting clip ends 1.98 m under the rope, hat included; the
# shell's inside is at 1.79 m there, 0.19 m higher: room for a guest 0.10 m taller, with a helmet. Knees reach 0.76 m from the hinge, hands and bar 0.59 m.
HOOD_OUTLINE = ((-37.5, 0.856), (-20.0, 0.705), (0.0, 0.638), (12.0, 0.636), (25.0, 0.637), (38.0, 0.618), (52.0, 0.580), (70.0, 0.527), (90.0, 0.505), (110.0, 0.526), (120.0, 0.548))
RAIL_OUT = 0.165  # the grip's rollers: outside the rope
RAIL_TOP = -0.022
PLATE_OUT = 0.118  # its middle, outside the rope: whatever stands higher than 2 cm over the rope keeps 5.5 cm away from it, or it would hit the wheels that
# press the rope down before a station (found on the gondola of 1986)
PLATE = 0.095  # the friction plate the tyres press on: over the rope. The validator lets nothing of a hanging part stand more than 0.1 m over its pivot

TOWER_ROPE = 12.0


def hood_reach(angle: float) -> float:
    """The shell's distance from the hinge line at an angle, shut: a smooth curve through HOOD_OUTLINE."""
    t = HOOD_OUTLINE
    k = max(0, min(len(t) - 2, max((i for i in range(len(t)) if t[i][0] <= angle), default=0)))
    (x0, y0), (x1, y1) = t[k], t[k + 1]
    slope = lambda i: (t[min(len(t) - 1, i + 1)][1] - t[max(0, i - 1)][1]) / (t[min(len(t) - 1, i + 1)][0] - t[max(0, i - 1)][0])  # noqa: E731
    h, u = x1 - x0, (angle - x0) / (x1 - x0)
    return y0 * (1 + 2 * u) * (1 - u) ** 2 + slope(k) * h * u * (1 - u) ** 2 + y1 * u * u * (3 - 2 * u) + slope(k + 1) * h * u * u * (u - 1)


def slowing() -> float:
    """Metres per second squared on the tyres."""
    return (ROPE_SPEED**2 - SLOW**2) / (2 * (TYRES_TO - SLOW_TO))


def seconds_in_station() -> tuple[float, float]:
    """(on each row of tyres, on the chain)"""
    return (ROPE_SPEED - SLOW) / slowing(), (math.pi * HALF + 2 * SLOW_TO) / SLOW


if __name__ == "__main__":
    tyres, chain = seconds_in_station()
    print(f"a chair every {EVERY:.1f} s, {SPACING:.0f} m apart on the rope and {SLOW * EVERY:.0f} m on the chain")
    print(f"slows by {slowing():.2f} m/s2 for {tyres:.1f} s; {chain:.1f} s on the chain; {(2 * tyres + chain) / EVERY:.1f} chairs in a station")
