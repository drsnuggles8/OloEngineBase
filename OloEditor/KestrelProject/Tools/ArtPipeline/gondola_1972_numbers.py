"""Measures of the gondola with egg-shaped cabins of 1972, for four. Metres; what is measured and what is reasoned:
OloEditor/KestrelProject/docs/content/reference/gondola-1972.md.
"""

from __future__ import annotations

GAUGE = 4.40  # rope to rope
HALF = GAUGE / 2
ROPE_SPEED = 3.5

# --- the cabin, in its own frame: the rope in the grip is the origin, it travels towards -Z, hangs on -X and opens on -X
FOOT, TALL = -3.05, 1.72  # its lowest edge under the rope; foot to crown
HX, HZ, CORNER = 0.67, 0.92, 0.41  # half its width and length at the waist; its "corners" are most of its outline: an egg has none
CORNER_GROWS = -0.55  # and by how much more for every metre the wall stands back: less, so that the outline stays an egg down to the foot
BOW_SIDE, BOW_END = 0.050, 0.090
PROFILE = ((0.00, 0.330), (0.03, 0.285), (0.09, 0.232), (0.20, 0.165), (0.36, 0.090), (0.55, 0.030), (0.74, 0.0), (0.92, 0.004), (1.12, 0.032), (1.30, 0.082), (1.44, 0.142), (1.56, 0.212), (1.66, 0.29), (1.72, 0.36))
ENDS = 1.0
FACE = 0.42  # about half the length of a face, for the angle at which it runs into its corner
STRAIGHT = (0.33, 0.0)  # on the sides and at the ends: this far from the middle a place keeps its distance at every height
FLOOR, SEAT = 0.10, 0.52
SILL, HEAD, DOOR_HEAD, EAVE = 0.80, 1.40, 1.48, 1.56
LEAF, OPENED, PUSHED = 0.315, 0.300, 0.075  # half a door: its width, how far it slides, how far it comes out first
SEATS_X = (-0.27, 0.27)
OUT = -0.290  # where the hanger passes the towers' wheels

TOWER_ROPE = 12.0

# --- the station, in its own frame: the wheel's axis at z = 0, the line towards +Z
ROPE = 3.25  # over the ground: the cabin's lowest edge passes 0.20 m over it
WHEEL = 2.02  # less than half the gauge, so that a grip on the rail passes the rim
TURN = -3.2  # the middle of the bend behind the wheel
PLATFORM = 0.12
EDGE = HALF + 0.50  # where the platform begins, under the cabins' sides
BACK, FRONT, SIDE, ROUND = -7.4, 5.2, 5.1, 1.7  # the walls' outer faces, and the radius of the hall's corners
SILL_Y, GLASS_Y, CEILING, ROOF_Y = 0.85, 2.75, 4.34, 4.98  # concrete, glass, wall; the roof's band from the ceiling up
OVER = 0.85  # the roof's reach over the walls
JOISTS = (-5.9, -3.9, -1.9, 0.1, 2.1, 4.3)  # z of the beams from wall to wall that carry the rail
GUIDE = 6.6  # the rope runs level as far as this
DOORS = (-3.0, -1.2)  # z of the doorways in both long walls


def inset(y: float) -> float:
    """How far the wall stands back at `y` over the foot: a smooth curve through PROFILE."""
    from gondola_1986_numbers import smooth_through

    return smooth_through(PROFILE, y)
