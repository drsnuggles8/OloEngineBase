"""People on foot: guests in shoes, and the resort's workers.

Metres, seconds, +Y up, +Z forward, +X to the person's own left. Clips here are for
bodies without skis and poles; the ski joints stay on the boots and the pole joints in the hands.
"""

from math import cos, sin, tau

from skier_pose import Arm, Leg, Style, ease, loop, mix


def stride(phase, length, height, stiff=0.0, lean=.05):
    """One walking cycle of two steps, `length` metres long. The left heel lands at phase 0."""
    STANCE = .60

    def leg(t):
        # On the ground the foot goes back at the walking speed; then it swings through.
        ahead = .30 * length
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
        # Opposite its own leg.
        return Arm(x=.235, y=-.490 + .03 * sin(tau * (t + .75)) ** 2, z=.055 - .16 * cos(tau * (t - .02)), slack=1)

    other = phase + .5
    bob = -cos(2 * tau * (phase - .02))
    side = sin(tau * (phase - .03))
    return Style(height=height + .017 * bob, x=.022 * side, z=.010, hip_pitch=lean * .5, hip_yaw=-.11 * cos(tau * phase),
                 hip_roll=.045 * sin(tau * (phase - .02)), pitch=lean + .012 * bob, yaw=.10 * cos(tau * (phase - .03)), roll=-.020 * side,
                 nod=.04 - .010 * bob, look=.02 * side, boots=1,
                 left=leg(phase), right=leg(other).mirror(), left_arm=arm(phase), right_arm=arm(other).mirror())
