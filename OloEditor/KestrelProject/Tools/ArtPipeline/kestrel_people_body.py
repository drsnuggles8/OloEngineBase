"""KESTREL's base bodies (#1748): a woman and a man with real proportions, faces and hands, fitted to the skier's rig.

The source is MakeHuman's own data (base mesh, morph targets, rig weights, eyes, brows and skins), which its
project released under CC0 1.0. `people_pins.json` names every file by address and SHA-256; they are fetched once
into ~/.cache/kestrel-people (or KESTREL_PEOPLE_CACHE). None of MakeHuman's program code (AGPL) is used: the
morph rules below are written from the targets' names.

`body(person)` returns one mesh in the rig's bind pose: metres, +Y up, +Z forwards, arms hanging, the 22 joints of
skier_motion.JOINTS at their places. All clothes, from 1950 to 2026, are made on these bodies.

Needs numpy only, so it runs in Blender's Python as well as in a plain one.
"""

from __future__ import annotations

import hashlib
import json
import math
import os
import sys
import urllib.request
import zipfile
from dataclasses import dataclass, field
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
SKIER = HERE.parent.parent / "Assets" / "Models" / "Skier"
sys.path.insert(0, os.environ.get("KESTREL_SKIER_MOTION", str(SKIER)))  # another folder tries out other clips
sys.path.append(str(SKIER))

from skier_motion import JOINTS  # noqa: E402

PINS = HERE / "people_pins.json"
CACHE = Path(os.environ.get("KESTREL_PEOPLE_CACHE", Path.home() / ".cache" / "kestrel-people"))
JOINT_NAMES = list(JOINTS)
INDEX = {name: i for i, name in enumerate(JOINT_NAMES)}
SOLE = 0.045  # the boot's inner sole above the snow: ski, binding plate and boot sole


# --- the pinned sources -------------------------------------------------------------------------------------------
def source(name: str, pin: bool = False) -> Path:
    """The cached copy of a pinned MakeHuman file (`data/...`) or of a member of the system asset pack (`pack/...`)."""
    pins = json.loads(PINS.read_text(encoding="utf-8"))
    local = CACHE / "files" / name
    if not local.is_file():
        local.parent.mkdir(parents=True, exist_ok=True)
        if name.startswith("pack/"):
            archive = CACHE / "packs" / "makehuman_system_assets_cc0.zip"
            if not archive.is_file():
                archive.parent.mkdir(parents=True, exist_ok=True)
                urllib.request.urlretrieve(pins["pack"]["url"], archive)
            if _sha(archive) != pins["pack"]["sha256"]:
                raise RuntimeError(f"{archive} is not the pinned asset pack")
            with zipfile.ZipFile(archive) as z:
                local.write_bytes(z.read(name.removeprefix("pack/")))
        else:
            urllib.request.urlretrieve(pins["base"] + name.replace(" ", "%20"), local)
    digest, known = _sha(local), pins["files"].get(name)
    if known is None and pin:
        pins["files"][name] = digest
        pins["files"] = dict(sorted(pins["files"].items()))
        PINS.write_text(json.dumps(pins, indent=1) + "\n", encoding="utf-8")
    elif known != digest:
        raise RuntimeError(f"{name}: SHA-256 {digest} is not the pinned one ({known}); check its licence, then run with pin")
    return local


def _sha(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


_PIN = "KESTREL_PEOPLE_PIN" in os.environ


def _src(name: str) -> Path:
    return source(name, _PIN)


# --- people -------------------------------------------------------------------------------------------------------
@dataclass(frozen=True)
class Person:
    """A head and a body. Shape values are 0..1 as in MakeHuman; `face` names extra targets with their weights."""

    name: str
    sex: float  # 0 woman, 1 man
    age: float = 0.0  # 0 is about 25 years, 1 about 70 (older faces only: the body keeps its posture)
    muscle: float = 0.5
    weight: float = 0.5
    ideal: float = 0.5
    cup: float = 0.5
    stature: float = 1.715  # barefoot, fitted to the rig's joints
    head_scale: float = 1.05
    neck_long: float = 0.012  # the rig's neck is a little longer than MakeHuman's
    face: tuple = ()
    skin: str = "young_caucasian_male/young_lightskinned_male_diffuse.png"
    brow: str = "eyebrow001"
    eye: str = "blue"
    hair: tuple = (0.10, 0.062, 0.035)  # linear colour

    @property
    def looks(self) -> dict:
        """What `finished` does to a dressed figure. A head of real size looks small on a body in winter clothes: `head` makes it larger,
        `shoulders` brings the arms closer to the body, in metres."""
        return {"head": 1.055, "shoulders": 0.0} if self.sex < 0.5 else {"head": 1.065, "shoulders": 0.016}

    @property
    def build(self) -> dict:
        """What a woman's figure needs on a rig whose joints were measured on a man. All of it is in the mesh: the joints stay.

        `inward` moves the arms towards the body in metres, the rest are factors on width."""
        if self.sex < 0.5:
            return {"inward": 0.030, "slope": 0.034, "arm": 0.86, "leg": 0.94, "neck": 0.95, "ahead": 0.016, "waist": 0.86, "hips": 1.10, "hand": 0.80}
        return {"inward": 0.0, "slope": 0.024, "arm": 1.0, "leg": 1.0, "neck": 1.0, "ahead": 0.018, "waist": 1.0, "hips": 1.0, "hand": 0.89}


@dataclass
class Mesh:
    points: np.ndarray
    quads: np.ndarray
    uv: np.ndarray  # per corner, (faces, 4, 2)
    weights: np.ndarray  # (points, 22)
    parts: dict = field(default_factory=dict)  # name -> face indices
    marks: dict = field(default_factory=dict)  # named positions


def _axis(low: str, mid: str, high: str, value: float) -> dict:
    """MakeHuman's three-point sliders: weights of the minimum, average and maximum target."""
    v = min(1.0, max(0.0, value))
    return {low: max(0.0, 1 - 2 * v), mid: 1 - abs(2 * v - 1), high: max(0.0, 2 * v - 1)}


def _targets(p: Person) -> list[tuple[str, float]]:
    sexes = {"female": 1 - p.sex, "male": p.sex}
    ages = {"young": 1 - p.age, "old": p.age}
    muscles = _axis("minmuscle", "averagemuscle", "maxmuscle", p.muscle)
    weights = _axis("minweight", "averageweight", "maxweight", p.weight)
    cups = _axis("mincup", "averagecup", "maxcup", p.cup)
    out = []
    for s, sw in sexes.items():
        for a, aw in ages.items():
            out.append((f"macrodetails/caucasian-{s}-{a}", sw * aw))
            for m, mw in muscles.items():
                for w, ww in weights.items():
                    k = sw * aw * mw * ww
                    out.append((f"macrodetails/universal-{s}-{a}-{m}-{w}", k))
                    out.append((f"macrodetails/proportions/{s}-{a}-{m}-{w}-idealproportions", k * p.ideal))
                    if s == "female":
                        # The average cup is the shape without a target.
                        out += [(f"breast/{s}-{a}-{m}-{w}-{c}-averagefirmness", k * cw) for c, cw in cups.items() if c != "averagecup"]
    out += [(name, float(w)) for name, w in p.face]
    return [(n, w) for n, w in out if abs(w) > 1e-4]


def _read_obj(path: Path):
    points, uv, faces, corner_uv, groups, group = [], [], [], [], {}, None
    for line in path.read_text(encoding="utf-8").splitlines():
        head, _, rest = line.partition(" ")
        if head == "v":
            points.append([float(x) for x in rest.split()[:3]])
        elif head == "vt":
            uv.append([float(x) for x in rest.split()[:2]])
        elif head == "g":
            group = groups.setdefault(rest.strip(), [])
        elif head == "f":
            corners = [c.split("/") for c in rest.split()]
            if len(corners) == 3:
                corners.append(corners[2])
            if group is not None:
                group.append(len(faces))
            faces.append([int(c[0]) - 1 for c in corners])
            corner_uv.append([uv[int(c[1]) - 1] if len(c) > 1 and c[1] else (0.0, 0.0) for c in corners])
    return np.array(points), np.array(faces), np.array(corner_uv), {k: np.array(v, int) for k, v in groups.items()}


def _apply_targets(points: np.ndarray, targets) -> np.ndarray:
    points = points.copy()
    for name, weight in targets:
        path = _src(f"data/targets/{name}.target")
        rows = np.array([l.split()[:4] for l in path.read_text(encoding="utf-8").splitlines() if l and l[0] not in "#\""], float)
        if len(rows):
            np.add.at(points, rows[:, 0].astype(int), rows[:, 1:] * weight)
    return points


# --- fitting to the rig ------------------------------------------------------------------------------------------
def _turn(a: np.ndarray, b: np.ndarray) -> np.ndarray:
    """The smallest rotation taking direction a to direction b."""
    a, b = a / np.linalg.norm(a), b / np.linalg.norm(b)
    v, c = np.cross(a, b), float(a @ b)
    k = np.array([[0, -v[2], v[1]], [v[2], 0, -v[0]], [-v[1], v[0], 0]])
    return np.eye(3) + k + k @ k / (1 + c)


def _about(axis, angle) -> np.ndarray:
    a = np.asarray(axis, float)
    a = a / np.linalg.norm(a)
    k = np.array([[0, -a[2], a[1]], [a[2], 0, -a[0]], [-a[1], a[0], 0]])
    return np.eye(3) + math.sin(angle) * k + (1 - math.cos(angle)) * k @ k


# MakeHuman's bones, gathered into the rig's joints.
GROUPS = {
    "Hips": ("root", "pelvis", "spine05"),
    "Spine": ("spine04", "spine03"),
    "Chest": ("spine02", "spine01", "clavicle", "shoulder01", "breast"),
    "Neck": ("neck01", "neck02", "neck03"),
    "UpLeg": ("upperleg01", "upperleg02"),
    "Leg": ("lowerleg01", "lowerleg02"),
    "Foot": ("foot", "toe"),
    "Arm": ("upperarm01", "upperarm02"),
    "ForeArm": ("lowerarm01", "lowerarm02"),
    "Hand": ("wrist", "metacarpal", "finger"),
}


def _gather(names) -> dict[str, str]:
    """MakeHuman bone -> rig joint (with its side)."""
    out = {}
    for bone in names:
        base, _, side = bone.partition(".")
        joint = next((j for j, stems in GROUPS.items() if base.startswith(stems)), "Head")
        if joint in ("UpLeg", "Leg", "Foot", "Arm", "ForeArm", "Hand"):
            joint = {"L": "Left", "R": "Right"}[side] + joint
        out[bone] = joint
    return out


FIST = {  # degrees each finger joint closes round the grip: knuckle, middle, tip
    "finger2": (62, 88, 52), "finger3": (68, 92, 55), "finger4": (72, 92, 55), "finger5": (74, 88, 52),
}


THUMB, THUMB_UNDER = (20, 46, 52), 66


# Average adults: skull width, depth from brow to back, height from the eyes to the crown (woman, man). Metres.
SKULL = ((0.146, 0.188, 0.113), (0.153, 0.198, 0.116))


def _true_skull(points: np.ndarray, skin: np.ndarray, head: np.ndarray, eye: float, sex: float) -> np.ndarray:
    """Brings the vault of the skull to real sizes. MakeHuman's face targets widen a woman's by a centimetre, and with hair on it the
    head looks like a helmet; a man's crown is a centimetre too low. A fifth of what sets one person apart stays. The face stays as it is."""
    ramp = lambda a, b, v: (lambda t: t * t * (3 - 2 * t))(np.clip((v - a) / (b - a), 0, 1))  # noqa: E731
    out = points.copy()
    q = points[skin][head[skin] > 0.9]
    want = np.array(SKULL[0]) * (1 - sex) + np.array(SKULL[1]) * sex
    middle = q[np.abs(q[:, 0]) < 0.012]
    brow = middle[np.abs(middle[:, 1] - eye - 0.015) < 0.008][:, 2].max()
    back = middle[middle[:, 1] > eye - 0.03][:, 2].min()
    have = np.array([np.ptp(q[q[:, 1] > eye + 0.030][:, 0]), brow - back, q[:, 1].max() - eye])
    share = (want + 0.2 * (have - want)) / have
    y, z = points[:, 1], points[:, 2]
    axis = brow - 0.45 * (brow - back)  # what lies ahead of it keeps its depth
    out[:, 0] *= 1 + (share[0] - 1) * ramp(eye - 0.032, eye + 0.022, y) * head
    # Widest above the ears and round from there to the crown; narrowed evenly it becomes an egg.
    full = np.exp(-(((y - eye - 0.076) / 0.030) ** 2)) * ramp(brow - 0.030, brow - 0.090, z)
    out[:, 0] *= 1 + 0.060 * full * head
    deep = 1 + ((brow - back) * (share[1] - 1)) / (axis - back)
    out[:, 2] = z + (np.minimum(z, axis) - axis) * (deep - 1) * ramp(eye - 0.070, eye - 0.015, y) * head
    over = np.clip((y - eye - 0.022) / (have[2] - 0.022), 0, 1)
    out[:, 1] = y + have[2] * (share[2] - 1) * over**1.2 * head
    return out


def body(p: Person) -> Mesh:
    raw, quads, uv, groups = _read_obj(_src("data/3dobjs/base.obj"))
    shaped = _apply_targets(raw, _targets(p)) * 0.1
    rig = json.loads(_src("data/rigs/default.mhskel").read_text(encoding="utf-8"))
    table = json.loads(_src("data/rigs/default_weights.mhw").read_text(encoding="utf-8"))["weights"]
    head_of = lambda bone, end="head": shaped[rig["joints"][rig["bones"][bone][end]]].mean(0)  # noqa: E731

    body_faces = groups["body"]
    skin = np.unique(quads[body_faces])
    height = shaped[skin, 1].max() - shaped[skin, 1].min()
    scale = p.stature / height
    shaped = shaped * scale
    shaped[:, 1] -= shaped[skin, 1].min()

    bones = _gather(table)
    fine = {b: np.zeros(len(raw)) for b in table}
    for b, rows in table.items():
        rows = np.array(rows)
        fine[b][rows[:, 0].astype(int)] = rows[:, 1]
    total = sum(fine.values())
    total[total == 0] = 1
    coarse = np.zeros((len(raw), len(JOINT_NAMES)))
    for b, w in fine.items():
        coarse[:, INDEX[bones[b]]] += w / total

    rest = {n: np.array(at, float) for n, (_, at) in JOINTS.items()}
    move = {}  # joint -> (matrix, offset): what carries MakeHuman's pose to the bind pose

    # Close the hands first, in MakeHuman's own pose, round each finger's hinge axis.
    fingers = {}
    for side in ("L", "R"):
        wrist, knuckle, little = head_of(f"wrist.{side}"), head_of(f"finger2-1.{side}"), head_of(f"finger5-1.{side}")
        along = (knuckle + little) / 2 - wrist
        back = np.cross(along, knuckle - little) * (1 if side == "L" else -1)
        back /= np.linalg.norm(back)
        fingers[side] = (wrist, along / np.linalg.norm(along), back, (knuckle - little) / np.linalg.norm(knuckle - little))
    grips, bones_of = {}, {}
    acc = np.zeros((len(raw), 3))
    mass = np.zeros(len(raw))
    for side in ("L", "R"):
        wrist, along, back, across = fingers[side]
        ring = []
        palm_in = -back - 0.55 * across  # across the palm, towards the little finger
        for finger in ("finger1", "finger2", "finger3", "finger4", "finger5"):
            m, t = np.eye(3), np.zeros(3)
            for k in (1, 2, 3):
                bone = f"{finger}-{k}.{side}"
                pivot = m @ head_of(bone) + t
                if finger == "finger1":
                    # The thumb swings under the palm and closes over the first two fingers.
                    bend = np.cross(m @ (head_of(bone, "tail") - head_of(bone)), palm_in)
                    turn = _about(bend, math.radians(THUMB[k - 1]))
                    if k == 1:
                        turn = _about(along, math.radians(-THUMB_UNDER if side == "L" else THUMB_UNDER)) @ turn
                else:
                    hinge = np.cross(head_of(bone, "tail") - head_of(bone), back)
                    hinge = m @ (hinge / np.linalg.norm(hinge))
                    turn = _about(hinge, -math.radians(FIST[finger][k - 1]))
                m, t = turn @ m, turn @ (t - pivot) + pivot
                bones_of.setdefault((side, finger), []).append(pivot)
                if k == 3:
                    bones_of[side, finger].append(m @ head_of(bone, "tail") + t)
                if finger != "finger1":
                    ring += [pivot, m @ head_of(bone, "tail") + t]
                w = fine[bone] / total
                acc += w[:, None] * (shaped @ m.T + t)
                mass += w
        grips[side] = np.mean(ring, 0)
    posed = shaped * (1 - mass[:, None]) + acc

    # Trunk, neck and head: a smooth change of heights, no turn.
    hip = (head_of("upperleg01.L") + head_of("upperleg01.R")) / 2
    shoulder = (head_of("upperarm01.L") + head_of("upperarm01.R")) / 2
    neck, skull = head_of("neck01"), head_of("head")
    ys = np.array([0.0, hip[1], shoulder[1], neck[1], skull[1]])
    build = p.build
    want = np.array([0.0, rest["LeftUpLeg"][1], rest["LeftArm"][1], rest["Neck"][1], rest["Head"][1]])
    trunk = posed.copy()
    trunk[:, 1] = np.interp(posed[:, 1], ys, want) + np.maximum(0, posed[:, 1] - skull[1])
    wide = np.interp(posed[:, 1], [hip[1], shoulder[1]], [rest["LeftUpLeg"][0] / head_of("upperleg01.L")[0], (rest["LeftArm"][0] - build["inward"]) / head_of("upperarm01.L")[0]])
    neckness = np.clip((posed[:, 1] - shoulder[1]) / (neck[1] - shoulder[1]), 0, 1)
    trunk[:, 0] *= wide * (1 - neckness) + neckness
    lean = np.interp(posed[:, 1], ys[1:], [hip[2], shoulder[2], neck[2] - 0.010, skull[2] - 0.004])
    trunk[:, 2] -= lean
    # The head goes as one piece. Its joint sits at the ears, so the heights between neck and head joint are changed for the
    # neck alone: chin and jaw lie there too, and squeezed with it every face turns into a child's.
    whole = np.clip(coarse[:, INDEX["Head"]] * 1.6 - 0.15, 0, 1)[:, None]
    face = posed + np.array([0, rest["Head"][1] - skull[1], build["ahead"] - skull[2]])
    trunk = trunk * (1 - whole) + face * whole
    bell = lambda at, reach: np.exp(-(((trunk[:, 1] - at) / reach) ** 2))  # noqa: E731
    trunk[:, 0] *= 1 + (build["waist"] - 1) * bell(1.115, 0.075) + (build["hips"] - 1) * bell(0.940, 0.090)
    trunk[:, 2] *= 1 + 0.6 * (build["waist"] - 1) * bell(1.115, 0.075)
    slim = np.clip((trunk[:, 1] - 1.440) / 0.045, 0, 1) * np.clip((1.580 - trunk[:, 1]) / 0.030, 0, 1)
    trunk[:, [0, 2]] *= (1 + (build["neck"] - 1) * slim * (1 - whole[:, 0]))[:, None]
    trunk[:, 1] += p.neck_long * np.maximum(np.clip((trunk[:, 1] - 1.47) / 0.07, 0, 1), whole[:, 0])
    if p.head_scale != 1.0:
        up = np.maximum(np.clip((trunk[:, 1] - rest["Head"][1] + 0.03) / 0.03, 0, 1)[:, None], whole)
        centre = rest["Head"]
        trunk = trunk * (1 - up) + (centre + (trunk - centre) * p.head_scale) * up
    out = trunk * coarse[:, [INDEX[j] for j in ("Root", "Hips", "Spine", "Chest", "Neck", "Head")]].sum(1)[:, None]

    def carry(joint, a, b, A, B, wide_by=1.0, twist=None):
        long = np.linalg.norm(B - A) / np.linalg.norm(b - a)
        d = (b - a) / np.linalg.norm(b - a)
        stretch = np.eye(3) * wide_by + np.outer(d, d) * (long - wide_by)
        m = _turn(b - a, B - A) @ stretch
        if twist is not None:
            m = twist @ m
        move[joint] = (m, A - m @ a)

    for side, mh in (("Left", "L"), ("Right", "R")):
        hipj, knee, ankle = head_of(f"upperleg01.{mh}"), head_of(f"lowerleg01.{mh}"), head_of(f"foot.{mh}")
        carry(side + "UpLeg", hipj, knee, rest[side + "UpLeg"], rest[side + "Leg"], build["leg"])
        carry(side + "Leg", knee, ankle, rest[side + "Leg"], rest[side + "Foot"], build["leg"])
        toe = head_of(f"toe2-1.{mh}")
        ahead = toe - ankle
        flat = np.array([ahead[0], 0, ahead[2]])
        m = _turn(flat, np.array([0, 0, 1.0]))
        drop = (rest[side + "Foot"][1] - SOLE) / ankle[1]
        m = np.diag([1, drop, 1]) @ m
        move[side + "Foot"] = (m, rest[side + "Foot"] - m @ ankle)
        sh, elbow, wrist = head_of(f"upperarm01.{mh}"), head_of(f"lowerarm01.{mh}"), head_of(f"wrist.{mh}")
        closer = np.array([-build["inward"] if side == "Left" else build["inward"], 0, 0])
        carry(side + "Arm", sh, elbow, rest[side + "Arm"] + closer, rest[side + "ForeArm"] + closer * 0.6, build["arm"])
        carry(side + "ForeArm", elbow, wrist, rest[side + "ForeArm"] + closer * 0.6, rest[side + "Hand"], build["arm"])
        move[side + "Hand"] = _grip(side, fingers[mh], wrist, grips[mh], rest, build["hand"])
    for joint, (m, t) in move.items():
        w = coarse[:, INDEX[joint]][:, None]
        out += w * (posed @ m.T + t)

    # MakeHuman rests with half-raised arms, so its shoulders are shrugged: let them slope.
    side_on = np.clip((np.abs(out[:, 0]) - 0.055) / 0.115, 0, 1)
    top = np.clip((out[:, 1] - 1.34) / 0.10, 0, 1) * (1 - np.clip((out[:, 1] - 1.50) / 0.04, 0, 1))
    out[:, 1] -= build["slope"] * side_on * side_on * (3 - 2 * side_on) * top

    out = _true_skull(out, skin, whole[:, 0], out[np.unique(quads[groups["helper-l-eye"]]), 1].mean(), p.sex)

    keep = {"body": body_faces, "tights": groups["helper-tights"], "skirt": groups["helper-skirt"], "hair": groups["helper-hair"]}
    for name in ("l-eye", "r-eye", "upper-teeth", "lower-teeth", "tongue", "l-eyelashes-1", "l-eyelashes-2", "r-eyelashes-1", "r-eyelashes-2"):
        if "helper-" + name in groups:
            keep[name] = groups["helper-" + name]
    m, t = move["LeftHand"]
    hand = {finger: np.array([m @ q + t for q in chain_]) for (side, finger), chain_ in bones_of.items() if side == "L"}
    marks = {"scale": scale, "fingers": hand, "eye.L": shaped[np.unique(quads[groups["helper-l-eye"]])].mean(0)}
    return Mesh(out, quads, uv, coarse, keep, marks)


def finished(p: np.ndarray, weights: np.ndarray, person: Person) -> np.ndarray:
    """The last touch on points of a dressed figure in the bind pose: a larger head and narrower shoulders (`Person.looks`).

    It moves space, not parts, so whatever is worn keeps its fit: hats and hair grow with the head, straps and collars follow the shoulders.
    The joints stay. Hands stay on their poles, so the arms come in fully at the shoulder and not at all at the wrist."""
    ramp = lambda a, b, v: (lambda t: t * t * (3 - 2 * t))(np.clip((v - a) / (b - a), 0, 1))  # noqa: E731
    out = p.copy()
    near, y = np.abs(p[:, 0]), p[:, 1]
    out[:, 0] -= np.sign(p[:, 0]) * person.looks["shoulders"] * ramp(0.050, 0.170, near) * np.interp(y, [0.88, 1.12, 1.36], [0.0, 0.6, 1.0])
    chin = np.array([0.0, 1.520, 0.0])
    share = weights[:, INDEX["Head"]] * ramp(1.455, 1.535, y)  # not the throat, which a roll collar encloses
    return out + (out - chin) * ((person.looks["head"] - 1) * share)[:, None]


# The hand holds the pole at its joint: seen from the wrist the fist lies along WRIST_TO_GRIP, and the shaft crosses it,
# its top forwards and up, its point backwards and down, as a pole trails behind a skier. Both are in the hand
# joint's own frame, for the left hand; the right mirrors x.
WRIST_TO_GRIP = np.array(JOINTS["LeftPole"][1]) - np.array(JOINTS["LeftHand"][1])
SHAFT = np.array([0.0, 0.581, 0.814])


def _grip(side: str, hand, wrist, grip, rest, size: float = 1.0):
    """Where the closed hand goes: its grip on the pole's joint, its wrist behind it at the rig's wrist."""
    _, _, back, across = hand
    mirror = np.array([1.0 if side == "Left" else -1.0, 1, 1])

    def frame(long, over, out):
        x = long / np.linalg.norm(long)
        y = over - x * (over @ x)
        y /= np.linalg.norm(y)
        z = np.cross(x, y)
        return np.stack([x, y, z if z @ out > 0 else -z])

    have = frame(grip - wrist, across, back)
    want = frame(WRIST_TO_GRIP * mirror, SHAFT * mirror, np.array([1.0, 0, 0]) * mirror)
    m = want.T @ have * size
    return m, rest[side + "Pole"] - m @ grip


# --- posing -------------------------------------------------------------------------------------------------------
def matrices(pose) -> np.ndarray:
    """(22, 3, 4) skinning matrices of a skier_motion.skier_pose: they carry the bind pose to that pose."""
    out = np.zeros((len(JOINT_NAMES), 3, 4))
    for i, name in enumerate(JOINT_NAMES):
        at, (x, y, z, w) = pose[name]
        r = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                      [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                      [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
        out[i, :, :3] = r
        out[i, :, 3] = np.array(at) - r @ np.array(JOINTS[name][1])
    return out


def skin(points: np.ndarray, weights: np.ndarray, m: np.ndarray, inverse: bool = False) -> np.ndarray:
    """Linear blend skinning, or its exact inverse (from the pose back to the bind pose)."""
    blend = np.einsum("vj,jab->vab", weights, m)
    if inverse:
        return np.linalg.solve(blend[:, :, :3], (points - blend[:, :, 3])[:, :, None])[:, :, 0]
    return np.einsum("vab,vb->va", blend[:, :, :3], points) + blend[:, :, 3]
