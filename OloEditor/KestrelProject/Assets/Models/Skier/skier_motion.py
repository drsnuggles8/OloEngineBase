"""Every clip of KESTREL's people on skis, and the scripted preview run.

Metres, seconds, +Y up, +Z forward, +X to the skier's own left. A clip named
...Right turns towards +X, as positive steering does in Skier.oloanimgraph.
How a posture becomes joints is in skier_pose.py; people on foot and at work are in people_motion.py.
"""

from dataclasses import dataclass, replace
from math import atan, atan2, cos, exp, hypot, pi, sin, tau

from people_motion import (
    eat, empty_handed, instruct, on_sled, pull_roller, put_on_skis, shovel, sit, sit_down, sit_talk, sled, stand, stand_with_skis, stop_signal, take_skis, talk, wait_cold, wait_talk, walk_shoes, walk_with_skis,
)
from skier_pose import (
    IDENTITY, JOINTS, POLE_LENGTH, POLE_SHAFT, SIDES, SKI_PROFILE, Arm, Leg, Style, add, angles, axis_angle, clamp, cross,
    dot, ease, inverse, loop, mix, mul, poses, pulse, qmul, ripple, rotate, skier_pose, sub, track, unit,
)
from skier_moves import (
    double_pole, fall, get_up, get_up_from_the_front, head_over, hop, is_run_into, jump, jump_badly, jump_far, lose_a_ski, off_the_lift, rest_on_back, runs_into,
    set_off, shake_off, step_back_in, side_slip, sit_down_backwards, skate, slide_on_back, spin_round, stop, tuck, tumble,
)
from skier_turns import (
    ABILITIES, APEX, MANNERS, POWDER, carve, held_turn, join, linked_turns, plough, snowplough, straight, swing,
)


@dataclass(frozen=True)
class Clip:
    name: str
    seconds: float
    cycle: bool
    # Keys a second. A pole flicked to its plant or a body hitting the snow moves
    # centimetres between slower keys; the crowd renderer samples every clip 60 times.
    rate: int = 24


FAST = 60

CLIPS = (
    Clip("Straight", 1.60, True),
    Clip("Snowplough", 1.60, True),
    Clip("SnowploughLeft", 1.60, True),
    Clip("SnowploughRight", 1.60, True),
    Clip("ParallelLeft", 1.60, True),
    Clip("ParallelRight", 1.60, True),
    Clip("CarveLeft", 1.60, True),
    Clip("CarveRight", 1.60, True),
    Clip("Fall", .90, False, FAST),
    Clip("GetUp", 4.20, False, FAST),
    Clip("Queue", 3.20, True),
    Clip("Chair", 2.40, True),
    Clip("TBar", 2.00, True),
    Clip("Walk", 1.34, True),
    # At the lifts (#2175). The game holds a phase of these instead of playing them
    # freely, so each part begins and ends in a pose another clip also has.
    # The crowd's middle distance keeps nine samples a clip: a pose that must be
    # exact lies on an eighth.
    Clip("Shuffle", 1.80, True),
    Clip("Wait", 6.00, True),
    Clip("BoardBar", 2.00, False, FAST),
    Clip("BoardChair", 2.00, False),
    # Who works there: standing about in four scenes, helping somebody into a chair, and handing out a T-bar.
    Clip("Attendant", 16.00, True),
    Clip("AttendantHelp", 3.00, False),
    Clip("AttendantBar", 3.00, False, FAST),
    # Two on a T-bar have its stem between them: these are for the one who has it on the right.
    Clip("BoardBarRight", 2.00, False, FAST),
    Clip("TBarRight", 2.00, True),
    # The rope tow's handle comes past on the right, at the hip.
    Clip("BoardRope", 2.00, False, FAST),
    # Standing about in many ways, letting go of a lift, sliding on from it, and lying in the snow.
    Clip("AtEase", 18.00, True),
    Clip("GetOff", 4.80, True, FAST),
    Clip("GlideOut", 4.00, True),
    Clip("Lie", 16.00, True),
    Clip("SideStep", 1.20, True),
    Clip("RopeTow", 2.00, True),
    # Whole linked turns (#1748), one set of four abilities for gentle and one for steep
    # ground. Phase 0 crosses the run towards +X, the first half turns towards -X, the
    # second back. The game holds the phase of the turn the skier is in, so the weight,
    # the edges and the pole plant fall where they belong.
    *(Clip("Turns" + ability + ground, MANNERS[ability, steep].seconds, True, FAST if ability in ("Good", "Expert") else 24)
      for steep, ground in enumerate(("", "Steep")) for ability in ABILITIES),
    Clip("TurnsPowder", POWDER.seconds, True, FAST),
    # Into the turns, out of them and into a fall, on gentle and on steep ground; and from standing to gliding.
    Clip("JoinGentle", 2.40, False, FAST),
    Clip("JoinSteep", 2.40, False, FAST),
    Clip("SetOff", 2.40, False),
    # Between the turns. What each begins and ends as is in skier_moves.py.
    Clip("Skate", 2.20, True),
    Clip("DoublePole", 1.90, True, FAST),
    Clip("Tuck", 1.60, True),
    Clip("SideSlip", 1.60, True),
    Clip("Stop", 1.50, False, FAST),
    Clip("Hop", .80, False, FAST),
    Clip("Jump", 1.70, False, FAST),
    Clip("JumpFar", 2.30, False, FAST),
    Clip("JumpBad", 2.20, False, FAST),
    Clip("FallBack", 1.70, False, FAST),
    Clip("FallForward", 1.70, False, FAST),
    # More ways down, and up again (#1748). What each begins and ends as is in skier_moves.py.
    Clip("FallSlide", 3.60, False, FAST),
    Clip("FallSpin", 2.60, False, FAST),
    Clip("FallTumble", 2.40, False, FAST),
    Clip("FallLoseSki", 2.60, False, FAST),
    Clip("FallOffLift", 2.40, False, FAST),
    Clip("StepBackIn", 8.00, False, FAST),
    Clip("RunsInto", 2.20, False, FAST),
    Clip("IsRunInto", 2.20, False, FAST),
    Clip("RestOnBack", 5.00, False, FAST),
    Clip("GetUpFront", 5.00, False, FAST),
    Clip("ShakeOff", 4.00, False, FAST),
    # In the queue: two short scenes each, as Wait has.
    Clip("WaitCold", 6.00, True),
    Clip("WaitTalk", 6.00, True),
    # In ski boots, the skis in the hands: Walk has them on the shoulder.
    Clip("WalkUnderArm", 1.34, True),
    Clip("WalkInHand", 1.34, True),
    Clip("PutOnSkis", 9.00, False, FAST),
    Clip("StandWithSkis", 6.00, True),
    # From the coach's back onto the shoulder; and on foot with nothing at all, on a body that has skis.
    Clip("TakeSkis", 4.00, False, FAST),
    Clip("OnFoot", 1.30, True, FAST),
    Clip("StandOnFoot", 6.00, True),
    # On foot, for bodies without skis and poles.
    Clip("WalkShoes", 1.30, True, FAST),
    Clip("Stand", 6.00, True),
    Clip("Talk", 6.00, True),
    Clip("SitDown", 1.60, False, FAST),
    Clip("Sit", 6.00, True),
    Clip("SitTalk", 6.00, True),
    Clip("Eat", 6.00, True, FAST),
    # At work.
    Clip("StopSignal", 3.00, False, FAST),
    Clip("Sled", 3.20, True),
    Clip("Instruct", 7.00, True, FAST),
    Clip("PullRoller", 1.40, True, FAST),
    Clip("Shovel", 2.60, True, FAST),
    Clip("OnSled", 8.00, True),
)


# ── Standing, waiting, riding ────────────────────────────────────────────────

PLANTED = dict(x=.265, y=-.36, z=.21, px=.04, py=-.99, pz=.02, tx=.300, tz=.265, plant=1, close=1)


def queue(phase):
    """Standing at ease on skis: the weight on one leg, the hands on the poles, breathing."""
    breath = sin(tau * phase)
    late = sin(tau * (phase - .10))
    # Small enough that no clip that begins in this pose jumps when it takes over.
    return Style(height=.955 + .0025 * breath, x=-.034 + .005 * (1 - cos(tau * phase)), z=.004, hip_pitch=-.03, hip_roll=-.065, hip_yaw=.05,
                 pitch=.085 - .010 * breath, roll=.035, yaw=.02, nod=.06 - .006 * late, look=.05 + .02 * late, tilt=-.03,
                 left=Leg(x=.130, z=.085, yaw=.05), right=Leg(x=-.105, z=-.025),
                 left_arm=Arm(**PLANTED), right_arm=Arm(**{**PLANTED, "x": .245, "z": .25, "tx": .315, "tz": .370}).mirror())


def stays(u, off, on, length):
    """Where something that stands in the snow is for who goes `length` metres over it in u = 0 to 1: it stays behind,
    is lifted at `off` and set again at `on`, and is where it began at the end."""
    return length * ((1 - on + off) * ease((u - off) / (on - off)) - min(u, off) - max(u - on, 0))


SIDE_LENGTH = .55  # metres a cycle


def side_step(phase):
    """One step to the left on skis: the left ski is lifted, set out and stood on, and the right one comes after it,
    each with its pole. Backwards it is a step to the right. Begins and ends as Queue."""
    u = phase % 1
    left, right = stays(u, .04, .47, SIDE_LENGTH), stays(u, .53, .96, SIDE_LENGTH)
    up, after = pulse(u, .04, .17, .32, .47), pulse(u, .53, .66, .81, .96)
    wide = sin(pi * u) ** 2
    return queue(0).add(height=-.022 * pulse(u, 0, .05, .95, 1) - .040 * wide, pitch=.05 * wide, nod=.10 * wide, x=-.035 * up + .070 * after, hip_roll=-.03 * up + .04 * after, roll=.03 * up - .04 * after,
                        left_x=left, right_x=right, left_y=.075 * up, right_y=.075 * after, left_arm_tx=left, right_arm_tx=right, left_arm_ty=.09 * up, right_arm_ty=.09 * after,
                        left_arm_x=.5 * left, right_arm_x=.5 * right)


SHUFFLE_LENGTH = 1.8  # metres a cycle, two steps


def shuffle(phase):
    """Two long sliding steps: one ski slides ahead and the other comes up to it, and each pole stands in the snow
    while the skier goes past it, is lifted, and is set again further on. Nothing is dragged along."""
    still = queue(0)
    second = phase % 1 >= .5
    u = 2 * (phase % 1) - second
    step, up = SHUFFLE_LENGTH / 2, sin(.5 * tau * u)
    side = -1 if second else 1  # +1: the left ski leads
    # The pole across from the leading ski stands first; the other one is on its way ahead meanwhile. Each stays where
    # it is in the snow until it is lifted, and from where it is set again.
    def pole(off, on):
        return dict(tz=stays(u, off, on, step), ty=.10 * pulse(u, off, off + .15, on - .15, on))

    swings, stands = pole(.04, .47), pole(.53, .96)
    left, right = (stands, swings) if second else (swings, stands)
    return still.add(height=-.034 * up * up, z=.020 * up, pitch=.120 * up * up, x=.030 * side * up, hip_roll=.030 * side * up, hip_yaw=-.12 * side * up, yaw=.10 * side * up,
                     roll=-.020 * side * up, nod=.05 * up * up, left_z=.36 * step * side * up, right_z=-.36 * step * side * up,
                     left_heel=.30 * up * up * second, right_heel=.30 * up * up * (not second),
                     left_arm_z=-.09 * side * up, right_arm_z=.09 * side * up,
                     left_arm_tz=left["tz"], left_arm_ty=left["ty"], right_arm_tz=right["tz"], right_arm_ty=right["ty"])


WAY_IN = .34  # from Queue into a way to stand, of its sixth of AtEase


def ways(still):
    """Ways to stand and wait, no two alike from a distance."""
    top = dict(plant=0, hold=1, close=.3)
    return (
        # The chest over both poles, the hands on top of them, the seat out.
        still.but(height=.915, x=0, z=-.170, pitch=.50, hip_pitch=.24, hip_roll=0, roll=0, nod=-.22, look=.30,
                  left_arm=Arm(hx=.085, hy=1.115, hz=.330, px=.10, py=-.99, pz=.05, **top), right_arm=Arm(hx=-.085, hy=1.100, hz=.345, px=-.10, py=-.99, pz=.06, **top)),
        # All the weight on the right leg, the left ski far ahead with the knee bent, the trunk leaned back.
        still.add(x=-.075, hip_roll=-.13, roll=.12, pitch=-.13, yaw=-.22, look=-.45, tilt=.08, left_x=.03, left_z=.26, left_yaw=.04, left_arm_tx=.10, left_arm_tz=.20, left_arm_z=.06, right_arm_tz=-.12),
        # Turned to the one on the left from the hips up.
        still.add(yaw=.70, hip_yaw=.30, look=.62, roll=-.05, x=.05, hip_roll=.09, right_z=.10, right_arm_tz=.06, left_arm_tz=-.10, left_arm_tx=.06),
        # A hand on the right hip, the elbow out, the weight across.
        still.add(x=.080, hip_roll=.14, roll=-.10, look=-.35, yaw=-.16, tilt=-.05, right_x=-.03, right_z=.08).but(right_arm=Arm(hx=-.250, hy=.990, hz=.080, hold=1, px=-.30, py=-.90, pz=.32, elbow=.60, close=0)),
        # The right arm straight on its pole, out ahead, leaning on it: aside a neighbour stands less than a yard away.
        still.add(x=-.090, roll=.20, hip_roll=-.10, look=-.75, yaw=-.24, tilt=.06, right_arm_tx=-.17, right_arm_tz=.36, right_arm_x=-.07, right_arm_z=.16, right_arm_y=.06, right_arm_close=-.8, left_arm_tz=-.05),
        # A hand over the eyes, looking up the line, the pole hanging from its strap.
        still.add(z=.030, x=.05, hip_roll=.08, roll=-.05, hip_pitch=-.06, pitch=-.12, nod=-.20, look=.10, right_z=.09, right_arm_tz=-.12).but(
            left_arm=Arm(hx=.150, hy=1.610, hz=.225, hold=1, px=.34, py=-.93, pz=.14, elbow=.35, close=0)),
    )


def at_ease(phase):
    """Six ways to stand, a sixth of the clip for each: up to a third of its sixth from Queue into it, from there to the
    middle a small movement, and the same back again. The game holds each person in one."""
    still = queue(0)
    way, u = divmod(6 * (phase % 1), 1)
    v = min(u, 1 - u)
    alive = max(v - WAY_IN, 0) / (.5 - WAY_IN)
    return still.blend(ways(still)[int(way)], ease(v / WAY_IN)).add(look=.16 * alive, nod=.05 * alive, x=.012 * alive, yaw=.04 * alive, height=-.004 * alive, pitch=.015 * alive)


def glide_out(phase):
    """Sliding out from a lift, slower and slower: loose knees, a look to each side, the arms coming down. Begins and
    ends as Straight."""
    bump = ripple(phase, (3, 1.0, 0), (5, .55, 0), (8, .30, 0))
    late = ripple(phase - .02, (3, 1.0, 0), (5, .55, 0), (8, .30, 0)) - ripple(-.02, (3, 1.0, 0), (5, .55, 0), (8, .30, 0))
    left, right = pulse(phase, .06, .18, .30, .44), pulse(phase, .50, .62, .74, .90)
    tall = pulse(phase, .0, .22, .78, 1.0)
    return straight(0).add(height=.030 * tall + .010 * bump, z=.012 * tall, pitch=-.10 * tall - .016 * late, look=.62 * left - .55 * right, yaw=.16 * left - .14 * right, nod=.05 * (left + right),
                           x=.018 * left - .018 * right, left_z=.050 * left - .030 * right, right_z=-.040 * left + .045 * right,
                           left_arm_y=-.030 * tall + .035 * left + .012 * late, right_arm_y=-.030 * tall + .035 * right + .012 * late, left_arm_x=.03 * left, right_arm_x=-.03 * right)


# What a lift lets go of, in the order of GetOff: an even eighth is the ride's first pose, the one after it Straight.
LETS_GO = ("TBar", "TBarRight", "RopeTow", "Chair")


def get_off(phase):
    """Let go by a lift, one quarter for each kind. The first half of a quarter goes from the ride to sliding: up out
    of the seat or off the bar, the hand that held on opening on the way down. The game plays only those; the second
    halves lead to the next one."""
    quarter, u = divmod(4 * (phase % 1), 1)
    rides = (t_bar(0), t_bar(0, BAR_BELOW).mirror(), rope_tow(0), chair(0))
    if u >= .5:
        return straight(0).blend(rides[(int(quarter) + 1) % 4], ease(2 * u - 1))
    u *= 2
    # The arms come after the body: two who rode together have to be further apart before they open (Leaving in the game).
    ride, opens = rides[int(quarter)], ease((u - .25) / .75)
    body = ride.blend(straight(0), ease(u)).but(left_arm=ride.left_arm.blend(straight(0).left_arm, opens), right_arm=ride.right_arm.blend(straight(0).right_arm, opens))
    rises = pulse(u, 0, .45, .55, 1)
    if LETS_GO[int(quarter)] == "Chair":  # leans over the feet, then stands up
        return body.add(pitch=.22 * rises, z=.05 * rises, nod=-.06 * rises)
    return body.add(height=-.030 * rises, pitch=.05 * rises)


# How a fall ends, in the order of Lie: a quarter each, begun and ended as that clip ends.
LIES = ("Fall", "FallSlide", "FallBack", "FallLoseSki")


def lie(phase):
    """Down in the snow and waiting for the patrol: lifts the head and looks down the hill, rests, wipes the snow off."""
    quarter, u = divmod(4 * (phase % 1), 1)
    down = clip_style(LIES[int(quarter)], 1)
    breath = sin(tau * 2 * u)
    looks = pulse(u, .06, .20, .34, .48)
    wipes = pulse(u, .52, .64, .80, .95)
    stroke = sin(tau * 6 * u) * wipes
    on_back = LIES[int(quarter)] == "FallSlide"
    return down.add(pitch=(.26 if on_back else -.05) * looks - .010 * breath, nod=(.30 if on_back else .10) * looks + .12 * wipes, look=.70 * looks - .45 * wipes, yaw=.22 * looks - .10 * wipes,
                    left_arm_y=.080 * looks + .010 * breath, left_arm_z=.060 * wipes + .045 * stroke, left_arm_x=-.060 * wipes, right_arm_y=.070 * wipes + .010 * breath, right_arm_z=.045 * stroke)


# Where Wait and Attendant go from their first part to their second. The board
# clips are ready for the carrier here and on it at their end.
HALF = .5


def wait(phase):
    still = queue(0)
    if phase < HALF:
        # Shifts its weight across, looks along the queue, rests on that leg (LINGER), then looks up the line.
        ahead = pulse(phase, .02, .09, .13, .20)
        up = pulse(phase, .32, .37, .43, .49)
        late = pulse(phase, .025, .11, .385, .49)
        after = pulse(phase, .33, .385, .44, .495)
        return still.add(look=.98 * ahead - .78 * up, nod=.05 * ahead - .16 * up, yaw=.20 * ahead + .12 * late - .30 * after,
                         hip_yaw=.10 * late - .08 * after, x=.055 * late, hip_roll=.095 * late, roll=-.060 * late + .01 * after,
                         height=.004 * late, tilt=.05 * late - .03 * up, left_z=-.05 * late, right_z=.05 * late,
                         left_arm_tx=.02 * late, right_arm_tx=-.02 * late)
    # Leans on both poles and stretches its back, then stamps the snow off its skis.
    lean = pulse(phase, .51, .59, .70, .78)
    left = pulse(phase, .785, .820, .832, .865) + .8 * pulse(phase, .915, .94, .95, .985)
    right = pulse(phase, .855, .890, .900, .930)
    return still.add(height=-.050 * lean - .010 * (left + right), z=-.135 * lean, pitch=.56 * lean + .05 * (left + right), hip_pitch=.26 * lean,
                     nod=.10 * lean + .16 * (left + right), x=.026 * lean - .020 * left + .075 * right, hip_roll=.05 * lean + .05 * left - .03 * right,
                     roll=-.03 * lean - .03 * left + .05 * right, look=-.05 * lean, left_y=.105 * left, right_y=.105 * right,
                     left_heel=-.03 * left, left_arm_tz=.12 * lean, right_arm_tz=.05 * lean, left_arm_z=.13 * lean, right_arm_z=.10 * lean, left_arm_y=.03 * lean, right_arm_y=.03 * lean,
                     left_arm_x=-.05 * lean, right_arm_x=.05 * lean, left_arm_tx=-.05 * lean, right_arm_tx=.05 * lean)


def chair(phase):
    """Sitting in the chair with the skis hanging: they swing a little, the poles lie across the knees. The hips on the
    slats and back against the planks, which lean forward with somebody's weight on the chair: so does the trunk, and on
    the single chair the hanger goes up a hand's breadth behind the head."""
    swing = sin(tau * phase)
    late = sin(tau * (phase - .13))
    return Style(height=.530, z=-.310, hip_pitch=-.10, pitch=.165 + .008 * late, yaw=.02 * swing, nod=.02 + .02 * late,
                 look=.10 * late, roll=.010 * swing,
                 left=Leg(x=.118, y=.015, z=.250 + .035 * swing, tip=.030 - .05 * late, yaw=.03),
                 right=Leg(x=-.118, y=.010, z=.262 - .030 * late, tip=.040 + .045 * swing, yaw=-.02),
                 # The elbows by the ribs: on the double chair somebody sits a hand's breadth away.
                 left_arm=Arm(x=.198, y=-.235, z=.330 + .004 * late, px=.255, py=-.76, pz=.62, close=1),
                 right_arm=Arm(x=-.180, y=-.215, z=.345 + .004 * late, px=-.25, py=-.74, pz=.64, close=1))


BAR_STEM = (.280, 1.060, -.160)  # the bar is 0.16 m behind the rider's feet (CarrierForward in the game), its stem between the two
BAR_BELOW = (.280, .850, -.160)  # where the other of two has it: one hand over the other, and clear of it


def t_bar(phase, stem=BAR_STEM):
    """Drawn up the hill: standing straight, leaning a little on the bar behind, the near hand on its stem."""
    bump = ripple(phase, (1, 1.0, .1), (2, .55, .45), (3, .35, .9))
    late = ripple(phase - .06, (1, 1.0, .1), (2, .55, .45), (3, .35, .9))
    # The bar carries the pelvis, so the snow's bumps go through the knees. The shoulders are turned to the stem, or the
    # arm would have to reach straight back for it; the one with the hand further up more than the other.
    turned = .68 if stem is BAR_STEM else .42
    return Style(height=.886 + .003 * bump, z=0, hip_pitch=-.02, pitch=.060 - .012 * late, yaw=turned, hip_yaw=.12, roll=-.020, hip_roll=-.02,
                 nod=.02 - .010 * late, look=.02 - turned + .07 * sin(tau * phase), tilt=.02,
                 left=Leg(x=.105, z=.085 + .010 * bump, y=0, knee=.02), right=Leg(x=-.115, z=.045 - .010 * bump),
                 left_arm=Arm(hx=stem[0], hy=stem[1], hz=stem[2], hold=1, px=.10, **(dict(py=-.93, pz=-.36) if stem is BAR_STEM else dict(py=-.72, pz=-.69)), elbow=-.10, back=.7 if stem is BAR_STEM else 1),
                 right_arm=Arm(x=-.315, y=-.415 + .008 * late, z=.235, px=-.16, py=-.70, pz=-.64, elbow=.0))


TOW_HANDLE = (-.300, .800, .270)  # where the hand has it: the rope runs 0.29 m to the right, the handle hangs under it


def rope_tow(phase):
    """Drawn up by a handle on a low rope: the right arm nearly straight before the hip, the body a little back and low
    against the pull, the poles in the left hand held clear."""
    bump = ripple(phase, (1, 1.0, .1), (2, .55, .45), (3, .35, .9))
    late = ripple(phase - .06, (1, 1.0, .1), (2, .55, .45), (3, .35, .9))
    x, y, z = TOW_HANDLE
    return Style(height=.858 + .004 * bump, x=.010, z=-.075, hip_pitch=.10, hip_yaw=.06, pitch=.215 - .014 * late, yaw=-.16, roll=.035, nod=.03 - .010 * late, look=.10 + .07 * sin(tau * phase), tilt=.02,
                 left=Leg(x=.120, z=.085 + .010 * bump, knee=.02), right=Leg(x=-.110, z=.015 - .010 * bump),
                 right_arm=Arm(hx=x, hy=y, hz=z, hold=1, px=-.42, py=-.50, pz=-.76, elbow=.0),
                 left_arm=Arm(x=.335, y=-.395 + .008 * late, z=.235, px=.30, py=-.62, pz=-.72, elbow=.10))


def follows(style, side, phase, at, reach, takes, opens=.10, elbow=None):
    """The hand on what comes up from behind, along the way the game brings it (LiftBoarding::Taking): in the second half
    of a board clip the rider gets up to the rope's speed over `reach` metres either side of where they stood. It opens
    towards it before `takes`, and from there on it has it."""
    s = 2 * phase - 1
    has = ease((phase - takes + opens) / opens)
    if not has:
        return style
    arm = getattr(style, side)
    arm = arm.blend(replace(arm, hx=at[0], hy=at[1], hz=at[2] - reach * (1 - s) ** 2), has)
    if elbow is not None:  # out to the side while the hand is far back
        arm = replace(arm, elbow=mix(arm.elbow, elbow, pulse(phase, takes - opens - .02, takes - .02, takes + .02, .98)))
    return style.but(**{side: arm})


BAR_REACH, TOW_REACH = 1.8, 1.25  # half the rope's speed times TakeSeconds in PlanValley: 3 m/s and 1.2 s, 2.5 m/s and 1 s


def lift_ready(kind):
    if kind == "BoardRope":
        # Knees soft, looking back past the right shoulder, the hand down and back for the handle.
        return Style(.845, x=-.010, z=-.050, hip_pitch=.12, hip_yaw=-.24, pitch=.26, yaw=-.60, roll=.05, nod=.20, look=-1.55, tilt=.06,
                     left=Leg(x=.120, z=.010), right=Leg(x=-.120, z=.040),
                     right_arm=Arm(hx=-.425, hy=.830, hz=-.070, hold=1, px=-.28, py=-.76, pz=-.58, elbow=.10),
                     left_arm=Arm(x=.310, y=-.345, z=.320, px=.26, py=-.76, pz=-.58, elbow=.10))
    if kind == "BoardBarRight":
        return lift_ready("BoardBar").mirror()
    if kind == "BoardBar":
        # Knees soft, looking back past the inside shoulder, a glove back for the stem: beside the own hip, for the other
        # rider's is a hand's breadth away, and both arms have to stay on their own side of the stem (x .28).
        return Style(.850, x=-.015, z=-.040, hip_pitch=.10, hip_yaw=.24, pitch=.20, yaw=.56, roll=.03, nod=.12, look=1.62, tilt=-.04,
                     left=Leg(x=.125, z=.050), right=Leg(x=-.115, z=-.010),
                     left_arm=Arm(hx=.185, hy=.960, hz=-.250, hold=1, px=-.10, py=-.80, pz=-.58, back=1),
                     right_arm=Arm(x=-.335, y=-.350, z=.330, px=-.40, py=-.78, pz=-.46, elbow=.10))
    # Bent at the knees, a glove back for the slats beside the own hip: on the double chair somebody stands there too.
    return Style(.795, x=.015, z=-.110, hip_pitch=.24, hip_yaw=.16, pitch=.42, yaw=.46, roll=-.06, nod=.16, look=1.18, tilt=-.06,
                 left=Leg(x=.120, z=.040), right=Leg(x=-.110, z=-.005),
                 left_arm=Arm(hx=.225, hy=.880, hz=-.190, hold=1, px=.20, py=-.74, pz=-.52, close=1),
                 right_arm=Arm(x=-.270, y=-.215, z=.360, px=-.10, py=-.92, pz=.36, elbow=.10))


def board(name, phase, stem=BAR_STEM):
    still, ready = queue(0), lift_ready(name)
    if phase < HALF:
        settle = pulse(phase, .30, .375, .40, .49)
        lift_off = still.blend(ready, ease(phase / .375))
        return lift_off.add(height=-.012 * settle)
    if name == "BoardRope":
        # The hand closes on the handle as it comes past, the arm gives, and then it draws the hips along.
        grasp = ready.blend(rope_tow(0), .5).but(look=-.95, nod=.24, right_arm=replace(ready.right_arm, hx=-.370, hy=.800, hz=.120))
        tug = pulse(phase, .74, .81, .83, .97)
        body = poses(phase, (HALF, ready), (.70, grasp), (.86, rope_tow(0).add(look=-.10)), (1, rope_tow(0))).add(
            pitch=-.15 * tug, hip_pitch=-.06 * tug, z=.030 * tug, height=-.030 * tug, left_arm_y=.09 * tug, left_arm_x=.05 * tug)
        return follows(body, "right_arm", phase, TOW_HANDLE, TOW_REACH, .74)
    if name == "BoardBarRight":
        # The same as at the other end of the bar, but for the way everybody stands before it and the lower hand.
        return board("BoardBar", phase, BAR_BELOW).mirror()
    if name == "BoardBar":
        # The hand sets the bar under the seat, then it pulls: the trunk stays behind, the knees give.
        rides = t_bar(0, stem)
        under = ready.blend(rides, .45).but(look=1.05, nod=.26, yaw=.60, left_arm=replace(ready.left_arm, hx=.225, hy=stem[1], hz=-.260))
        tug = pulse(phase, .80, .87, .89, .99)
        body = poses(phase, (HALF, ready), (.76, under), (.93, rides.add(look=.10)), (1, rides)).add(
            pitch=-.17 * tug, hip_pitch=-.07 * tug, nod=-.10 * tug, height=-.045 * tug, z=.030 * tug, right_arm_y=.09 * tug, right_arm_z=.05 * tug)
        return follows(body, "left_arm", phase, stem, BAR_REACH, .87, .16)
    # Sits down into the seat before the feet leave the snow.
    seated = chair(0)
    onto = ready.blend(seated, .5).but(height=.610, z=-.265, pitch=.32, look=.45, nod=.12, left=Leg(x=.120, z=.120), right=Leg(x=-.115, z=.100),
                                            left_arm=Arm(x=.120, y=-.300, z=.235, px=.62, py=-.66, pz=.10, close=1))
    return poses(phase, (HALF, ready), (.76, onto), (1, seated))


# At rest between two carriers: all the weight on the left leg, the right one out ahead with a loose knee, a thumb in the
# waistcoat, the other arm hanging.
ON_DUTY = Style(.950, x=.068, hip_roll=.105, hip_yaw=-.08, pitch=.030, roll=-.070, yaw=-.02, nod=.04, look=.10, tilt=.035, planted=1, boots=1,
                left=Leg(x=.105, z=-.020, yaw=.14), right=Leg(x=-.165, z=.125, yaw=-.38, knee=-.05),
                left_arm=Arm(x=.262, y=-.530, z=.090, slack=1, close=.8), right_arm=Arm(x=-.130, y=-.300, z=.165, slack=1, elbow=.22))


def attendant(phase):
    """Between two carriers, by the lift: four scenes, a quarter each, that begin and end as ON_DUTY and between which
    the weight goes from leg to leg. Looks along the queue; hands low behind the back and the belly out, up the line; pulls
    a mitten up; onto the other leg with a fist on the hip, back to the wheel."""
    quarter, u = divmod(4 * (phase % 1), 1)
    breath = sin(tau * 2 * u) * pulse(u, 0, .2, .8, 1)
    into, late = pulse(u, .02, .30, .66, .98), pulse(u, .10, .38, .70, .98)
    stand = ON_DUTY.add(height=.003 * breath, pitch=-.016 * breath, nod=.008 * breath, left_arm_y=.006 * breath, right_arm_y=.006 * breath)
    if quarter == 0:
        # Over onto the right leg, the left knee loose, and along the queue: first the near ones, then its end.
        near, far = pulse(u, .10, .28, .42, .58), pulse(u, .42, .58, .72, .94)
        return stand.add(x=-.140 * into, hip_roll=-.190 * into, hip_yaw=.12 * into, roll=.125 * late, yaw=.12 * late + .10 * far, look=.42 * near + .80 * far, nod=.06 * near - .05 * far, tilt=.05 * far, height=-.006 * into,
                         left_heel=.16 * into, right_arm_x=-.02 * late, left_arm_z=.050 * late)
    if quarter == 1:
        # Hands low behind the back, slumped, the belly out, over on the right leg, and looks up the line.
        sinks = sin(tau * (u - .36)) * pulse(u, .36, .46, .58, .66)
        behind = stand.but(left_arm=Arm(x=.075, y=-.535, z=-.150, slack=1, elbow=.20), right_arm=Arm(x=-.060, y=-.560, z=-.165, slack=1, elbow=.20))
        round_ = pulse(u, .06, .18, .22, .36) + pulse(u, .66, .78, .82, .94)
        return stand.blend(behind, pulse(u, .06, .34, .66, .94)).add(z=.045 * into, hip_pitch=-.10 * into, pitch=.015 * into + .02 * sinks, x=-.135 * into - .012 * sinks, hip_roll=-.185 * into, hip_yaw=.10 * into, roll=.120 * late,
                                                                     look=-.60 * late, yaw=-.10 * late, nod=-.04 * late, height=-.008 * into, left_heel=.18 * into, left_arm_x=.11 * round_, right_arm_x=-.17 * round_)
    if quarter == 2:
        # Pulls the right mitten up with the left hand, tug by tug, and looks at it; the hips sway across.
        tug = pulse(u, .34, .40, .42, .47) + pulse(u, .47, .53, .55, .60) + .7 * pulse(u, .60, .65, .66, .70)
        low = stand.but(left_arm=Arm(x=-.035, y=-.300, z=.300, slack=1, elbow=.30), right_arm=Arm(x=-.060, y=-.365, z=.345, slack=1, elbow=.05))
        out = pulse(u, .04, .14, .20, .34) + pulse(u, .70, .82, .90, .99)
        return stand.blend(low, pulse(u, .04, .32, .70, .97)).add(nod=.30 * late, look=-.16 * late, pitch=.06 * into, x=-.080 * into, z=-.010 * into, hip_roll=-.125 * into, roll=.085 * late, height=-.010 * into, left_heel=.08 * into,
                                                                  left_arm_x=.10 * out + .040 * tug, left_arm_y=.055 * tug, left_arm_z=.05 * out - .035 * tug, right_arm_z=.05 * out)
    # The left fist on the hip, the weight across to the right, a look back at the wheel and the bars that come.
    hip = stand.but(left_arm=Arm(x=.215, y=-.375, z=.045, slack=1, elbow=.65))
    return stand.blend(hip, pulse(u, .05, .32, .68, .96)).add(x=-.140 * into, hip_roll=-.190 * into, roll=.125 * late, look=.95 * late, yaw=.24 * late, hip_yaw=.12 * late, nod=-.06 * late, tilt=-.05 * late,
                                                               left_heel=.10 * into, left_arm_x=.07 * (pulse(u, .08, .18, .22, .34) + pulse(u, .68, .80, .84, .95)))


def lifted_foot(body, phase, out, back, at):
    """The right foot stays; the left one is lifted, set to `at` (x, z, yaw) and brought back at the end."""
    gone = ease((phase - out[0]) / (out[1] - out[0])) - ease((phase - back[0]) / (back[1] - back[0]))
    lifts = sum(pulse(phase, a, mix(a, b, .4), mix(a, b, .6), b) for a, b in (out, back))
    foot = ON_DUTY.left
    return body.but(left=replace(foot, x=mix(foot.x, at[0], gone), z=mix(foot.z, at[1], gone), yaw=mix(foot.yaw, at[2], gone), y=.050 * lifts, heel=.12 * lifts)).add(x=-.030 * lifts, hip_roll=-.03 * lifts)


def attendant_help(phase):
    """Steps in, reaches up for the chair or the handle from its left, draws it round, lets go and nods the guest off.
    Begins and ends as Attendant."""
    stand = ON_DUTY
    reach = stand.but(height=.915, x=.050, pitch=.02, yaw=.42, hip_yaw=.16, roll=.04, nod=-.22, look=.85, tilt=.05, hip_roll=.02,
                      left_arm=Arm(x=.392, y=.200, z=.385, elbow=.10, slack=1), right_arm=Arm(x=-.260, y=-.340, z=.260, elbow=.20, slack=1))
    give = stand.but(height=.850, x=.040, z=-.030, hip_pitch=.18, pitch=.34, yaw=-.22, hip_yaw=-.06, roll=-.02, nod=.18, look=-.12,
                     left_arm=Arm(x=.150, y=-.310, z=.410, elbow=.20, slack=1), right_arm=Arm(x=-.180, y=-.330, z=.400, elbow=.15, slack=1))
    off = stand.but(height=.920, x=.015, pitch=.05, yaw=-.12, nod=.16, look=-.30,
                    left_arm=Arm(x=.260, y=-.420, z=.220, slack=1), right_arm=Arm(x=-.300, y=-.260, z=.330, elbow=.15, slack=1))
    body = poses(phase, (0, stand), (.25, reach.add(left_arm_x=-.030, left_arm_y=-.085, left_arm_z=-.020)), (.36, reach.add(height=-.010)), (.60, give), (.80, off), (1, stand))
    return lifted_foot(body, phase, (.03, .23), (.81, .99), (.200, .050, .36))


# A T-bar as whoever hands it out sees it, from where they stand and face the rope (PlanValley: Attendant, AttendantYaw).
# It comes from the left at the rope's speed and is drawn down on the way (BarDrawn). The game holds AttendantBar so that
# the bar passes the wheel BAR_PASSES seconds into it, and keeps the bar where the hand here has it.
ROPE_SPEED = 3.0
BAR_FROM, BAR_AWAY = 1.900, .430  # the wheel to the left, and the bar's end ahead, a fist's width in from its cap
BAR_HOME, BAR_HIPS, BAR_DOWN = 2.014, .814, 2.30  # its end's height wound in and behind its riders, and metres from the wheel until it is there
BAR_PASSES = .6867  # kHelpBefore less the seconds from the wheel to the riders
BAR_TAKEN, BAR_GIVEN = 1.06, 1.41  # seconds into the clip


def bar_end(seconds):
    along = ROPE_SPEED * (seconds - BAR_PASSES)
    return BAR_FROM - along, mix(BAR_HOME, BAR_HIPS, ease(along / BAR_DOWN)), BAR_AWAY


def attendant_bar(phase):
    """Hands out a T-bar: sees it come, takes its end out of the air, goes with it and draws it down behind the two
    riders, lets go and looks after them. The hand is on the wood from BAR_TAKEN to BAR_GIVEN. Begins and ends as Attendant."""
    t, stand = 3 * phase, ON_DUTY
    free = stand.left_arm
    waits = stand.but(height=.935, x=.100, z=.030, hip_roll=.03, hip_yaw=.24, pitch=.06, yaw=.62, roll=-.06, look=1.30, nod=-.16, tilt=-.03,
                      left_arm=Arm(x=.500, y=.020, z=.180, slack=1, elbow=.10), right_arm=Arm(x=-.300, y=-.440, z=.120, slack=1, elbow=.10))
    takes = waits.but(height=.925, x=.155, z=.085, hip_yaw=.12, yaw=.20, roll=-.26, pitch=.20, look=1.05, nod=-.02, right_arm=Arm(x=-.370, y=-.380, z=.060, slack=1, elbow=.15))
    draws = takes.but(height=.890, x=.060, z=.085, hip_yaw=.00, yaw=-.14, roll=-.02, pitch=.28, look=.35, nod=.20, right_arm=Arm(x=-.290, y=-.330, z=.260, slack=1, elbow=.10))
    gives = takes.but(height=.865, x=-.060, z=.075, hip_yaw=-.24, yaw=-.64, roll=.20, pitch=.36, look=-.60, nod=.16, left_arm=Arm(x=-.330, y=-.420, z=.330, slack=1), right_arm=Arm(x=-.200, y=-.290, z=.360, slack=1, elbow=.05))
    after = stand.but(height=.930, x=-.040, z=.020, hip_yaw=-.14, yaw=-.40, roll=.05, pitch=.08, look=-.95, nod=.04, left_arm=Arm(x=.060, y=-.420, z=.360, slack=1), right_arm=Arm(x=-.270, y=-.470, z=.170, slack=1))
    nods = after.but(height=.945, x=-.010, look=-.95, nod=.16, yaw=-.30, left_arm=free.but(x=.285, z=.170), right_arm=Arm(x=-.260, y=-.500, z=.120, slack=1))
    body = poses(t, (0, stand), (.62, waits), (.98, takes), (1.24, draws), (1.50, gives), (1.95, after), (2.35, nods), (3, stand))
    has = pulse(t, BAR_TAKEN - .42, BAR_TAKEN, BAR_GIVEN, BAR_GIVEN + .26)
    if has:
        # Held out a little way before the bar it gets up to its speed, and let go of it runs out.
        with_it = clamp(t, BAR_TAKEN, BAR_GIVEN) - .055 * (1 - exp(-max(BAR_TAKEN - t, 0) / .055)) + .08 * (1 - exp(-max(t - BAR_GIVEN, 0) / .08))
        x, y, z = bar_end(with_it)
        # Close before the chest the forearm points along the wood: there the fist lies on it at a slant, or the wrist would break.
        round_it = dict(px=.42 * pulse(t, 1.17, 1.24, 1.26, 1.36) - .35 * pulse(t, 1.02, 1.11, 1.13, 1.20), py=-.62 * pulse(t, 1.04, 1.16, 1.22, 1.32), pz=1, long=.10)
        fist = replace(body.left_arm, hx=x, hy=y, hz=z, hold=1, slack=0, elbow=-.80, close=0, **round_it)
        body = body.but(left_arm=replace(body.left_arm, **round_it).blend(fist, has))
    return lifted_foot(body, phase, (.05, .22), (.80, .97), (.270, .050, .30))


def clip_style(name, phase):
    """The posture of a clip at a phase of it, 0 to 1."""
    if name == "TurnsPowder":
        return swing(phase, POWDER)
    if name.startswith("Turns"):
        steep = name.endswith("Steep")
        ability = ABILITIES.index(name.removeprefix("Turns").removesuffix("Steep")) / (len(ABILITIES) - 1)
        return linked_turns(phase, ability, float(steep))
    if name.startswith("Join"):
        return join(phase, float(name == "JoinSteep"))
    if name.startswith("Board"):
        return board(name, phase)
    side = 1 if name.endswith("Right") else -1
    if name in ("SnowploughLeft", "SnowploughRight"):
        return held_turn(side, phase, plough(APEX), .009, 1.5)
    if name in ("ParallelLeft", "ParallelRight"):
        return held_turn(side, phase, swing(APEX, MANNERS["Good", 0]), .012, .7)
    if name in ("CarveLeft", "CarveRight"):
        return held_turn(side, phase, carve(phase), .010, .6)
    from_queue = {"GetUp": get_up, "Stop": stop, "SetOff": set_off, "WaitCold": wait_cold, "WaitTalk": wait_talk, "Instruct": instruct, "PutOnSkis": put_on_skis, "FallOffLift": off_the_lift, "GetUpFront": get_up_from_the_front, "ShakeOff": shake_off, "StepBackIn": step_back_in}
    if name in from_queue:
        return from_queue[name](phase, queue(0))
    if name == "StopSignal":
        return stop_signal(phase, attendant(0))
    simple = {"AtEase": at_ease, "GetOff": get_off, "GlideOut": glide_out, "Lie": lie, "SideStep": side_step, "FallSlide": slide_on_back, "FallSpin": spin_round, "FallTumble": tumble, "FallLoseSki": lose_a_ski, "RunsInto": runs_into, "IsRunInto": is_run_into, "RestOnBack": rest_on_back,
              "RopeTow": rope_tow, "TBarRight": lambda t: t_bar(t, BAR_BELOW).mirror(), "Skate": skate, "DoublePole": double_pole, "Tuck": tuck, "SideSlip": side_slip, "Hop": hop, "Jump": jump, "JumpFar": jump_far, "JumpBad": jump_badly,
              "WalkShoes": walk_shoes, "Stand": stand, "StandWithSkis": stand_with_skis, "TakeSkis": take_skis, "OnFoot": lambda t: empty_handed(walk_shoes(t)), "StandOnFoot": lambda t: empty_handed(stand(t)), "Talk": talk, "SitDown": sit_down, "Sit": sit, "SitTalk": sit_talk, "Eat": eat,
              "Sled": sled, "OnSled": on_sled, "PullRoller": pull_roller, "Shovel": shovel, "FallBack": sit_down_backwards, "FallForward": head_over, "Straight": straight, "Snowplough": snowplough, "Fall": fall, "Queue": queue, "Shuffle": shuffle,
              "Wait": wait, "Chair": chair, "TBar": t_bar, "Walk": lambda t: walk_with_skis(t, "carry"), "WalkUnderArm": lambda t: walk_with_skis(t, "under"), "WalkInHand": lambda t: walk_with_skis(t, "low"), "Attendant": attendant, "AttendantHelp": attendant_help, "AttendantBar": attendant_bar}
    if name not in simple:
        raise ValueError(f"Unknown skier clip {name}")
    return simple[name](phase)


def descent_style(travelled, rate, ability, carving_available):
    """The scripted run's posture: its bends are wide, so half of a full turn is enough for a good skier.

    `travelled` is the path's own clock and `rate` its turn, radians a second towards +X."""
    phase = (PATH_FREQUENCY * travelled / tau - .25) % 1
    if ability < .42:
        return linked_turns(phase, 0, 0)
    tall = straight(travelled * .7 % 1)
    if carving_available:
        side = "Right" if rate >= 0 else "Left"
        return tall.blend(clip_style("Carve" + side, travelled * .7 % 1), clamp(abs(rate) / .19))
    return tall.blend(linked_turns(phase, 2 / 3, 0), .6)


# The centreline is authored in metres. Only the fixture advances its clock.
# The character samples the path analytically, including curvature, with no integration drift.
SLOPE = .18
PATH_FREQUENCY = .86
RUN_START = 9.0
RUN_END = 17.0
GETS_UP_AFTER = 2.10  # seconds on the snow, the fall included
PREVIEW_SECONDS = 25.0


def snow_height(z):
    return -abs(z) * SLOPE


def descent_path(elapsed):
    # Accelerate onto the track over the same second in which steering fades in.
    # The closed form and its first derivative join the constant-speed section.
    ramp = min(elapsed, 1)
    progress = ramp ** 3 - .5 * ramp ** 4 + max(elapsed - 1, 0)
    progress_rate = ramp * ramp * (3 - 2 * ramp)
    z = 5.0 * progress
    frequency = PATH_FREQUENCY
    amplitude = 2.8
    x = amplitude * (1 - cos(frequency * progress)) * .5
    dx = amplitude * frequency * sin(frequency * progress) * .5
    ddx = amplitude * frequency ** 2 * cos(frequency * progress) * .5
    return (x, -z * SLOPE, z), atan2(dx, 5), hypot(dx, 5) * progress_rate, 5 * ddx / (25 + dx * dx) * progress_rate, progress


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
        # Ready for the carrier while it comes up from behind, on it as it takes over.
        ready = .5 * ease((seconds - 1.7) / 1.3) + .5 * board
        style = clip_style("Queue", 0).blend(clip_style("Queue", seconds / 3.2), 1 - ease((seconds - 1.2) / .5))
        if ready > 0:
            style = clip_style("BoardChair" if chair else "BoardBar", ready)
        if seconds > 4.2:
            style = style.blend(clip_style(ride, (seconds - 4.2) / 2.4), ease((seconds - 4.2) / .3))
        style = style.blend(preview_sample(RUN_START, ability, carving_available)[2], dismount)
        z = mix(-5.7, 0, ease((seconds - 3.2) / 5.8))
        elevation = (.78 if chair else 0) * board * (1 - dismount)
        uphill_pitch = -atan(SLOPE) * (1 - board if chair else 1)
        pitch = mix(uphill_pitch, crest_pitch(z), dismount)
        heading = slope_heading(0, pitch)
        position = crest_contact((0, snow_height(z) + elevation, z), heading, style)
        return position, heading, style
    time_down = min(seconds, RUN_END) - RUN_START
    position, yaw, _, rate, progress = descent_path(time_down)
    if seconds < RUN_END:
        style = straight(0).blend(descent_style(progress, rate, ability, carving_available), ease(time_down))
        heading = slope_heading(yaw, crest_pitch(position[2]))
        return crest_contact(position, heading, style), heading, style
    after_run = seconds - RUN_END
    slide = 1.7 * (1 - (1 - clamp(after_run / .72)) ** 2)
    position = add(position, (sin(yaw) * slide, -cos(yaw) * slide * SLOPE, cos(yaw) * slide))
    final_descent = descent_style(progress, rate, ability, carving_available)
    if after_run < .90:
        style = final_descent.blend(clip_style("Fall", after_run / .90), ease(after_run / .25))
    elif after_run < GETS_UP_AFTER:
        style = clip_style("Fall", 1)
    else:
        style = clip_style("GetUp", clamp((after_run - GETS_UP_AFTER) / next(clip.seconds for clip in CLIPS if clip.name == "GetUp")))
    return position, slope_heading(yaw), style
