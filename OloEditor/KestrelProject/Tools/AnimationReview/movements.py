"""Every movement of KESTREL's people that review measures and draws: each clip on its own, and what the game makes of them (#1748)."""

from dataclasses import dataclass
from math import cos, pi, sin, sqrt

import numpy as np

import game
from game import FALLS, LIFTS, Moment, Run, Summit, Valley, glide, idle, stands_about, walk, walk_seconds
from rig import SKIER, Body

SECONDS = Body(SKIER / "LodenLOD0.gltf").seconds
STAND_INS = game.SET["clips"]


@dataclass
class Movement:
    name: str
    used: str            # where a player sees it
    seconds: float
    moment: object       # seconds -> Moment
    snow: object = None  # points (N, 3) -> metres above the snow; None is the person's own ground
    tags: tuple = ()     # boots: no skis on; bare: a body without skis and poles; carries: skis or poles in the hands; seated; drawn: something holds it
    begins: float = 0.0
    down: tuple = ()     # seconds in which somebody falls or lies
    air: tuple = ()
    steps: float = 0.0   # steps a second as it is played
    pace: float = 0.0    # as it is played against the clip's own time


def slope(grade):
    return lambda p: p[:, 1] + grade * p[:, 2]


def on_plane(z, grade):
    n = np.array([0, 1, grade])
    return np.array([0, -grade * z, z]), n / np.linalg.norm(n)


def clip(name, speed=0.0, grade=0.0, used="no", tags=(), way=None, seconds=None, phase=None, high=None, **more):
    """A clip by itself on an even slope: `way` is metres along it after so many seconds, `high` metres over it."""
    length = SECONDS[name]
    seconds = seconds or length * (2 if Body_loops[name] else 1)

    def moment(t):
        along = way(t) if way else speed * t
        place, up = on_plane(along / sqrt(1 + grade * grade), grade)
        share = phase(t) if phase else (t / length) % 1 if Body_loops[name] else min(t / length, 1)
        return Moment(place + (0, high(t) if high else 0, 0), 0.0, name, share, up)

    return Movement(f"clip {name}", used, seconds, moment, slope(grade), tags, **more)


Body_loops = Body(SKIER / "LodenLOD0.gltf").loops
SKILL = {"Beginner": 120, "Intermediate": 390, "Good": 670, "Expert": 910}
GENTLE, STEEP = .17, .34


def a_run(ability, grade, **more):
    return Run(guest=more.pop("guest", 4), skill=SKILL[ability], grade=grade, **more)


def skiing():
    rows = []
    for grade, ground in ((GENTLE, "gentle"), (STEEP, "steep")):
        for ability in game.ABILITIES:
            run = a_run(ability, grade)
            cycle = run.turn_length / run.cruising
            begins = run.moving * run.reached((run.begin + 2 * run.turn_length) / run.length)
            rows.append(Movement(f"turns {ability} {ground}", "always", 2 * cycle, run.moment, slope(grade), (), begins, pace=SECONDS[run.turns["clip"]] / cycle))
    for grade, ground in ((GENTLE, "gentle"), (STEEP, "steep")):
        for ability in game.ABILITIES:
            run = a_run(ability, grade)
            starts = run.moving * run.reached((run.begin + .4 * run.turn_length) / run.length)
            ends = run.moving * run.reached((run.end - .4 * run.turn_length) / run.length)
            rows.append(Movement(f"sets off {ability} {ground}", "every run", starts, run.moment, slope(grade)))
            rows.append(Movement(f"runs out {ability} {ground}", "every run", run.moving - ends, run.moment, slope(grade), (), ends))
    # Through a junction without a stop: PassAt puts everybody within 1.5 m of it, at its own height.
    for grade, ground in ((GENTLE, "gentle"), (STEEP, "steep")):
        run = a_run("Good", grade, ends=((1.2, 1.4, 0.0), (-1.0, -1.4, .3)), through=True, passes=True, at_node_height=True)
        rows.append(Movement(f"skis on past a junction {ground}", "every junction", 4.0, run.moment, slope(grade)))
        rows.append(Movement(f"skis up to a junction {ground}", "every junction", 4.0, run.moment, slope(grade), (), run.moving - 4.0))
    # As far as the simulation lets it: the slowest and the fastest of a kind.
    for skill, grade, name in ((0, STEEP, "slowest beginner steep"), (249, GENTLE, "fastest beginner gentle"), (1000, STEEP, "fastest expert steep"), (1000, GENTLE, "fastest expert gentle"), (819, STEEP, "fastest good steep")):
        run = Run(guest=4, skill=skill, grade=grade)
        cycle = run.turn_length / run.cruising
        rows.append(Movement(f"turns {name}", "always", 2 * cycle, run.moment, slope(grade), (), run.moving * run.reached((run.begin + 2 * run.turn_length) / run.length), pace=SECONDS[run.turns["clip"]] / cycle))
    for ability, grade, fall in (("Beginner", GENTLE, "FallBack"), ("Beginner", STEEP, "FallBack"), ("Intermediate", GENTLE, "Fall"), ("Intermediate", STEEP, "Fall"), ("Good", STEEP, "FallForward"), ("Good", GENTLE, "FallForward"), ("Expert", STEEP, "FallForward"),
                                 ("Intermediate", GENTLE, "FallSlide"), ("Intermediate", GENTLE, "FallSpin"), ("Intermediate", GENTLE, "FallLoseSki"), ("Good", GENTLE, "FallTumble")):
        lasts, slide = FALLS[fall]
        run = a_run(ability, grade, falls=(fall, lasts, slide))
        begins = run.moving * run.reached(run.crash / run.length)
        rows.append(Movement(f"falls {fall} {ability} {'steep' if grade == STEEP else 'gentle'}", "no" if fall in STAND_INS else "rarely", 1.4 + game.JOIN_SECONDS + max(lasts, slide) + .4, run.moment, slope(grade), (), begins - 1.4,
                             down=((begins + game.JOIN_SECONDS + .05, begins + 9),)))
    return rows


def lifts():
    rows = []
    for kind in LIFTS:
        valley = Valley(kind)
        seats = LIFTS[kind]["seats"]
        for k in range(2, 2 + seats):
            who = f"{kind}{f' {k % seats + 1}. rider' if seats > 1 else ''}"
            leaves, passes, taken = valley.leaves[k], valley.passes[k], valley.taken_at(k)
            path = valley.path.length + 1
            snow = lambda p, v=valley: p[:, 1] - v.snow(p[:, 2])
            deck = () if not valley.chair else None
            person = lambda t, k=k, v=valley: v.moment(k, t)
            rows.append(Movement(f"lift goes to the mark {who}", "at every lift", passes - 3.8 - leaves, person, None if deck is None else snow, (), leaves, steps=max(round(2 * path / 1.8), 1) / (passes - 4.6 - leaves)))
            rows.append(Movement(f"lift steps onto the mark {who}", "at every lift", 2.4, person, None if deck is None else snow, (), passes - 3.8, steps=2 * max(round(.85 / .55), 1) / 2.4))
            rows.append(Movement(f"lift gets on {who}", "at every lift", taken - passes + 1.4 + 1.5, person, None if deck is None else snow, ("drawn",), passes - 1.4))
            rows.append(Movement(f"lift rides {who}", "at every lift", 6, person, None if deck is None else snow, ("drawn", "seated") if valley.chair else ("drawn",), taken + 2))
        k = 6
        begins = valley.leaves[2] - 1
        rows.append(Movement(f"lift queue moves up {kind}", "at every lift", 6, lambda t, v=valley: v.moment(k, t), lambda p, v=valley: p[:, 1] - v.snow(p[:, 2]), (), begins))
        rows.append(Movement(f"lift attendant {kind}", "at every lift", 12, valley.attendant, None, ("bare", "boots"), valley.passes[0] - 1))
        for seat in range(seats):
            top = Summit(kind, seat)
            rows.append(Movement(f"lift gets off {kind}{f' {seat + 1}. rider' if seats > 1 else ''}", "at every lift", 1.0 + top.stop + .6, top.moment, None, ("drawn",), -1.0))
        top = Summit(kind)
        rows.append(Movement(f"lift goes to its own place {kind}", "at speeds 1 to 5", 7.5, lambda t, top=top: top.moment(t, top.stop + .5), None, (), top.stop + .2))
    a, b = (np.array([-6.0, 0, 5.0]), .4), (np.array([2.4, 0, -9.0]), 0.0)
    far = float(np.hypot(*(b[0] - a[0])[[0, 2]]))
    took = walk_seconds(far)
    rows.append(Movement("walks to the queue", "every ride", took + .5, lambda t: walk(a, b, took, 9, t), None, (), steps=2 * round(far / 1.3) / took))
    rows.append(Movement("glides over by the station", "at speeds 1 to 5", 6.5, lambda t: glide(a, b, t / 6, 9, t), None))
    for grade, ground in ((.08, "of 8 %"), (.17, "of 17 %"), (.30, "of 30 %")):
        rows.append(Movement(f"stands in a queue on a hillside {ground}", "at every station", 3.2, lambda t: Moment(np.zeros(3), 0.0, *idle(3, t)), slope(-grade)))
    rows.append(Movement("stands about", "always", 40, lambda t: Moment(np.zeros(3), 0.0, *stands_about(17, t)), None))
    rows.append(Movement("stands in a queue", "always", 40, lambda t: Valley("DoubleChair", 24, 400).moment(17, t), None))
    return rows


def alone():
    """Clips the game does not play yet, or only in the editor's preview scene, and those it does, unmixed with a run."""
    rows = [clip("Straight", 6.2, GENTLE, "every run"), clip("Snowplough", 4.6, GENTLE, "before a beginner's fall")]
    for name in ("SnowploughLeft", "SnowploughRight", "ParallelLeft", "ParallelRight", "CarveLeft", "CarveRight"):
        radius = {"S": 9, "P": 11, "C": 14}[name[0]] * (1 if name.endswith("Right") else -1)
        speed = {"S": 4.0, "P": 7.0, "C": 9.0}[name[0]]

        def bend(t, radius=radius, speed=speed, name=name):
            a = speed * t / radius
            return Moment(np.array([radius * (1 - cos(a)), 0, radius * sin(a)]), a, name, (t / SECONDS[name]) % 1)
        rows.append(Movement(f"clip {name}", "preview scene", 3.2, bend, None))
    rows += [clip("Queue"), clip("Chair", tags=("seated", "drawn"), used="chairs"), clip("TBar", 3.0, tags=("drawn",), used="T-bar"), clip("TBarRight", 3.0, tags=("drawn",), used="T-bar"), clip("RopeTow", 2.5, tags=("drawn",), used="rope tow"),
             clip("Shuffle", 1.8, used="lifts", seconds=3.0, phase=lambda t: t % 1, steps=2), clip("Wait", used="queues"), clip("WaitCold", used="queues"), clip("WaitTalk", used="queues"),
             clip("BoardBar", tags=("drawn",), used="T-bar"), clip("BoardBarRight", tags=("drawn",), used="T-bar"), clip("BoardRope", tags=("drawn",), used="rope tow"), clip("BoardChair", tags=("drawn",), used="chairs"),
             clip("Attendant", used="lifts", tags=("bare", "boots")), clip("AttendantHelp", used="chairs", tags=("bare", "boots")), clip("AttendantBar", used="T-bar", tags=("bare", "boots")), clip("AtEase", used="queues"), clip("GetOff", used="lifts", tags=("drawn",)), clip("GlideOut", 2.0, used="lifts"),
             clip("Lie", used="falls", down=((0, 99),))]
    rows.append(Movement("clip SideStep", "lifts", 2.4, lambda t: Moment(np.array([.55 * t / 1.2, 0, 0]), 0.0, "SideStep", (t / 1.2) % 1), None, steps=2 / 1.2))
    rows += [clip("SetOff", grade=GENTLE, way=lambda t: .5 * 1.5 * t * t, used="every run")]
    powder = dict(length=15, width=1.7)

    def deep(t):
        z = 6.0 * t
        x, a = powder["width"] * sin(2 * pi * z / powder["length"]), np.arctan(powder["width"] * 2 * pi / powder["length"] * cos(2 * pi * z / powder["length"]))
        place, up = on_plane(z, .25)
        return Moment(place + (x, 0, 0), float(a), "TurnsPowder", (z / powder["length"]) % 1, up)
    rows.append(Movement("clip TurnsPowder", "no", 5.0, deep, slope(.25)))
    rows += [clip("Skate", 4.0), clip("DoublePole", 5.0 / 1.9), clip("Tuck", 15.0, GENTLE), clip("SideSlip", 1.3, STEEP)]
    stops = lambda t: 7 * min(t, .3) + 7 * 1.0 * (lambda u: u - .5 * u * u)(min(max(t - .3, 0) / 1.0, 1))
    rows.append(clip("Stop", grade=GENTLE, way=stops))
    for name, speed, grade in (("Hop", 7, .17), ("Jump", 8, .17), ("JumpFar", 11, .17), ("JumpBad", 8, .17)):
        off, on = {"Hop": (0, 0), "Jump": (.29, .57), "JumpFar": (.25, .555), "JumpBad": (.22, .49)}[name]
        whole = SECONDS[name]
        flight = (on - off) * whole

        def high(t, off=off, on=on, whole=whole, flight=flight):
            u = (t / whole - off) / (on - off) if on > off else -1
            return 9.81 * flight * flight / 2 * u * (1 - u) if 0 < u < 1 else 0.0
        slides = 1.4
        way = (lambda t, v=speed, land=on * whole: v * min(t, land) + v * slides * (lambda u: u - .5 * u * u)(min(max(t - land, 0) / slides, 1))) if name == "JumpBad" else None
        rows.append(clip(name, speed, grade, way=way, high=high, air=((off * whole, on * whole),) if on else (), down=((on * whole, whole),) if name == "JumpBad" else ()))
    rows += [clip("GetUp", down=((0, .63 * SECONDS["GetUp"]),)), clip("GetUpFront", down=((0, .72 * SECONDS["GetUpFront"]),)), clip("RestOnBack", down=((0, SECONDS["RestOnBack"]),)), clip("ShakeOff"), clip("StepBackIn", down=((0, .40 * SECONDS["StepBackIn"]),), tags=("loose",)),
             clip("FallOffLift", way=lambda t: 1.5 * 1.2 * (lambda u: u - .5 * u * u)(min(t / 1.2, 1)), down=((.30 * SECONDS["FallOffLift"], SECONDS["FallOffLift"]),))]
    for name, speed, slide, down in (("RunsInto", 6.0, 1.1, .24), ("IsRunInto", 3.4, 1.5, .26)):
        touch = .24 * SECONDS["RunsInto"]
        rows.append(clip(name, grade=GENTLE, way=lambda t, v=speed, touch=touch, slide=slide: v * min(t, touch) + 4.2 * slide * (lambda u: u - .5 * u * u)(min(max(t - touch, 0) / slide, 1)), down=((down * SECONDS[name], SECONDS[name]),)))
    for name, length in (("Walk", 1.16), ("WalkUnderArm", 1.16), ("WalkInHand", 1.16)):
        rows.append(clip(name, length / SECONDS[name], tags=("boots", "carries"), used="arrivals", steps=2 / SECONDS[name]))
    rows += [clip("StandWithSkis", tags=("boots", "carries"), used="arrivals"), clip("TakeSkis", tags=("boots", "carries"), used="arrivals"), clip("PutOnSkis", tags=("carries",), used="arrivals")]
    foot = ("boots", "bare")
    rows += [clip("OnFoot", 1.30 / SECONDS["OnFoot"], tags=foot, used="arrivals", steps=2 / SECONDS["OnFoot"]), clip("StandOnFoot", tags=foot)]
    rows += [clip("WalkShoes", 1.30 / SECONDS["WalkShoes"], tags=foot, steps=2 / SECONDS["WalkShoes"]), clip("Stand", tags=foot), clip("Talk", tags=foot), clip("SitDown", tags=(*foot, "seated")), clip("Sit", tags=(*foot, "seated")), clip("SitTalk", tags=(*foot, "seated")),
             clip("Eat", tags=(*foot, "seated")), clip("StopSignal", tags=foot), clip("Sled", 3.0, STEEP, tags=("drawn",)), clip("OnSled", tags=("boots", "drawn")), clip("Instruct"), clip("PullRoller", .84 / SECONDS["PullRoller"], tags=(*foot, "drawn"), steps=2 / SECONDS["PullRoller"]), clip("Shovel", tags=foot)]
    return rows


def every():
    global _ROWS
    if not _ROWS:
        _ROWS = skiing() + lifts() + alone()
    return _ROWS


_ROWS = []

# These clips are measured inside a run and not once more by themselves.
IN_RUNS = {"Fall", "FallBack", "FallForward", "FallSlide", "FallSpin", "FallTumble", "FallLoseSki", "JoinGentle", "JoinSteep", *(t["clip"] for t in game.SET["turns"])}


def missing():
    """Clips no movement shows."""
    shown = {m.name.removeprefix("clip ") for m in every() if m.name.startswith("clip ")} | IN_RUNS
    return sorted(set(SECONDS) - shown)
