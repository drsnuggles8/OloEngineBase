"""The measures of the detachable chairlift for six of about 1993 (#2353): what differs from the lift for four, whose machinery it shares
(fast_quad_numbers.py). Metres, seconds."""

from fast_quad_numbers import *  # noqa: F401,F403

GAUGE = 6.10  # rope to rope: 6.1 m on lifts of the kind
HALF = GAUGE / 2
HOURLY = 3000
EVERY = 6 * 3600 / HOURLY  # 7.2 s from chair to chair
SPACING = 5.0 * EVERY  # on the rope: 36 m

ROPE = 3.55
SIDE = 4.22  # the hall's walls at their widest
ROUND = -0.50  # behind this the hall ends in half a circle about (0, ROUND)
BACK = ROUND - SIDE
SKIRT = ROPE + 0.02

SEAT = -3.08
PLACES = tuple(0.51 * (k - 2.5) for k in range(6))
FRAME = 1.66
TOP = -1.22
BAR_PIVOT = (-2.29, 0.36)
