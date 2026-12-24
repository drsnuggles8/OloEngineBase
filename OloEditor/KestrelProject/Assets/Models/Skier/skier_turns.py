"""How people ski: linked turns by ability and steepness, and what lies between turns.

A turn is generated from a `Manner`, not drawn: the path it follows, how far the skier
comes down and up, where hips, shoulders and hands go. `linked_turns(phase, ability, steep)`
is the whole family; the clips are samples of it. Later equipment, or a snowboard's
sideways stance, is another function that returns a `Style`: nothing below the Style knows about skis side by side.
"""

from dataclasses import dataclass
from math import atan, atan2, cos, hypot, sin, tau

from skier_pose import Arm, Leg, Style, ease, loop, mix, poses, pulse, ripple, track


def alt(phase, *keys):
    """A number that changes sides with the turn: keys over the first half, the second mirrors them."""
    return loop(phase, *keys, *((t + .5, -v) for t, v in keys))


def both(phase, *keys):
    """A number that is the same in both turns: keys over the first half."""
    return loop(2 * phase, *((2 * t, v) for t, v in keys))


def legs_and_arms(phase, leg, arm):
    """The left side from its own keys, the right side half a cycle later and mirrored."""
    phase, other = phase % 1, (phase + .5) % 1
    return dict(left=leg(phase), right=leg(other).mirror(), left_arm=arm(phase), right_arm=arm(other).mirror())


# ── The way down ─────────────────────────────────────────────────────────────

@dataclass(frozen=True)
class Manner:
    """A way of turning. Two turns take `length` metres of the run and swing `width` metres to
    either side: aside = width * sin(tau * phase). The game puts the skier on that line."""
    length: float
    width: float
    seconds: float         # for the two turns at an ordinary speed
    tall: float = .893     # the pelvis between turns, and at the bottom of one: the knees never lock
    low: float = .752
    inside: float = .150   # the hips towards the inside of the turn
    feet: float = .092     # half the distance between the boots
    edge: float = .40
    skid: float = .19      # the skis turned further than the way they go
    face: float = .50      # the shoulders stay this much down the hill while the skis turn across
    lean: float = .17      # the trunk's own lean into the turn: less than the legs', never away from it
    late: float = 0        # the pressure held into the end of the turn
    touch: float = 0       # instead of a plant the pole is swung forward this much and only brushes the snow: at more than
                           # a few metres a second one that stuck would be snatched away
    bow: float = .39       # the trunk forward at the bottom
    hop: float = .030      # the skis lifted where the edges change
    reach: float = 1.0     # how far the pole swings out for its plant
    flick: float = .40     # when it leaves its trail for that, in cycles: a wrist needs its fifth of a second
    hands: float = .390    # out from the middle, and below the shoulders
    drop: float = -.400
    ahead_of: float = .270  # the hands in front of the shoulders
    uneven: float = 1.0     # the outside hand low and forward, the inside one high
    ahead: float = .16     # how far down its line it looks, in cycles
    sink: float = 0        # the skis under a deep snow's surface at the bottom of the turn
    back: float = 0        # the weight back, off the tips

    def heading(self, phase):
        return atan(self.width * tau / self.length * cos(tau * phase))

    def gaze(self, phase, ahead=None):
        """The head's turn that looks at the place it will reach `ahead` cycles from now."""
        a = ahead or self.ahead
        return atan2(self.width * (sin(tau * (phase + a)) - sin(tau * phase)), self.length * a) - self.heading(phase)

    def path(self, distance, start=0.0):
        """Aside, heading and phase after `distance` metres of the run."""
        phase = start + distance / self.length
        return self.width * sin(tau * phase), self.heading(phase), phase

    @property
    def travel(self):
        """Metres the skier goes in a cycle where it crosses the run, the way sideways included."""
        return hypot(self.length, self.width * tau)

    def passed(self, point, start, phase):
        """Where a point on the snow is for the skier at `phase` that was at `point` (x, z) for it at `start`."""
        def turned(x, z, angle):
            return x * cos(angle) + z * sin(angle), z * cos(angle) - x * sin(angle)

        x, z = turned(*point, self.heading(start))
        x += self.width * (sin(tau * start) - sin(tau * phase))
        z += self.length * (start - phase)
        return turned(x, z, -self.heading(phase))


# Ability down the page, gentle and steep ground across it. On steep ground a beginner
# crosses the hill in fear, an expert goes straight down it in quick short swings.
# As long as they have to be at the speed the game skis at (SPEEDS): then a bend pulls with a third of a
# skier's weight for a beginner and with nearly all of it for a racer, and they lean as far as that takes.
SPEEDS = {"Beginner": 5.1, "Intermediate": 5.9, "Good": 7.0, "Expert": 8.3}  # metres a second along the run
ABILITIES = ("Beginner", "Intermediate", "Good", "Expert")
MANNERS = {
    ("Beginner", 0): Manner(36, 2.8, 7.0, ahead=.06),
    ("Beginner", 1): Manner(40, 3.4, 7.8, ahead=.06),
    ("Intermediate", 0): Manner(34, 3.6, 5.8, ahead=.10),
    ("Intermediate", 1): Manner(36, 4.0, 6.2, ahead=.10),
    # Works for its turns: well down, well up, the feet a hand apart, the shoulders swinging along.
    ("Good", 0): Manner(35, 4.0, 5.0, tall=.898, low=.755, inside=.300, feet=.112, edge=.60, skid=.20, face=.40, lean=.21, bow=.38, hop=.012, touch=.25,
                        drop=-.400, reach=1.0),
    ("Good", 1): Manner(32, 3.2, 4.6, tall=.880, low=.768, inside=.275, feet=.100, edge=.60, skid=.26, face=.55, lean=.21,
                        late=.015, bow=.34, hop=.012, uneven=1.2, reach=1.1, touch=.50, back=.080, hands=.400, drop=-.385),
    # The legs far out, one ski against the other, the body in one line with them, the arms open and low.
    ("Expert", 0): Manner(41, 4.6, 5.0, tall=.893, low=.772, inside=.360, feet=.078, edge=.74, skid=.08, face=.45, lean=.29, touch=.25, back=.030,
                          bow=.22, hop=0, uneven=.60, reach=.95, hands=.410, drop=-.420, ahead=.20),
    ("Expert", 1): Manner(19, 1.0, 2.3, tall=.885, low=.826, inside=.290, feet=.085, edge=.60, skid=.30, face=.80, lean=.23,
                          bow=.22, hop=.010, uneven=.45, reach=.75, touch=.24, back=.075, flick=.31, hands=.390, drop=-.400, ahead=.75),
}
# In deep snow a good skier bobs: down into it, up and nearly out of it, the tips held up.
POWDER = Manner(15, 1.7, 2.4, tall=.925, low=.690, inside=.110, feet=.072, edge=.24, skid=.10, face=.60, lean=.10, bow=.32, hop=.050, reach=.9,
                hands=.400, drop=-.330, ahead=.40, sink=.130, back=.045)
TRAIL = dict(px=.36, py=-.56, pz=-.75)


def lived_in(style, u, chatter=1.0, side=1.0):
    """What no two turns share: everybody has a better side, and the snow is never glass. The skis chatter where
    they are pressed hardest, the knees take it up and the hands follow late."""
    pressed = .35 + .65 * (.5 - .5 * cos(2 * tau * (u - .04)))
    bumps = ripple(u, (7, .8, .13), (11, .6, .47), (17, .45, .81)) * pressed * chatter
    late = ripple(u - .012, (7, .8, .13), (11, .6, .47), (17, .45, .81)) * pressed * chatter
    better = side * sin(tau * (u - .03))
    return style.add(
        height=-.020 * better + .0060 * bumps, x=-.022 * abs(better) * better, z=.0030 * bumps, pitch=.040 * better - .006 * late, roll=.034 * better + .005 * late,
        yaw=.050 * better, nod=.006 * late, look=.03 * better, left_edge=.030 * bumps, right_edge=.030 * late, left_yaw=.006 * late, right_yaw=-.006 * bumps,
        left_arm_y=.030 * better + .009 * late, right_arm_y=.042 * better - .008 * bumps, left_arm_x=.020 * better, left_arm_z=.022 * better, right_arm_z=-.030 * better)


def swing(u, m):
    """Parallel turns of the 1950s: the feet together, down through the turn and up out of it, one line
    from the skis to the head into the turn, a little bent at the hip, a pole for every turn. Measured against
    a film of the Middlebury College ski team, about 1940 (README)."""
    drop, s = m.tall - m.low, m.late
    height = m.tall - drop * (.5 - .5 * cos(2 * tau * (u - .02 - .5 * s)))
    # As much as the bend pulls, and that goes to and fro like the path itself.
    into = sin(tau * (u - .25 * s))
    inside = -m.inside * into
    facing = -m.face * m.heading(u - .015)

    def leg(t):
        # Outside in the first half, inside in the second.
        out = .45 * m.inside * sin(tau * (t - .25 * s))
        light = pulse((t - .5) % 1, .005, .055, .070, .150)
        both_light = pulse((t + .06) % .5, .015, .055, .070, .125)
        deep = m.sink * (.5 - .5 * cos(2 * tau * (t - .03)))
        return Leg(x=m.feet + out + .008 * light, y=m.hop * (.5 * light + .5 * both_light * min(m.hop / .05, 1)) - deep,
                   z=loop(t, (.02, .030), (.14, -.020), (.32, -.045), (.47, -.020), (.60, .035), (.80, .070), (.94, .055)),
                   yaw=m.skid * alt(t, (.0, .16), (.08, -.50), (.22, -1), (.35 + s, -.85), (.45, -.22)),
                   edge=-m.edge * sin(tau * (t - .25 * s)),
                   tip=-m.hop * .7 * light + m.sink * .9 * (.4 + .6 * cos(2 * tau * (t - .03))), knee=alt(t, (.02, 0), (.12, -.16), (.30, -.34), (.43, -.16)))

    def arm(t):
        # This side's pole is planted at half the cycle, for the turn towards it.
        # The point stays where it went in for half a metre of the skier's way, which here is across the run.
        stays = .484 + .5 / m.travel
        plant = pulse(t, .464, .484, stays, stays + .024) if not m.touch else 0
        r = m.touch or m.reach
        tx, tz = m.passed((m.hands + .13, .28 + .24 * r), .480, t)
        upright = m.flick + .56 * (.474 - m.flick)
        # Outside in the first half it is low and ahead, inside in the second it is high and further back.
        e = m.uneven
        return Arm(x=m.hands + loop(t, (.10, .005), (.30, .030), (.44, -.015), (.53, -.005), (.74, .055 + .060 * e), (.92, .010)),
                   y=m.drop + e * loop(t, (.02, -.030), (.26, -.060), (.40, -.020), (.55, .010), (.76, .060), (.92, .015))
                   + r * loop(t, (.08, .0), (.32, .0), (.45, .125), (.49, .115), (.56, .030), (.66, .0), (.85, .0)),
                   z=m.ahead_of + e * loop(t, (.06, .0), (.26, .055), (.40, .020), (.60, -.010), (.78, -.075), (.94, -.030))
                   + r * loop(t, (.08, .0), (.32, .0), (.47, .120), (.54, .090), (.66, .0), (.85, .0)),
                   px=loop(t, (.10, .46), (m.flick - .06, .52), (upright, .50), (.474, .20), (.55, .30), (.66, .40), (.80, .38)),
                   py=loop(t, (.05, -.54), (m.flick - .10, -.52), (m.flick, -.58), (upright, -.78), (.474, -.90), (.53, -.80), (.62, -.58), (.80, -.54)),
                   pz=loop(t, (.05, -.66), (m.flick - .10, -.68), (m.flick, -.60), (upright, -.10), (.474, .42 * r), (.53, -.46), (.62, -.74), (.80, -.70)),
                   elbow=loop(t, (.10, -.12), (.30, -.10), (.47, -.24), (.76, -.42)),
                   tx=tx, tz=tz, plant=plant)

    return Style(
        height=height - .6 * m.sink * (.5 - .5 * cos(2 * tau * (u - .03))), x=inside, z=-.022 - m.back - .42 * (.893 - height) + .035 * both(u, (.0, 1), (.12, .1), (.38, 0)),
        hip_pitch=.13 + .55 * (.893 - height), hip_yaw=.36 * facing, hip_roll=.55 * m.lean * into,
        pitch=both(u, (.02, .20), (.18, mix(.20, m.bow, .5)), (.33 + s, m.bow), (.44, mix(.20, m.bow, .5))), yaw=facing,
        roll=m.lean * into,
        nod=both(u, (.0, .10), (.25, .05)), look=m.gaze(u), tilt=.35 * m.lean * into, **legs_and_arms(u, leg, arm))


def plough(u, steep=0.0):
    """A beginner's linked snowplough turns: sitting back, bent at the waist, arms stiff and wide,
    shoulders steering, eyes on the ski tips. On steep ground it clings to the hill."""
    m = MANNERS["Beginner", round(steep)]

    def g(gentle, on_steep):
        return mix(gentle, on_steep, steep)

    def leg(t):
        # Outside in the first half: pressed and turned in. The other one drifts along. The wedge
        # is never the same for long: it opens when it gets fast and lets go again.
        opens = ripple(t, (3, .6, .15), (5, .6, .55), (9, .45, .3))
        wide = .026 + g(0, .040) + .030 * opens
        return Leg(x=wide + loop(t, (.05, .315), (.27, .345), (.52, .305), (.77, .290)), z=loop(t, (.0, .02), (.27, -.03), (.77, .04)),
                   yaw=-g(0, .045) - .058 * ripple(t - .015, (3, .6, .15), (5, .6, .55), (9, .45, .3)) + loop(t, (.02, -.25), (.26, -.315), (.52, -.24), (.77, -.205)),
                   edge=loop(t, (.02, -.12), (.27, -.22), (.52, -.10), (.77, -.04)) - g(0, .10),
                   knee=loop(t, (.02, -.32), (.27, -.46), (.52, -.32), (.77, -.24)))

    def arm(t):
        # Across a steep hill the arm above (t = 0) feels for the snow and the one below flies up.
        shiver = ripple(t, (4, .022, .3), (7, .022, .1), (11, .014, .4), (15, .008, .7)) * g(1, 1.5)
        jerk = pulse(t, .115, .135, .150, .200) - .7 * pulse(t, .385, .405, .415, .460) + .8 * pulse(t, .890, .910, .925, .975)
        return Arm(x=mix(loop(t, (.0, .42), (.27, .40), (.60, .44)), loop(t, (.0, .45), (.25, .48), (.50, .54), (.75, .50)), steep) + .03 * jerk,
                   y=mix(loop(t, (.0, -.31), (.27, -.36), (.60, -.27)), loop(t, (.0, -.42), (.25, -.29), (.50, -.10), (.72, -.19)), steep) + shiver + .085 * jerk,
                   z=mix(loop(t, (.0, .25), (.27, .32), (.60, .20)), loop(t, (.0, .24), (.27, .34), (.52, .12)), steep) + .5 * shiver,
                   elbow=.30, px=.34, py=-.56, pz=-.74)

    height = both(u, (.03, .812), (.27, .768), (.44, .800)) - g(0, .055) + g(1, 1.4) * ripple(u, (5, .007, .4), (8, .007, .1), (13, .004, .6))
    # Crossing the hill it looks down it, and wishes it had not.
    peek = alt(u, (.02, 0), (.36, 0), (.415, 1), (.445, .9), (.485, 0))
    # Upright between its skis, a little into the turn; on the steep it clings to the hill.
    hill = steep * alt(u, (.0, 1), (.12, .75), (.25, .0), (.36, -.70))
    return Style(
        height=height, x=g(1, 1.0) * alt(u, (.04, -.010), (.27, -.085), (.44, -.040)) + .040 * hill, z=-.145 - g(0, .060), hip_pitch=g(.24, .12),
        hip_yaw=alt(u, (.03, .04), (.30, -.10), (.43, -.08)), hip_roll=alt(u, (.03, .0), (.27, .03)) - .03 * hill,
        pitch=both(u, (.03, .47), (.27, .55), (.44, .49)) + g(0, .06) + g(1, 1.6) * ripple(u, (5, .018, .2), (8, .016, .5), (13, .008, .8)),
        yaw=g(1, .5) * alt(u, (.0, .10), (.12, -.08), (.27, -.28), (.42, -.22)) + .16 * hill,
        roll=alt(u, (.03, .0), (.27, .05), (.44, .02)) - .08 * hill + g(1, 1.5) * ripple(u, (4, .020, .6), (7, .018, .2), (11, .008, .4)),
        # Down at the tips, and once a turn a quick look at where it is going.
        nod=both(u, (.01, .50), (.08, .48), (.14, .10), (.21, .12), (.29, .50)) + g(0, .06), look=mix(.25, 1, both(u, (.02, 0), (.16, 1), (.30, 0))) * m.gaze(u) + .55 * peek,
        tilt=alt(u, (.03, 0), (.27, .03)), **legs_and_arms(u, leg, arm)).add(nod=-.26 * abs(peek), pitch=-.05 * abs(peek), height=.010 * abs(peek))


def plough_turns(u, steep=0.0):
    # In the second turn it nearly goes over and catches itself with its arms.
    fright, after = pulse(u, .60, .66, .69, .82), pulse(u, .66, .72, .75, .90)
    more = mix(1, .7, steep)
    return plough(u, steep).add(
        x=-.045 * fright, roll=more * (.10 * fright - .04 * after), pitch=-.16 * fright + .05 * after,
        left_arm_y=more * .30 * fright, left_arm_x=.07 * fright, left_arm_z=-.12 * fright, right_arm_y=-.10 * fright + .10 * after,
        right_arm_x=-.06 * fright, nod=-.20 * fright, left_y=.035 * fright, left_edge=.05 * fright)


def stem_turns(u, steep=0.0):
    """The turn of most holiday skiers: across the hill with the skis together, the upper one stemmed
    out, the weight thrown on it with a swing of the shoulders, and the other ski lifted in beside it.
    On steep ground the skis slip sideways between turns, the stem is wider and the body stiffer."""
    m = MANNERS["Intermediate", round(steep)]

    def g(gentle, on_steep):
        return mix(gentle, on_steep, steep)

    slip = steep * .30 * alt(u, (.0, .55), (.10, .0), (.25, -.10), (.36, -.85), (.45, -1.0))

    def leg(t):
        # Stems out before its own turn (t = 0), carries the first half and closes in the second.
        step = pulse(t, -.15, -.10, -.09, -.045) + pulse(t, .85, .90, .91, .955)
        close = pulse(t, .66, .705, .73, .775)
        own = steep * .30 * alt(t, (.0, .55), (.10, .0), (.25, -.10), (.36, -.85), (.45, -1.0))
        return Leg(x=loop(t, (.03, .350), (.13, .330), (.27, .190), (.40, .110), (.62, .130), (.76, .095), (.85, .095), (.96, .340)) + g(0, .015),
                   y=.035 * step + .060 * close,
                   z=loop(t, (.0, .03), (.20, -.02), (.40, -.04), (.62, .01), (.80, .06)),
                   yaw=g(1, 1.12) * loop(t, (.02, -.285), (.12, -.265), (.27, -.150), (.42, .0), (.62, -.10), (.75, .0), (.85, .0), (.96, -.27)) + own,
                   edge=g(1, 1.15) * loop(t, (.0, -.10), (.14, -.30), (.30, -.44), (.43, -.20), (.62, .06), (.80, .32), (.90, .10)),
                   tip=.05 * close, knee=loop(t, (.05, -.26), (.25, -.28), (.45, -.05), (.75, .12), (.90, 0)))

    def arm(t):
        # The outside arm swings round with the shoulders.
        return Arm(x=loop(t, (.0, .35), (.16, .29), (.28, .28), (.44, .31), (.72, .34), (.90, .35)) + g(0, .04),
                   y=loop(t, (.0, -.40), (.18, -.31), (.42, -.42), (.72, -.39)) + g(0, .04) + ripple(t, (5, .012, .7), (8, .013, .2), (13, .007, .5)),
                   z=loop(t, (.93, .16), (1.0, .20), (1.18, .43), (1.29, .41), (1.45, .30), (1.70, .24)),
                   elbow=.10, px=.40, py=-.53, pz=loop(t, (.0, -.76), (.2, -.60), (.5, -.74)))

    height = both(u, (.055, .880), (.17, .840), (.30, .790), (.38, .820), (.445, .795)) - g(0, .025)
    hill = steep * alt(u, (.0, 1), (.09, .3), (.22, -.2), (.36, -.8))
    sway = ripple(u, (5, .7, .2), (8, .6, .6), (13, .35, .1))
    return Style(
        height=height + .005 * sway, x=.006 * sway + alt(u, (.0, -.01), (.09, .035), (.19, -.120), (.30, -.225), (.39, -.170), (.46, -.045)) + .030 * hill,
        z=-.035 - .45 * (.90 - height) - g(0, .085), hip_pitch=.14 + .4 * (.90 - height),
        hip_yaw=alt(u, (.0, .06), (.12, -.14), (.25, -.20), (.40, -.05)) + .5 * slip, hip_roll=alt(u, (.0, 0), (.10, -.03), (.28, .08), (.40, .05)),
        pitch=both(u, (.06, .22), (.20, .30), (.31, .36), (.42, .33)) + g(0, .05) + .014 * sway,
        yaw=g(1, .85) * alt(u, (.0, .22), (.08, -.08), (.19, -.44), (.29, -.36), (.42, -.14)) + .35 * slip,
        roll=alt(u, (.0, 0), (.10, -.03), (.27, .13), (.40, .07)) - .05 * hill + .016 * ripple(u, (4, .7, .5), (7, .6, .1), (11, .35, .8)),
        nod=both(u, (.0, .10), (.14, .16), (.30, .08)) + g(0, .12), look=m.gaze(u),
        tilt=alt(u, (.0, 0), (.12, -.02), (.28, .05)), **legs_and_arms(u, leg, arm))


def linked_turns(phase, ability, steep):
    """Two turns by anybody anywhere: ability 0 (first day) to 1 (racer), steep 0 (nursery slope) to 1."""
    def at(name, s):
        if name == "Beginner":
            return lived_in(plough_turns(phase, s), phase, 1.0, -.6)
        if name == "Intermediate":
            return lived_in(stem_turns(phase, s), phase, 1.0, 1.4)
        return lived_in(swing(phase, MANNERS[name, s]), phase, (.8 if name == "Good" else .5) + .5 * s, 1.7 if name == "Good" else .7 + .4 * s)

    place = max(0.0, min(ability, 1.0)) * (len(ABILITIES) - 1)
    first = min(int(place), len(ABILITIES) - 2)
    rows = [at(ABILITIES[k], 0) if steep <= 0 else at(ABILITIES[k], 1) if steep >= 1 else at(ABILITIES[k], 0).blend(at(ABILITIES[k], 1), steep)
            for k in (first, first + 1)]
    share = place - first
    return rows[0] if share <= 0 else rows[1] if share >= 1 else rows[0].blend(rows[1], share)


# ── Into the turns and out of them ───────────────────────────────────────────

TURN_JOINT = .5  # the phase of every linked-turns clip at which the game leaves it or comes to it


def join(phase, steep):
    """From riding straight into the linked turns of each ability and back: an odd eighth is Turns<Ability> at
    TURN_JOINT, the even ones beside it are Straight, and the first of all is Snowplough, for a beginner's fall.
    The game plays one eighth, forwards or backwards, wherever a skier begins to turn, stops turning or falls."""
    eighth = min(int(phase * 8), 7)

    def at(k):
        return linked_turns(TURN_JOINT, (k // 2) / (len(ABILITIES) - 1), steep) if k % 2 else straight(0) if k else snowplough(0)

    return at(eighth).blend(at(eighth + 1), ease(phase * 8 - eighth))


# ── One posture at a time ────────────────────────────────────────────────────

APEX = .29


def held_turn(side, phase, apex, depth, wobble):
    """A turn that goes on: the pose at its middle, alive with the snow under the skis. `side` +1 turns towards +X."""
    bump = ripple(phase, (1, 1.0, .1), (2, .55, .35), (3, .35, .8))
    quick = ripple(phase, (2, .7, .2), (4, .4, .55), (5, .3, .1))
    late = ripple(phase - .06, (1, 1.0, .1), (2, .55, .35), (3, .35, .8))
    held = apex.add(height=depth * bump, z=-.3 * depth * bump, pitch=-.8 * depth * late, yaw=.05 * wobble * quick,
                    roll=.030 * wobble * quick, nod=.02 * late, look=.05 * ripple(phase, (1, 1, .6)),
                    left_edge=.05 * wobble * quick, right_edge=.05 * wobble * ripple(phase, (2, .6, .4), (3, .5, .1)),
                    left_z=.012 * bump, right_z=-.012 * bump,
                    left_arm_y=.016 * late + .010 * quick, right_arm_y=.014 * late - .012 * quick,
                    left_arm_pz=.05 * quick, right_arm_pz=-.05 * quick)
    return held if side < 0 else held.mirror()


def straight(phase):
    """Straight down: tall and loose, the knees taking up the snow before the body notices it."""
    bump = ripple(phase, (1, 1.0, 0), (2, .60, .30), (3, .40, .75))
    late = ripple(phase - .07, (1, 1.0, 0), (2, .60, .30), (3, .40, .75))
    sway = ripple(phase, (1, 1.0, .20), (2, .4, .6))
    height = .858 + .013 * bump
    leg = Leg(x=.088, knee=.02)
    return Style(height=height, x=.010 * sway, z=-.050 - .35 * (height - .858), hip_pitch=.15, hip_roll=-.012 * sway,
                 pitch=.30 - .020 * late, roll=.010 * sway, yaw=.03 * sway, nod=.05 - .012 * late,
                 look=.09 * ripple(phase, (1, 1, .55)),
                 left=leg.but(z=.030 + .012 * sway), right=leg.but(z=-.020 - .012 * sway).mirror(),
                 left_arm=Arm(x=.325 + .008 * sway, y=-.405 + .018 * late, z=.290 + .010 * bump, elbow=.12, **TRAIL),
                 right_arm=Arm(x=.330 - .008 * sway, y=-.415 + .015 * late - .006 * sway, z=.280 - .008 * bump, elbow=.12, **TRAIL).mirror())


def snowplough(phase):
    """A beginner's straight snowplough: knees in, weight back, both arms out for balance."""
    calm = plough(.27).blend(plough(.77), .5)
    shake = ripple(phase, (1, 1.0, .1), (3, .5, .4), (5, .35, .8))
    quick = ripple(phase, (2, .7, .5), (5, .5, .1), (7, .4, .6))
    return calm.add(height=.008 * shake, x=.014 * ripple(phase, (1, 1, .3), (2, .4, .7)), roll=.030 * quick, pitch=.018 * shake,
                    yaw=.04 * ripple(phase, (1, 1, .8)), nod=-.36 * pulse(phase, .42, .52, .64, .76), look=.10 * quick,
                    left_arm_y=.035 * quick, right_arm_y=-.030 * quick, left_arm_z=.02 * shake, right_arm_z=-.02 * shake,
                    left_yaw=-.018 * shake, right_yaw=.018 * quick)


def carve(phase):
    """Later equipment: feet apart, the whole body inside the turn, both hands level and ahead. Turns towards -X."""
    low = swing(.30, MANNERS["Good", 0])
    return low.add(height=-.055, x=-.105, z=.01, hip_roll=.05, roll=.10, yaw=.02, pitch=-.03,
                   left_x=.075, right_x=-.075, left_edge=-.22, right_edge=-.22, left_yaw=.15, right_yaw=.15,
                   left_knee=-.12, right_knee=-.10,
                   left_arm_x=.03, right_arm_x=-.08, left_arm_y=.06, right_arm_y=-.02, left_arm_z=.10, right_arm_z=.10)
