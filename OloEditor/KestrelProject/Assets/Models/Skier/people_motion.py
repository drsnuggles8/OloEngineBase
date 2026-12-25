"""People who wait, people on foot and people at work.

Metres, seconds, +Y up, +Z forward, +X to the person's own left.

Clips on foot are for bodies without skis and poles: the ski joints stay on the shoes and the
pole joints in the hands. A tool can be modelled on a pole joint, along POLE_SHAFT: the shovel is held so.
The waiting clips are two short scenes each, one in either half; both halves begin and end as Queue
does, so the game can play one without the other.
"""

from dataclasses import replace
from math import cos, sin, sqrt, tau

from skier_pose import LAID, RACKED, TRAIL, UPRIGHT, Arm, Leg, Style, add, ease, loop, mix, mul, poses, pulse, ripple, stuck_grip, track, unit

HALF = .5

# Where a scene can stay for a while: from here to there in the clip, there and back as often as one likes. This
# is how two people who play the same clip stand differently. LiftBoarding.cpp has the same places for Wait. The
# halves of a talk stay equally long, so two people who begin together also end together.
LINGER = {
    ("Wait", 0): (.24, .31),      # on the other leg
    ("Wait", 1): (.60, .69),      # leaning on both poles
    ("WaitTalk", 0): (.20, .32),  # telling
    ("WaitTalk", 1): (.61, .73),  # listening
    ("Stand", 0): (.20, .30),     # the hands in the pockets
    ("Stand", 1): (.70, .80),     # the hands behind the back
    ("Talk", 0): (.20, .32),      # telling
    ("Talk", 1): (.64, .76),      # listening with the arms folded
}


def lingering(clip, half, seconds, stays, length):
    """The phase of a clip of `length` seconds, `seconds` after one of its halves began, that goes `stays` times
    back and forth in its lingering place."""
    a, b = LINGER[clip, half]
    begins, w = .5 * half, b - a
    t = seconds / length - (a - begins)
    if t <= 0:
        return a + t
    if t >= (2 * stays + 1) * w:
        return b + t - (2 * stays + 1) * w
    t %= 2 * w
    return a + (t if t <= w else 2 * w - t)


# ── Waiting in the queue ─────────────────────────────────────────────────────

def hands_free(still, weight, left, right):
    """Both poles lifted out of the snow and hanging from the hands while they do something else."""
    def arm(was, now):
        lifted = replace(was, plant=0, hold=1, hx=now[0], hy=now[1], hz=now[2], px=now[3], py=-.95, pz=now[4], elbow=now[5])
        return was.blend(lifted, weight)

    return still.but(left_arm=arm(still.left_arm, left), right_arm=arm(still.right_arm, right))


def wait_cold(phase, still):
    """First half: beats the gloves together and stamps from ski to ski. Second half: shoulders up,
    bouncing at the knees, then pulls a glove tight."""
    if phase < HALF:
        free = pulse(phase, .02, .09, .40, .48)
        beat = .5 - .5 * cos(tau * 6 * (phase - .10) / .30) if .10 < phase < .40 else 0
        stamp = sin(tau * 3 * (phase - .10) / .30) if .10 < phase < .40 else 0
        style = hands_free(still, free, (.042 + .150 * beat, 1.165 + .03 * beat, .340, .34, -.12, .20), (-.042 - .150 * beat, 1.150 + .03 * beat, .345, -.34, -.10, .20))
        return style.add(pitch=.05 * free, nod=.12 * free, shrug=.018 * free, height=-.012 * free - .010 * abs(stamp), x=.026 * free + .020 * stamp,
                         hip_roll=.05 * free + .035 * stamp, left_y=.055 * max(0, -stamp), right_y=.055 * max(0, stamp), look=.10 * free)
    shiver = pulse(phase, .515, .575, .69, .75)
    bounce = (.5 - .5 * cos(tau * 5 * (phase - .54) / .19)) * shiver
    twist = sin(tau * 2.5 * (phase - .54) / .19) * shiver
    tug = pulse(phase, .73, .80, .905, .98)
    pull = .5 - .5 * cos(tau * 3 * (phase - .80) / .10) if .80 < phase < .90 else 0
    style = hands_free(still, tug, (.120, 1.130, .345, .34, -.10, .20), (-.005 - .035 * pull, 1.175, .330, -.34, -.10, .20))
    return style.add(shrug=.034 * shiver + .010 * tug, nod=.13 * shiver + .30 * tug, pitch=.09 * shiver + .06 * tug, height=-.012 * shiver - .034 * bounce, z=-.010 * bounce,
                     yaw=.10 * twist, hip_yaw=-.06 * twist, look=.12 * tug - .05 * twist, x=.030 * shiver + .020 * tug, hip_roll=.06 * shiver + .03 * tug)


def wait_talk(phase, still):
    """First half: turns to the neighbour on the left and tells something, one hand helping. Second
    half: listens to the one on the right, nods and laughs. Two neighbours play one half each."""
    if phase < HALF:
        turned = pulse(phase, .02, .10, .40, .48)
        late = pulse(phase, .035, .115, .41, .485)
        tells = pulse(phase, .11, .17, .33, .40)
        beat = ripple(phase, (6, .7, .1), (10, .5, .4)) * tells
        lifted = replace(still.right_arm, plant=0, hold=1, hx=-.110 + .05 * tells - .10 * beat, hy=1.120 + .11 * beat, hz=.385 + .07 * beat, px=-.40, py=-.92, pz=-.16, close=.5)
        return still.but(right_arm=still.right_arm.blend(lifted, tells)).add(
            look=1.15 * turned, yaw=.62 * late, hip_yaw=.28 * late, nod=.08 * beat - .02 * turned, tilt=.05 * turned + .06 * beat, x=.050 * late + .012 * beat,
            hip_roll=.090 * late, roll=-.050 * late, pitch=.03 * late + .02 * beat, left_z=-.03 * late, right_z=.03 * late)
    turned = pulse(phase, .52, .60, .90, .98)
    late = pulse(phase, .535, .615, .91, .985)
    nods = pulse(phase, .61, .64, .70, .73) * (.5 - .5 * cos(tau * 3 * (phase - .61) / .12))
    laughs = pulse(phase, .74, .78, .85, .90)
    shake = sin(tau * 5 * (phase - .74) / .16) * laughs
    rock = sin(tau * 1.5 * (phase - .74) / .16)
    return still.add(look=-1.12 * turned, yaw=-.58 * late, hip_yaw=-.26 * late, tilt=-.07 * turned, nod=.17 * nods - .22 * laughs + .06 * shake, pitch=(-.10 + .07 * rock) * laughs + .035 * shake,
                     shrug=.016 * laughs + .016 * shake, x=.012 * late + .020 * rock * laughs, roll=-.03 * late + .03 * rock * laughs, height=.008 * shake - .012 * laughs)


# ── On foot ──────────────────────────────────────────────────────────────────

LOOSE = dict(x=.228, y=-.600, z=.030, slack=1, close=1)  # an empty hand beside the thigh
POCKET = Arm(x=.178, y=-.430, z=.095, slack=1, close=.45)
BESIDE = Arm(x=.262, y=-.500, z=-.090, slack=1, close=.6)   # on the way round the hip
BEHIND = Arm(x=.075, y=-.440, z=-.170, slack=1, elbow=.20)
FOLDED = Arm(x=-.160, y=-.200, z=.225, slack=1, elbow=.25), Arm(x=.150, y=-.265, z=.260, slack=1, elbow=.25)


def round_the_hip(arm, to, weight):
    """From the thigh to the small of the back without going through the body."""
    beside = BESIDE if to.z < 0 and arm.x > 0 else BESIDE.mirror()
    return arm.blend(beside, 2 * weight) if weight < .5 else beside.blend(to, 2 * weight - 1)


def stride(phase, length, height, stiff=0.0, lean=.05, swing=1.0, front=.30):
    """One walking cycle of two steps, `length` metres long. The left heel lands at phase 0,
    `front` of the cycle's length ahead of the body: less for somebody who pushes behind them."""
    STANCE = .60

    def leg(t):
        # On the ground the foot goes back at the walking speed; then it swings through.
        ahead = front * length
        behind = ahead - length * STANCE
        t %= 1
        if t < STANCE:
            z = ahead - length * t
        else:
            s = (t - STANCE) / (1 - STANCE)
            # Leaves and lands at the ground's speed, so it never skids.
            slope = -length * (1 - STANCE)
            z = ((2 * s ** 3 - 3 * s * s + 1) * behind + (s ** 3 - 2 * s * s + s) * slope
                 + (-2 * s ** 3 + 3 * s * s) * ahead + (s ** 3 - s * s) * slope)
        push = mix(.62, .42, stiff)
        return Leg(x=.092 + .02 * stiff, y=loop(t, (.0, 0), (.30, 0), (.58, 0), (.70, .055), (.80, .060), (.92, .035)), z=z,
                   yaw=.10, tip=loop(t, (.0, .24), (.09, 0), (.50, 0), (.62, 0), (.80, .02), (.94, .24)),
                   heel=loop(t, (.0, 0), (.36, 0), (.60, push), (.70, .8 * push), (.84, 0)),
                   knee=.02)

    def arm(t):
        # Opposite its own leg: it swings from the shoulder like a pendulum, and only bends as it comes forward.
        way = -cos(tau * (t - .035)) * swing
        z = .030 + (.215 if way > 0 else .165) * way
        return Arm(x=.230 - .030 * max(0, way), y=-sqrt(mix(.602, .565, max(0, way)) ** 2 - z * z), z=z, slack=1, close=.9)

    other = phase + .5
    bob = -cos(2 * tau * (phase - .02))
    side = sin(tau * (phase - .03))
    long = length / 1.24
    return Style(height=height + .017 * long * bob, x=.026 * side, z=.010, hip_pitch=lean * .5, hip_yaw=-.12 * long * cos(tau * phase),
                 hip_roll=.050 * sin(tau * (phase - .02)), pitch=lean + .012 * bob, yaw=.12 * long * cos(tau * (phase - .03)), roll=-.026 * side,
                 nod=.04 - .010 * bob, look=.02 * side, boots=1,
                 left=leg(phase), right=leg(other).mirror(), left_arm=arm(phase), right_arm=arm(other).mirror())


def swinging(back, bend, out=.215):
    """A hand at the end of a loose arm: the upper arm `back` radians ahead of hanging, the elbow bent by `bend`."""
    upper, lower = .292, .315
    return dict(x=out, y=-(upper * cos(back) + lower * cos(back + bend)), z=upper * sin(back) + lower * sin(back + bend), slack=1, close=.9)


def step_on(phase, length=1.30, height=.936, lean=.045, arms=1.0, wide=.075, heavy=0.0):
    """Two steps of somebody walking, `length` metres, the left heel landing at phase 0. The leg that carries is
    nearly straight, gives a little as it takes the weight and pushes off far behind; the other one swings through
    from the hip with the shin hanging. The hips sink and turn over it, the shoulders the other way, the head
    stays where it is. Measured against a film of 1953 (README). `heavy` is for boots and a load: less push, more sway."""
    STANCE = .62

    def leg(t):
        t %= 1
        ahead = .228 * length
        behind = ahead - length * STANCE
        if t < STANCE:
            z = ahead - length * t
        else:
            # It leaves and lands at the ground's own speed, and hurries in between.
            s = (t - STANCE) / (1 - STANCE)
            slope = -length * (1 - STANCE)
            z = ((2 * s ** 3 - 3 * s * s + 1) * behind + (s ** 3 - 2 * s * s + s) * slope + (-2 * s ** 3 + 3 * s * s) * ahead + (s ** 3 - s * s) * slope)
        push = mix(.80, .62, heavy)
        return Leg(x=wide, y=loop(t, (.0, 0), (.30, 0), (.60, 0), (.70, .030), (.80, .034), (.90, .030), (.97, .010)), z=z, yaw=.12,
                   tip=loop(t, (.0, .30), (.075, .02), (.11, 0), (.50, 0), (.78, 0), (.88, .16), (.95, .31)),
                   heel=loop(t, (.10, 0), (.36, 0), (.50, .20), (.62, push), (.69, 1.22 * push), (.78, .60 * push), (.87, 0)), knee=.02)

    def arm(t, reach, late):
        # With the other side's leg. Further back than forward, the elbow bending as it comes and straight as it goes.
        way = -cos(tau * (t - .02 - late))
        bend = .5 - .5 * cos(tau * (t - .09 - late))
        return Arm(**swinging((-.05 + .37 * way) * reach * arms, .34 + .42 * bend * arms))

    other = phase + .5
    # Highest over the carrying leg, lowest just after the other heel lands.
    bob = -cos(2 * tau * (phase - .055))
    side = sin(tau * (phase - .02))
    sinks = sin(tau * (phase + .02)) + .30 * sin(3 * tau * (phase + .02))
    turn = cos(tau * (phase - .01))
    return Style(height=height + .015 * bob, x=(.020 + .012 * heavy) * side, z=.006 * cos(2 * tau * (phase - .20)), hip_pitch=.03, hip_yaw=-.105 * turn,
                 hip_roll=(.050 + .015 * heavy) * sinks, pitch=lean + .012 * cos(2 * tau * (phase - .10)), yaw=.085 * cos(tau * (phase - .05)), roll=-(.020 - .035 * heavy) * side,
                 nod=.035, look=.02 * sin(tau * phase), tilt=.004 * side, boots=1,
                 left=leg(phase), right=leg(other).mirror(), left_arm=arm(phase, 1.0, .0), right_arm=arm(other, .88, .015).mirror())


# Metres for the two steps of WalkShoes: 1.0 m a second and 92 steps a minute, at ease in heavy boots.
WALK_LENGTH = 1.30


def walk_shoes(phase):
    return step_on(phase, WALK_LENGTH)


# ── With skis in the hands ───────────────────────────────────────────────────

STICK = dict(x=.300, y=-.400, z=.170, px=.10, py=-.98, pz=.06, close=.75)  # both poles in the left hand, as a stick


ON_THE_SKIS = Arm(x=-.226, y=.105, z=.330, px=.0, py=-.35, pz=.94, elbow=.05, slack=.6)  # the hand over the skis on the shoulder


def walk_with_skis(phase, how):
    """In ski boots with the skis "carry"-ed on the shoulder, "under" the arm or "low" in the hand: shorter, heavier
    steps, the body against the load, the poles in the left hand like a stick, set down with every other step."""
    base = step_on(phase, SKIS_LENGTH, .930, lean=.055, arms=.55, wide=.090, heavy=1.0)
    down = 2 * tau * (phase - .055)
    # Set down as the right boot lands, left behind, and swung through.
    stick = Arm(**{**STICK, "z": .150 + .105 * cos(tau * (phase - .52)), "y": -.395 + .045 * pulse((phase + .10) % 1, .0, .08, .22, .36),
                   "pz": .02 - .34 * sin(tau * (phase - .52)), "tx": 0, "tz": 0})
    right = {
        "carry": ON_THE_SKIS.but(y=ON_THE_SKIS.y + .006 * cos(down)),
        "under": Arm(x=-.275, y=-.380 + .006 * cos(down), z=.215, px=.0, py=-.20, pz=.98, elbow=.30, slack=.8),
        # As in a photograph of 1961: the arm hangs, the pair slants through the fist beside the hip.
        "low": Arm(x=-.292, y=-.545 + .008 * cos(down), z=.105 + .020 * cos(tau * (phase - .5)), px=.0, py=-sin(TRAIL), pz=-cos(TRAIL), elbow=.06),
    }[how]
    against = {"carry": .045, "under": .055, "low": .050}[how]
    return base.but(**{how: 1}, both=1, right_arm=right, left_arm=stick).add(
        roll=-against, x=.012, look=.10 if how == "carry" else 0, tilt=-.05 if how == "carry" else .02, yaw=-.03, shrug=.012 if how == "carry" else 0)


SKIS_LENGTH = 1.16  # metres for two steps with skis


def holding_skis():
    """Stands with the skis on the shoulder."""
    return standing().but(carry=1, both=1, right_arm=ON_THE_SKIS,
                          left_arm=Arm(**STICK), left=Leg(x=.115, z=.030, yaw=.15), right=Leg(x=-.105, z=-.010, yaw=-.12))


def stand_with_skis(phase):
    """Waits with the skis on the shoulder: a look to the left, away from them, the weight on the other leg, and the load
    hitched up when it has begun to press. Begins and ends as holding_skis, where PutOnSkis begins."""
    left = pulse(phase, .07, .15, .25, .34)
    across = pulse(phase, .30, .42, .80, .95)
    hitch = pulse(phase, .55, .585, .61, .67)
    dips = pulse(phase, .51, .55, .56, .60)
    return breathing(holding_skis(), phase, 2).add(
        look=.62 * left - .06 * across, yaw=.13 * left - .03 * across, nod=.03 * left - .05 * hitch, x=.058 * across, hip_roll=.105 * across, roll=-.045 * across, hip_yaw=-.08 * across,
        height=-.016 * dips + .010 * hitch, shrug=.026 * hitch, right_arm_y=.012 * hitch, left_x=-.012 * across, pitch=.02 * dips - .015 * hitch)


def take_skis(phase):
    """Takes a pair of skis down from a coach: it stands against the back of the coach, .62 m ahead, its poles tied to it.
    Reaches up, lifts it off, sets it on its tails beside the right foot, takes the poles in the left hand and swings it onto
    the shoulder. Begins as Stand, ends as StandWithSkis. Backwards it puts them up again."""
    end = holding_skis()
    held = dict(hold=1, slack=.7, elbow=.15, px=.0, py=-.98, pz=.10, long=.04)
    firm = dict(hold=1, slack=0, elbow=.15, px=.0, py=-1, pz=.02)  # round the poles
    begin = standing().but(carry=1, upright=1, racked=1, tied=1, both=1)
    x, y, z = RACKED
    level = begin.but(x=0, z=0, hip_roll=0, roll=0, hip_yaw=0, yaw=0, tilt=0, look=0, left=Leg(x=.105, z=.030, yaw=.10), right=Leg(x=-.105, z=-.010, yaw=-.10))
    high = level.but(height=.968, z=.055, pitch=.06, nod=-.42, shrug=.045, left_arm=Arm(hx=x + .070, hy=1.640, hz=z - .055, **held), right_arm=Arm(hx=x - .065, hy=1.900, hz=z - .055, **held)).add(left_heel=.22, right_heel=.22)
    # The hands come up before the chest, not swung out at the end of straight arms.
    bends = level.but(height=.957, nod=-.12, shrug=.012, left_arm=Arm(hx=.120, hy=1.260, hz=.290, **{**held, "elbow": .05}), right_arm=Arm(hx=-.190, hy=1.300, hz=.290, **{**held, "elbow": .05}))
    off = high.but(raised=.055, nod=-.46, height=.972).add(left_arm_hy=.055, right_arm_hy=.055)
    free = off.but(racked=.72, raised=.02, nod=-.20, height=.950, z=.010, pitch=.03, left_arm=Arm(hx=x + .040, hy=1.420, hz=.440, **held), right_arm=Arm(hx=x - .120, hy=1.690, hz=.430, **held)).add(left_heel=-.16, right_heel=-.16)
    down = level.but(racked=0, height=.935, pitch=.12, nod=.20, look=-.30, yaw=-.16, left_arm=Arm(hx=UPRIGHT[0] + .060, hy=UPRIGHT[1] + .300, hz=UPRIGHT[2] - .010, **firm),
                     right_arm=Arm(hx=UPRIGHT[0] - .035, hy=UPRIGHT[1] + .070, hz=UPRIGHT[2] - .020, **held))
    parts = down.but(tied=0, look=-.12, nod=.14, yaw=-.08, left_arm=Arm(**{**STICK, "x": .180, "y": -.330, "z": .290}))
    lifts = down.but(tied=.45, look=-.20, nod=.18, left_arm=Arm(hx=-.110, hy=1.310, hz=.215, **firm))  # the poles come away from the skis upright
    # Past the head on its right: first onto the slant, then up.
    swings = parts.but(upright=.42, look=.16, yaw=.02, nod=.08, tilt=.06, roll=.03, height=.945, left_arm=Arm(**STICK), right_arm=Arm(x=-.285, y=.045, z=.315, elbow=.12, slack=.6, px=.0, py=-.35, pz=.94))
    return poses(phase, (0, begin), (.03, begin), (.17, bends), (.31, high), (.34, high), (.39, off), (.48, free), (.61, down), (.64, down), (.69, lifts), (.75, parts), (.88, swings), (.97, end), (1, end))


def empty_handed(style):
    """The same posture of somebody on foot who has neither skis nor poles with them, on a body that has."""
    return style.but(buried=1)


def put_on_skis(phase, queue):
    """Begins as holding_skis: sticks the poles into the snow, takes the skis from the shoulder, sets them down either side,
    steps into one and then the other, a heel stamped into each, and takes the poles. Ends as Queue. Backwards it takes them off."""
    start = holding_skis()
    held = dict(hold=1, plant=0, slack=.7, elbow=.15, px=.0, py=-.98, pz=.10, long=.04)  # no pole in it
    level = start.but(x=0, z=0, hip_roll=0, roll=0, hip_yaw=0, yaw=0, tilt=0, look=0, left=Leg(x=.100, yaw=.06), right=Leg(x=-.100, yaw=-.06))
    grips = [stuck_grip(sign) for sign in (1, -1)]
    sticks = start.but(stuck=0, pitch=.16, nod=.22, look=.35, yaw=.10, x=.03, left_arm=Arm(hx=grips[0][0], hy=grips[0][1], hz=grips[0][2], hold=1, px=.02, py=-1, pz=-.05, elbow=.10))
    # Off the shoulder with both hands and on end before the body.
    takes = level.but(stuck=1, both=0, upright=1, pitch=.10, nod=.12, look=-.25, yaw=-.16, right_arm=Arm(hx=UPRIGHT[0] - .035, hy=UPRIGHT[1] + .070, hz=UPRIGHT[2] - .02, **held),
                      left_arm=Arm(hx=UPRIGHT[0] + .060, hy=UPRIGHT[1] + .220, hz=UPRIGHT[2] - .02, **held))
    parts = level.but(stuck=1, both=0, upright=1, apart=1, height=.905, pitch=.14, nod=.20,
                      right_arm=Arm(hx=-LAID + .02, hy=.905, hz=.520, **held), left_arm=Arm(hx=LAID - .02, hy=.905, hz=.520, **held))
    bends = level.but(stuck=1, both=0, upright=1, apart=1, laid=1, height=.560, z=-.260, hip_pitch=.86, pitch=1.18, nod=.75,
                      right_arm=Arm(hx=-LAID + .02, hy=.130, hz=.060, **{**held, "elbow": .0}), left_arm=Arm(hx=LAID - .02, hy=.130, hz=.060, **{**held, "elbow": .0}))
    laid = dict(stuck=1, both=0, upright=1, apart=1, laid=1)
    out = [Arm(x=.340, y=-.380, z=.160, elbow=.25, slack=1), Arm(x=-.340, y=-.380, z=.160, elbow=.25, slack=1)]
    up = level.but(**laid, height=.930, pitch=.10, nod=.34, left_arm=out[0], right_arm=out[1])
    on = Leg(x=LAID, y=.0, z=0)
    lifts = up.but(x=-.085, height=.925, hip_roll=-.05, roll=.06, nod=.42, look=.22, left=Leg(x=.260, y=.170, z=-.030, tip=-.10, yaw=.06)).add(left_arm_y=.12, left_arm_x=.10, right_arm_x=-.06)
    left_on = up.but(x=.060, height=.895, pitch=.18, nod=.46, look=.20, left=on)
    stamps = left_on.add(height=-.020, pitch=.05).but(x=.215, left=on, right=Leg(x=-.070, heel=.25))
    other = left_on.but(x=.240, height=.910, hip_roll=.06, roll=-.07, look=-.20, right=Leg(x=-.160, y=.170, z=-.030, tip=-.10, yaw=-.06)).add(right_arm_y=.12, right_arm_x=-.10)
    both_on = up.but(x=0, height=.880, pitch=.18, nod=.40, look=-.15, left=on, right=on.mirror())
    stamped = both_on.add(height=-.016, pitch=.06, x=-.040)
    reach = both_on.but(x=.050, height=.890, pitch=.16, yaw=.20, nod=.22, look=.40, left_arm=Arm(hx=grips[0][0], hy=grips[0][1], hz=grips[0][2], hold=1, px=.02, py=-1, pz=-.05, elbow=.10),
                        right_arm=Arm(hx=grips[1][0], hy=grips[1][1], hz=grips[1][2], hold=1, px=.02, py=-1, pz=-.05, elbow=.10))
    if phase < .84:
        return poses(phase, (0, start), (.055, sticks), (.075, sticks.but(stuck=1)), (.145, takes.but(stuck=1)), (.225, parts), (.33, bends), (.36, bends), (.45, up), (.505, lifts), (.56, left_on), (.60, stamps),
                     (.66, other), (.72, both_on), (.76, stamped), (.84, reach))
    # The skis are on the boots now, and follow them together.
    own = reach.but(boots=0, carry=0, upright=0, apart=0, laid=0)
    taken = own.but(stuck=0)
    return poses(phase, (.84, own), (.865, taken), (.925, taken.blend(queue, .55).add(height=-.020)), (1, queue))


def standing():
    """At ease on foot: the weight on the right leg, the left foot out."""
    return Style(height=.957, x=-.034, z=.004, hip_pitch=-.02, hip_roll=-.065, hip_yaw=.06, pitch=.045, roll=.035, yaw=.02, nod=.06, look=.04, tilt=-.02, boots=1,
                 left=Leg(x=.135, z=.060, yaw=.30), right=Leg(x=-.100, z=-.010, yaw=-.12),
                 left_arm=Arm(**LOOSE), right_arm=Arm(**{**LOOSE, "z": .055}).mirror())


def breathing(style, phase, times=2):
    breath = sin(tau * times * phase)
    return style.add(pitch=-.008 * breath, height=.0025 * breath, nod=.005 * breath, left_arm_y=.004 * breath, right_arm_y=.004 * breath)


def stand(phase):
    """Two ways to stand about. First half: hands into the pockets, the weight on the other leg, a look to the left.
    Second half: hands behind the back, a look to the right, up on the toes. Both halves begin and end alike."""
    base = breathing(standing(), phase, 4)
    if phase < HALF:
        pockets = pulse(phase, .03, .13, .40, .49)
        across = pulse(phase, .06, .17, .38, .49)
        left = pulse(phase, .10, .15, .17, .22)
        up = pulse(phase, .30, .34, .37, .42)
        return base.but(left_arm=base.left_arm.blend(POCKET, pockets), right_arm=base.right_arm.blend(POCKET.mirror(), pulse(phase, .05, .15, .39, .48))).add(
            x=.076 * across, hip_roll=.140 * across, roll=-.080 * across, hip_yaw=-.12 * across, yaw=.16 * left - .05 * across, left_z=-.050 * across, right_z=.070 * across, right_x=-.020 * across,
            right_yaw=-.16 * across, look=.75 * left - .35 * up, nod=.04 * left - .20 * up, tilt=.05 * across, shrug=.014 * pockets, pitch=.02 * pockets, height=-.004 * across)
    behind = pulse(phase, .53, .66, .86, .985)
    right = pulse(phase, .57, .63, .66, .71)
    toes = pulse(phase, .815, .835, .845, .87)
    return base.but(left_arm=round_the_hip(base.left_arm, BEHIND, behind), right_arm=round_the_hip(base.right_arm, BEHIND.mirror().but(z=-.195, y=-.420), behind)).add(
        look=-.80 * right, yaw=-.20 * right, nod=-.08 * right, pitch=-.060 * behind, x=.034 * behind, hip_roll=.065 * behind, roll=-.035 * behind, left_x=-.020 * behind, left_yaw=-.10 * behind,
        height=.028 * toes, left_heel=.20 * toes, right_heel=.20 * toes)


def talk(phase):
    """Talking on foot. First half: turned to the one on the left, one hand in the pocket, the other explains.
    Second half: turned to the one on the right, listening with the arms folded. Both halves begin and end as Stand."""
    base = breathing(standing(), phase, 2)
    if phase < HALF:
        turned = pulse(phase, .015, .08, .42, .49)
        late = pulse(phase, .025, .11, .41, .49)
        tells = pulse(phase, .10, .16, .34, .42)
        wide = pulse(phase, .22, .26, .30, .35)
        beat = ripple(phase, (6, .7, .1), (10, .5, .4)) * tells
        speaks = Arm(x=-.115 - .14 * wide - .04 * beat, y=-.285 + .05 * wide + .06 * beat, z=.275 + .04 * beat, slack=1, close=.7)
        return base.but(left_arm=base.left_arm.blend(POCKET, late), right_arm=base.right_arm.blend(speaks, tells)).add(
            look=1.05 * turned, yaw=.74 * late, hip_yaw=.46 * late, left_yaw=.26 * late, right_yaw=.42 * late, left_z=-.05 * late, right_z=.05 * late, x=.050 * late, hip_roll=.09 * late,
            roll=-.05 * late, nod=.06 * beat - .03 * wide, tilt=.06 * beat, pitch=.04 * tells + .015 * beat)
    turned = pulse(phase, .515, .59, .92, .99)
    late = pulse(phase, .525, .62, .91, .99)
    folds = pulse(phase, .53, .63, .88, .98)
    nods = pulse(phase, .66, .69, .75, .78) * (.5 - .5 * cos(tau * 3 * (phase - .66) / .12))
    return base.but(left_arm=base.left_arm.blend(FOLDED[0], folds), right_arm=base.right_arm.blend(FOLDED[1], folds)).add(
        look=-1.12 * turned, yaw=-.70 * late, hip_yaw=-.44 * late, left_yaw=-.42 * late, right_yaw=-.20 * late, left_z=.03 * late, right_z=-.04 * late, nod=.16 * nods,
        tilt=-.08 * turned, pitch=-.05 * folds, x=-.010 * late, hip_roll=-.03 * late, roll=.02 * late)


SEAT = .45        # a bench's height
BENCH_BEHIND = .40  # the pelvis behind the feet once seated: the root stays where the feet are


def seated():
    """On a bench, the hands on the thighs."""
    return Style(height=SEAT + .105, z=-BENCH_BEHIND, hip_pitch=-.06, pitch=.13, nod=.08, boots=1, left=Leg(x=.135, z=.015, yaw=.16, knee=.03),
                 right=Leg(x=-.125, z=-.030, yaw=-.12, knee=-.03), left_arm=Arm(x=.165, y=-.355, z=.265, elbow=.12, slack=.8, px=.6, py=-.6, pz=.4),
                 right_arm=Arm(x=-.160, y=-.360, z=.250, elbow=.12, slack=.8, px=-.6, py=-.6, pz=.4))


def sit_down(phase):
    """Begins as Stand, ends as Sit; played backwards it is getting up. The feet stay where they are."""
    up = standing()
    feels = up.add(height=-.020, z=-.030, x=.030, hip_roll=.05, roll=-.03, pitch=.16, hip_pitch=.10, nod=.22, look=.55, yaw=.22, left_yaw=-.12).but(
        left=Leg(x=.135, z=.015, yaw=.20), right=Leg(x=-.125, z=-.030, yaw=-.12))
    low = seated().add(height=.130, z=.090, pitch=.52, hip_pitch=.42, nod=.20, left_arm_z=.02, right_arm_z=.02)
    down = seated().add(pitch=.10, nod=.05, height=-.006)
    return poses(phase, (0, up), (.26, feels), (.62, low), (.82, down), (1, seated()))


def sit(phase):
    """Sitting in the sun: looks about, leans back on the hands, then forward again."""
    back = pulse(phase, .30, .42, .70, .84)
    left = pulse(phase, .06, .14, .22, .30)
    up = pulse(phase, .44, .54, .64, .74)
    base = breathing(seated(), phase, 2)
    return base.add(pitch=-.36 * back, hip_pitch=-.12 * back, nod=-.16 * back - .22 * up, look=.80 * left - .25 * up, yaw=.16 * left, tilt=.04 * left - .05 * up,
                    left_z=.10 * back, right_z=.17 * back, left_tip=.12 * back, right_tip=.16 * back, left_arm_x=.10 * back, right_arm_x=-.10 * back,
                    left_arm_y=-.060 * back, right_arm_y=-.060 * back, left_arm_z=-.42 * back, right_arm_z=-.41 * back)


TABLE = .74  # what the hands come down to


def eat(phase):
    """At a table. First half: three spoonfuls, the left hand by the bowl. Second half: a drink from a mug and a
    look round. Both halves begin and end alike; a bowl, a spoon and a mug can be modelled on the pole joints."""
    base = breathing(seated(), phase, 2).add(pitch=.13, nod=.10)
    mouth = (-.050, 1.055, -.020)  # the hand's place with a spoon or a mug at the lips

    def at(x, y, z):
        return dict(hx=x, hy=y, hz=z, hold=1)

    rest_left, rest_right = at(.170, TABLE + .075, .020), at(-.165, TABLE + .080, .015)
    if phase < HALF:
        lift = sum(pulse(phase, .04 + .14 * k, .085 + .14 * k, .105 + .14 * k, .15 + .14 * k) for k in range(3))
        bowl = (-.055, TABLE + .110, .070)
        away = pulse(phase, .0, .035, .455, .495)
        hand = tuple(mix(mix(r, b, away), m, lift) for r, b, m in zip((rest_right["hx"], rest_right["hy"], rest_right["hz"]), bowl, mouth))
        right = at(*hand)
        left = at(.115 * away + .170 * (1 - away), TABLE + .075, .055 * away + .020 * (1 - away))
        return base.but(left_arm=replace(base.left_arm, **left, elbow=.15), right_arm=replace(base.right_arm, **right, elbow=.15 - 1.0 * lift)).add(
            pitch=.10 * away + .07 * lift, nod=.24 * away - .06 * lift)
    takes = pulse(phase, .52, .57, .87, .93)
    drinks = pulse(phase, .57, .64, .71, .79)
    looks = pulse(phase, .76, .81, .90, .97)
    mug = tuple(mix(mix(r, b, takes), m, drinks) for r, b, m in zip((rest_right["hx"], rest_right["hy"], rest_right["hz"]), (-.140, TABLE + .105, .080), (-.050, 1.085, -.035)))
    return base.but(left_arm=replace(base.left_arm, **rest_left, elbow=.15), right_arm=replace(base.right_arm, **at(*mug), elbow=.15 - .9 * drinks)).add(
        pitch=-.03 * drinks - .05 * looks, nod=-.20 * drinks - .08 * looks, look=.70 * looks, yaw=.14 * looks)


def sit_talk(phase):
    """Talking on a bench. First half: to the one on the left, with the hands. Second half: listens to the one on
    the right and laughs. Both halves begin and end as Sit."""
    base = breathing(seated(), phase, 2)
    if phase < HALF:
        turned, late = pulse(phase, .02, .09, .41, .49), pulse(phase, .03, .11, .42, .49)
        tells = pulse(phase, .10, .16, .34, .42)
        beat = ripple(phase, (6, .7, .1), (10, .5, .4)) * tells
        return base.add(look=.90 * turned, yaw=.42 * late, roll=-.05 * late, nod=.05 * beat, tilt=.05 * beat, pitch=.06 * tells, right_arm_x=.08 * tells,
                        right_arm_y=.170 * tells + .05 * beat, right_arm_z=.090 * tells + .03 * beat, left_arm_y=.060 * tells - .03 * beat, left_arm_z=.040 * tells)
    turned, late = pulse(phase, .52, .60, .91, .99), pulse(phase, .53, .62, .92, .99)
    laughs = pulse(phase, .72, .77, .84, .90)
    shake = sin(tau * 5 * (phase - .72) / .18) * laughs
    nods = pulse(phase, .61, .63, .68, .71) * (.5 - .5 * cos(tau * 2 * (phase - .61) / .10))
    return base.add(look=-.92 * turned, yaw=-.36 * late, roll=.05 * late, nod=.16 * nods - .24 * laughs + .03 * shake, pitch=-.16 * laughs + .02 * shake, shrug=.012 * laughs + .008 * shake,
                    right_arm_z=.05 * laughs, left_arm_z=-.03 * laughs)


# ── At work ──────────────────────────────────────────────────────────────────

def stop_signal(phase, attendant):
    """An attendant stops the lift: a step forward, one arm straight up, the other held out flat against whoever comes.
    Begins and ends as Attendant."""
    wave = sin(tau * 4 * phase) * pulse(phase, .18, .26, .70, .80)
    shows = attendant.but(height=.925, x=.010, z=.030, hip_pitch=-.02, hip_roll=.0, pitch=-.02, roll=.02, nod=-.04, look=.30, left=Leg(x=.150, z=.130, yaw=.10), right=Leg(x=-.140, z=-.060, yaw=-.20),
                          left_arm=Arm(x=.300, y=-.020, z=.440, elbow=.10, slack=1), right_arm=Arm(x=-.235, y=.560, z=.060, elbow=.10, slack=1))
    held = shows.add(right_arm_x=.050 * wave, right_arm_y=-.012 * abs(wave), left_arm_y=.020 * wave, look=-.55 * pulse(phase, .40, .50, .60, .70))
    # Up and down in front of the body, the arm stretched.
    halfway = shows.blend(attendant, .5).but(right_arm=Arm(x=-.270, y=.050, z=.480, elbow=.10, slack=1), left_arm=Arm(x=.270, y=-.250, z=.330, elbow=.10, slack=1))
    if phase < .18:
        return poses(phase, (0, attendant), (.10, halfway), (.18, held))
    return held if phase <= .76 else poses(phase, (.76, held), (.86, halfway), (1, attendant))


HANDLES = (.290, .800, -.230)  # the rescue sled's front handles, for its left one


def sled(phase):
    """A patroller on skis in front of the rescue sled, a handle in each hand behind the hips: a wide braking plough that
    takes up the load as it pushes, and a look back at whoever lies in it. The poles are on the sled."""
    push = ripple(phase, (1, 1.0, .0), (2, .5, .35), (3, .3, .7))
    late = ripple(phase - .06, (1, 1.0, .0), (2, .5, .35), (3, .3, .7))
    back = pulse(phase, .44, .54, .66, .78)
    x, y, z = HANDLES
    leg = Leg(x=.330 + .010 * push, yaw=-.275 - .020 * push, edge=-.24 - .05 * push, knee=-.22)
    arm = Arm(hx=x, hy=y + .010 * late, hz=z + .014 * late, hold=1, px=.30, py=-.62, pz=-.72, elbow=.05)
    return Style(height=.778 - .026 * push, x=.014 * ripple(phase, (1, 1, .3)), z=-.120 - .012 * push, hip_pitch=.10, pitch=.20 + .06 * late, roll=.03 * ripple(phase, (1, 1, .4)), yaw=-.15 * back, nod=.10 - .06 * back, look=-1.05 * back, tilt=-.06 * back, towed=1,
                 left=leg.but(z=.010), right=leg.but(z=-.015).mirror(), left_arm=arm, right_arm=arm.mirror())


def on_sled(phase):
    """Whoever the patrol brings down, on the back on the sled's floor (y = 0): the gloves on the belly, the feet ahead,
    skis and poles strapped to its sides. Breathes, and lifts the head once to look where it goes."""
    breath = sin(tau * 2 * phase)
    looks = pulse(phase, .30, .42, .56, .70)
    arm = Arm(hx=.075, hy=.340 + .008 * breath, hz=-.190, hold=1, slack=1, close=.6, elbow=.12)
    leg = Leg(x=.085, y=.015, z=.830, yaw=.16, tip=1.25)
    return Style(height=.184, z=-.040, hip_pitch=-1.55, pitch=-1.52 + .008 * breath + .05 * looks, nod=-1.38 + .62 * looks, look=.10 - .16 * looks, boots=1, stowed=1,
                 left=leg, right=leg.but(yaw=.10).mirror(), left_arm=arm, right_arm=arm.but(hz=-.150, hy=.350 + .008 * breath).mirror())


def instruct(phase, still):
    """A ski instructor in front of the class. First half: shows the plough twice, tails out and knees down, and up
    again. Second half: points a pole at one pupil, waves them on and nods. Both halves begin and end as Queue."""
    if phase < HALF:
        shown = pulse(phase, .025, .09, .15, .22) + pulse(phase, .23, .30, .37, .46)
        ready = pulse(phase, .01, .06, .43, .49)
        arms = dict(plant=0, hold=0, px=.24, py=-.62, pz=-.72, close=.4)
        lifted = still.but(left_arm=replace(still.left_arm, **arms, x=.400, y=-.330, z=.300, elbow=.25), right_arm=replace(still.right_arm, **{**arms, "px": -.24}, x=-.400, y=-.330, z=.300, elbow=.25),
                           left=Leg(x=.100), right=Leg(x=-.100), x=0, hip_roll=0, roll=0)
        style = still.blend(lifted, ready)
        return style.add(height=-.110 * shown, z=-.060 * shown, hip_pitch=.12 * shown, pitch=.18 * shown + .04 * ready, nod=-.04 * ready + .20 * shown, look=.25 * ready * sin(tau * 2 * phase),
                         left_x=.225 * shown, right_x=-.225 * shown, left_yaw=-.260 * shown, right_yaw=.260 * shown, left_edge=-.16 * shown, right_edge=.16 * shown,
                         left_knee=-.20 * shown, right_knee=.20 * shown)
    points = pulse(phase, .53, .60, .70, .76)
    beckons = pulse(phase, .72, .77, .88, .95)
    curl = (.5 - .5 * cos(tau * 3 * (phase - .77) / .12)) if .77 < phase < .89 else 0
    raised = replace(still.right_arm, plant=0, hold=1, close=0, hx=-.360, hy=1.180, hz=.420, px=-.18, py=-.18, pz=.96, elbow=.15)
    calls = replace(still.right_arm, plant=0, hold=1, close=0, hx=-.330 + .08 * curl, hy=1.260 + .06 * curl, hz=.380 - .14 * curl, px=-.62, py=-.62, pz=-.40, elbow=.20)
    between = raised.but(hx=-.370, hy=1.140, hz=.400, px=-.46, py=-.62, pz=.42)
    arm = poses(phase, (HALF, still), *((t, still.but(right_arm=hand)) for t, hand in ((.60, raised), (.70, raised), (.745, between), (.79, calls), (.88, calls))),
                (.96, still), (1, still)).right_arm
    nods = pulse(phase, .86, .88, .93, .96) * (.5 - .5 * cos(tau * 2 * (phase - .86) / .10))
    return still.but(right_arm=arm).add(look=-.38 * points - .22 * beckons, yaw=-.26 * points - .10 * beckons, nod=.12 * nods - .04 * beckons, pitch=.06 * points, x=.050 * points,
                                        hip_roll=.09 * points, roll=-.04 * points)


ROLLER_LENGTH = .84  # metres for two steps in front of the snow roller


def pull_roller(phase):
    """Drawing the wooden snow roller: the crossbar at the belly, the whole weight leaning into it, short digging steps."""
    base = stride(phase, ROLLER_LENGTH, .772, stiff=.6, lean=.86, swing=0, front=.10)
    heave = cos(2 * tau * (phase - .14))
    # The body hangs in the bar well ahead of the feet, the long rear leg pushes.
    arm = Arm(hx=.310, hy=.905 + .010 * heave, hz=.620 + .015 * heave, hold=1, px=.85, py=-.25, pz=-.10, elbow=.35)
    return base.add(z=.250 + .018 * heave, hip_pitch=.10, pitch=.05 * heave, nod=.34 + .05 * heave, height=-.014 * heave, shrug=.012, left_z=-.030, right_z=-.030).but(
        left_arm=arm, right_arm=arm.mirror())


SHOVEL_GRIP = .420  # from the upper hand down the shaft to the lower one


def shovel(phase):
    """Clearing snow: in low with a push of the knee, up with the legs, and over the shoulder's side. The shovel is on the
    left pole joint, its blade where a pole has its point; the right hand pushes at the upper end."""
    def held(x, y, z, px, py, pz):
        return (x, y, z), unit((px, py, pz))

    keys = (  # the upper hand and the way down the shaft
        (.0, held(-.260, .970, .080, .34, -.44, .83)),     # drawn back, low
        (.20, held(-.190, .780, .320, .26, -.62, .74)),    # in, over the knee
        (.38, held(-.240, .930, .200, .34, -.36, .87)),    # up with the legs
        (.56, held(-.090, 1.130, .260, .90, -.10, .42)),   # thrown out to the left
        (.66, held(-.080, 1.150, .240, .95, .08, .30)),
        (.86, held(-.240, .990, .120, .48, -.40, .78)),
    )
    grip = tuple(loop(phase, *((t, at[i]) for t, (at, _) in keys)) for i in range(3))
    way = unit(tuple(loop(phase, *((t, down[i]) for t, (_, down) in keys)) for i in range(3)))
    low = add(grip, mul(way, SHOVEL_GRIP))
    return Style(height=loop(phase, (.0, .830), (.20, .690), (.42, .795), (.60, .905), (.84, .850)), x=loop(phase, (.0, -.030), (.20, .010), (.60, .050), (.84, .0)),
                 z=loop(phase, (.0, -.060), (.20, .050), (.42, -.020), (.64, -.020)), hip_pitch=loop(phase, (.0, .20), (.20, .42), (.42, .24), (.64, .06), (.84, .12)),
                 hip_yaw=loop(phase, (.0, -.16), (.22, -.08), (.60, .30), (.84, .0)), pitch=loop(phase, (.0, .60), (.20, 1.04), (.42, .74), (.62, .12), (.84, .46)),
                 yaw=loop(phase, (.0, -.34), (.22, -.16), (.60, .62), (.84, .02)), roll=loop(phase, (.0, .04), (.22, -.04), (.60, -.10), (.84, .0)),
                 nod=loop(phase, (.0, .34), (.20, .50), (.44, .30), (.62, .10), (.84, .26)), look=loop(phase, (.0, .04), (.22, .10), (.62, .70), (.84, .12)), boots=1,
                 left=Leg(x=.170, z=.260, yaw=.16, knee=.02), right=Leg(x=-.180, z=-.200, yaw=-.45, knee=-.02, heel=.30 * pulse(phase, .08, .18, .24, .40)),
                 right_arm=Arm(hx=grip[0], hy=grip[1], hz=grip[2], hold=1, elbow=.25, slack=1),
                 left_arm=Arm(hx=low[0], hy=low[1], hz=low[2], hold=1, px=way[0], py=way[1], pz=way[2], elbow=.15, long=.76))
