"""Metres, seconds, +Y up, +Z forward. All clip poses use the same bind rig."""

from dataclasses import dataclass
from math import atan, atan2, cos, hypot, sin, sqrt, tau


def add(a, b):
    return tuple(x + y for x, y in zip(a, b))


def sub(a, b):
    return tuple(x - y for x, y in zip(a, b))


def mul(a, s):
    return tuple(x * s for x in a)


def dot(a, b):
    return sum(x * y for x, y in zip(a, b))


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def unit(v):
    return mul(v, 1 / sqrt(dot(v, v)))


def clamp(x, low=0.0, high=1.0):
    return max(low, min(x, high))


def mix(a, b, weight):
    return a + (b - a) * weight


def ease(x):
    x = clamp(x)
    return x * x * (3 - 2 * x)


IDENTITY = (0, 0, 0, 1)
DOWN = (0, -1, 0)


def axis_angle(axis, angle):
    return (*mul(axis, sin(angle / 2)), cos(angle / 2))


def qmul(a, b):
    return (*add(add(mul(a[:3], b[3]), mul(b[:3], a[3])), cross(a, b)), a[3] * b[3] - dot(a[:3], b[:3]))


def inverse(q):
    return (*mul(q[:3], -1), q[3])


def rotate(q, v):
    twice_cross = mul(cross(q[:3], v), 2)
    return add(v, add(mul(twice_cross, q[3]), cross(q[:3], twice_cross)))


def angles(pitch=0, yaw=0, roll=0):
    return qmul(axis_angle((0, 1, 0), yaw),
                qmul(axis_angle((0, 0, 1), roll), axis_angle((1, 0, 0), pitch)))


def aim(bind_direction, direction):
    a, b = unit(bind_direction), unit(direction)
    return unit((*cross(a, b), 1 + dot(a, b)))


SIDES = (("Left", 1), ("Right", -1))
# Cross-sections in ski-local coordinates. The lift-to-slope pose uses the
# same sidecut and shovel as the mesh when it solves contact at the crest.
SKI_PROFILE = ((-.91, .025, .020), (-.86, .041, .014), (-.51, .040, .010),
               (0, .036, .012), (.48, .042, .010), (.77, .048, .014),
               (.88, .046, .037), (.97, .033, .091), (1.01, .008, .119))
# The body proportions vary in mesh girth. Keeping these anchors shared preserves boot,
# ski, arm and lift contact when switching bodies or detail levels.
JOINTS = {
    "Root": (None, (0, 0, 0)),
    "Hips": ("Root", (0, .963, 0)),
    "Spine": ("Hips", (0, 1.077, 0)),
    "Chest": ("Spine", (0, 1.271, 0)),
    "Neck": ("Chest", (0, 1.487, 0)),
    "Head": ("Neck", (0, 1.566, 0)),
}
for side, sign in SIDES:
    JOINTS.update({
        side + "UpLeg": ("Hips", (sign * .100, .963, 0)),
        side + "Leg": (side + "UpLeg", (sign * .100, .553, 0)),
        side + "Foot": (side + "Leg", (sign * .100, .143, 0)),
        side + "Arm": ("Chest", (sign * .180, 1.409, 0)),
        side + "ForeArm": (side + "Arm", (sign * .228, 1.121, 0)),
        side + "Hand": (side + "ForeArm", (sign * .256, .864, 0)),
        side + "Pole": (side + "Hand", (sign * .266, .801, .045)),
        # A mounted ski follows its boot through skeletal cross-fades. Walk
        # authors a carried local offset on the same joint.
        side + "Ski": (side + "Foot", (sign * .100, 0, 0)),
    })


@dataclass(frozen=True)
class Clip:
    name: str
    seconds: float
    cycle: bool


CLIPS = (
    Clip("Straight", 1.60, True),
    Clip("Snowplough", 1.60, True),
    Clip("SnowploughLeft", 1.60, True),
    Clip("SnowploughRight", 1.60, True),
    Clip("ParallelLeft", 1.60, True),
    Clip("ParallelRight", 1.60, True),
    Clip("CarveLeft", 1.60, True),
    Clip("CarveRight", 1.60, True),
    Clip("Fall", .90, False),
    Clip("GetUp", 2.10, False),
    Clip("Queue", 3.20, True),
    Clip("Chair", 2.40, True),
    Clip("TBar", 2.00, True),
    Clip("Walk", 1.20, True),
    # At the lifts (#2175). The game holds a phase of these instead of playing them
    # freely, so each part begins and ends in a pose another clip also has.
    # The crowd's middle distance keeps nine samples a clip: a pose that must be
    # exact lies on an eighth.
    Clip("Shuffle", .80, True),
    Clip("Wait", 6.00, True),
    Clip("BoardBar", 2.00, False),
    Clip("BoardChair", 2.00, False),
    Clip("Attendant", 6.00, True),
)


@dataclass(frozen=True)
class Style:
    height: float
    pitch: float = .04
    lean: float = 0
    stance: float = .135
    wedge: float = 0
    ski_edge: float = 0
    hand_forward: float = .24
    hand_height: float = 1.05
    walk: float = 0
    carry: float = 0
    fall: float = 0
    recovery: float = 0
    chair: float = 0
    tbar: float = 0
    look: float = 0  # the head turned towards +X, radians
    twist: float = 0  # the shoulders with it
    slide: float = 0  # the left ski ahead of the right, metres
    lift_left: float = 0
    lift_right: float = 0
    left_x: float = 0  # each glove away from where the pose puts it
    left_y: float = 0
    left_z: float = 0
    right_x: float = 0
    right_y: float = 0
    right_z: float = 0
    planted: float = 0  # in boots, with skis and poles stuck in the snow beside

    def blend(self, other, weight):
        return Style(**{key: mix(value, getattr(other, key), weight) for key, value in vars(self).items()})


def pulse(x, start, rise, fall, end):
    """0 outside start..end, 1 between rise and fall, eased."""
    return ease((x - start) / (rise - start)) * (1 - ease((x - fall) / (end - fall)))


# Where Wait and Attendant go from their first part to their second. The board
# clips are ready for the carrier here and on it at their end.
HALF = .5


def lift_style(name, phase):
    """Poses at the lifts. Phase 0 is the pose Queue starts with."""
    still = Style(.935, hand_forward=.13, hand_height=1.00)
    if name == "Shuffle":
        # One ski slides ahead, then the other. Neither leaves the snow.
        wave = sin(tau * phase)
        bend = .5 - .5 * cos(2 * tau * phase)
        return still.blend(Style(.905, .14, hand_forward=.21, hand_height=.99), bend).blend(
            Style(.935, hand_forward=.13, hand_height=1.00, slide=.30 if wave > 0 else -.30), abs(wave) * .5)
    if name == "Wait":
        if phase < HALF:
            # Looks along the queue, then up the line.
            look = .95 * pulse(phase, .02, .11, .19, .28) - .70 * pulse(phase, .26, .34, .41, .49)
            return Style(.935, .04 + .02 * abs(look), hand_forward=.13, hand_height=1.00, look=look, twist=.28 * look)
        # Leans on the poles, then stamps the snow off.
        lean = pulse(phase, .51, .59, .71, .79)
        left = pulse(phase, .79, .825, .84, .875)
        right = pulse(phase, .87, .905, .92, .955)
        return Style(.935 - .035 * lean, .04 + .26 * lean, .03 * (right - left), hand_forward=.13 + .23 * lean,
                     hand_height=1.00 - .02 * lean, lift_left=.09 * left, lift_right=.09 * right)
    if name == "BoardBar":
        # Knees soft, looking back past the inside shoulder, a glove back for the stem.
        ready = Style(.865, .20, stance=.140, hand_forward=.20, hand_height=1.02, look=1.05, twist=.40,
                      left_x=.06, left_y=-.04, left_z=-.30)
        if phase < HALF:
            return still.blend(ready, ease(phase / .375))
        return ready.blend(clip_style("TBar", 0), ease((phase - HALF) / HALF))
    if name == "BoardChair":
        # Bent at the knees, a glove back to catch the seat's edge.
        ready = Style(.825, .26, stance=.130, hand_forward=.18, hand_height=.98, look=.95, twist=.34,
                      left_x=.05, left_y=-.10, left_z=-.34)
        if phase < HALF:
            return still.blend(ready, ease(phase / .375))
        return ready.blend(clip_style("Chair", 0), ease((phase - HALF) / HALF))
    if name == "Attendant":
        stand = Style(.905, .03, stance=.150, hand_forward=.12, hand_height=.98, planted=1)
        if phase < HALF:
            # Watches the bars come in, then the queue.
            look = .85 * pulse(phase, .03, .11, .22, .30) - .60 * pulse(phase, .30, .36, .43, .49)
            return stand.blend(Style(.905, .03, stance=.150, hand_forward=.12, hand_height=.98, planted=1,
                                     look=look, twist=.25 * look), 1)
        # Reaches up to the carrier from its left, draws it down and in, lets go.
        reach = Style(.915, .02, .05, stance=.170, hand_forward=.16, hand_height=1.02, planted=1, look=.80, twist=.35,
                      left_x=.14, left_y=.62, left_z=.12)
        hand_over = Style(.875, .20, stance=.170, hand_forward=.24, hand_height=1.00, planted=1, look=.10, twist=-.10,
                          left_x=-.12, left_y=-.06, left_z=.20, right_x=.06, right_z=.16)
        return stand.blend(reach, ease((phase - HALF) / .125)).blend(
            hand_over, ease((phase - .65) / .15)).blend(stand, ease((phase - .84) / .15))
    raise ValueError(f"Unknown lift clip {name}")


def clip_style(name, phase):
    wave = sin(tau * phase)
    still = Style(.935 + .008 * wave, hand_forward=.13, hand_height=1.00)
    straight = Style(.812 + .009 * wave, .24, hand_height=.97)
    if name == "Queue":
        return still
    if name == "Walk":
        return Style(.909 + .014 * cos(2 * tau * phase), .12, hand_forward=.15, hand_height=1.10,
                     walk=wave, carry=1)
    if name == "Chair":
        return Style(.595 + .005 * wave, .05, stance=.126, hand_forward=.34, hand_height=.79, chair=1)
    if name == "TBar":
        return Style(.886 + .008 * wave, .11, stance=.145, hand_forward=.26, hand_height=1.00, tbar=1)
    if name == "Fall":
        return straight.blend(Style(.29, .45, .11, .26, hand_forward=.1, hand_height=.66, fall=1), ease(phase))
    if name == "GetUp":
        fallen = clip_style("Fall", 1)
        kneel = Style(.51, .53, .07, .19, hand_forward=.43, hand_height=.55, recovery=1)
        return (fallen.blend(kneel, ease(phase / .52)) if phase < .52
                else kneel.blend(still, ease((phase - .52) / .48)))
    if name in ("Shuffle", "Wait", "BoardBar", "BoardChair", "Attendant"):
        return lift_style(name, phase)
    if name == "Straight":
        return straight
    turn = (1 if name.endswith("Right") else -1) if name.endswith(("Left", "Right")) else 0
    if name.startswith("Snowplough"):
        return Style(.82 + .008 * wave, .22, turn * .045, .265, .218,
                     turn * .055, .27, .99)
    if name.startswith("Parallel"):
        return Style(.806 + .015 * wave, .25, turn * .092, .15, 0,
                     turn * .21, .29, .99)
    if name.startswith("Carve"):
        return Style(.738 + .019 * wave, .30, turn * .168, .17, 0,
                     turn * .39, .31, .93)
    raise ValueError(f"Unknown skier clip {name}")


@dataclass(frozen=True)
class Descent:
    speed: float
    slope: float
    turn_rate: float
    ability: float
    ski_grip: float
    carving_available: bool


def descent_style(inputs, phase):
    """Map a read-only guest sample to a pose. Positive angular velocity bends towards +X."""
    speed = clamp(inputs.speed / 9)
    steepness = clamp(abs(inputs.slope) / .4)
    turn = clamp(abs(inputs.turn_rate) / .19)
    side = "Right" if inputs.turn_rate >= 0 else "Left"
    straight = clip_style("Straight", phase)
    wedge = clip_style("Snowplough", phase).blend(clip_style("Snowplough" + side, phase), turn)
    parallel = straight.blend(clip_style("Parallel" + side, phase), turn)
    carve = clamp((inputs.ability - .7) / .3) * speed * clamp(inputs.ski_grip)
    if inputs.carving_available:
        parallel = parallel.blend(straight.blend(clip_style("Carve" + side, phase), turn), carve)
    style = wedge.blend(parallel, ease((inputs.ability - .32) / .39))
    adjustments = dict(vars(style))
    adjustments["height"] += .036 * (1 - speed)
    adjustments["pitch"] += .12 * steepness
    return Style(**adjustments)


def limb(joints, side, names, base, tip, bend):
    upper, lower, end = [side + name for name in names]
    upper_length = sqrt(dot(sub(JOINTS[lower][1], JOINTS[upper][1]), sub(JOINTS[lower][1], JOINTS[upper][1])))
    lower_length = sqrt(dot(sub(JOINTS[end][1], JOINTS[lower][1]), sub(JOINTS[end][1], JOINTS[lower][1])))
    ray = sub(tip, base)
    reach = sqrt(dot(ray, ray))
    direction = mul(ray, 1 / reach)
    # Keep a soft bend at full reach. Near extension, a millimetre of target
    # movement would otherwise produce a large jump in the hinge angle.
    distance = min(reach, (upper_length + lower_length) * .975)
    tangent = unit(sub(bend, mul(direction, dot(direction, bend))))
    along = (upper_length ** 2 - lower_length ** 2 + distance ** 2) / (2 * distance)
    hinge = add(base, add(mul(direction, along), mul(tangent, sqrt(max(0, upper_length ** 2 - along ** 2)))))
    target = add(base, mul(direction, distance))
    joints[upper] = (base, aim(sub(JOINTS[lower][1], JOINTS[upper][1]), sub(hinge, base)))
    joints[lower] = (hinge, aim(sub(JOINTS[end][1], JOINTS[lower][1]), sub(target, hinge)))
    return target


def skier_pose(style, root=(0, 0, 0), heading=IDENTITY):
    """World joint pose, before export rebases each joint into its parent's space."""
    fall = style.fall
    hips = (style.lean + .22 * fall, style.height, -.20 * fall - .20 * style.chair)
    hips_rot = angles(style.pitch * .28, roll=-style.lean * 1.55 - 1.04 * fall)
    chest_rot = angles(style.pitch, yaw=style.lean * -.5 + style.twist, roll=-style.lean * 1.32 - 1.26 * fall)
    spine = add(hips, rotate(hips_rot, (0, .114, 0)))
    chest = add(spine, rotate(chest_rot, (0, .194, 0)))
    neck = add(chest, rotate(chest_rot, (0, .216, 0)))
    head = add(neck, rotate(chest_rot, (0, .079, 0)))
    joints = {
        "Root": (root, heading),
        "Hips": (hips, hips_rot),
        "Spine": (spine, chest_rot),
        "Chest": (chest, chest_rot),
        "Neck": (neck, chest_rot),
        "Head": (head, angles(style.pitch * .28, yaw=style.look, roll=-style.lean * .66 - 1.12 * fall)),
    }
    for side, sign in SIDES:
        step = sign * style.walk
        lifted = style.lift_left if sign > 0 else style.lift_right
        ankle = (sign * style.stance + .28 * fall, .143 + .115 * max(step, 0) + .11 * fall + lifted - .030 * style.planted,
                 .11 + .13 * sign * style.lean + .21 * step + .43 * style.chair + .34 * fall + .5 * sign * style.slide)
        hip = add(hips, rotate(hips_rot, (sign * .1, 0, 0)))
        knee_bend = (sign * .30, .95 * fall + .35 * style.recovery, 1)
        foot = limb(joints, side, ("UpLeg", "Leg", "Foot"), hip, ankle, knee_bend)
        foot_rot = angles(-.13 * step + style.chair * .09 + .24 * fall,
                          -sign * style.wedge + .14 * fall, -style.ski_edge - .38 * fall)
        joints[side + "Foot"] = (foot, foot_rot)
        ski = add(foot, rotate(foot_rot, (0, -.143, 0)))
        # A ski rolls around its downhill edge, with the opposite edge clear of the snow.
        ski = add(ski, (0, .041 * abs(sin(style.ski_edge)), 0))
        shoulder = add(chest, rotate(chest_rot, (sign * .180, .138, 0)))
        # A solo T-bar rider sits off-centre on the spreader. One glove is
        # beside its stem while the outside hand keeps the poles clear.
        bar_hand_x = .275 if sign > 0 else -.172
        bar_hand_z = .026 if sign > 0 else style.hand_forward
        moved = ((style.left_x, style.left_y, style.left_z) if sign > 0
                 else (style.right_x, style.right_y, style.right_z))
        hand = limb(joints, side, ("Arm", "ForeArm", "Hand"), shoulder,
                    (mix(sign * .288, bar_hand_x, style.tbar) + .16 * fall + moved[0], style.hand_height + moved[1],
                     mix(style.hand_forward, bar_hand_z, style.tbar) - .105 * step - .3 * sign * style.slide + moved[2]),
                    (sign, 0, -.18))
        hand_rot = angles(-.15 - .39 * style.chair + .25 * step, .15 * sign)
        joints[side + "Hand"] = (hand, hand_rot)
        pole = add(hand, rotate(hand_rot, (sign * .010, -.063, .045)))
        joints[side + "Pole"] = (pole, angles(.13 - .44 * style.chair + .20 * step,
                                              roll=sign * (.20 + .36 * fall)))
        carried = add(hand, (sign * .062, -.055, .032))
        ski = tuple(mix(p, q, style.carry) for p, q in zip(ski, carried))
        ski_rot = angles(-1.39 * style.carry - .13 * step + style.chair * .09 + .24 * fall,
                         -sign * style.wedge + .14 * fall, -style.ski_edge - .38 * fall)
        joints[side + "Ski"] = (ski, ski_rot)
        if style.planted:
            # Stuck in the snow behind the left shoulder: tips up, poles beside them.
            joints[side + "Ski"] = ((.72 + .055 * sign, .84, -.42), angles(-1.5708, roll=.035 * sign))
            joints[side + "Pole"] = ((.72 + .20 * sign, .88, -.44), angles(.51 + .04 * sign, roll=.04 * sign))
    for name in JOINTS:
        if name != "Root":
            position, rotation = joints[name]
            joints[name] = add(root, rotate(heading, position)), qmul(heading, rotation)
    return joints


# The centreline is authored in metres. Only the fixture advances its clock.
# The character samples the path analytically, including curvature, with no integration drift.
SLOPE = .18
RUN_START = 9.0
RUN_END = 17.0
PREVIEW_SECONDS = 23.0


def snow_height(z):
    return -abs(z) * SLOPE


def descent_path(elapsed):
    # Accelerate onto the track over the same second in which steering fades in.
    # The closed form and its first derivative join the constant-speed section.
    ramp = min(elapsed, 1)
    progress = ramp ** 3 - .5 * ramp ** 4 + max(elapsed - 1, 0)
    progress_rate = ramp * ramp * (3 - 2 * ramp)
    z = 5.0 * progress
    frequency = .86
    amplitude = 2.8
    x = amplitude * (1 - cos(frequency * progress)) * .5
    dx = amplitude * frequency * sin(frequency * progress) * .5
    ddx = amplitude * frequency ** 2 * cos(frequency * progress) * .5
    return (x, -z * SLOPE, z), atan2(dx, 5), hypot(dx, 5) * progress_rate, 5 * ddx / (25 + dx * dx) * progress_rate


def slope_heading(yaw, pitch=atan(SLOPE)):
    # Rotate yaw in the tangent plane, preserving both ski edges at the surface
    # when the skier is upright. The adjusted yaw keeps the tip on the path heading.
    return qmul(angles(pitch), angles(yaw=atan2(sin(yaw) * cos(pitch), cos(yaw))))


def crest_pitch(z):
    # A ski bridges both faces near the crest. Ease across its length so the
    # downhill tangent takes over after the tails leave the approach.
    return mix(-atan(SLOPE), atan(SLOPE), ease((z + 1.1) / 2.2))


def crest_crossing_height(first, second):
    _, y, z = first
    _, next_y, next_z = second
    if z * next_z < 0:
        return mix(y, next_y, -z / (next_z - z))
    return float("inf")


def crest_contact(position, heading, style):
    weight = 1 - ease((abs(position[2]) - 1.2) / .7)
    if weight == 0:
        return position
    pose = skier_pose(style, position, heading)
    clearance = float("inf")
    for side, _ in SIDES:
        origin, orientation = pose[side + "Ski"]
        previous = ()
        for z, width, height in SKI_PROFILE:
            # Bound the wood sole, painted tip and steel edge with two rails.
            # An affine snow face needs only the endpoints. Where the snow
            # bends, also sample the section and strip edges at the ridge.
            station = tuple(add(origin, rotate(orientation, (x, height - .010, z)))
                            for x in (-width - .002, width + .002))
            for _, world_y, world_z in station:
                clearance = min(clearance, world_y - snow_height(world_z))
            clearance = min(clearance, crest_crossing_height(*station))
            for first in previous:
                for second in station:
                    clearance = min(clearance, crest_crossing_height(first, second))
            previous = station
    return add(position, (0, weight * max(0, .002 - clearance), 0))


def preview_sample(seconds, ability=.54, carving_available=False):
    """Queue on skis, take a carrier, descend, fall and stand up."""
    # Before release the chair carries the skier above the slope. The T-bar uses
    # the exact same progression at snow level with the free end behind the hips.
    chair = ability > .3
    ride = "Chair" if chair else "TBar"
    if seconds < RUN_START:
        board = ease((seconds - 3.2) / .95)
        dismount = ease((seconds - 7.45) / 1.55)
        style = clip_style("Queue", seconds / 3.2)
        style = style.blend(clip_style(ride, seconds / 2.4), board)
        style = style.blend(preview_sample(RUN_START, ability, carving_available)[2], dismount)
        z = mix(-5.7, 0, ease((seconds - 3.2) / 5.8))
        elevation = (.78 if chair else 0) * board * (1 - dismount)
        uphill_pitch = -atan(SLOPE) * (1 - board if chair else 1)
        pitch = mix(uphill_pitch, crest_pitch(z), dismount)
        heading = slope_heading(0, pitch)
        position = crest_contact((0, snow_height(z) + elevation, z), heading, style)
        return position, heading, style
    time_down = min(seconds, RUN_END) - RUN_START
    position, yaw, speed, rate = descent_path(time_down)
    if seconds < RUN_END:
        # The signed turn input is zero at release and gains weight as the track bends.
        style = descent_style(Descent(speed, atan(SLOPE), rate,
                                     ability, .87, carving_available), time_down * .71)
        heading = slope_heading(yaw, crest_pitch(position[2]))
        return crest_contact(position, heading, style), heading, style
    after_run = seconds - RUN_END
    slide = 1.7 * (1 - (1 - clamp(after_run / .72)) ** 2)
    position = add(position, (sin(yaw) * slide, -cos(yaw) * slide * SLOPE, cos(yaw) * slide))
    final_descent = descent_style(Descent(speed, atan(SLOPE), rate, ability, .87, carving_available),
                                  time_down * .71)
    if after_run < .90:
        style = final_descent.blend(clip_style("Fall", 1), ease(after_run / .90))
    elif after_run < 2.10:
        style = clip_style("Fall", 1)
    else:
        style = clip_style("GetUp", clamp((after_run - 2.10) / 2.10))
    return position, slope_heading(yaw), style
