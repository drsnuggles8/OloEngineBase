"""The measures of the fast chairlift for four (#2353), in one place and without Blender: the kit builds from them, `draw_fast_quad.py` draws the sheet of
proportions from them, and Assets/Models/Lifts/FastQuad/README.md tells the game about them. Metres, seconds; sources in
docs/content/reference/fast-chairlift-1981.md.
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
HOOD_RADIUS = 1.03  # it has to pass under the frame's upper tube, 1.12 m from the hinge
HOOD_HALF = 1.015  # half its width at the hinge; the frame's tubes begin at 1.058
HOOD_FROM, HOOD_TO, HOOD_TURN = -37.5, 135.0, 108.0
RAIL_OUT = 0.165  # the grip's rollers: outside the rope
RAIL_TOP = -0.022
PLATE = 0.095  # the friction plate the tyres press on: over the rope. The validator lets nothing of a hanging part stand more than 0.1 m over its pivot

TOWER_ROPE = 12.0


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
