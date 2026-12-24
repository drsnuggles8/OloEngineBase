"""How far a skier has to lean for the turns the game makes, and how far they do (#1748): python lean.py"""

import numpy as np

import measure
from game import ABILITIES, Run
from movements import GENTLE, SKILL, STEEP, Movement, slope


def rows(skills=None):
    for grade, ground in ((GENTLE, "gentle"), (STEEP, "steep")):
        for ability in ABILITIES:
            run = Run(guest=4, skill=(skills or SKILL)[ability], grade=grade)
            cycle = run.turn_length / run.cruising
            begins = run.moving * run.reached((run.begin + 2 * run.turn_length) / run.length)
            s = measure.series(Movement("", "", 2 * cycle, run.moment, slope(grade), (), begins))
            needed, shown, speed = measure.leaning(s)
            edge = 8
            k = edge + np.abs(needed[edge:-edge]).argmax()
            sense = np.sign(needed)
            wrong = np.mean((shown * sense < 0) & (np.abs(needed) > 10))
            radius = speed[k] ** 2 / (9.81 * np.tan(np.radians(abs(needed[k]))))
            yield ability, ground, run, cycle, abs(needed[k]), sense[k] * shown[k], radius, speed[k], wrong


if __name__ == "__main__":
    print(f"{'':24}{'m/s':>6}{'two turns':>11}{'bend of':>9}{'pull':>7}{'needs':>7}{'shows':>7}  the wrong way")
    for ability, ground, run, cycle, needed, shown, radius, speed, wrong in rows():
        print(f"{ability:14}{ground:10}{speed:6.1f}{cycle:9.2f} s{radius:7.1f} m{np.tan(np.radians(needed)):6.2f}g{needed:6.0f}°{shown:6.0f}°  {100 * wrong:3.0f} %")
