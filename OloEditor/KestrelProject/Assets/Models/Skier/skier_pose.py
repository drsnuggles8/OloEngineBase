"""The people's rig and the solver that turns a described posture into 22 joints.

Metres, seconds, +Y up, +Z forward, +X to the person's own left. The snow is the
plane y = 0 under the root. A `Style` says where the pelvis, trunk, head, feet
and gloves are; `skier_pose` puts the legs, arms, skis and poles there.
"""

from dataclasses import dataclass, field, replace
from math import atan2, cos, exp, log, sin, sqrt, tau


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


def length(v):
    return sqrt(dot(v, v))


def unit(v):
    return mul(v, 1 / length(v))


def clamp(x, low=0.0, high=1.0):
    return max(low, min(x, high))


def mix(a, b, weight):
    return a + (b - a) * weight


def mix3(a, b, weight):
    return tuple(mix(x, y, weight) for x, y in zip(a, b))


def ease(x):
    x = clamp(x)
    return x * x * (3 - 2 * x)


def soft_max(a, b, width=.04):
    """The larger of the two, rounded off over `width` where they meet."""
    high, low = max(a, b), min(a, b)
    return high + width * log(1 + exp((low - high) / width))


# ── Rotations: unit quaternions (x, y, z, w) ─────────────────────────────────

IDENTITY = (0, 0, 0, 1)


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
    """Pitch bows forward, yaw turns towards +X, roll leans the top towards -X."""
    return qmul(axis_angle((0, 1, 0), yaw),
                qmul(axis_angle((0, 0, 1), roll), axis_angle((1, 0, 0), pitch)))


def slerp(a, b, weight):
    along = dot(a, b)
    if along < 0:
        b, along = mul(b, -1), -along
    if along > .9999:
        return unit(tuple(mix(x, y, weight) for x, y in zip(a, b)))
    side = sqrt(1 - along * along)
    angle = atan2(side, along)
    return add(mul(a, sin((1 - weight) * angle) / side), mul(b, sin(weight * angle) / side))


def frame_turn(along, across, to_along, to_across):
    """The rotation taking one pair of directions to another. The first pair meets
    exactly, the second as nearly as the first allows."""
    def frame(first, second):
        x = unit(first)
        y = unit(sub(second, mul(x, dot(x, second))))
        return x, y, cross(x, y)

    a, b = frame(along, across), frame(to_along, to_across)
    m = [[sum(b[k][row] * a[k][column] for k in range(3)) for column in range(3)] for row in range(3)]
    trace = m[0][0] + m[1][1] + m[2][2]
    if trace > 0:
        s = 2 * sqrt(1 + trace)
        q = ((m[2][1] - m[1][2]) / s, (m[0][2] - m[2][0]) / s, (m[1][0] - m[0][1]) / s, s / 4)
    else:
        i = max(range(3), key=lambda axis: m[axis][axis])
        j, k = (i + 1) % 3, (i + 2) % 3
        s = 2 * sqrt(1 + m[i][i] - m[j][j] - m[k][k])
        q = [0, 0, 0, (m[k][j] - m[j][k]) / s]
        q[i], q[j], q[k] = s / 4, (m[j][i] + m[i][j]) / s, (m[k][i] + m[i][k]) / s
    return unit(tuple(q))


# ── The rig ──────────────────────────────────────────────────────────────────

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

# The closed hand holds the pole, and the pole never turns against it: the pole
# joint has the hand's rotation. This is the shaft in the bind pose from its point
# to its top. It stands square to the line from the wrist to the grip, as in a fist.
POLE_SHAFT = (0, .581, .814)
POLE_LENGTH = 1.010  # from the grip's joint to the point
GRIP = sub(JOINTS["LeftPole"][1], JOINTS["LeftHand"][1])

ANKLE = .143     # above the sole
SOLE_HEEL = .070  # the boot's sole behind the ankle and ahead of it
SOLE_TOE = .170
BINDING = .125   # where the toe iron holds the boot: the heel lifts about it
SKI_EDGE = .041


# ── A posture ────────────────────────────────────────────────────────────────

class Blendable:
    MIRRORED = ()

    def blend(self, other, weight):
        return type(self)(**{key: value.blend(getattr(other, key), weight) if isinstance(value, Blendable)
                             else mix(value, getattr(other, key), weight) for key, value in vars(self).items()})

    def mirror(self):
        return type(self)(**{key: -value if key in self.MIRRORED else value for key, value in vars(self).items()})

    def but(self, **changes):
        return replace(self, **changes)


@dataclass(frozen=True)
class Leg(Blendable):
    """Where a boot is. Turns are the ski's while one is on it."""
    x: float = .10
    y: float = 0       # the lowest point of the sole or ski above the snow
    z: float = 0
    yaw: float = 0     # the toes towards +X
    edge: float = 0    # the +X edge pressed into the snow
    tip: float = 0     # the toes up
    heel: float = 0    # the heel lifted out of the binding, the ski flat
    knee: float = 0    # the knee towards +X, away from the toes' direction

    MIRRORED = ("x", "yaw", "edge", "knee")


@dataclass(frozen=True)
class Arm(Blendable):
    """Where a glove is and where its pole points.

    x, y, z are from the middle of the shoulders and go most of the way with the
    chest. `hold` fixes the glove at hx, hy, hz over the snow instead, `plant` puts
    the pole's point on the snow at tx, tz and moves the glove onto the pole."""
    x: float = .30
    y: float = -.42
    z: float = .27
    px: float = .16    # from the grip to the pole's point
    py: float = -.72
    pz: float = -.66
    elbow: float = 0   # raised out to the side; below 0 hanging under the hand, as when it goes to the mouth
    tx: float = .33
    tz: float = .16
    ty: float = 0      # and this far over it while the pole is set further on
    plant: float = 0
    hx: float = 0
    hy: float = 0
    hz: float = 0
    hold: float = 0
    close: float = 0   # 1 keeps the elbow by the ribs, as when nobody holds the arm up
    back: float = 0    # 1 bends it straight back, beside somebody whose arm is there too
    slack: float = 0   # an empty hand: it goes on from the forearm, its pole aside
    long: float = POLE_LENGTH  # what the hand holds, from the grip to its point: kept out of the snow

    MIRRORED = ("x", "px", "tx", "hx")

    def heading_for(self, other):
        """A glove that is not held or planted yet goes straight to where the other one will be."""
        arm = self
        if not arm.hold and other.hold:
            arm = replace(arm, hx=other.hx, hy=other.hy, hz=other.hz)
        if not arm.plant and other.plant:
            arm = replace(arm, tx=other.tx, tz=other.tz)
        return arm

    def blend(self, other, weight):
        return super(Arm, self.heading_for(other)).blend(other.heading_for(self), weight)


@dataclass(frozen=True)
class Style(Blendable):
    height: float = .935   # the pelvis
    x: float = 0
    z: float = 0
    hip_pitch: float = 0
    hip_yaw: float = 0
    hip_roll: float = 0
    pitch: float = 0       # the chest
    yaw: float = 0
    roll: float = 0
    nod: float = 0         # the head, against the horizon and not against the chest
    look: float = 0
    tilt: float = 0
    shrug: float = 0       # the shoulders up, metres
    left: Leg = field(default_factory=Leg)
    right: Leg = field(default_factory=lambda: Leg().mirror())
    left_arm: Arm = field(default_factory=Arm)
    right_arm: Arm = field(default_factory=lambda: Arm().mirror())
    boots: float = 0       # no skis on the boots: they roll from heel to toe
    # Skis that are not on the boots (boots = 1). Each of these takes them over from the one before it.
    carry: float = 0       # over the right shoulder
    under: float = 0       # under the right arm
    low: float = 0         # in the right hand beside the hip, the tips ahead and up, the tails trailing
    racked: float = 0      # on end against the back of a coach, half of them above its roof's edge
    raised: float = 0      # and this far off it, metres up
    tied: float = 0        # the poles lie along the skis, wherever those are
    buried: float = 0      # skis and poles far below the ground: this person has none with them
    upright: float = 0     # on end before the right hip, the tails just off the snow
    apart: float = 0       # on end, one before either hand
    laid: float = 0        # flat on the snow, one beside either boot
    both: float = 0        # both poles in the left hand
    stuck: float = 0       # both poles in the snow by the left hand
    planted: float = 0     # skis and poles stuck in the snow beside
    stowed: float = 0      # skis and poles lie on a rescue sled, one of each along either side of whoever is on it
    towed: float = 0       # the poles lie on the sled this person pulls, behind them
    turn: float = 0        # the whole person against the way they travel: skis across the hill
    over: float = 0        # the whole person head over heels, forwards, about a point `middle` above the snow
    middle: float = .45
    lost: float = 0        # the right ski is off the boot and lies or runs here
    lost_x: float = 0
    lost_y: float = 0
    lost_z: float = 0
    lost_yaw: float = 0
    lost_tip: float = 0

    MIRRORED = ("x", "hip_yaw", "hip_roll", "yaw", "roll", "look", "tilt", "turn")  # a lost ski is always the right one

    def mirror(self):
        swapped = super().mirror()
        return replace(swapped, left=self.right.mirror(), right=self.left.mirror(),
                       left_arm=self.right_arm.mirror(), right_arm=self.left_arm.mirror())

    def add(self, **offsets):
        """The same posture with some of its numbers moved: add(height=-.1, left_z=.2, right_arm_y=.1)."""
        changes = {}
        for key, value in offsets.items():
            for part in ("left_arm", "right_arm", "left", "right"):
                if key.startswith(part + "_") and not hasattr(self, key):
                    limb = changes.get(part, getattr(self, part))
                    name = key[len(part) + 1:]
                    changes[part] = replace(limb, **{name: getattr(limb, name) + value})
                    break
            else:
                changes[key] = changes.get(key, getattr(self, key)) + value
        return replace(self, **changes)


# ── The solver ───────────────────────────────────────────────────────────────

def limb(joints, side, names, base, target, bend, bind_bend, straight=.985):
    """Two bones from `base` to `target`, the middle joint towards `bend`. Both bones
    turn with the bend, so a kneecap or an elbow stays on its own side of the limb."""
    upper, lower, end = [side + name for name in names]
    upper_bone = sub(JOINTS[lower][1], JOINTS[upper][1])
    lower_bone = sub(JOINTS[end][1], JOINTS[lower][1])
    upper_length, lower_length = length(upper_bone), length(lower_bone)
    ray = sub(target, base)
    reach = length(ray)
    direction = mul(ray, 1 / reach)
    # Keep a soft bend at full reach. Near extension, a millimetre of target
    # movement would otherwise produce a large jump in the hinge angle.
    distance = min(reach, (upper_length + lower_length) * straight)
    tangent = unit(sub(bend, mul(direction, dot(direction, bend))))
    along = (upper_length ** 2 - lower_length ** 2 + distance ** 2) / (2 * distance)
    hinge = add(base, add(mul(direction, along), mul(tangent, sqrt(max(0, upper_length ** 2 - along ** 2)))))
    reached = add(base, mul(direction, distance))
    joints[upper] = (base, frame_turn(upper_bone, bind_bend, sub(hinge, base), tangent))
    joints[lower] = (hinge, frame_turn(lower_bone, bind_bend, sub(reached, hinge), tangent))
    return reached


def solve_leg(joints, style, side, sign, hips, hips_rot):
    leg = style.left if sign > 0 else style.right
    boots = style.boots
    ski_rot = angles(-leg.tip, leg.yaw, -leg.edge)
    # A ski rolls around its downhill edge, with the opposite edge clear of the
    # snow, and tips about its end. A boot does so about its own heel and toe.
    tail = mix(-SKI_PROFILE[0][0], SOLE_HEEL, boots) if leg.tip > 0 else mix(SKI_PROFILE[6][0], SOLE_TOE, boots)
    lift = leg.y + SKI_EDGE * abs(sin(leg.edge)) + tail * abs(sin(leg.tip)) * cos(leg.edge)
    lift += boots * (SOLE_TOE - BINDING) * abs(sin(leg.heel))  # the toes under the ball of a rolling foot
    ski = (leg.x, lift, leg.z)
    # The heel comes up about the toe iron while the ski stays flat; without a ski
    # the foot rolls over the ball.
    pivot = (0, .050 * (1 - boots), BINDING)
    heel = axis_angle((1, 0, 0), leg.heel)
    ankle = add(ski, rotate(ski_rot, add(pivot, rotate(heel, sub((0, ANKLE, 0), pivot)))))
    hip = add(hips, rotate(hips_rot, (sign * .1, 0, 0)))
    knee = rotate(axis_angle((0, 1, 0), leg.yaw), (leg.knee + sign * .10, 0, 1))
    # A raised knee points up as well as forwards: straight ahead is along a level thigh.
    knee = add(knee, (0, .55 * clamp((hip[1] - ankle[1] - .75) / -.35), 0))
    # Face down, or on the back with the legs in the air, it bends about the hips' own axis: forwards of the
    # leg, wherever the leg points. The way the pelvis faces would turn the knee over as the leg passes it.
    across = rotate(hips_rot, (1, 0, 0))
    hinged = add(cross(unit(sub(ankle, hip)), across), mul(across, leg.knee + sign * .10))
    knee = mix3(knee, hinged, max(ease((style.hip_pitch - .6) / .5), ease((-style.hip_pitch - .35) / .35), ease(style.over / .3)))
    foot = limb(joints, side, ("UpLeg", "Leg", "Foot"), hip, ankle, knee, (0, 0, 1), mix(.985, .994, boots))  # who walks stands on a nearly straight leg
    foot_rot = qmul(ski_rot, heel)
    joints[side + "Foot"] = (foot, foot_rot)
    drift = sub(foot, ankle)
    on_boot = add(foot, rotate(foot_rot, (0, -ANKLE, 0)))
    joints[side + "Ski"] = (mix3(add(ski, drift), on_boot, boots), slerp(ski_rot, foot_rot, boots))


def solve_arm(joints, style, side, sign, chest, chest_rot):
    arm = style.left_arm if sign > 0 else style.right_arm
    shoulder = add(chest, rotate(chest_rot, (sign * .180, .138 + style.shrug, 0)))
    middle = add(chest, rotate(chest_rot, (0, .138, 0)))
    glove = add(middle, rotate(slerp(IDENTITY, chest_rot, .7), (arm.x, arm.y, arm.z)))
    glove = mix3(glove, (arm.hx, arm.hy, arm.hz), arm.hold)
    # From the grip to the point. A planted pole stands on its point; any other
    # stays on top of the snow.
    pole = unit((arm.px, arm.py, arm.pz))
    point = (arm.tx, .004 + arm.ty, arm.tz)
    if arm.plant:
        planted = unit(sub(point, glove))
        pole = unit(mix3(pole, planted, arm.plant))
        glove = add(glove, mul(sub(sub(point, mul(planted, POLE_LENGTH)), glove), arm.plant))
    # A pole swinging through upright is lifted over the snow by the hand; one that
    # trails is only turned further back.
    loose = 1 - arm.plant
    clear = mix(.05, .004, arm.plant)
    upright = ease((-pole[1] - .74) / .18)
    glove = add(glove, (0, upright * (soft_max(0, clear - glove[1] - arm.long * pole[1], .001 + .014 * loose) - .0007 * arm.plant), 0))
    flat = sqrt(pole[0] ** 2 + pole[2] ** 2)
    if loose and flat > 1e-4:
        lowest = -max(glove[1] - clear, .02) / arm.long
        level = max(pole[1], lowest)
        level += loose * (soft_max(pole[1], lowest, .025) - level)
        level = clamp(mix(pole[1], level, 1 - upright), -.999, .999)
        scale = sqrt(1 - level * level) / flat
        pole = (pole[0] * scale, level, pole[2] * scale)
    line = (sign * GRIP[0], GRIP[1], GRIP[2])
    # An elbow hangs behind the arm and a little out.
    up, down = max(arm.elbow, 0), clamp(-arm.elbow)
    bend = mix3((sign * (.55 + .9 * up - .47 * arm.close), -.32 + .45 * up - .25 * arm.close, -.80), (sign * .45, -1, -.05), down)
    bend = rotate(slerp(IDENTITY, chest_rot, .7), bend)
    # An arm stretched back that way has its elbow up and out instead.
    behind = ease((dot(unit(sub(glove, shoulder)), unit(bend)) - .55) / .35)
    bend = mix3(unit(bend), (sign * .70, .70, -.10), behind)
    bend = mix3(bend, (sign * -.12, -.2, -1), arm.back)
    # The glove's place is the grip. The wrist is found once, from the forearm that
    # would reach that far, so a small move of the glove never turns the hand over.
    trial = {}
    limb(trial, side, ("Arm", "ForeArm", "Hand"), shoulder, sub(glove, mul(unit(sub(glove, shoulder)), .06)), bend, (0, 0, -1))
    elbow, forearm_rot = trial[side + "ForeArm"]
    forearm = unit(sub(glove, elbow))
    # The knuckles go on along the forearm. With the arm stretched along the pole it
    # no longer says where that is: then they are ahead and down.
    along = sub(forearm, mul(pole, dot(forearm, pole)))
    held = frame_turn(POLE_SHAFT, line, mul(pole, -1), add(along, mul((0, -.5, .87), .7 * ease((.70 - length(along)) / .40))))
    hand_rot = slerp(held, forearm_rot, arm.slack)
    wrist = sub(glove, rotate(hand_rot, line))
    reached = limb(joints, side, ("Arm", "ForeArm", "Hand"), shoulder, wrist, bend, (0, 0, -1))
    # The forearm turns half of the way with the hand.
    elbow, forearm_rot = joints[side + "ForeArm"]
    bone = unit(sub(JOINTS[side + "Hand"][1], JOINTS[side + "ForeArm"][1]))
    twist = qmul(inverse(forearm_rot), hand_rot)
    about = dot(twist[:3], bone)
    turn = 2 * atan2(about, twist[3])
    turn = (turn + tau / 2) % tau - tau / 2
    turn *= .5 * (1 - ease((abs(turn) - 1.6) / (tau / 2 - 1.6)))
    joints[side + "ForeArm"] = (elbow, qmul(forearm_rot, axis_angle(bone, turn)))
    joints[side + "Hand"] = (reached, hand_rot)
    joints[side + "Pole"] = (add(reached, rotate(hand_rot, line)), hand_rot)


SOFT_SNOW = .08  # how far a tip digs in
LAID = .340  # a ski on the snow beside its boot, from the middle
TOWED = .340, .335, -2.42  # where: outside those of whoever is on it, from the feet of who pulls to the grips
STOWED = .300  # skis and poles strapped to the sides of a rescue sled, from its middle
RACKED = (-.060, 2.060, .500)  # the bindings of a pair that stands against a coach's back, .62 m ahead of who takes it down
BURIED = 6.0  # metres
UPRIGHT = (-.300, .975, .330)  # skis on end: where the bindings are, for the hand that holds them


def stuck_grip(sign):
    """The grip of a pole that stands in the snow in front of the left hand."""
    return .500 + .060 * sign, .905, .330 + .030 * sign


def stuck_turn(sign):
    return frame_turn(POLE_SHAFT, (1, 0, 0), unit((-.04 * sign, 1, .05)), (1, 0, 0))


TRAIL = .80  # radians the skis slant in a hanging hand, tips up
HELD_AT = .17  # metres ahead of their middle where that hand has them: at the toe irons


def carry_skis(joints, style, chest, chest_rot):
    """Skis in the hands, base to base, or laid down for the boots."""
    # On the shoulder's outer half: straight ahead beside the face, and no nearer to the neck behind it.
    over = add(chest, rotate(chest_rot, (-.212, .246, -.02)))
    on_edge = axis_angle((0, 0, 1), 1.50)  # first, or their dip would become a turn towards the face
    over_rot = qmul(slerp(IDENTITY, chest_rot, .6), qmul(angles(.16, -.035), on_edge))
    # They hang in the fist, wherever the arm has it.
    low_rot = qmul(slerp(IDENTITY, chest_rot, .5), angles(-TRAIL, .03))
    low = add(joints["RightPole"][0], rotate(low_rot, (0, 0, -HELD_AT)))
    beside = add(chest, rotate(chest_rot, (-.232, -.175, .060)))
    beside_rot = qmul(slerp(IDENTITY, chest_rot, .5), qmul(angles(.04, -.03), on_edge))
    sway = (style.x, 0, 0)
    for side, sign in SIDES:
        turned = IDENTITY if sign > 0 else axis_angle((0, 0, 1), tau / 2)
        end_up = qmul(angles(-tau / 4), axis_angle((0, 0, 1), sign * tau / 4))
        places = ((style.carry, add(over, rotate(over_rot, (.012 * sign, 0, -.30))), qmul(over_rot, turned)),
                  (style.under, add(beside, rotate(beside_rot, (0, .012 * sign, -.06))), qmul(beside_rot, turned)),
                  (style.low, low, qmul(low_rot, turned)),
                  (style.upright, add(add(UPRIGHT, sway), (.014 * sign, 0, 0)), end_up),
                  (style.apart, (LAID * sign, .905, .560), angles(-tau / 4)),
                  (style.laid, (LAID * sign, 0, 0), IDENTITY),
                  (style.racked, add(RACKED, (.014 * sign, style.raised, 0)), end_up))
        position, rotation = joints[side + "Ski"]
        for weight, at, turn in places:
            position, rotation = mix3(position, at, weight), slerp(rotation, turn, weight)
        # Let down from standing to lying they turn about the end that is on the snow, not about the middle.
        ends = [add(position, rotate(rotation, (0, 0, z)))[1] for z in (SKI_PROFILE[0][0], SKI_PROFILE[-1][0])]
        lift = max(0, -min(ends)) * max(style.apart, style.laid)
        joints[side + "Ski"] = add(position, (0, lift, 0)), rotation
    if style.tied:
        middle = mul(add(joints["LeftSki"][0], joints["RightSki"][0]), .5)
        along = rotate(joints["LeftSki"][1], (0, 0, 1))
        beside = rotate(joints["LeftSki"][1], (1, 0, 0))
        for side, sign in SIDES:
            position, rotation = joints[side + "Pole"]
            grip = add(middle, add(mul(along, .36 + .03 * sign), mul(beside, .062)))
            joints[side + "Pole"] = mix3(position, grip, style.tied), slerp(rotation, frame_turn(POLE_SHAFT, (1, 0, 0), along, (1, 0, 0)), style.tied)


def skier_pose(style, root=(0, 0, 0), heading=IDENTITY):
    """World joint pose, before export rebases each joint into its parent's space."""
    hips = (style.x, style.height, style.z)
    hips_rot = angles(style.hip_pitch, style.hip_yaw, style.hip_roll)
    chest_rot = angles(style.pitch, style.yaw, style.roll)
    spine_rot = slerp(hips_rot, chest_rot, .5)
    spine = add(hips, rotate(hips_rot, (0, .114, 0)))
    chest = add(spine, rotate(spine_rot, (0, .194, 0)))
    head_rot = angles(style.nod, style.look, style.tilt)
    neck_rot = slerp(chest_rot, head_rot, .5)
    neck = add(chest, rotate(chest_rot, (0, .216, 0)))
    joints = {
        "Root": (root, heading),
        "Hips": (hips, hips_rot),
        "Spine": (spine, spine_rot),
        "Chest": (chest, chest_rot),
        "Neck": (neck, neck_rot),
        "Head": (add(neck, rotate(neck_rot, (0, .079, 0))), head_rot),
    }
    for side, sign in SIDES:
        solve_leg(joints, style, side, sign, hips, hips_rot)
        solve_arm(joints, style, side, sign, chest, chest_rot)
        if style.planted:
            # Stuck in the snow behind the left shoulder: tips up, poles beside them.
            joints[side + "Ski"] = ((.72 + .055 * sign, .84, -.42), angles(-1.5708, roll=.035 * sign))
            top = unit((.05 * sign, 1, -.06))
            joints[side + "Pole"] = (add((.72 + .20 * sign, -.10, -.44), mul(top, POLE_LENGTH)),
                                     frame_turn(POLE_SHAFT, (1, 0, 0), top, (1, 0, 0)))
    if style.over:
        somersault = axis_angle((1, 0, 0), style.over)
        for name in JOINTS:
            if name != "Root":
                position, rotation = joints[name]
                joints[name] = add(rotate(somersault, sub(position, (0, style.middle, 0))), (0, style.middle, 0)), qmul(somersault, rotation)
        # The tips dig in a hand's breadth, and then the body is thrown over them.
        ends = [add(joints[side + "Ski"][0], rotate(joints[side + "Ski"][1], (0, 0, z))) for side in ("Left", "Right") for z in (SKI_PROFILE[0][0], SKI_PROFILE[-1][0])]
        ends += [add(joints[side + "Pole"][0], mul(rotate(joints[side + "Pole"][1], POLE_SHAFT), -POLE_LENGTH)) for side in ("Left", "Right")]
        thrown = ease(style.over / .3) * ease((tau - style.over) / .3) * soft_max(0, -SOFT_SNOW - min(end[1] for end in ends), .04)
        for name in JOINTS:
            if name != "Root":
                joints[name] = add(joints[name][0], (0, thrown, 0)), joints[name][1]
    if style.lost:
        position, rotation = joints["RightSki"]
        joints["RightSki"] = (mix3(position, (style.lost_x, style.lost_y, style.lost_z), style.lost), slerp(rotation, angles(-style.lost_tip, style.lost_yaw), style.lost))
    if style.carry or style.under or style.low or style.upright or style.apart or style.laid or style.racked:
        carry_skis(joints, style, chest, chest_rot)
    if style.stowed:
        for side, sign in SIDES:
            # The ski on its edge, its base against the sled; the pole above it, its point at the feet.
            for joint, at, turned in (("Ski", (STOWED * sign, .130, 0), axis_angle((0, 0, 1), -sign * tau / 4)),
                                      ("Pole", ((STOWED + .012) * sign, .205, -.52), frame_turn(POLE_SHAFT, (1, 0, 0), (0, 0, -1), (1, 0, 0)))):
                position, rotation = joints[side + joint]
                joints[side + joint] = mix3(position, at, style.stowed), slerp(rotation, turned, style.stowed)
    if style.towed:
        for side, sign in SIDES:
            position, rotation = joints[side + "Pole"]
            joints[side + "Pole"] = (mix3(position, (TOWED[0] * sign, *TOWED[1:]), style.towed),
                                     slerp(rotation, frame_turn(POLE_SHAFT, (1, 0, 0), (0, 0, -1), (1, 0, 0)), style.towed))
    if style.both or style.stuck:
        held, held_rot = joints["LeftPole"]
        position, rotation = joints["RightPole"]
        beside = (add(held, rotate(held_rot, (-.022, .010, -.012))), qmul(held_rot, axis_angle((1, 0, 0), .035)))
        joints["RightPole"] = (mix3(position, beside[0], style.both), slerp(rotation, beside[1], style.both))
        for side, sign in SIDES if style.stuck else ():
            position, rotation = joints[side + "Pole"]
            joints[side + "Pole"] = (mix3(position, stuck_grip(sign), style.stuck), slerp(rotation, stuck_turn(sign), style.stuck))
    if style.buried:
        for side, _ in SIDES:
            for joint in (side + "Ski", side + "Pole"):
                joints[joint] = add(joints[joint][0], (0, -BURIED * style.buried, 0)), joints[joint][1]
    heading = qmul(heading, axis_angle((0, 1, 0), style.turn)) if style.turn else heading
    for name in JOINTS:
        if name != "Root":
            position, rotation = joints[name]
            joints[name] = add(root, rotate(heading, position)), qmul(heading, rotation)
    return joints


# ── Curves ───────────────────────────────────────────────────────────────────

def _hermite(t, a, b, slope_a, slope_b):
    span = b[0] - a[0]
    s = (t - a[0]) / span
    return ((2 * s ** 3 - 3 * s * s + 1) * a[1] + (s ** 3 - 2 * s * s + s) * span * slope_a
            + (-2 * s ** 3 + 3 * s * s) * b[1] + (s ** 3 - s * s) * span * slope_b)


def _slope(before, at, after):
    """A key's slope: level at a high or low point, so no curve overshoots its keys."""
    h0, h1 = at[0] - before[0], after[0] - at[0]
    d0, d1 = (at[1] - before[1]) / h0, (after[1] - at[1]) / h1
    if d0 * d1 <= 0:
        return 0.0
    w0, w1 = 2 * h1 + h0, h1 + 2 * h0
    return (w0 + w1) / (w0 / d0 + w1 / d1)


def loop(phase, *keys):
    """A smooth closed curve through (phase, value) keys, phases rising within one cycle."""
    if len(keys) == 1:
        return keys[0][1]
    phase = (phase - keys[0][0]) % 1 + keys[0][0]
    ring = [(t - 1, v) for t, v in keys[-2:]] + list(keys) + [(t + 1, v) for t, v in keys[:2]]
    for i in range(1, len(ring) - 2):
        if ring[i][0] <= phase <= ring[i + 1][0]:
            return _hermite(phase, ring[i], ring[i + 1], _slope(*ring[i - 1:i + 2]), _slope(*ring[i:i + 3]))
    raise ValueError("keys must rise within one cycle")


def track(time, *keys):
    """A smooth curve through (time, value) keys, resting at both ends."""
    if time <= keys[0][0]:
        return keys[0][1]
    if time >= keys[-1][0]:
        return keys[-1][1]
    for i in range(len(keys) - 1):
        if keys[i][0] <= time <= keys[i + 1][0]:
            first = _slope(*keys[i - 1:i + 2]) if i else 0
            second = _slope(*keys[i:i + 3]) if i + 2 < len(keys) else 0
            return _hermite(time, keys[i], keys[i + 1], first, second)
    raise ValueError("keys must rise")


def pulse(x, start, rise, fall, end):
    """0 outside start..end, 1 between rise and fall, eased."""
    return ease((x - start) / (rise - start)) * (1 - ease((x - fall) / (end - fall)))


def ripple(phase, *waves):
    """A sum of (cycles, size, offset) waves that closes over one cycle: breathing, bumps, trembling."""
    return sum(size * sin(tau * (cycles * phase + offset)) for cycles, size, offset in waves)


def poses(phase, *keys):
    """From posture to posture: (phase, Style) keys joined by smooth curves in every number."""
    keys = list(keys)
    for step in (range(len(keys) - 2, -1, -1), range(1, len(keys))):
        for i in step:
            near = keys[i + 1 if step.step < 0 else i - 1][1]
            at, style = keys[i]
            keys[i] = at, replace(style, left_arm=style.left_arm.heading_for(near.left_arm),
                                  right_arm=style.right_arm.heading_for(near.right_arm))

    def sample(parts):
        first = parts[0][1]
        values = {}
        for key, value in vars(first).items():
            rows = [(t, getattr(part, key)) for t, part in parts]
            values[key] = sample(rows) if isinstance(value, Blendable) else track(phase, *rows)
        return type(first)(**values)

    return sample(keys)
