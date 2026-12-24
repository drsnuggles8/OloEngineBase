"""What a skier does besides turning: flat ground, speed, bumps and jumps, stopping, falling, getting up.

A clip that ends in another clip's pose says so in its first line: the game changes clips
there, and the crowd renderer blends nothing.
"""

from dataclasses import replace
from math import sin, tau

from skier_pose import Arm, Leg, Style, ease, loop, mix, poses, pulse, ripple
from skier_turns import TRAIL, alt, both, legs_and_arms, snowplough, straight


# ── Flat ground and speed ────────────────────────────────────────────────────

def skate(u):
    """Skating over flat ground: glides on one ski, pushes off the other turned out, the arms swinging across."""
    def leg(t):
        # Lands under the body at 0, glides out with it, pushes at .45 and comes back in the air.
        return Leg(x=loop(t, (.0, .060), (.22, .150), (.42, .330), (.54, .410), (.72, .230), (.92, .070)),
                   y=loop(t, (.0, 0), (.25, 0), (.47, 0), (.58, .050), (.74, .110), (.90, .040)),
                   z=loop(t, (.0, .100), (.22, .040), (.46, -.120), (.58, -.250), (.74, -.120), (.92, .090)),
                   yaw=loop(t, (.0, .14), (.25, .20), (.47, .36), (.62, .34), (.86, .12)),
                   edge=loop(t, (.0, .03), (.25, -.06), (.47, -.34), (.60, -.10), (.80, .02)),
                   tip=.10 * pulse(t, .52, .64, .78, .95), knee=loop(t, (.0, .02), (.45, -.20), (.70, .05)))

    def arm(t):
        # Forward while the other leg pushes.
        swing = sin(tau * (t + .30))
        return Arm(x=.330 + .05 * swing, y=-.370 + .070 * max(swing, 0) + .02 * swing, z=.170 + .230 * swing, elbow=.15,
                   px=.20, py=-.55, pz=-.80 + .12 * swing)

    height = both(u, (.02, .845), (.20, .885), (.44, .800))
    return Style(
        height=height, x=alt(u, (.0, .000), (.18, .115), (.36, .080)), z=-.060 - .4 * (.885 - height), hip_pitch=.24,
        hip_yaw=alt(u, (.0, -.02), (.22, .14), (.42, .10)), hip_roll=alt(u, (.0, 0), (.20, .05), (.42, -.05)),
        pitch=both(u, (.02, .40), (.20, .30), (.44, .50)), yaw=alt(u, (.0, -.20), (.20, -.10), (.40, .16)),
        roll=alt(u, (.0, .0), (.20, -.09), (.40, -.05)), nod=.10, look=alt(u, (.0, .02), (.25, .10)), **legs_and_arms(u, leg, arm))


POLING_LENGTH = 5.0  # metres of ground in one cycle


def double_pole(u):
    """Both poles at once over flat ground: up on the toes, both in, and the back pushes past the hips."""
    pushes = pulse(u, .02, .30, .40, .85)
    plant = pulse(u, -.03, .005, .27, .33) + pulse(u, .97, 1.005, 1.2, 1.3)
    arm = Arm(x=loop(u, (.0, .250), (.30, .330), (.45, .400), (.75, .320)),
              y=loop(u, (.0, -.150), (.12, -.300), (.30, -.480), (.42, -.330), (.60, -.330), (.86, -.120)),
              z=loop(u, (.0, .420), (.12, .280), (.30, -.080), (.42, -.330), (.60, -.080), (.86, .400)),
              px=loop(u, (.0, .06), (.30, .10), (.48, .34), (.80, .12)),
              py=loop(u, (.0, -.95), (.30, -.66), (.45, -.72), (.65, -.80), (.88, -.95)),
              pz=loop(u, (.0, .14), (.30, -.74), (.45, -.62), (.65, -.50), (.88, -.02)),
              elbow=loop(u, (.0, .15), (.30, .10), (.70, .2)), tx=.330, tz=.450 - POLING_LENGTH * (u if u < .6 else u - 1), plant=min(plant, 1))
    height = loop(u, (.0, .925), (.15, .880), (.34, .800), (.60, .850), (.88, .920))
    leg = Leg(x=.092, heel=.16 * pulse(u, .80, .92, .98, 1.10) + .16 * pulse(u, -.20, -.08, -.02, .10))
    return Style(height=height, z=.020 - .115 * pushes, hip_pitch=.10 + .48 * pushes, pitch=.16 + .86 * pushes, nod=.10 + .34 * pushes,
                 left=leg.but(z=.02 + .03 * pushes), right=leg.but(z=-.01 + .03 * pushes).mirror(), left_arm=arm, right_arm=arm.mirror())


def tuck(phase):
    """Fast and straight: down behind the knees, hands ahead of the shins, poles along the hips."""
    bump = ripple(phase, (2, .8, .1), (3, .5, .45), (5, .35, .8))
    late = ripple(phase - .04, (2, .8, .1), (3, .5, .45), (5, .35, .8))
    arm = Arm(hx=.185, hy=.545 + .010 * late, hz=.350, hold=1, px=.40, py=-.08, pz=-.91, elbow=.05)
    leg = Leg(x=.095, knee=.03)
    return Style(height=.560 + .012 * bump, z=-.195, hip_pitch=.58, pitch=1.12 - .02 * late, nod=.06, look=.03 * ripple(phase, (1, 1, 0)),
                 roll=.010 * ripple(phase, (1, 1, .3)), left=leg.but(z=.030 + .008 * bump), right=leg.but(z=-.010 - .008 * bump).mirror(),
                 left_arm=arm, right_arm=arm.mirror())


# ── Across the hill ──────────────────────────────────────────────────────────

ACROSS = 1.25  # how far the skis are turned out of the way they travel


def side_slip(phase):
    """Slipping sideways down, skis across, edges scraping: travels along +Z with the skis towards -X."""
    scrape = ripple(phase, (3, .7, .1), (5, .5, .3), (8, .4, .7))
    slow = ripple(phase, (1, 1.0, .2), (2, .5, .6))
    return Style(height=.835 + .012 * scrape, x=-.085, z=-.055, turn=-ACROSS, hip_pitch=.18, hip_yaw=.22, hip_roll=-.05, pitch=.34, yaw=.62 + .05 * slow,
                 roll=-.17 + .02 * slow, nod=.26, look=.95 + .05 * slow, tilt=-.05,
                 left=Leg(x=.115, z=-.040, edge=-.20 + .07 * scrape, knee=-.12), right=Leg(x=-.085, z=.060, edge=-.24 + .06 * scrape, knee=-.14),
                 left_arm=Arm(x=.370, y=-.360 + .02 * slow, z=.250, elbow=.25, px=.22, py=-.62, pz=-.72),
                 right_arm=Arm(x=-.360, y=-.280 - .02 * slow, z=.300, elbow=.25, px=-.25, py=-.62, pz=-.70))


def stop(phase, standing):
    """Swings the skis across the hill and digs in. Begins as Straight, ends as Queue turned by -ACROSS: there the
    game turns the skier's heading and plays Queue."""
    start = straight(0)
    up = start.add(height=.045, pitch=-.08, yaw=.12, look=.10, left_arm_y=.06, right_arm_y=.09, left_arm_x=.05, right_arm_x=-.05)
    dig = Style(height=.700, x=-.200, z=-.090, turn=-ACROSS, hip_pitch=.28, hip_yaw=.30, hip_roll=-.07, pitch=.44, yaw=.72, roll=-.28, nod=.20, look=1.00,
                tilt=-.08, left=Leg(x=.105, z=-.030, edge=-.52, knee=-.30), right=Leg(x=-.090, z=.070, edge=-.56, knee=-.30),
                left_arm=Arm(x=.440, y=-.260, z=.270, elbow=.35, px=.25, py=-.60, pz=-.75),
                right_arm=Arm(x=-.440, y=-.120, z=.240, elbow=.45, px=-.30, py=-.60, pz=-.72))
    stands = replace(standing, turn=-ACROSS)
    settle = stands.add(height=-.030, pitch=.10, yaw=.22, look=.40, x=-.02).but(
        left_arm=replace(standing.left_arm, plant=0, px=.20, py=-.92, pz=-.20), right_arm=replace(standing.right_arm, plant=0, px=-.20, py=-.92, pz=-.20))
    return poses(phase, (0, start), (.17, up), (.40, dig), (.58, dig.add(height=.018, roll=.04, left_edge=.08, right_edge=.08)), (.84, settle), (1, stands))


def set_off(phase, standing):
    """The poles come out of the snow, the knees give, and it glides. Begins as Queue, ends as Straight; backwards it
    runs out and stands."""
    lifts = standing.add(height=-.030, z=.010, pitch=.10, nod=.02).but(
        left_arm=replace(standing.left_arm, plant=0, y=-.34, z=.27, px=.12, py=-.90, pz=-.30, close=.4),
        right_arm=replace(standing.right_arm, plant=0, y=-.35, z=.30, px=-.12, py=-.90, pz=-.30, close=.4))
    rolls = standing.blend(straight(0), .65).add(height=-.025, pitch=.06).but(left_arm=lifts.left_arm.blend(straight(0).left_arm, .6), right_arm=lifts.right_arm.blend(straight(0).right_arm, .6))
    return poses(phase, (0, standing), (.25, lifts), (.625, rolls), (1, straight(0)))


# ── In the air ───────────────────────────────────────────────────────────────
# The root is the snow under the skis on the ground and the skis themselves in the air: the game lifts it between the
# two phases of AIR. How high belongs to how long: g T^2 / 8 above the line from the edge to the landing.

AIR = {"Jump": (.29, .57), "JumpFar": (.25, .555), "JumpBad": (.22, .49)}
GRAVITY = 9.81


def flight_height(seconds):
    return GRAVITY * seconds * seconds / 8


def gather():
    return straight(0).add(height=-.215, z=-.075, hip_pitch=.22, pitch=.42, nod=-.02, left_arm_y=.02, right_arm_y=.02, left_arm_z=-.24, right_arm_z=-.24)


def spring():
    return straight(0).add(height=.068, z=.060, hip_pitch=-.10, pitch=-.04, nod=-.02, left_arm_x=.06, right_arm_x=-.06, left_arm_y=.30, right_arm_y=.30,
                           left_arm_z=.12, right_arm_z=.12, left_heel=.10, right_heel=.10)


def leap(phase, clip, much):
    """Gathers, springs off the edge, quiet in the air with the hands ahead, and lands into the knees. `much`: how far it
    all goes, 1 for a good skier's jump."""
    off, on = AIR[clip]
    ready = straight(0)
    air = ready.add(height=-.250 * much, z=-.075 * much, hip_pitch=.28 * much, pitch=.27 * much, nod=.08, left_tip=.03, right_tip=.02, left_arm_x=.15 * much, right_arm_x=-.17 * much,
                    left_arm_y=.18 * much, right_arm_y=.22 * much, left_arm_z=.03, right_arm_z=.05, left_arm_elbow=.2 * much, right_arm_elbow=.2 * much)
    reach = ready.add(height=.020, z=.010, pitch=.06, nod=.12, left_tip=-.03, right_tip=-.04, left_arm_x=.08 * much, right_arm_x=-.09 * much, left_arm_y=.10 * much, right_arm_y=.12 * much)
    deep = ready.add(height=-.260 * much, z=-.100 * much, hip_pitch=.29 * much, pitch=.44 * much, left_arm_y=.08, right_arm_y=.09, left_arm_z=.08, right_arm_z=.08, left_arm_x=.06, right_arm_x=-.06)
    return poses(phase, (0, ready), (.56 * off, ready.blend(gather(), much)), (off, ready.blend(spring(), .4 + .6 * much)), (mix(off, on, .40), air), (mix(off, on, .62), air.add(yaw=.03 * much)),
                 (on, reach), (on + .27 * (1 - on), deep), (on + .72 * (1 - on), ready.add(height=.010, pitch=-.02)), (1, ready))


def jump(phase):
    """Off a bump, about 30 cm of air. Begins and ends as Straight."""
    return leap(phase, "Jump", .60)


def jump_far(phase):
    """A good skier off a bigger edge, about 60 cm and twice as far. Begins and ends as Straight."""
    return leap(phase, "JumpFar", 1)


def jump_badly(phase):
    """Off balance in the air: the skis run ahead, the arms go round, it lands on its tails and goes down. Begins as
    Straight, ends as GetUp begins."""
    ready = straight(0)
    behind = ready.add(height=-.080, z=-.130, hip_pitch=-.20, pitch=-.36, roll=-.10, nod=.10, look=.12, left_z=.120, right_z=.200, left_tip=.24, right_tip=.38,
                       left_yaw=.10, right_yaw=-.12, right_x=-.10, left_arm_x=.26, right_arm_x=-.26, left_arm_y=.62, right_arm_y=.20, left_arm_z=-.12,
                       right_arm_z=-.10, left_arm_elbow=.6, right_arm_elbow=.4, left_arm_px=.55, right_arm_px=-.55)
    flails = behind.add(pitch=-.08, roll=.06, left_tip=.10, right_tip=-.12, left_arm_y=-.42, right_arm_y=.46, left_arm_z=.06, right_arm_z=-.04,
                        left_y=.05, x=.02)
    tails = ready.but(height=.500, x=.130, z=-.440, hip_pitch=-.24, hip_roll=-.34, pitch=.10, roll=-.40, yaw=.12, nod=.20, tilt=-.20,
                      left=Leg(x=.020, z=.180, tip=.16, yaw=.10, edge=.15), right=Leg(x=-.210, z=.260, y=.03, tip=.26, yaw=-.02),
                      left_arm=Arm(hx=.720, hy=.460, hz=-.420, hold=1, px=.80, py=-.35, pz=-.30, elbow=.3),
                      right_arm=Arm(hx=-.280, hy=1.120, hz=-.120, hold=1, px=-.80, py=-.25, pz=.30, elbow=.6))
    return settling(phase, (0, ready), (.12, gather()), (.22, spring()), (.31, behind), (.39, flails), (.52, tails), (.66, 1))


def hop(phase):
    """A bump: the knees swallow it, the skis are light behind it. Begins and ends as Straight."""
    ready = straight(0)
    swallow = ready.add(height=-.200, z=-.060, hip_pitch=.20, pitch=.26, left_arm_y=.06, right_arm_y=.06)
    light = ready.add(height=.045, z=.02, pitch=-.06, left_y=.050, right_y=.065, left_tip=-.04, right_tip=-.05, left_arm_y=.13, right_arm_y=.15,
                      left_arm_x=.06, right_arm_x=-.06)
    return poses(phase, (0, ready), (.30, swallow), (.54, light), (.76, ready.add(height=-.110, z=-.04, pitch=.14)), (1, ready))


# ── Falling and getting up ───────────────────────────────────────────────────

def settling(phase, *keys):
    """Keys to a fall that ends lying down: from the last one's time the slide runs out, then the legs, the free
    arm and last the head come to rest."""
    *rows, (begins, _) = keys
    rest = lying()

    def ease_out(start, end):
        return ease((phase - start) / (end - start))

    if phase <= begins:
        return poses(phase, *rows, (begins, still_moving(rest)))
    left = 1 - begins
    out = still_moving(rest)
    legs, arm, head = ease_out(begins, begins + .55 * left), ease_out(begins + .20 * left, begins + .80 * left), ease_out(begins + .45 * left, 1)
    settled = out.blend(rest, ease_out(begins, begins + .7 * left))
    return settled.but(left=out.left.blend(rest.left, legs), right=out.right.blend(rest.right, legs), right_arm=out.right_arm.blend(rest.right_arm, arm),
                       nod=mix(out.nod, rest.nod, head), look=mix(out.look, rest.look, head), tilt=mix(out.tilt, rest.tilt, head))


def still_moving(rest):
    return rest.add(height=.018, x=-.03, pitch=.06, roll=.12, right_y=.10, right_tip=.10, right_x=-.05, left_z=-.05, right_arm_hy=.24, right_arm_hz=.10, right_arm_hx=.08,
                    nod=-.30, tilt=.42)


def lying():
    """On the left side in the snow, skis across below, one arm out ahead."""
    return Style(
        height=.170, x=.300, z=-.200, hip_pitch=.10, hip_yaw=.15, hip_roll=-1.30, pitch=.42, yaw=.30, roll=-1.16,
        nod=.34, look=.50, tilt=-1.36,
        left=Leg(x=-.200, z=.120, yaw=.12, edge=1.05, knee=.55), right=Leg(x=-.430, y=.060, z=.300, yaw=.30, edge=1.05, knee=.55),
        left_arm=Arm(hx=.98, hy=.075, hz=.33, hold=1, px=.88, py=-.05, pz=.45, elbow=-.2),
        right_arm=Arm(hx=.42, hy=.14, hz=.36, hold=1, px=-.75, py=-.10, pz=.55, elbow=.4))


def fall(phase):
    """An edge catches: thrown up and round, down on the hip, and a slide. Begins as Straight, ends as GetUp begins."""
    start = straight(0)
    caught = start.add(height=-.03, x=.06, z=-.06, roll=-.30, pitch=.18, yaw=.35, hip_roll=-.12, nod=.10, look=.25, tilt=-.10,
                       left_x=-.06, left_yaw=.10, left_edge=.25, right_x=-.16, right_yaw=.25, right_y=.05, right_tip=.06,
                       left_arm_x=.22, left_arm_y=.42, left_arm_z=-.05, right_arm_x=-.12, right_arm_y=.62, right_arm_z=.05,
                       left_arm_px=.60, left_arm_pz=.50, right_arm_px=-.60, right_arm_pz=.70, left_arm_elbow=.6, right_arm_elbow=.8)
    going = lying().but(height=.42, x=.24, z=-.20, hip_roll=-.72, roll=-.74, pitch=.30, tilt=-.45, nod=.0, look=.35,
                        left=Leg(x=-.10, z=.10, yaw=.16, edge=.45, knee=.30),
                        right=Leg(x=-.40, y=.12, z=.22, yaw=.42, edge=.25, tip=.20, knee=.30),
                        left_arm=Arm(hx=.80, hy=.34, hz=.22, hold=1, px=.75, py=-.20, pz=.55, elbow=.1),
                        right_arm=Arm(hx=.12, hy=1.02, hz=.42, hold=1, px=-.75, py=.25, pz=.45, elbow=.8))
    return settling(phase, (0, start), (.24, caught), (.50, going), (.70, 1))


SITS_AT = .24  # the phase of GetUp in which somebody sits on the hip


def sitting_on_the_hip():
    return Style(height=.205, x=.330, z=-.180, hip_pitch=.14, hip_yaw=.10, hip_roll=-.72, pitch=.44, yaw=.26, roll=-.50,
                 nod=.50, look=.30, tilt=-.30,
                 left=Leg(x=-.040, z=.10, edge=.85, knee=.40), right=Leg(x=-.225, y=.020, z=.15, edge=.70, knee=.40),
                 left_arm=Arm(hx=.86, hy=.115, hz=-.12, hold=1, px=.90, py=-.10, pz=.10, elbow=.0),
                 right_arm=Arm(hx=.70, hy=.135, hz=.30, hold=1, px=-.80, py=-.08, pz=.60, elbow=.15))


def sit_down_backwards(phase):
    """The skis run away from a beginner: arms up, down on the seat, and a moment to take it in. Begins as Snowplough,
    ends as GetUp at SITS_AT."""
    start = snowplough(0)
    slips = start.add(height=-.070, z=-.110, pitch=-.32, hip_pitch=-.16, nod=-.06, left_z=.10, right_z=.13, left_arm_y=.34, right_arm_y=.40, left_arm_z=-.05,
                      right_arm_z=-.02, left_arm_elbow=.3, right_arm_elbow=.3)
    drops = Style(height=.360, z=-.500, hip_pitch=-.20, pitch=.18, nod=.24, left=Leg(x=.250, z=.120, yaw=-.16, tip=.10), right=Leg(x=-.250, z=.150, yaw=.14, tip=.14),
                  left_arm=Arm(hx=.560, hy=.700, hz=-.420, hold=1, px=.75, py=-.45, pz=-.40, elbow=.4),
                  right_arm=Arm(hx=-.560, hy=.760, hz=-.380, hold=1, px=-.75, py=-.45, pz=-.40, elbow=.4))
    lands = Style(height=.135, z=-.580, hip_pitch=-.42, pitch=-.20, nod=.16, left=Leg(x=.200, z=.060, yaw=-.05, tip=.16), right=Leg(x=-.210, z=.090, yaw=.06, tip=.22),
                  left_arm=Arm(hx=.420, hy=.110, hz=-.850, hold=1, px=.85, py=-.08, pz=-.45, elbow=.1),
                  right_arm=Arm(hx=-.420, hy=.110, hz=-.840, hold=1, px=-.85, py=-.08, pz=-.45, elbow=.1))
    sits = lands.add(pitch=.34, hip_pitch=.16, nod=.12, look=.0, left_tip=-.13, right_tip=-.19, left_z=-.02, right_z=-.04)
    return poses(phase, (0, start), (.20, slips), (.40, drops), (.52, lands), (.64, sits), (.76, sits.add(look=.35, nod=-.20)), (1, sitting_on_the_hip()))


def head_over(phase):
    """The tips dig in at speed: over the front, down on the chest with the skis in the air, and a long slide on
    to the side. Begins as Straight, ends as GetUp begins."""
    start = straight(0)
    trips = start.add(height=-.040, z=.150, hip_pitch=.40, pitch=.62, nod=.20, left_z=-.06, right_z=-.10, left_heel=.55, right_heel=.62, left_arm_z=.22,
                      right_arm_z=.20, left_arm_y=.34, right_arm_y=.40, left_arm_elbow=.3, right_arm_elbow=.4)
    # The skis swing out to the side with the legs, or they would go through him.
    flies = Style(height=.600, z=.260, x=.04, hip_pitch=.80, hip_yaw=.30, hip_roll=-.35, pitch=1.10, yaw=.62, roll=-.42, nod=.55, look=.40, tilt=-.25,
                  left=Leg(x=-.080, y=.10, z=-.220, tip=-.16, heel=.35, yaw=-.55), right=Leg(x=-.330, y=.26, z=-.240, tip=-.20, heel=.30, yaw=-.75),
                  left_arm=Arm(hx=.560, hy=.440, hz=.980, hold=1, px=.85, py=-.22, pz=.42), right_arm=Arm(hx=-.300, hy=.760, hz=.860, hold=1, px=-.90, py=.05, pz=.35, elbow=.4))
    lands = Style(height=.330, z=.260, x=.140, hip_pitch=.62, hip_yaw=.40, hip_roll=-.90, pitch=.98, yaw=.80, roll=-1.00, nod=.62, look=.55, tilt=-.85,
                  left=Leg(x=-.260, y=.20, z=-.060, tip=-.06, yaw=-.95, edge=.30, knee=.3), right=Leg(x=-.440, y=.42, z=.000, tip=-.10, yaw=-1.15, edge=.20, knee=.3),
                  left_arm=Arm(hx=.900, hy=.090, hz=.760, hold=1, px=.88, py=-.05, pz=.40), right_arm=Arm(hx=.100, hy=.420, hz=.840, hold=1, px=-.80, py=.12, pz=.55, elbow=.4))
    slides = Style(height=.205, z=.060, x=.240, hip_pitch=.26, hip_yaw=.20, hip_roll=-1.36, pitch=.62, yaw=.46, roll=-1.24, nod=.36, look=.40, tilt=-1.12,
                   left=Leg(x=-.260, y=.02, z=.080, tip=.0, yaw=-.45, edge=.55, knee=.5), right=Leg(x=-.520, y=.16, z=.220, tip=.04, yaw=-.55, edge=.40, knee=.5),
                   left_arm=Arm(hx=.980, hy=.120, hz=.500, hold=1, px=.88, py=-.05, pz=.44), right_arm=Arm(hx=.330, hy=.260, hz=.560, hold=1, px=-.78, py=.0, pz=.58, elbow=.4))
    return settling(phase, (0, start), (.15, trips), (.29, flies), (.41, lands), (.60, slides), (.80, 1))


def free(x, y, z, px, py, pz, elbow=.2):
    """A glove somewhere over the snow and the way its pole points."""
    return Arm(hx=x, hy=y, hz=z, hold=1, px=px, py=py, pz=pz, elbow=elbow)


def on_back():
    """On the back in the snow, the head uphill, the skis down the hill and up in the air a little."""
    return Style(height=.150, x=.02, z=-.300, hip_pitch=-1.34, pitch=-1.42, nod=-.92, look=.10, left=Leg(x=.170, y=.060, z=.330, tip=.10, yaw=.10), right=Leg(x=-.190, y=.090, z=.420, tip=.16, yaw=-.14),
                 left_arm=free(.700, .085, -.420, .92, -.05, -.30), right_arm=free(-.720, .085, -.560, -.92, -.05, -.25))


def on_front():
    """Face down, head downhill, one ski flat and turned out, the other standing up behind on its tip."""
    return Style(height=.165, x=.0, z=-.250, hip_pitch=1.36, pitch=1.46, yaw=.05, nod=1.10, look=.75, left=Leg(x=.330, y=.030, z=-.950, yaw=1.15, edge=.35), right=Leg(x=-.200, y=.022, z=-.960, tip=-.62, yaw=-.10),
                 left_arm=free(.560, .085, .640, .80, -.05, .60), right_arm=free(-.480, .085, .720, -.85, -.05, .50))


def slide_on_back(phase):
    """The skis shoot ahead, down on the back, and a long way on down the hill feet first, until the snow has had
    enough. Begins as Straight, ends on_back."""
    start = straight(0)
    slips = start.add(height=-.100, z=-.180, pitch=-.42, hip_pitch=-.26, nod=.10, left_z=.14, right_z=.20, left_tip=.05, right_tip=.08, left_arm_y=.42, right_arm_y=.52, left_arm_x=.14, right_arm_x=-.18,
                      left_arm_z=-.10, right_arm_z=-.06, left_arm_elbow=.4, right_arm_elbow=.4)
    drops = Style(height=.360, z=-.420, hip_pitch=-.80, pitch=-.62, nod=.05, left=Leg(x=.150, y=.10, z=.240, tip=.22), right=Leg(x=-.170, y=.16, z=.300, tip=.30),
                  left_arm=free(.640, .780, -.300, .85, .20, -.30, .5), right_arm=free(-.660, .860, -.260, -.85, .30, -.25, .5))
    lands = on_back().add(height=-.010, pitch=.04, left_y=.32, right_y=.40, left_tip=.42, right_tip=.55, nod=.20, left_arm_hy=.30, right_arm_hy=.36)
    rocks = on_back().add(left_y=.20, right_y=.13, left_tip=.24, right_tip=.12, left_arm_hy=.10, right_arm_hy=.18, left_arm_hz=-.10, nod=-.05, roll=.06)
    looks = on_back().add(pitch=.30, nod=.72, left_y=.05, right_y=.02, left_arm_hz=.10, right_arm_hz=.12)
    slides = poses(phase, (0, start), (.10, slips), (.19, drops), (.26, lands), (.40, rocks), (.56, rocks.add(left_y=-.10, right_y=.12, roll=-.10)), (.72, looks), (.84, looks), (1, on_back()))
    shakes = pulse(phase, .24, .30, .55, .78)
    return slides.add(height=.012 * shakes * abs(ripple(phase, (23, 1, 0))), left_y=.03 * shakes * abs(ripple(phase, (19, 1, .3))), right_y=.03 * shakes * abs(ripple(phase, (21, 1, .6))))


def spin_round(phase):
    """An edge bites and swings him round: once about himself, lower and lower, and down on the seat. Begins as
    Straight, ends as GetUp at SITS_AT."""
    start = straight(0)
    bites = start.add(height=-.070, x=-.05, pitch=.10, yaw=-.45, look=-.60, left_edge=-.25, right_edge=-.20, left_arm_x=.16, right_arm_x=-.20, left_arm_y=.26, right_arm_y=.34, left_arm_elbow=.4, right_arm_elbow=.4)
    whirls = bites.add(height=-.150, z=-.120, pitch=-.20, look=.75, yaw=.80, left_x=.10, right_x=-.10, left_arm_y=.22, right_arm_y=.16, left_z=.06, right_z=-.06)
    sinks = Style(height=.360, z=-.420, hip_pitch=-.20, pitch=.10, nod=.12, look=.40, yaw=.20, left=Leg(x=.230, z=.110, yaw=-.10, tip=.10), right=Leg(x=-.230, z=.180, yaw=.10, tip=.14),
                  left_arm=free(.700, .640, -.260, .85, -.10, -.40, .4), right_arm=free(-.700, .700, -.220, -.85, -.10, -.40, .4))
    sits = Style(height=.145, z=-.520, hip_pitch=-.34, pitch=.06, nod=.20, left=Leg(x=.210, z=.060, tip=.10), right=Leg(x=-.210, z=.110, tip=.15),
                 left_arm=free(.480, .110, -.760, .85, -.08, -.40, .1), right_arm=free(-.480, .110, -.740, -.85, -.08, -.40, .1))
    body = poses(phase, (0, start), (.12, bites), (.34, whirls), (.54, sinks), (.68, sits), (.77, sits.add(look=.45, nod=-.12)), (.88, sits.blend(sitting_on_the_hip(), .5).but(right_arm=free(.020, .600, .020, -.80, .12, -.10, .4))), (1, sitting_on_the_hip()))
    return body.but(turn=-tau * track_ease(phase, .05, .72))


def track_ease(x, a, b):
    return ease((x - a) / (b - a))


def tumble(phase):
    """At speed the tips dig in: right over the head, skis and poles flying, onto the back, and a slide. After a soldier
    in a training film of 1942 (README). Begins as Straight, ends on_back."""
    start = straight(0)
    digs = start.add(height=-.060, z=.170, hip_pitch=.42, pitch=.66, nod=.30, left_heel=.50, right_heel=.58, left_arm_z=.20, right_arm_z=.22, left_arm_y=.36, right_arm_y=.30, left_arm_elbow=.3, right_arm_elbow=.4)
    ball = Style(height=.640, z=-.060, hip_pitch=.72, pitch=1.10, nod=1.10, left=Leg(x=.130, y=.10, z=.040, tip=-.10, yaw=.12), right=Leg(x=-.170, y=.20, z=-.060, tip=-.20, yaw=-.20),
                 left_arm=Arm(x=.420, y=-.120, z=.330, elbow=.5, px=.70, py=-.20, pz=.40), right_arm=Arm(x=-.480, y=-.020, z=.260, elbow=.6, px=-.72, py=.20, pz=.30))
    opens = Style(height=.420, z=-.180, hip_pitch=-.45, pitch=-.36, nod=-.10, left=Leg(x=.200, y=.30, z=.240, tip=.40, yaw=.14), right=Leg(x=-.240, y=.18, z=.420, tip=.20, yaw=-.20),
                  left_arm=free(.780, .560, -.240, .85, .20, -.20, .5), right_arm=free(-.800, .700, -.180, -.85, .35, -.10, .5))
    lands = on_back().add(left_y=.30, right_y=.22, left_tip=.35, right_tip=.22, left_arm_hy=.12, right_arm_hy=.20, nod=.12)
    body = poses(phase, (0, start), (.12, digs), (.26, ball), (.38, ball.add(yaw=.12, left_y=.05)), (.48, opens), (.57, lands), (.72, on_back().add(left_y=.12, right_y=.05, left_tip=.10, roll=.06)), (1, on_back()))
    # Round the shoulders, high enough that the head goes over the snow and not through it.
    return body.but(over=tau * track_ease(phase, .13, .50), middle=mix(.45, .74, pulse(phase, .10, .22, .40, .52)))


def lose_a_ski(phase):
    """The binding of the right ski opens: it runs on ahead by itself, he hops on the other leg, and falls over the
    side. Begins as Straight, ends as GetUp begins, but for that ski."""
    start = straight(0)
    opens = start.add(height=.020, x=.050, pitch=.10, look=-.30, nod=.35, right_y=.060, right_heel=.35, left_arm_x=.12, right_arm_x=-.14, left_arm_y=.18, right_arm_y=.24)
    hops = opens.but(right=Leg(x=-.200, y=.260, z=-.180, yaw=-.20)).add(height=-.050, x=.060, roll=-.22, pitch=.12, left_arm_y=.30, right_arm_y=.36, left_arm_elbow=.6, right_arm_elbow=.6, left_edge=.12)
    tips = lying().but(height=.480, x=.230, z=-.160, hip_roll=-.62, roll=-.70, pitch=.40, tilt=-.40, nod=.10, look=.30, left=Leg(x=-.080, z=.080, yaw=.14, edge=.40, knee=.30), right=Leg(x=-.440, y=.260, z=.000, yaw=-.30),
                       left_arm=free(.800, .380, .260, .75, -.20, .55, .1), right_arm=free(.080, 1.040, .380, -.75, .25, .45, .8))
    rest = beside_the_ski()
    body = poses(phase, (0, start), (.10, opens), (.24, hops), (.32, hops.add(height=.035, left_y=.045, roll=-.05)), (.46, tips), (.60, rest.add(height=.020, right_y=.12, right_arm_hy=.20, nod=-.20)), (.76, rest), (1, rest))
    # Seen from him: it runs away from who is already slowing down, sticks in the snow, and he slides up to it.
    seconds = phase * LOSE_SECONDS
    slows = 5.0 / LOSE_SLIDES
    runs = .5 * .9 * slows * max(seconds - .18, 0) ** 2
    stuck = .5 * slows * max(LOSE_SLIDES - seconds, 0) ** 2
    ahead = runs * stuck / (runs ** 3 + stuck ** 3) ** (1 / 3) if stuck else 0
    aside = track_ease(seconds, .18, 1.2)
    return body.but(lost=ease((phase - .07) / .02), lost_x=mix(start.right.x, LOST[0], aside), lost_z=mix(start.right.z, LOST[1], aside) + ahead, lost_yaw=LOST[2] * aside)


LOSE_SECONDS, LOSE_SLIDES = 2.6, 1.9  # the clip, and how long he slides on after the fall began
LOST = (-.560, .260, -.14)  # where the ski ends beside him, and how it is turned


def beside_the_ski():
    return lying().but(right=Leg(x=-.300, y=.0, z=.180, yaw=-.35, knee=.3)).add(nod=-.12, look=.10, left_arm_hy=.012)


def step_back_in(phase, standing):
    """Up on the one ski, and with the other boot back into the binding of the ski that came off. Begins as
    FallLoseSki ends, ends as Queue."""
    up = .56
    if phase < up:
        rises = get_up(phase / up, standing)
        body = beside_the_ski().blend(rises, ease(phase / .10))
    else:
        there = Leg(x=LOST[0], z=LOST[1], yaw=LOST[2])
        wide = free(-.800, .960, .060, -.38, -.92, -.10, .2)  # the pole out of the leg's way
        over = standing.add(x=-.200, height=-.060, pitch=.16, nod=.30, look=-.35).but(right=replace(there, y=.150, heel=.10), right_arm=wide)
        down = standing.add(x=-.270, height=-.075, pitch=.22, nod=.34, look=-.40).but(right=replace(there, heel=.12), right_arm=wide)
        treads = standing.add(x=-.330, height=-.090, pitch=.20, nod=.32, look=-.40).but(right=there, right_arm=wide)
        body = poses((phase - up) / (1 - up), (0, standing), (.16, standing.add(height=-.02, nod=.32, look=-.45, x=.03).but(right_arm=replace(wide, hx=-.600))), (.36, over), (.50, down), (.60, treads), (.68, treads.add(height=.03)), (1, standing))
    # From the click on it is on the boot again.
    return body.but(lost=1 - ease((phase - (up + .52 * (1 - up))) / .02), lost_x=LOST[0], lost_z=LOST[1], lost_yaw=LOST[2])


def off_the_lift(phase, standing):
    """Just let go of by the lift: the skis cross, the arms go round, and down on the seat beside the way. Begins as
    Queue, ends as GetUp at SITS_AT."""
    loose = dict(plant=0, hold=0, close=0)
    left, right = replace(standing.left_arm, **loose, px=.40, py=-.70, pz=-.50), replace(standing.right_arm, **loose, px=-.40, py=-.70, pz=-.50)
    wobbles = standing.but(left_arm=left, right_arm=right).add(height=-.050, z=.040, pitch=.22, roll=.16, x=-.05, left_yaw=-.16, right_yaw=.10, left_arm_x=.22, right_arm_x=-.10, left_arm_y=.34, right_arm_y=.08, left_arm_elbow=.6, nod=.25)
    back = wobbles.add(height=-.040, z=-.140, pitch=-.52, roll=-.36, x=.10, left_arm_y=-.16, right_arm_y=.46, right_arm_x=-.16, right_arm_elbow=.6, left_z=.08, right_z=.02, left_yaw=-.10, nod=-.15)
    drops = Style(height=.360, x=.120, z=-.380, hip_pitch=-.24, hip_roll=-.30, pitch=.10, roll=-.24, nod=.26, look=.30, left=Leg(x=.060, z=.090, yaw=-.24, tip=.06), right=Leg(x=-.150, z=.150, yaw=.16, tip=.12),
                  left_arm=free(.700, .420, -.380, .85, -.30, -.30, .3), right_arm=free(-.420, .820, -.160, -.80, -.10, -.40, .5))
    sits = sitting_on_the_hip().add(height=-.010, pitch=-.24, nod=-.10, left_arm_hz=-.10)
    return poses(phase, (0, standing), (.18, wobbles), (.36, back), (.54, drops), (.68, sits), (.84, sits.add(nod=-.22, look=-.40, pitch=.10)), (1, sitting_on_the_hip()))


def runs_into(phase):
    """Runs into somebody ahead: arms out too late, the chest against their back, and down beside them. The one ahead
    plays is_run_into from the same second, half a metre before and a hand's breadth to the left. Begins as Straight, ends as GetUp begins."""
    start = straight(0)
    sees = start.add(height=-.090, z=-.120, pitch=-.20, nod=-.10, left_yaw=-.20, right_yaw=.20, left_x=.10, right_x=-.10, left_edge=-.10, right_edge=.10, left_arm_z=.24, right_arm_z=.24, left_arm_y=.36, right_arm_y=.36, left_arm_elbow=.4, right_arm_elbow=.4)
    hits = start.add(height=-.060, z=.120, pitch=.34, hip_pitch=.10, look=-.70, roll=-.10, left_arm_z=.16, right_arm_z=.22, left_arm_y=.40, right_arm_y=.44, right_arm_x=.14, left_arm_elbow=.6, right_arm_elbow=.6)
    turns = lying().but(height=.500, x=.200, z=-.060, hip_roll=-.56, roll=-.62, pitch=.40, tilt=-.35, nod=.05, look=.10, left=Leg(x=-.060, z=.080, yaw=.12, edge=.40, knee=.30), right=Leg(x=-.330, y=.140, z=.160, yaw=.36, edge=.2, tip=.18, knee=.3),
                       left_arm=free(.780, .420, .260, .75, -.20, .55, .1), right_arm=free(-.060, 1.000, .420, -.75, .10, .50, .8))
    return settling(phase, (0, start), (.13, sees), (.24, hits), (.30, hits.add(z=-.05, pitch=-.12)), (.48, turns), (.66, 1))


def is_run_into(phase):
    """Skiing along, and somebody runs into the back: thrown forwards onto the knees and the chest. Begins as Straight,
    ends on_front."""
    start = straight(0)
    struck = start.add(height=-.040, z=.130, pitch=-.24, hip_pitch=.26, nod=-.30, left_arm_y=.40, right_arm_y=.46, left_arm_z=-.24, right_arm_z=-.20, left_arm_x=.16, right_arm_x=-.16, left_arm_elbow=.5, right_arm_elbow=.5)
    throws = Style(height=.560, z=.180, hip_pitch=.66, pitch=.98, nod=.30, look=.10, left=Leg(x=.120, z=-.180, heel=.62), right=Leg(x=-.130, z=-.240, heel=.70), left_arm=free(.420, .560, .800, .70, -.35, .40, .3), right_arm=free(-.420, .620, .780, -.70, -.35, .40, .3))
    knees = Style(height=.360, z=.060, hip_pitch=1.02, pitch=1.24, nod=.70, look=.30, left=Leg(x=.200, y=.05, z=-.560, heel=.85, yaw=.50), right=Leg(x=-.180, y=.08, z=-.580, tip=-.30, yaw=-.10),
                  left_arm=free(.520, .090, .800, .80, -.05, .60, .2), right_arm=free(-.500, .100, .820, -.80, -.05, .60, .2))
    return poses(phase, (0, start), (.225, start.add(nod=-.06)), (.30, struck), (.46, throws), (.60, knees), (.76, on_front().add(height=.015, right_tip=-.16, nod=.12)), (1, on_front()))


def rest_on_back(phase):
    """Lies there for a moment, laughs, and rolls over to sit. Begins on_back, ends as GetUp at SITS_AT."""
    lies = on_back()
    laughs = pulse(phase, .24, .32, .52, .62)
    shake = ripple(phase, (26, 1, 0)) * laughs
    knees = lies.but(height=.150, pitch=-1.20, nod=-.60, left=Leg(x=.150, z=.100, tip=.0, edge=.05), right=Leg(x=-.160, z=.140, tip=.0, edge=.05), left_arm=free(.620, .100, -.560, .92, -.05, -.20), right_arm=free(-.380, .420, -.300, -.80, -.20, .40, .4))
    rolls = sitting_on_the_hip().add(height=-.020, pitch=-.70, hip_pitch=-.36, nod=-.20, z=-.080, left_arm_hz=-.26).but(right_arm=free(.160, .420, .160, -.80, -.10, .50, .3))
    body = poses(phase, (0, lies), (.22, lies.add(nod=.03)), (.30, lies.add(pitch=.10, nod=.26, right_arm_hx=.14, right_arm_hy=.20)), (.54, lies.add(pitch=.10, nod=.20, right_arm_hx=.14, right_arm_hy=.16)), (.70, knees), (.86, rolls), (1, sitting_on_the_hip()))
    return body.add(pitch=.030 * shake, nod=.045 * shake, shrug=.010 * shake, height=.004 * shake)


def get_up_from_the_front(phase, standing):
    """Lifts the head, up on hands and knees, draws the skis in under him, one after the other, and stands with a push off
    the knee. Begins on_front, ends as Queue."""
    lies = on_front()
    looks = lies.add(pitch=-.20, nod=-.55, look=-.75, left_arm_hz=-.10, right_arm_hz=-.10)
    fours = Style(height=.500, z=-.320, hip_pitch=1.16, pitch=1.18, nod=.50, look=.10, left=Leg(x=.170, y=.02, z=-.700, yaw=.40, heel=.95), right=Leg(x=-.180, y=.02, z=-.700, yaw=-.10, heel=.95),
                  left_arm=free(.300, .090, .260, .80, -.05, .60, .1), right_arm=free(-.300, .090, .280, -.80, -.05, .60, .1))
    one = Style(height=.500, z=-.330, hip_pitch=.72, pitch=.92, nod=.42, look=.10, left=Leg(x=.130, z=-.020, knee=.10), right=Leg(x=-.170, y=.02, z=-.700, yaw=-.10, heel=.95),
                left_arm=free(.190, .560, .170, .75, -.30, .50, .2), right_arm=free(-.330, .110, .240, -.80, -.05, .60, .1))
    both = Style(height=.500, z=-.200, hip_pitch=.62, pitch=.92, nod=.42, left=Leg(x=.110, z=.030), right=Leg(x=-.120, z=-.060), left_arm=free(.200, .600, .200, .75, -.35, .45, .2), right_arm=free(-.230, .620, .160, -.90, -.30, .35, .2))
    rises = standing.add(height=-.090, pitch=.42, hip_pitch=.20, z=-.060, nod=.20, x=.02).but(left_arm=replace(standing.left_arm, plant=0, x=.300, y=-.350, z=.250, px=.30, py=-.85, pz=-.30), right_arm=replace(standing.right_arm, plant=0, x=-.340, y=-.350, z=.250, px=-.42, py=-.85, pz=-.30))
    return poses(phase, (0, lies), (.12, looks), (.19, looks.add(height=.030, left_y=.03)), (.27, looks.blend(fours, .5).add(height=.060)), (.36, fours), (.46, fours.add(look=.30, nod=-.15)), (.60, one), (.72, both), (.86, rises), (1, standing))


def shake_off(phase, standing):
    """Beats the snow off the sleeve and the thigh, shakes the head and laughs. Begins and ends as Queue."""
    def off(arm, **to):
        return replace(arm, plant=0, hold=1, close=.3, **to)
    left, right = standing.left_arm, standing.right_arm
    beat = ripple(phase, (9, 1, 0))
    sleeve = standing.but(left_arm=off(left, hx=.250, hy=1.020, hz=.300, px=.34, py=-.90, pz=-.10), right_arm=off(right, hx=.130, hy=1.160, hz=.300, px=-.52, py=-.80, pz=-.06, elbow=.2)).add(look=.45, nod=.26, pitch=.05)
    thigh = standing.but(left_arm=off(left, hx=.260, hy=.800, hz=.190, px=.36, py=-.72, pz=-.50), right_arm=off(right, hx=-.245, hy=.770, hz=.190, px=-.50, py=-.72, pz=-.42)).add(pitch=.36, hip_pitch=.12, height=-.020, nod=.34, z=-.03)
    laughs = standing.but(left_arm=off(left, hx=.340, hy=.920, hz=.230, px=.24, py=-.94, pz=-.20), right_arm=off(right, hx=-.340, hy=.920, hz=.250, px=-.24, py=-.94, pz=-.20)).add(pitch=-.10, nod=-.22, look=.20)
    body = poses(phase, (0, standing), (.12, sleeve), (.30, sleeve.add(right_arm_hy=-.10, left_arm_hy=-.02)), (.42, thigh), (.60, thigh.add(right_arm_hy=-.05, left_arm_hy=.03)), (.72, laughs), (.88, laughs), (1, standing))
    at_sleeve, at_thigh, shakes = pulse(phase, .10, .14, .28, .33), pulse(phase, .40, .45, .57, .62), pulse(phase, .68, .73, .80, .87)
    return body.add(right_arm_hy=.060 * beat * at_sleeve + .055 * beat * at_thigh, left_arm_hy=-.055 * beat * at_thigh, look=.20 * shakes * ripple(phase, (14, 1, 0)), shrug=.012 * shakes * ripple(phase, (17, 1, 0)))


def get_up(phase, standing):
    """Skis across the hill, up on the hip, both poles into the snow, and up with a push. Ends as Queue begins."""
    crouch = Style(height=.445, x=.115, z=-.235, hip_pitch=.45, hip_roll=-.20, pitch=.78, yaw=-.04, roll=-.10, nod=.42, look=-.05,
                   left=Leg(x=.050, z=.07, edge=.18, knee=.12), right=Leg(x=-.125, z=.05, edge=.18, knee=.12),
                   left_arm=Arm(hx=.500, hy=.620, hz=.330, hold=1, tx=1.20, tz=.42, plant=1, px=.7, py=-.6, pz=.1, elbow=.15),
                   right_arm=Arm(hx=-.330, hy=.620, hz=.360, hold=1, tx=-1.03, tz=.42, plant=1, px=-.7, py=-.6, pz=.1, elbow=.15))
    rises = Style(height=.690, x=.045, z=-.120, hip_pitch=.44, hip_roll=-.05, pitch=.66, nod=.26,
                  left=Leg(x=.095, z=.03, edge=.05), right=Leg(x=-.115, z=.01, edge=.05),
                  left_arm=Arm(hx=.520, hy=.830, hz=.370, hold=1, tx=1.20, tz=.42, plant=1, px=.6, py=-.7, pz=.1, elbow=.15),
                  right_arm=Arm(hx=-.400, hy=.830, hz=.390, hold=1, tx=-1.03, tz=.42, plant=1, px=-.6, py=-.7, pz=.1, elbow=.15))
    stands = standing.add(height=-.020, pitch=.12, x=.018, roll=-.02, nod=.10).but(
        left_arm=replace(standing.left_arm, plant=0, px=.20, py=-.95, pz=.24, y=-.32, z=.24),
        right_arm=replace(standing.right_arm, plant=0, px=-.18, py=-.95, pz=.26, y=-.32, z=.26))
    sits = sitting_on_the_hip()
    # Off the hip with both hands, a breath, then the poles.
    pushes = sits.but(height=.330, x=.250, z=-.220, hip_pitch=.34, hip_roll=-.48, pitch=.72, yaw=.16, roll=-.36, nod=.55, look=.10, tilt=-.20,
                      left=Leg(x=.010, z=.09, edge=.34, knee=.25), right=Leg(x=-.170, z=.10, edge=.32, knee=.25))
    # From here the right hand lets go of the snow and takes its pole across,
    # well in front of the knees.
    lets_go = pushes.blend(crouch, .35).but(right_arm=replace(crouch.right_arm, plant=0, hx=.300, hy=.440, hz=.640, px=-.76, py=-.25, pz=.62))
    reaches = pushes.blend(crouch, .70).but(right_arm=replace(crouch.right_arm, plant=0, hx=-.200, hy=.610, hz=.560, px=-.75, py=-.42, pz=.45))
    return poses(phase, (0, lying()), (.12, lying().blend(sits, .45).add(height=.02, nod=.10)), (SITS_AT, sits), (.33, sits.add(nod=-.18, look=-.35, pitch=-.05)), (.41, pushes),
                 (.48, lets_go), (.55, reaches), (.63, crouch), (.71, crouch.add(height=.025, nod=-.16, pitch=-.04)), (.82, rises), (.93, stands), (1, standing))
