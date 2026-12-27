"""Measures of the small gondola of 1954, cabins for four on one rope. Metres; what is measured and what is reasoned:
OloEditor/KestrelProject/docs/content/reference/gondola-1954.md.
"""

from __future__ import annotations

GAUGE = 3.80  # rope to rope
HALF = GAUGE / 2
ROPE_SPEED = 3.0

# --- the cabin, in its own frame: the rope in the grip is the origin, it travels towards -Z, hangs on -X and opens on -X
FOOT, TALL = -2.95, 1.70  # its lowest edge under the rope; foot to crown
HX, HZ, CORNER = 0.60, 0.80, 0.11  # half its width and length at the waist, the radius of its upright edges
CORNER_GROWS = 0.05  # and by how much more for every metre the wall stands back
BOW_SIDE, BOW_END = 0.014, 0.020  # how far a face bulges between its corners
# How far the wall stands back from the waist by height over the foot. Bent sheet metal, no egg: a straight slope below, an upright wall, a straight slope up to a narrow
# roof, each bend a hand's breadth round.
PROFILE = ((0.00, 0.205), (0.04, 0.165), (0.12, 0.132), (0.30, 0.086), (0.46, 0.042), (0.57, 0.012), (0.68, 0.0), (1.05, 0.0), (1.22, 0.004), (1.31, 0.024), (1.40, 0.072), (1.55, 0.172), (1.62, 0.218), (1.70, 0.28))
ENDS = 0.85  # the ends stand back less than the sides
FACE = 0.52  # about half the length of a face, for the angle at which it runs into its corner
STRAIGHT = (0.34, 0.0)  # on the sides and at the ends: this far from the middle a place keeps its distance at every height
FLOOR, SEAT = 0.09, 0.50
SILL, HEAD, EAVE = 0.84, 1.36, 1.55
SIDE_HEAD = 1.500  # the door and the windows beside it reach up into the slope
DOOR_HALF = 0.310  # half the doorway
SEATS_X = (-0.26, 0.26)
OUT = -0.280  # where the hanger passes the towers' wheels

TOWER_ROPE = 10.0

# --- the station, in its own frame: the wheel's axis at z = 0, the line towards +Z
ROPE = 3.15  # over the ground: the cabin's lowest edge passes 0.20 m over it
WHEEL = 1.72  # less than half the gauge, so that a grip on the rail passes the rim
TURN = -3.0  # the middle of the bend behind the wheel
PLATFORM = 0.12
EDGE = HALF + 0.50  # where the platform begins, under the cabins' sides
BACK, FRONT, SIDE = -6.7, 4.6, 4.3  # the walls' outer faces
WALL, PITCH = 4.35, 15.0  # the eaves, the roof's slope in degrees
JOISTS = (-5.6, -3.6, -1.6, 0.4, 2.4, 4.0)  # z of the beams from wall to wall that carry the rail
GUIDE = 5.9  # the rope runs level as far as this
DOORS = (-2.9, -1.2)  # z of the doorways in both long walls


def inset(y: float) -> float:
    """How far the wall stands back at `y` over the foot: a smooth curve through PROFILE."""
    from gondola_1986_numbers import smooth_through

    return smooth_through(PROFILE, y)
