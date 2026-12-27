"""The measures of the gondola with cabins for eight of 1986 (#2353), in one place and without Blender: the kit builds from them,
and Assets/Models/Lifts/Gondola1986/README.md tells the game about them. Metres, seconds; sources in
OloEditor/KestrelProject/docs/content/reference/gondola-1986.md.
"""

import math

GAUGE = 5.20  # rope to rope: 4.2 m (1980), 4.5 m, 5.5 m (1981) for six seats, 6.1 m for eight in 2005
HALF = GAUGE / 2
ROPE_SPEED, SLOW = 5.0, 0.30  # on the line; past the platform
HOURLY = 2400
EVERY = 8 * 3600 / HOURLY  # seconds from cabin to cabin
SPACING = ROPE_SPEED * EVERY

# --- the cabin, in its own frame: the rope in the grip is the origin, it travels towards -Z, hangs on -X and opens on -X -------------------------------
FOOT, TALL = -4.25, 2.05  # its lowest edge under the rope; foot to crown
HX, HZ, CORNER = 1.00, 0.975, 0.125  # half its width (guests side by side) and length at the waist; the radius of its upright edges
# How far the wall stands back from the waist, by height over the foot: tucked in below, leaning in above.
CORNER_GROWS = 0.05  # and by how much more for every metre the wall stands back
BOW_SIDE, BOW_END = 0.032, 0.055  # how far a side's and an end's face bulges between its corners
PROFILE = ((0.00, 0.330), (0.04, 0.262), (0.10, 0.212), (0.30, 0.120), (0.52, 0.042), (0.72, 0.004), (0.86, 0.0), (1.15, 0.012), (1.45, 0.046), (1.70, 0.092), (1.95, 0.155), (2.05, 0.19))
FACE = 0.85  # about half the length of a face, for the angle at which it runs into its corner
STRAIGHT = (0.58, 0.58)  # on the sides and at the ends: this far from the middle, a place keeps its distance at every height; beyond, it follows the narrowing corner
ENDS = 0.74  # the ends stand back less than the sides
FLOOR, SEAT = 0.10, 0.54  # over the foot
SILL, HEAD, EAVE = 0.80, 1.83, 1.93
PLACES = (-0.69, -0.23, 0.23, 0.69)  # x of four guests on a bench; the other four look at them
SEAT_FRONT, SEAT_BACK = 0.50, 0.90  # |z| of a bench
LEAF, OPENED = 0.560, 0.390  # a door leaf's width, and how far it slides: 0.78 m clear
PUSHED = 0.085  # and how far it comes out before it slides: past the fender
SKI_TOP = 0.47  # the ski boxes' rim over the foot
RAIL_OUT, RAIL_TOP, PLATE = 0.165, -0.022, 0.095  # the grip's rollers and friction plate, as on the fast chairlift
PLATE_OUT = 0.118  # the friction plate's middle and the tyres': this far outside the rope, so that it passes beside the wheels that press on the rope

# --- the station, in its own frame: the wheel's axis at z = 0, the line towards +Z (at the top: -Z) -----------------------------------------------------
ROPE = 4.40  # over the ground
WHEEL = 2.42  # its radius: narrower than the gauge, or a grip on its way to the bend would meet the rim. The rope runs out to the gauge as far as GUIDE
PLATFORM = 0.12  # what guests stand on; the cabin's floor is 0.13 m higher, its ski boxes pass 0.05 m over it
TURN = -5.0  # the middle of the bend behind the wheel
SLOW_TO = 4.0  # the chain's part ends here
TYRES_TO = 14.4  # 5 to 0.3 m/s at 1.2 m/s2
COUPLE_TO = 15.8
GUIDE = 16.5
HALL_BACK, HALL_FRONT, HALL_SIDE = -11.2, 5.2, 6.45  # the walls' outer faces
EDGE = HALF + 0.84  # where the platform begins: under the sill, so nobody steps over a gap
WALL, PITCH = 6.05, 17.0  # the eaves, the roof's slope in degrees
HOOD_SIDE = 3.95
COLUMNS = (8.6, 14.7)  # under the hood; in the hall the wheel's and the bend's own

TOWER_ROPE = 14.0


def slowing() -> float:
    return (ROPE_SPEED**2 - SLOW**2) / (2 * (TYRES_TO - SLOW_TO))


def on_chain() -> float:
    """Metres of the chain's way: both sides and the bend."""
    return 2 * (SLOW_TO - TURN) + math.pi * HALF


def inset(y: float) -> float:
    """How far the cabin's side wall stands back from the waist at `y` over the foot."""
    return smooth_through(PROFILE, y)


def smooth_through(p, y: float) -> float:
    """The value at `y` of a smooth curve through the points of `p`, (y, value) in rising order."""
    if y <= p[0][0]:
        return p[0][1]
    for k in range(len(p) - 1):
        (y0, v0), (y1, v1) = p[k], p[k + 1]
        if y <= y1:
            m0 = (v1 - p[max(0, k - 1)][1]) / (y1 - p[max(0, k - 1)][0])
            m1 = (p[min(len(p) - 1, k + 2)][1] - v0) / (p[min(len(p) - 1, k + 2)][0] - y0)
            d, t = y1 - y0, (y - y0) / (y1 - y0)
            return v0 * (1 + 2 * t) * (1 - t) ** 2 + d * m0 * t * (1 - t) ** 2 + v1 * t * t * (3 - 2 * t) + d * m1 * t * t * (t - 1)
    return p[-1][1]


if __name__ == "__main__":
    pitch = SLOW * EVERY
    inner = 2 * (HALF - HX) * math.sin(pitch / HALF / 2)
    print(f"a cabin every {EVERY:.1f} s, {SPACING:.0f} m apart on the rope, {pitch:.1f} m on the chain (cabin {2 * HZ:.2f} m; {inner:.2f} m between middles of the inner walls in the bend)")
    print(f"slows by {slowing():.2f} m/s2 for {(ROPE_SPEED - SLOW) / slowing():.1f} s; {on_chain():.1f} m of chain in {on_chain() / SLOW:.0f} s, {on_chain() / pitch:.1f} cabins on it")
