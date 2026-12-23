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
    arm = Arm(hx=.165, hy=.535 + .010 * late, hz=.330, hold=1, px=.17, py=-.10, pz=-.97, elbow=.05)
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
# The root is the snow under the skis on the ground and the skis themselves in the air:
# the game lifts it along the jump between TAKE_OFF and LANDING.

TAKE_OFF, LANDING = .26, .66


def gather():
    return straight(0).add(height=-.215, z=-.075, hip_pitch=.22, pitch=.42, nod=-.02, left_arm_y=.02, right_arm_y=.02, left_arm_z=-.24, right_arm_z=-.24)


def spring():
    return straight(0).add(height=.068, z=.060, hip_pitch=-.10, pitch=-.04, nod=-.02, left_arm_x=.06, right_arm_x=-.06, left_arm_y=.30, right_arm_y=.30,
                           left_arm_z=.12, right_arm_z=.12, left_heel=.10, right_heel=.10)


def jump(phase):
    """Gathers, springs off the edge, knees drawn up and arms wide in the air, and lands deep. Begins and ends as Straight."""
    ready = straight(0)
    air = ready.add(height=-.270, z=-.085, hip_pitch=.30, pitch=.26, nod=.10, left_tip=.05, right_tip=.03, left_arm_x=.24, right_arm_x=-.26,
                    left_arm_y=.36, right_arm_y=.41, left_arm_z=-.10, right_arm_z=-.08, left_arm_elbow=.3, right_arm_elbow=.3)
    reach = ready.add(height=.030, z=.015, pitch=.02, nod=.16, left_tip=-.06, right_tip=-.07, left_arm_x=.13, right_arm_x=-.14, left_arm_y=.16, right_arm_y=.19)
    deep = ready.add(height=-.265, z=-.105, hip_pitch=.30, pitch=.46, nod=.0, left_arm_y=.10, right_arm_y=.11, left_arm_z=.10, right_arm_z=.10,
                     left_arm_x=.08, right_arm_x=-.08)
    return poses(phase, (0, ready), (.14, gather()), (TAKE_OFF, spring()), (.40, air), (.50, air.add(yaw=.04, left_arm_y=.03, right_arm_y=-.03)),
                 (LANDING, reach), (.77, deep), (.90, ready.add(height=.015, pitch=-.03)), (1, ready))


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
    return settling(phase, (0, ready), (.12, gather()), (.22, spring()), (.35, behind), (.47, flails), (.60, tails), (.74, 1))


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
        left=Leg(x=-.200, z=.120, yaw=.12, edge=.62, knee=.55), right=Leg(x=-.430, z=.300, yaw=.30, edge=.50, knee=.55),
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
                 left=Leg(x=-.040, z=.10, edge=.50, knee=.40), right=Leg(x=-.225, z=.15, edge=.45, knee=.40),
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
