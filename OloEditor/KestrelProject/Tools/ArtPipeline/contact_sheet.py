"""Contact sheets from the engine's captures, for looking at an asset batch (#2147).

    python OloEditor/KestrelProject/Tools/ArtPipeline/contact_sheet.py [--capture] [--out DIR]
        [--binary OloEngine-Tests.exe] <Name>.oloassetspec ...

One sheet per part: the close-ups, the turntable and the two strategy distances, OpenGL above
Vulkan, with the validator's figures and what the spec says about the part: its `Reference`
photograph (relative to KestrelProject) and its `Notes` (what is good, what is not there yet, how
long it took). --capture first runs the validator
and the captures on both backends (KestrelArtCaptureEvidenceTest); without it the sheets are laid out
from the PNGs already in OloEditor/assets/tests/visual. A picture that is missing is drawn as a
labelled gap and makes the exit code 1: a sheet never passes for complete when it is not.
Each run's full output goes to a log beside the PNGs (kestrel-art-validator.log and
kestrel-art-captures-{gl,vulkan}.log); its gtest lines are also printed, as the run's evidence.
Needs Pillow. Run it from the repository root.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

import yaml
from PIL import Image, ImageDraw, ImageFont

PROJECT = Path(__file__).resolve().parents[2]
ROOT = PROJECT.parents[1]
VISUAL = ROOT / "OloEditor" / "assets" / "tests" / "visual"
REPORT = "kestrel-art-validator.log"
CAPTURE_LOG = "kestrel-art-captures-{}.log"
BACKENDS = (("OpenGL", "GL_"), ("Vulkan", "Vulkan_"))
CELL = (640, 360)
PAPER, INK, FAINT, GAP = (246, 245, 241), (34, 36, 38), (110, 112, 114), (214, 205, 200)


def run(command: list[str], log: Path) -> None:
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    print(" ".join(command), flush=True)
    with log.open("wb") as out:
        result = subprocess.run(command, cwd=ROOT, creationflags=flags, stdout=out, stderr=subprocess.STDOUT)
    lines = log.read_text(encoding="utf-8", errors="replace").splitlines()
    print("\n".join(line for line in lines if re.match(r"\[(=+|-+| +[A-Z]+ +)\]", line)), flush=True)
    print(f"exit {result.returncode}, full output: {log}", flush=True)
    if result.returncode:
        raise SystemExit("\n".join(line for line in lines if "Failure" in line or "error" in line.lower())[-4000:] + f"\nexit {result.returncode}")


def figures(report: Path) -> dict[str, str]:
    """Part name -> the validator's line about it."""
    out = {}
    if report.is_file():
        for line in report.read_text(encoding="utf-8", errors="replace").splitlines():
            match = re.match(r"\s+(\w+)\.gltf \[(\w+)\]: (.*)", line)
            if match:
                out[match[1]] = f"{match[2]}: {match[3]}"
    return out


def summary(line: str) -> list[str]:
    if not line:
        return ["No validator figures: run with --capture."]
    size = re.search(r"size ([\d.x ]+ m)", line)
    lods = re.search(r"LODs ([\d./ ]+)", line)
    maps = re.search(r"(\d+) maps \(largest (\d+)\), ([\d.]+) MiB", line)
    out = [line.split(":")[0] + (f", {size[1]}" if size else "")]
    if lods:
        counts = [level.split("/")[0] for level in lods[1].split()]
        out.append(f"{int(counts[0]):,} triangles; {len(counts)} LOD levels: " + " > ".join(f"{int(c):,}" for c in counts))
    if maps:
        out.append(f"{maps[1]} maps up to {maps[2]} px, {maps[3]} MiB of texture memory if nothing else uses them")
    return out


def wrapped(draw: ImageDraw.ImageDraw, text: str, font, width: int) -> list[str]:
    lines, line = [], ""
    for word in text.split():
        if line and draw.textlength(line + " " + word, font=font) > width:
            lines.append(line)
            line = word
        else:
            line = f"{line} {word}".strip()
    return lines + [line]


def picture(path: Path) -> Image.Image | None:
    if not path.is_file():
        return None
    image = Image.open(path).convert("RGB")
    image.thumbnail(CELL, Image.Resampling.LANCZOS)
    return image


def sheet(part: str, closeups: int, lines: list[str], notes: dict[str, str], references: list[Path], out: Path) -> list[str]:
    poses = [f"CloseUp{k}" for k in range(closeups)] + [f"Turntable{k}" for k in range(4)] + ["Station50m", "Slope250m"]
    columns, margin = 5, 14
    rows = -(-(len(poses) + len(references)) // columns)
    block = 34 + rows * (CELL[1] + 30)
    width = margin + columns * (CELL[0] + margin)
    measure = ImageDraw.Draw(Image.new("RGB", (1, 1)))
    said = [line for key, text in notes.items() for line in wrapped(measure, f"{key}: {' '.join(str(text).split())}", ImageFont.load_default(25), width - 2 * margin)]
    head = 72 + 34 * (len(lines) + len(said)) + 16
    image = Image.new("RGB", (width, head + 2 * block + margin), PAPER)
    draw = ImageDraw.Draw(image)
    title, body, small = (ImageFont.load_default(size) for size in (44, 25, 19))
    draw.text((margin, 14), part, font=title, fill=INK)
    for k, line in enumerate(lines):
        draw.text((margin, 72 + 34 * k), line, font=body, fill=FAINT)
    for k, line in enumerate(said):
        draw.text((margin, 72 + 34 * (len(lines) + k)), line, font=body, fill=INK)
    missing = []
    for b, (backend, prefix) in enumerate(BACKENDS):
        top = head + b * block
        draw.text((margin, top), backend, font=body, fill=INK)
        for k, pose in enumerate(poses):
            x = margin + (k % columns) * (CELL[0] + margin)
            y = top + 34 + (k // columns) * (CELL[1] + 30)
            found = sorted(VISUAL.glob(f"KestrelArt_{part}_{prefix}*Forward_{pose}.png"))
            shot = picture(found[0]) if found else None
            if shot:
                image.paste(shot, (x, y))
            else:
                missing.append(f"{part} {backend} {pose}")
                draw.rectangle((x, y, x + CELL[0], y + CELL[1]), fill=GAP)
                draw.text((x + 20, y + 20), "not captured", font=body, fill=INK)
            draw.text((x, y + CELL[1] + 3), pose, font=small, fill=FAINT)
        for k, reference in enumerate(references, len(poses)):
            x, y = margin + (k % columns) * (CELL[0] + margin), top + 34 + (k // columns) * (CELL[1] + 30)
            photo = picture(reference)
            if photo is None:
                raise SystemExit(f"{reference}: the reference photograph is missing")
            image.paste(photo, (x, y))
            draw.text((x, y + CELL[1] + 3), "Photograph: " + reference.stem, font=small, fill=FAINT)
    out.parent.mkdir(parents=True, exist_ok=True)
    image.save(out, quality=92)
    return missing


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("specs", nargs="+", type=Path)
    parser.add_argument("--capture", action="store_true")
    parser.add_argument("--out", type=Path, default=VISUAL / "sheets")
    parser.add_argument("--binary", type=Path, default=ROOT / "build-cached" / "OloEngine" / "tests" / "Debug" / ("OloEngine-Tests.exe" if os.name == "nt" else "OloEngine-Tests"))
    args = parser.parse_args()
    report = VISUAL / REPORT
    if args.capture:
        VISUAL.mkdir(parents=True, exist_ok=True)
        names = [re.sub(r"[^A-Za-z0-9]", "_", spec.resolve().relative_to(PROJECT / "Assets").with_suffix("").as_posix()) for spec in args.specs]
        run([str(args.binary), "--gtest_filter=" + ":".join(f"*KestrelArtSpec.PassesValidation/{n}" for n in names)], report)
        captures = "--gtest_filter=" + ":".join(f"KestrelArt/KestrelArtCaptureEvidence.*/{n}" for n in names)
        for stale in VISUAL.glob("KestrelArt_*.png"):
            if any(stale.name.startswith(f"KestrelArt_{Path(part['Mesh']).stem}_") for spec in args.specs for part in yaml.safe_load(spec.read_text(encoding="utf-8"))["AssetSpec"]["Parts"] if "Mesh" in part):
                stale.unlink()
        run([str(args.binary), captures], VISUAL / CAPTURE_LOG.format("gl"))
        run([str(args.binary), captures, "--olo-rhi=vulkan", "--olo-require-vulkan"], VISUAL / CAPTURE_LOG.format("vulkan"))
    known, missing = figures(report), []
    for spec in args.specs:
        for part in yaml.safe_load(spec.read_text(encoding="utf-8"))["AssetSpec"]["Parts"]:
            if "Mesh" not in part:
                continue
            name = Path(part["Mesh"]).stem
            out = args.out / f"{name}.jpg"
            missing += sheet(name, len(part.get("CloseUps", [])), summary(known.get(name, "")), part.get("Notes", {}), [PROJECT / path for path in ([part["Reference"]] if "Reference" in part else []) + part.get("MoreReferences", [])], out)
            print(out.resolve())
    for gap in missing:
        print("missing: " + gap, file=sys.stderr)
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
