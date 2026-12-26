"""Many at once: how often neighbours do the same, and how bent people stand (#1748): python crowd.py"""

from collections import Counter

import numpy as np

import measure
from game import Run, Valley
from measure import J, flex


def queue(kind="DoubleChair", people=60, seconds=120):
    """Of all pairs who stand within 1.7 m: the share that shows one clip within a twentieth of each other. An idle
    pose is the same at every phase: it only breathes."""
    valley = Valley(kind, people, first_pass=16)
    same = pairs = 0
    doing = Counter()
    for t in np.arange(20, 20 + seconds, 1.7):
        rows = [(m.place, m.clip, m.phase) for m in (valley.moment(k, t) for k in range(people) if t < valley.leaves[k])]
        doing.update(r[1] for r in rows)
        for i, (a, clip, phase) in enumerate(rows):
            for b, other, second in rows[i + 1:]:
                if np.hypot(a[0] - b[0], a[2] - b[2]) < 1.7:
                    pairs += 1
                    gap = abs((phase - second + .5) % 1 - .5)
                    same += clip == other and (clip == "Queue" or gap < .05)
    total = sum(doing.values())
    return 100 * same / pairs, {k: round(100 * v / total) for k, v in doing.most_common()}


def turning(skill, grade=.34, people=400):
    """Of skiers of one kind on one run: the share of pairs less than 5 m apart along it that turn in step."""
    runs = [Run(guest=g, skill=skill, grade=grade) for g in range(1, people)]
    phases = np.array([r.turn_phase(120.0) for r in runs])
    gaps = np.abs((phases[:, None] - phases[None] + .5) % 1 - .5)[np.triu_indices(len(phases), 1)]
    return 100 * np.mean(gaps < .05)


def crossing(kind="DoubleChair", people=40, seconds=60):
    """Of those who wait or move up: how many have a ski across somebody else's, and how near the closest two stand, metres."""
    valley = Valley(kind, people, first_pass=16)
    crossed = total = 0
    nearest = 9.0

    def cut(a, b, c, d):
        turn = lambda p, q, r: (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0])
        return turn(a, b, c) * turn(a, b, d) < 0 and turn(c, d, a) * turn(c, d, b) < 0

    for t in np.arange(20, 20 + seconds, 2.3):
        rows = []
        for k in range(people):
            if t < valley.passes[k] - 4.6:
                m = valley.moment(k, t)
                p, q = measure.BODY.pose(m.clip, m.phase)
                f = m.frame()
                ends = []
                for side in ("Left", "Right"):
                    at, turn = p[0, J[side + "Ski"]], q[0, J[side + "Ski"]]
                    ends.append([(f[:3, :3] @ (at + measure.turned(turn, (0, 0, z))) + f[:3, 3])[[0, 2]] for z in (-.9, .95)])
                rows.append((m.place, ends))
        for i, (place, skis) in enumerate(rows):
            total += 1
            others = [r for j, r in enumerate(rows) if j != i and np.hypot(*(np.asarray(r[0]) - place)[[0, 2]]) < 2.6]
            crossed += any(cut(*mine, *theirs) for _, those in others for mine in skis for theirs in those)
            nearest = min([nearest, *(float(np.hypot(*(np.asarray(r[0]) - place)[[0, 2]])) for r in others)])
    return 100 * crossed / total, nearest


if __name__ == "__main__":
    for kind in ("RopeTow", "TBar", "SingleChair", "DoubleChair"):
        share, doing = queue(kind)
        print(f"{kind:12} neighbours in the same pose {share:.0f} %; at any moment {doing}")
        lying, near = crossing(kind)
        print(f"{'':12} {lying:.0f} % have a ski across somebody else's; the closest two stand {near:.2f} m apart")
    for skill in (120, 390, 670, 910):
        print(f"skill {skill}: at one place of a run {turning(skill):.0f} % of pairs in step (10 % is chance)")
    print("knees, degrees of bend, left and right; 0 is straight")
    for clip in ("Queue", "Wait", "WaitTalk", "Attendant", "Stand", "Talk", "Straight", "TBar", "WalkShoes"):
        p, q = measure.BODY.pose(clip, np.linspace(0, .99, 60))
        rows = [flex(p[:, J[s + "UpLeg"]], p[:, J[s + "Leg"]], p[:, J[s + "Foot"]]) for s in ("Left", "Right")]
        print(f"  {clip:10} least {rows[0].min():.0f} / {rows[1].min():.0f}, usual {np.median(rows[0]):.0f} / {np.median(rows[1]):.0f}")
