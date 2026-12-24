"""Each measure on a movement that is known to be good and on the same one broken on purpose (#1748).

A measure that stays quiet on the broken one measures nothing. The good ones are as plain as can be: somebody who
stands, rides straight on or walks at the clip's own speed.
"""

from dataclasses import replace
from math import atan, cos, degrees, sin

import numpy as np

import measure
from game import Moment
from limits import LIMITS, verdict
from measure import J, measure as measured, turned
from movements import Movement, clip, slope
from rig import about, qmul


def still(name="Queue", phase=0.0, **more):
    return Movement("still " + name, "", 2.0, lambda t: Moment(np.zeros(3), 0.0, name, phase), None, **more)


def bent(joint, axis, degrees, name="Queue", **more):
    """Somebody who stands, one joint and what hangs on it turned further about its own axis."""
    return still(name, **more), lambda s: turn_limb(s, joint, axis, np.radians(degrees))


def turn_limb(s, joint, axis, angle):
    below = {J[joint]}
    for i, parent in enumerate(measure.BODY.parent):
        if parent in below:
            below.add(i)
    for place, turn in ((s.place, s.turn), (s.own_place, s.own_turn)):
        q = about(turned(turn[:, J[joint]], axis), np.full(len(s.times), angle))
        centre = place[:, J[joint]].copy()
        for i in below:
            place[:, i] = centre + turned(q, place[:, i] - centre)
            turn[:, i] = qmul(q, turn[:, i])


def moved(joint, by, name="Queue", **more):
    def change(s):
        for place in (s.place, s.own_place):
            place[:, J[joint]] += by
    return still(name, **more), change


def cases():
    walk = clip("WalkShoes", 1.0, tags=("boots", "bare"))
    ride = clip("Straight", 6.2, .17)

    def skewed(t):
        m = ride.moment(t)
        return replace(m, yaw=m.yaw + .8)

    def lifted(by):
        def moment(t):
            m = ride.moment(t)
            return replace(m, place=m.place + (0, by, 0))
        return moment

    def skips(t):
        m = ride.moment(t)
        return replace(m, clip="Straight" if t < 1.5 else "Queue", phase=m.phase if t < 1.5 else 0)

    # Round a bend of 15 m at 7 m/s: whoever leans by atan(v v / r g) is in balance, that is all there is to it.
    bend = Movement("rides round a bend", "", 2.0, lambda t: Moment(np.array([15 * (1 - cos(7 * t / 15)), 0, 15 * sin(7 * t / 15)]), 7 * t / 15, "Straight", 0), None)

    down = ((0, 9),)
    lying = Movement("lies", "", 1.0, lambda t: Moment(np.zeros(3), 0, "GetUp", 0), slope(0), (), down=down)
    drop = Movement("drops", "", 1.0, lambda t: Moment(np.array([0, 3 - .5 * 9.81 * t * t, 0]), 0, "GetUp", 0), None, (), down=down)
    # limit, good, broken, what is done to the pose of the broken one, what is broken
    return [
        ("pole slides cm", still(), replace(still(), moment=lambda t: Moment(np.array([0, 0, .5 * t]), 0, "Queue", 0)), None, "stands with planted poles and moves half a metre a second"),
        ("boot slides cm", still("Stand", tags=("boots", "bare")), replace(walk, moment=lambda t: replace(walk.moment(t), place=np.array([0, 0, 1.3 * t]))), None, "walks a third faster than its legs"),
        ("ski sideways m/s", still(), replace(still(), moment=lambda t: Moment(np.array([.6 * t, 0, 0]), 0, "Queue", 0)), None, "stands and moves aside"),
        ("ski back cm", still(), replace(still(), moment=lambda t: Moment(np.array([0, 0, -.3 * t]), 0, "Queue", 0)), None, "slides back"),
        ("ski off its way deg", ride, replace(ride, moment=skewed), None, "rides 46 degrees across its way"),
        ("under the snow cm", ride, replace(ride, moment=lifted(-.05)), None, "5 cm lower"),
        ("above the snow cm", ride, replace(ride, moment=lifted(.05)), None, "5 cm higher"),
        ("body in the snow cm", lying, replace(lying, moment=lambda t: Moment(np.array([0, -.15, 0]), 0, "GetUp", 0)), None, "lies 15 cm lower"),
        ("body over the snow cm", lying, replace(lying, moment=lambda t: Moment(np.array([0, .10, 0]), 0, "GetUp", 0)), None, "lies 10 cm higher"),
        ("jump of a hand cm", ride, replace(ride, moment=skips), None, "from riding to standing in one picture"),
        ("jump of the body cm", ride, replace(ride, moment=skips), None, "the same"),
        ("jump of a turn deg", ride, replace(ride, moment=skips), None, "the same"),
        ("knee bend", still(), *bent("LeftLeg", (1, 0, 0), 140), "the shin folded up"),
        ("knee over-straight", still(), *bent("LeftLeg", (1, 0, 0), -60), "the shin forwards"),
        ("shin twist", still(), *bent("LeftFoot", (0, 1, 0), 70), "the boot turned out"),
        ("boot forward lean", still(), *bent("LeftFoot", (1, 0, 0), -60), "the toes up"),
        ("boot back lean", still(), *bent("LeftFoot", (1, 0, 0), 50), "the toes down"),
        ("boot sideways", still(), *bent("LeftFoot", (0, 0, 1), 40), "the boot on its edge under a straight shin"),
        ("hip bend", still(), *bent("LeftUpLeg", (1, 0, 0), -140), "the thigh at the chest"),
        ("hip back", still(), *bent("LeftUpLeg", (1, 0, 0), 70), "the thigh behind"),
        ("legs apart", still(), *bent("LeftUpLeg", (0, 0, 1), 60), "the leg out to the side"),
        ("legs crossed", still(), *bent("LeftUpLeg", (0, 0, 1), -50), "the leg across"),
        ("trunk bow", still(), *bent("Chest", (1, 0, 0), 90), "folded"),
        ("trunk back", still(), *bent("Chest", (1, 0, 0), -50), "bent back"),
        ("trunk side", still(), *bent("Chest", (0, 0, 1), 50), "bent aside"),
        ("trunk twist", still(), *bent("Chest", (0, 1, 0), 70), "wrung"),
        ("head turn", still(), *bent("Head", (0, 1, 0), 100), "an owl"),
        ("head down", still(), *bent("Head", (1, 0, 0), 80), ""),
        ("head up", still(), *bent("Head", (1, 0, 0), -85), ""),
        ("head side", still(), *bent("Head", (0, 0, 1), 60), ""),
        ("elbow bend", still(), *bent("LeftForeArm", (1, 0, 0), -90), "the hand at the shoulder"),
        ("elbow over-straight", still("Stand"), *bent("LeftForeArm", (1, 0, 0), 60, "Stand"), "the forearm backwards"),
        ("arm back", still(), *bent("LeftArm", (1, 0, 0), 90), "the arm up behind"),
        ("wrist bend", still(), *bent("LeftHand", (1, 0, 0), 100), ""),
        ("limb in body cm", still(), *moved("LeftHand", (-.25, .10, -.15)), "the left hand in the belly"),
        ("leg in leg cm", still(), *moved("LeftUpLeg", (-.16, 0, -.05)), "the left thigh in the right one"),
        ("pole in body cm", still(), *moved("LeftPole", (-.18, 0, -.20)), "the pole through the thigh"),
        ("ski in ski cm", still(), *moved("LeftSki", (-.20, 0, 0)), "the left ski where the right one is"),
        ("hand m/s", ride, replace(ride, moment=lambda t: replace(ride.moment(t), clip="DoublePole", phase=(t * 3) % 1)), None, "poles six times as fast as anybody"),
        ("head turns deg/s", still(), replace(still(), moment=lambda t: Moment(np.zeros(3), 0, "Wait", (t * 1.5) % 1)), None, "looks round nine times as fast"),
        ("trunk turns deg/s", still(), replace(still(), moment=lambda t: Moment(np.zeros(3), 1.5 * sin(5 * t), "Queue", 0)), None, "swings to and fro"),
        ("hips up or down m/s", still(), replace(still(), moment=lambda t: Moment(np.zeros(3), 0, "Hop", (t * 5) % 1)), None, "hops four times as fast"),
        ("steps a second", replace(walk, steps=1.54), replace(walk, steps=4.0), None, ""),
        ("clip faster", replace(walk, pace=1.1), replace(walk, pace=2.0), None, ""),
        ("clip slower", replace(walk, pace=.9), replace(walk, pace=.4), None, ""),
        ("off balance cm", still(), replace(bend, moment=bend.moment), None, "rides round a bend bolt upright"),
        ("falls faster than g", drop, replace(drop, moment=lambda t: Moment(np.array([0, 3 - 9.81 * t * t, 0]), 0, "GetUp", 0)), None, "twice as fast as a stone"),
    ]


def run():
    """0 if every measure lets the good one pass and catches the broken one."""
    whole = measure.series
    failed = 0
    # The bend again, leaning as much as it takes.
    good, broken, *_ = next(c[1:] for c in cases() if c[0] == "off balance cm")

    def leaning(movement, *rest, **more):
        s = whole(movement, *rest, **more)
        turn_limb(s, "Root", (0, 0, 1), -atan(49 / 15 / 9.81))
        return s
    away, _, middle, push = measure.balance(leaning(broken))
    found = 100 * float(np.nanmax(away[12:-12]))
    fine = verdict("off balance cm", found) == 0
    failed += not fine
    print(f"{'ok  ' if fine else 'FAIL'} {'off balance cm':24} good {found:8.2f}  the same bend with the {degrees(atan(49 / 15 / 9.81)):.0f} degrees of lean it takes")
    for limit, good, broken, change, what in cases():
        first = measured(good).get(limit, (0, 0, ""))[0]
        if change:
            def series(movement, *rest, change=change, **more):
                s = whole(movement, *rest, **more)
                change(s)
                return s
            measure.series = series
        try:
            second = measured(broken).get(limit, (0, 0, ""))[0]
        finally:
            measure.series = whole
        fine, caught = verdict(limit, first) == 0, verdict(limit, second) == 2
        if limit == "off balance cm" and not what:
            caught = True  # only that somebody who stands is in balance
        failed += not (fine and caught)
        print(f"{'ok  ' if fine and caught else 'FAIL'} {limit:24} good {first:8.2f}  broken {second:8.2f}  ({LIMITS[limit][0]} / {LIMITS[limit][1]})  {what}")
    print("every measure passes the good one and catches the broken one" if not failed else f"{failed} measures fail")
    return failed
