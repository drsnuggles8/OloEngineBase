"""The game beside Blender: one command takes the pairs of pairs.json, renders the Blender half and measures the difference (#2215).

    python OloEditor/KestrelProject/Tools/ArtPipeline/pairs.py [game] [blender] [measure] [judges] [--backend=vulkan|gl]
            [--only=Gasthof_Door,12_clear] [--path=Deferred] [--preset=Ultra] [--exe=<Kestrel-Tests.exe>] [--out=<folder>]
            [--blender=<blender.exe>] [--threads=6] [--samples=48] [--size=1280x720] [--compare=<an earlier numbers.json>]

Without a step it does the first three. `game` runs KestrelPairs.InTheStartValley (it needs the graphics card, and opens no window),
`blender` renders on the processor what has changed since the last run, `measure` writes the boards, numbers.json and numbers.md, and
`judges` puts every pair into a folder unlabelled and in a random order, with the answers in a file of their own.
Needs numpy and Pillow, and Blender 5.3 for the second step. What the numbers mean: docs/guides/kestrel-blender-pairs.md.
"""

from __future__ import annotations

import json
import os
import random
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
TAKEN = ROOT / "OloEditor" / "assets" / "tests" / "visual" / "pairs"
BLENDER = Path("C:/Program Files (x86)/Steam/steamapps/common/Blender/blender.exe")
QUIET = getattr(subprocess, "CREATE_NO_WINDOW", 0)
LUMINANCE = np.array([0.2126, 0.7152, 0.0722])
SMALL = 1.0  # metres: a shadow whose caster is closer than this is one of the small ones (lamps, skis, signs, window bars)
ENOUGH = 150  # pixels a mean needs


# ---- pictures as light ------------------------------------------------------------------------------------------------------------


def linear(display: np.ndarray) -> np.ndarray:
    return np.where(display <= 0.04045, display / 12.92, ((display + 0.055) / 1.055) ** 2.4)


def display(light: np.ndarray) -> np.ndarray:
    return np.where(light <= 0.0031308, light * 12.92, 1.055 * np.maximum(light, 0) ** (1 / 2.4) - 0.055)


def picture(path: Path, shape: tuple[int, int]) -> np.ndarray:
    """A screenshot as the light it sends out, averaged down to the masks' size."""
    pixels = linear(np.asarray(Image.open(path).convert("RGB"), np.float32) / 255)
    height, width = shape
    if pixels.shape[0] % height == 0 and pixels.shape[1] % width == 0:
        rows, columns = pixels.shape[0] // height, pixels.shape[1] // width
        return pixels.reshape(height, rows, width, columns, 3).mean((1, 3))
    planes = [np.asarray(Image.fromarray(pixels[..., k]).resize((width, height), Image.BOX)) for k in range(3)]
    return np.stack(planes, -1)


def lab(light: np.ndarray) -> np.ndarray:
    xyz = light @ np.array([[0.4124, 0.2126, 0.0193], [0.3576, 0.7152, 0.1192], [0.1805, 0.0722, 0.9505]]) / np.array([0.9505, 1.0, 1.089])
    f = np.where(xyz > 0.008856, np.cbrt(xyz), 7.787 * xyz + 16 / 116)
    return np.stack([116 * f[..., 1] - 16, 500 * (f[..., 0] - f[..., 1]), 200 * (f[..., 1] - f[..., 2])], -1)


def difference(a: np.ndarray, b: np.ndarray) -> float:
    """CIEDE2000 between two colours given as light: 1 is just visible, 5 plain, 20 another colour."""
    (l1, a1, b1), (l2, a2, b2) = lab(a), lab(b)
    c = (np.hypot(a1, b1) + np.hypot(a2, b2)) / 2
    g = 0.5 * (1 - np.sqrt(c**7 / (c**7 + 25.0**7)))
    a1, a2 = a1 * (1 + g), a2 * (1 + g)
    c1, c2 = np.hypot(a1, b1), np.hypot(a2, b2)
    h1, h2 = np.degrees(np.arctan2(b1, a1)) % 360, np.degrees(np.arctan2(b2, a2)) % 360
    turn = 0.0 if c1 * c2 == 0 else (h2 - h1 + 180) % 360 - 180
    dl, dc, dh = l2 - l1, c2 - c1, 2 * np.sqrt(c1 * c2) * np.sin(np.radians(turn / 2))
    lm, cm = (l1 + l2) / 2, (c1 + c2) / 2
    hm = h1 + h2 if c1 * c2 == 0 else (h1 + turn / 2) % 360
    t = 1 - 0.17 * np.cos(np.radians(hm - 30)) + 0.24 * np.cos(np.radians(2 * hm)) + 0.32 * np.cos(np.radians(3 * hm + 6)) - 0.20 * np.cos(np.radians(4 * hm - 63))
    sl, sc, sh = 1 + 0.015 * (lm - 50) ** 2 / np.sqrt(20 + (lm - 50) ** 2), 1 + 0.045 * cm, 1 + 0.015 * cm * t
    rt = -2 * np.sqrt(cm**7 / (cm**7 + 25.0**7)) * np.sin(np.radians(60 * np.exp(-(((hm - 275) / 25) ** 2))))
    return float(np.sqrt((dl / sl) ** 2 + (dc / sc) ** 2 + (dh / sh) ** 2 + rt * dc / sc * dh / sh))


# ---- numbers ----------------------------------------------------------------------------------------------------------------------


def inside(kind: np.ndarray, border: int = 2) -> np.ndarray:
    """The pixels that have the same kind all round: edges of shadows and things are left out."""
    keep = np.ones(kind.shape, bool)
    for dy in range(-border, border + 1):
        for dx in range(-border, border + 1):
            keep &= np.roll(kind, (dy, dx), (0, 1)) == kind
    keep[:border], keep[-border:], keep[:, :border], keep[:, -border:] = False, False, False, False
    return keep


def lined_up(a: np.ndarray, b: np.ndarray, seen: np.ndarray) -> float:
    """How well the outlines of two pictures agree, 0 to 1: a camera that is off shows here, whatever the light does."""

    def outlines(p):
        g = np.log(p @ LUMINANCE + 0.01)
        e = np.hypot(np.roll(g, -1, 0) - np.roll(g, 1, 0), np.roll(g, -1, 1) - np.roll(g, 1, 1))
        return np.minimum(e, np.percentile(e, 98))

    return float(np.corrcoef(outlines(a)[seen], outlines(b)[seen])[0, 1])


def measure(name: str, blender: Path, game: Path, masks: Path) -> dict:
    m = np.load(masks)
    material, sun, up, blocker = m["material"], m["sun"], m["up"], m["blocker"]
    names = [str(n) for n in m["names"]]
    sides = {"Blender": picture(blender, material.shape), "Game": picture(game, material.shape)}
    seen = material >= 0
    small = (sun == 2) & (blocker < SMALL)
    kind = material.astype(np.int32) * 16 + sun * 2 + (up < -0.6)
    core = inside(kind)
    ground = material == names.index("Ground") if "Ground" in names else np.zeros_like(seen)
    out: dict = {"LinedUp": round(lined_up(*sides.values(), seen & ~ground), 2)}

    def mean(side, where):
        return sides[side][where].mean(0) if where.sum() >= ENOUGH else None

    def share(where, against) -> dict | None:
        """How bright one set of pixels is against another, in percent of light, on both sides."""
        if min(where.sum(), against.sum()) < ENOUGH:
            return None
        return {s: round(float(100 * (sides[s][where].mean(0) @ LUMINANCE) / (sides[s][against].mean(0) @ LUMINANCE)), 1) for s in sides}

    level = ground & (up > 0.9)
    if (sun > 0).any():
        # The snow in the shade of the subject and in the sun; where no shade falls into the picture there is no number.
        if s := share(core & level & (sun == 2), core & level & (sun == 1)):
            out["SnowShade"] = s
        # Small shadows: each material's shaded part against its own sunlit part, all of them together by their size.
        parts = []
        for k in range(len(names)):
            own = (material == k) & (up > -0.6)
            if s := share(inside(kind, 1) & own & small, core & own & (sun == 1)):
                parts.append((int((own & small).sum()), s))
        if parts:
            total = sum(p for p, _ in parts)
            out["SmallShade"] = {side: round(sum(p * s[side] for p, s in parts) / total, 1) for side in sides}
    lit = level & (sun == 1) if (sun > 0).any() else level
    if s := share(inside(kind, 1) & seen & ~ground & (up < -0.6), core & lit):
        out["Undersides"] = s
    if (core & lit).sum() >= ENOUGH:
        out["White"] = {}
        for side in sides:
            light = mean(side, core & lit)
            _, a, b = lab(light)
            out["White"][side] = {"Rgb": [int(round(255 * v)) for v in display(light)], "Blue": round(float(-b), 1), "Red": round(float(a), 1)}
    # Every material against itself, in the sun and out of it.
    rows, errors, weights = {}, [], []
    for k, label in enumerate(names):
        for state, where in (("sun", sun == 1), ("shade", sun != 1)):
            here = core & (material == k) & where
            if here.sum() < ENOUGH:
                continue
            a, b = mean("Blender", here), mean("Game", here)
            error = difference(a, b)
            rows[f"{label}, {state}"] = {"Error": round(error, 1), "Light": round(float(100 * (b @ LUMINANCE) / (a @ LUMINANCE))), "Pixels": int(here.sum())}
            errors.append(error)
            weights.append(np.sqrt(here.sum()))
    out["Materials"] = rows
    if errors:
        out["ColourError"] = round(float(np.average(errors, weights=weights)), 1)
    return out


COLUMNS = (
    ("SnowShade", "Snow in the shade, % of snow in the sun"),
    ("SmallShade", "Small shadows, % of the sunlit surface"),
    ("Undersides", "Undersides, % of the snow"),
)


def table(numbers: dict) -> str:
    lines = ["| Pair | " + " | ".join(title + " (Blender / game)" for _, title in COLUMNS) + " | White (Blender / game) | Colour error | Lined up |", "|---|" + "---|" * 6]
    for name, n in numbers.items():
        cells = [f"{n[key]['Blender']:.0f} / {n[key]['Game']:.0f}" if key in n else "–" for key, _ in COLUMNS]
        white = " / ".join(" ".join(map(str, n["White"][s]["Rgb"])) for s in ("Blender", "Game")) if "White" in n else "–"
        lines.append(f"| {name} | " + " | ".join(cells) + f" | {white} | {n.get('ColourError', '–')} | {n['LinedUp']} |")
    gaps = {key: [abs(n[key]["Blender"] - n[key]["Game"]) for n in numbers.values() if key in n] for key, _ in COLUMNS}
    errors = [n["ColourError"] for n in numbers.values() if "ColourError" in n]
    lines += ["", "| Over all pairs | Mean gap | Largest gap |", "|---|---:|---:|"]
    lines += [f"| {title} | {np.mean(gaps[key]):.0f} | {max(gaps[key]):.0f} |" for key, title in COLUMNS if gaps[key]]
    if errors:
        lines.append(f"| Colour error | {np.mean(errors):.1f} | {max(errors):.1f} |")
    worst: dict[str, list[float]] = {}
    for n in numbers.values():
        for label, row in n["Materials"].items():
            worst.setdefault(label, []).append(row["Error"])
    lines += ["", "| Material | Mean colour error | Pairs |", "|---|---:|---:|"]
    lines += [f"| {label} | {np.mean(e):.1f} | {len(e)} |" for label, e in sorted(worst.items(), key=lambda kv: -np.mean(kv[1]))]
    return "\n".join(lines) + "\n"


# ---- boards -----------------------------------------------------------------------------------------------------------------------


def font(size: int) -> ImageFont.ImageFont:
    for name in ("segoeui.ttf", "DejaVuSans.ttf"):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            continue
    return ImageFont.load_default(size)


CAMERAS = {"Door": "at the door", "Street": "across the street", "Game": "from the game's camera"}


def board(path: Path, title: str, note: str, rows: list[tuple[str, Path, Path]], width: int = 960) -> None:
    height, gap, head = width * 9 // 16, 12, 84
    sheet = Image.new("RGB", (2 * width + 3 * gap, head + len(rows) * (height + 34) + gap), (246, 245, 241))
    draw = ImageDraw.Draw(sheet)
    draw.text((gap, 8), title, (30, 30, 30), font(32))
    draw.text((gap, 52), note, (70, 70, 70), font(17))
    for k, (caption, blender, game) in enumerate(rows):
        y = head + k * (height + 34)
        for x, file, side in ((gap, blender, "Blender"), (2 * gap + width, game, "The game")):
            sheet.paste(Image.open(file).convert("RGB").resize((width, height), Image.LANCZOS), (x, y))
            draw.text((x, y + height + 4), f"{side}, {caption}", (90, 90, 90), font(17))
    sheet.save(path, quality=93)


# ---- the command ------------------------------------------------------------------------------------------------------------------


def run(command: list[str], **more) -> int:
    print("[Pairs]", " ".join(command[:3]), "...", flush=True)
    lines = []
    process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace",
                               creationflags=QUIET | getattr(subprocess, "BELOW_NORMAL_PRIORITY_CLASS", 0), **more)
    for line in process.stdout:
        lines.append(line)
        if "[Pairs]" in line or "FAILED" in line or "PASSED" in line or "Failure" in line:
            print(line.rstrip(), flush=True)
    if process.wait():
        print("".join(lines[-40:]))
    return process.returncode


def main() -> int:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    arguments = sys.argv[1:]
    options = dict(a[2:].partition("=")[::2] for a in arguments if a.startswith("--"))
    unknown = set(options) - {"backend", "only", "path", "preset", "exe", "out", "blender", "threads", "samples", "size", "compare", "seed"}
    steps = [a for a in arguments if not a.startswith("--")] or ["game", "blender", "measure"]
    if unknown or set(steps) - {"game", "blender", "measure", "judges"}:
        print(__doc__, "\nnot understood:", *unknown, *(set(steps) - {"game", "blender", "measure", "judges"}))
        return 2
    backend = options.get("backend", "vulkan")
    suffix = "".join("_" + options[k] for k in ("path", "preset") if options.get(k)) + {"vulkan": "_Vulkan", "gl": "_OpenGL"}[backend]
    sidecar, out = TAKEN / f"pairs{suffix}.json", Path(options.get("out", TAKEN / f"boards{suffix}")).resolve()

    if "game" in steps:
        built = sorted((ROOT / "build-cached" / "GameModule" / "KestrelProject").glob("*/Kestrel-Tests.exe"), key=lambda p: -p.stat().st_mtime)
        if "exe" not in options and not built:
            print("no Kestrel-Tests.exe in build-cached: configure with -DOLO_GAME_PROJECT=KestrelProject and build it")
            return 1
        environment = os.environ | {"OLO_KESTREL_PAIRS": backend, "OLO_KESTREL_PAIRS_ONLY": options.get("only", ""),
                                    "OLO_KESTREL_PAIRS_PATH": options.get("path", ""), "OLO_KESTREL_PAIRS_PRESET": options.get("preset", "")}
        if run([str(options.get("exe", built[0] if built else "")), "--gtest_filter=KestrelPairs.*"], cwd=ROOT, env=environment):
            return 1
    if not sidecar.is_file():
        print(f"no {sidecar}: run the step 'game' first")
        return 1

    renders = TAKEN / "blender"
    if "blender" in steps:
        blender = options.get("blender", str(BLENDER))
        if run([blender, "-b", "--factory-startup", "--offline-mode", "-t", options.get("threads", "6"), "--python-exit-code", "1", "--python",
                str(HERE / "pairs_stage.py"), "--", str(sidecar), str(renders), "--only=" + options.get("only", ""),
                "--samples=" + options.get("samples", "48"), "--size=" + options.get("size", "1280x720")]):
            return 1

    record = json.loads(sidecar.read_text(encoding="utf-8"))
    only = [part for part in options.get("only", "").split(",") if part]
    pairs = {}
    for name, taken in record["Pictures"].items():
        if only and not any(part in name for part in only):
            continue
        files = (renders / f"{name}_Blender.png", TAKEN / taken["File"], renders / f"{name}_masks.npz")
        if missing := [f.name for f in files if not f.is_file()]:
            print(f"[Pairs] {name}: no {', '.join(missing)}")
            continue
        pairs[name] = (taken, *files)
    if "measure" in steps:
        out.mkdir(parents=True, exist_ok=True)
        numbers = {name: measure(name, *files) for name, (_, *files) in pairs.items()}
        heading = f"{record['Backend']}, {record['Path']}, preset {record['Preset']}"
        (out / "numbers.json").write_text(json.dumps(numbers, indent=1), encoding="utf-8")
        text = f"# The game beside Blender: {heading}\n\n{table(numbers)}"
        if "compare" in options:
            before = json.loads(Path(options["compare"]).read_text(encoding="utf-8"))
            text += "\n# Before\n\n" + table({n: v for n, v in before.items() if n in numbers})
        (out / "numbers.md").write_text(text, encoding="utf-8")
        print(text)
        for name, n in numbers.items():
            if n["LinedUp"] < 0.35:
                print(f"[Pairs] {name}: THE TWO PICTURES DO NOT LINE UP ({n['LinedUp']})")
        groups: dict[tuple[str, str], list] = {}
        for name, (taken, blender, game, _) in pairs.items():
            groups.setdefault((taken["Subject"], taken["Light"]), []).append((CAMERAS[name.split("_")[1]], blender, game, taken))
        for (subject, light), rows in groups.items():
            taken = rows[0][3]
            note = f"Same model, camera, lens, ground and sun. {heading}. {taken['Date']}, {light.replace('_', ':00, ')}. Nothing adjusted for these pictures."
            board(out / f"{subject}_{light}.jpg", subject, note, [r[:3] for r in rows])
        print(f"[Pairs] {len(numbers)} pairs, {len(groups)} boards in {out}")
    if "judges" in steps:
        folder = out / "judges"
        folder.mkdir(parents=True, exist_ok=True)
        dice, answers = random.Random(int(options.get("seed", "2215"))), {}
        for k, name in enumerate(dice.sample(sorted(pairs), len(pairs)), 1):
            order = [("Blender", pairs[name][1]), ("game", pairs[name][2])]
            dice.shuffle(order)
            for letter, (side, file) in zip("AB", order):
                Image.open(file).convert("RGB").resize((1280, 720), Image.LANCZOS).save(folder / f"{k:02d}_{letter}.jpg", quality=93)
                answers[f"{k:02d}_{letter}"] = [side, name]
        (out / "judges-answers.json").write_text(json.dumps(answers, indent=1), encoding="utf-8")
        print(f"[Pairs] {len(pairs)} unlabelled pairs in {folder}; the answers are beside the folder, not in it")
    return 0


if __name__ == "__main__":
    sys.exit(main())
