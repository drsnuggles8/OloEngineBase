#!/usr/bin/env python3
"""Play an input at fixed steps, film it along a planned camera path, and lay the pictures out.

    python scripts/film/film.py check PLAN              files, names and camera, without a GPU
    python scripts/film/film.py run PLAN --backend both numbered pictures, a contact sheet and data rows
    python scripts/film/film.py pair PLAN --before EXE --after EXE
    python scripts/film/film.py live PLAN --port N      the same poses in a running editor
    python scripts/film/film.py compare DIR DIR         do two runs hold the same rows?
    python scripts/film/film.py sheet DIR               make the contact sheet again

`run` checks first, then films, then holds each film's rows against the check's: the check took no
pictures, so equal rows mean taking them did not change the run. It opens no window. On the
owner's PC claim the GPU before `run`, `pair` and `live` (docs/process/task-loop.md 2c); `check`
needs no claim. What the tool prints are facts about the files. Whether the pictures look right is
for whoever opens them. Guide: docs/guides/play-and-film.md.
"""

import argparse
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
OUTPUT = Path("OloEditor/assets/tests/visual/films")  # git-ignored
BACKENDS = {"opengl": ["opengl"], "vulkan": ["vulkan"], "both": ["opengl", "vulkan"]}

# What a row says about the machine and the picture, not about the run.
OBSERVED = {"file", "frame", "timing", "image"}
# Two films of one plan must agree on the frame's work too, and only differ in time and pixels.
UNREPEATABLE = {"file", "timing", "image"}

# What this tool writes into a folder it owns. Nothing else is ever deleted.
OWN_FILES = re.compile(r"rows\.jsonl|film\.json|run\.log|sheet\.png|frames(/\d{4,}\.png)?")

PLAN_ID = re.compile(r"[a-z0-9-]+")  # as ParsePlan has it
SHEET_PICTURES = 48
FLAT_SPREAD = 2.0  # luminance steps out of 255


class FilmError(Exception):
    """Something the user has to fix; printed without a traceback."""


# ── The plan's files ───────────────────────────────────────────────────────

def read_json(path: Path):
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except OSError as error:
        raise FilmError(f"cannot read {path}: {error.strerror}") from error
    except json.JSONDecodeError as error:
        raise FilmError(f"{path} is not JSON: {error}") from error


def worktree_of(exe: Path) -> Path:
    """The checkout an executable was built in: its own shaders and assets are the ones it films."""
    for parent in exe.resolve().parents:
        # Not the directories alone: a build tree has folders of the same names.
        if (parent / "CMakePresets.json").is_file() and (parent / "OloEditor").is_dir():
            return parent
    raise FilmError(f"{exe} is not inside a checkout, so its assets cannot be found")


PROJECT_ASSETS = re.compile(r"^[ \t]*AssetDirectory:[ \t]*(.*?)[ \t]*$", re.M)


def asset_directory(project_file: Path) -> str:
    """The project's AssetDirectory as its .oloproj spells it ("Assets" when it names none)."""
    found = PROJECT_ASSETS.search(project_file.read_text(encoding="utf-8")) if project_file.is_file() else None
    return (found.group(1).strip("'\"").rstrip("/") if found else "") or "Assets"


def scene_file(plan: dict, editor: Path) -> Path | None:
    """The .olo a plan plays: named directly, or by its fixture."""
    source = plan.get("input", {})
    scene = source.get("scene")
    if not scene and source.get("fixture") and (editor / source["fixture"]).is_file():
        scene = read_json(editor / source["fixture"]).get("scene")
    if not scene:
        return None
    if not plan.get("project"):
        return editor / scene
    project_file = editor / plan["project"]
    return project_file.parent / asset_directory(project_file) / scene


ASSET_LINE = re.compile(r"^\s*(?:- )?\w*(?:Path|FilePath):\s*(.+?)\s*$")


def missing_files(plan: dict, editor: Path) -> list[str]:
    """Every file the plan or its scene names that is not there, by the spelling rule of ResolveContentPath."""
    missing = []
    source = plan.get("input", {})
    for key, name in [("project", plan.get("project")), *((key, source.get(key)) for key in ("fixture", "configuration", "save", "trace"))]:
        if name and not (editor / name).is_file():
            missing.append(f"{key}: {editor / name}")
    if missing:
        return missing
    scene = scene_file(plan, editor)
    if scene is None:
        return missing
    if not scene.is_file():
        return [f"scene: {scene}"]
    project = (editor / plan["project"]).parent if plan.get("project") else None
    # The engine's rule (ResolveContentPath): "<AssetDirectory>/..." and "../..." are the project's.
    project_prefixes = (asset_directory(editor / plan["project"]) + "/", "../") if project else ()
    for line in scene.read_text(encoding="utf-8").splitlines():
        found = ASSET_LINE.match(line)
        name = found.group(1).strip("'\"") if found else ""
        if not name or not Path(name).suffix:
            continue
        base = project if project and name.startswith(project_prefixes) else editor
        if not (base / name).is_file():
            entry = f"{scene.name} names {base / name}"
            if entry not in missing:
                missing.append(entry)
    return missing


# ── Running the tool ───────────────────────────────────────────────────────

def find_exe(args) -> Path:
    name = "OloEngine-Tests.exe" if os.name == "nt" else "OloEngine-Tests"
    exe = Path(args.exe) if args.exe else ROOT / "build-cached/OloEngine/tests" / args.config / name
    if not exe.is_file():
        raise FilmError(f"{exe} is not built. Build the OloEngine-Tests target, or name another with --exe or --config.")
    return exe.resolve()


def fresh_folder(directory: Path) -> None:
    """Empties a folder an earlier run wrote. One that holds anything else is somebody's: refused."""
    if directory.exists():
        inside = [entry.relative_to(directory).as_posix() for entry in directory.rglob("*")] if directory.is_dir() else [directory.name]
        foreign = sorted(name for name in inside if not OWN_FILES.fullmatch(name))
        if foreign:
            raise FilmError(f"{directory} holds something this tool did not write ({', '.join(foreign[:3])}), so it is not replaced. "
                            "Give another --out.")
        shutil.rmtree(directory)
    directory.mkdir(parents=True)


def play(exe: Path, plan_file: Path, out: Path, backend: str | None, timeout: float) -> dict:
    """One process: a dry run (backend None) or a film. Returns its film.json."""
    fresh_folder(out)
    command = [str(exe), f"--olo-film={plan_file}", f"--olo-film-out={out}",
               # One process films one world: the ceiling is for suites that pile them up.
               "--olo-rss-ceiling-mb=0"]
    if backend is None:
        command += ["--olo-film-dry-run", "--olo-gl-backend=none"]
    elif backend == "vulkan":
        command += ["--olo-rhi=vulkan", "--olo-require-vulkan"]
    else:
        command += ["--olo-require-gpu", *(["--olo-gl-backend=egl"] if os.name != "nt" else [])]
    environment = {key: value for key, value in os.environ.items() if key != "GTEST_FILTER"}
    log = out / "run.log"
    with log.open("w", encoding="utf-8") as stream:
        try:
            result = subprocess.run(command, cwd=worktree_of(exe), env=environment, stdout=stream, stderr=subprocess.STDOUT,
                                    timeout=timeout, check=False, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        except subprocess.TimeoutExpired as error:
            raise FilmError(f"{backend or 'dry run'}: stopped after {timeout:.0f} s. Log: {log}") from error
    report_file = out / "film.json"
    if not report_file.is_file():
        tail = "\n".join(log.read_text(encoding="utf-8", errors="replace").splitlines()[-15:])
        raise FilmError(f"{backend or 'dry run'}: the process ended with {result.returncode} and wrote no film.json.\n{tail}\nLog: {log}")
    report = read_json(report_file)
    # A renderer error (a GL error, a validation message) fails the process though the film is whole.
    if result.returncode != 0 and not report["problems"]:
        failures = [line for line in log.read_text(encoding="utf-8", errors="replace").splitlines() if "error:" in line.lower() or "Failure" in line]
        report["problems"].append({"check": "process", "message": f"exit code {result.returncode}: " + " | ".join(failures[:4])})
    return report


def read_rows(directory: Path) -> list[dict]:
    file = directory / "rows.jsonl"
    try:
        return [json.loads(line) for line in file.read_text(encoding="utf-8").splitlines() if line]
    except OSError as error:
        raise FilmError(f"cannot read {file}: {error.strerror}") from error


def first_difference(a, b, path: str = "") -> str | None:
    if isinstance(a, dict) and isinstance(b, dict):
        for key in sorted(a.keys() | b.keys()):
            if key not in a or key not in b:
                return f"{path}{key} is only in one of them"
            found = first_difference(a[key], b[key], f"{path}{key}.")
            if found:
                return found
        return None
    # Bit for bit on purpose: both came from the same arithmetic.
    return None if a == b else f"{path.rstrip('.')}: {a} against {b}"


def compare_rows(a: list[dict], b: list[dict], ignore: set[str]) -> str | None:
    """The first way two runs' rows differ, or None."""
    for left, right in zip(a, b):
        found = first_difference({k: v for k, v in left.items() if k not in ignore}, {k: v for k, v in right.items() if k not in ignore})
        if found:
            return f"picture {left['picture']}: {found}"
    return None if len(a) == len(b) else f"{len(a)} rows against {len(b)}"


def compared_state(*runs: list[dict]) -> str:
    """What equal rows say about the game's state. Two rows without a digest are equal too, and prove nothing about it."""
    rows = [row for run in runs for row in run]
    if not rows:
        return "but there are no rows, so nothing was compared"
    without = sum(1 for row in rows if not row.get("digest"))
    if not without:
        return "state digests included"
    if without == len(rows):
        return "but no row has a state digest: the camera, the clock and the columns agree, the game's state was not compared"
    return f"but {without} of {len(rows)} rows have no state digest"


# ── Pictures ───────────────────────────────────────────────────────────────

def pillow():
    try:
        from PIL import Image, ImageDraw, ImageFont
    except ImportError as error:
        raise FilmError("the contact sheet needs Pillow (python -m pip install pillow), or pass --no-sheet") from error
    return Image, ImageDraw, ImageFont


def spread_over(items: list, count: int) -> list:
    """`count` of the items, evenly, with the first and the last."""
    if len(items) <= count:
        return items
    return [items[round(i * (len(items) - 1) / (count - 1))] for i in range(count)]


def caption(row: dict) -> str:
    instant = f"  clock {row['instant']}" if row.get("instant") is not None else ""
    return f"#{row['picture']:04}  {row['seconds']:.2f} s{instant}"


def grid(columns_of_files: list[tuple[str, list[tuple[Path, str]]]], heading: str, target: Path, columns: int, width: int) -> None:
    """Pictures in reading order. With two files per cell (before, after) they stand side by side."""
    Image, ImageDraw, ImageFont = pillow()
    font = ImageFont.load_default(size=15)
    cells = list(zip(*(files for _, files in columns_of_files)))
    with Image.open(cells[0][0][0]) as first:
        height = round(width * first.height / first.width)
    strip = 22
    names = [name for name, _ in columns_of_files]
    cell_width = width * len(names) + 6
    rows = math.ceil(len(cells) / columns)
    sheet = Image.new("RGB", (cell_width * columns + 6, 34 + rows * (height + strip + 6)), (24, 26, 30))
    draw = ImageDraw.Draw(sheet)
    draw.text((8, 8), heading, fill=(235, 235, 235), font=font)
    for index, cell in enumerate(cells):
        x = 6 + index % columns * cell_width
        y = 34 + index // columns * (height + strip + 6)
        for side, (file, text) in enumerate(cell):
            with Image.open(file) as picture:
                sheet.paste(picture.convert("RGB").resize((width, height), Image.Resampling.LANCZOS), (x + side * width, y))
            label = f"{names[side]}  {text}" if names[side] else text
            draw.text((x + side * width + 4, y + height + 3), label, fill=(200, 205, 210), font=font)
    sheet.save(target)


def sheet_columns(count: int) -> int:
    return min(6, max(1, math.ceil(math.sqrt(count))))


def make_sheet(directory: Path) -> Path:
    report = read_json(directory / "film.json")
    rows = [row for row in read_rows(directory) if row.get("file")]
    if not rows:
        raise FilmError(f"{directory} holds no pictures")
    shown = spread_over(rows, SHEET_PICTURES)
    left_out = "" if len(shown) == len(rows) else f"  ({len(shown)} of {len(rows)} pictures)"
    heading = f"{report['id']}  {report['backend']}  {report['path']}  build {report['build']['id']}{left_out}"
    target = directory / "sheet.png"
    grid([("", [(directory / row["file"], caption(row)) for row in shown])], heading, target, sheet_columns(len(shown)), 480)
    return target


def picture_facts(rows: list[dict]) -> list[str]:
    images = [(row["picture"], row["image"]) for row in rows if row.get("image")]
    if not images:
        return []
    facts = []
    flat = [str(picture) for picture, image in images if image["spread"] < FLAT_SPREAD]
    if flat:
        facts.append(f"{len(flat)} pictures are nearly one flat colour: {', '.join(flat[:10])}")
    moved = [image["changed_from_previous"] for _, image in images if image.get("changed_from_previous") is not None]
    if moved:
        facts.append(f"from one picture to the next {min(moved):.1%} to {max(moved):.1%} of the pixels change")
    return facts


# ── Commands ───────────────────────────────────────────────────────────────

def show_report(name: str, report: dict) -> bool:
    print(f"{name}: {report['pictures']} of {report['pictures_planned']} pictures' steps played" if report["mode"] == "dry-run"
          else f"{name}: {report['pictures']} of {report['pictures_planned']} pictures taken")
    for problem in report["problems"]:
        print(f"  PROBLEM ({problem['check']}) {problem['message']}")
    for note in report["notes"]:
        print(f"  note: {note}")
    if report["digest"] != "in every row":
        print(f"  no state digest: {report['digest']}")
    return report["complete"] and not report["problems"]


def prepare(args, exe: Path) -> tuple[Path, dict, Path]:
    """The plan as this run plays it, its document, and the run's output folder."""
    source = Path(args.plan)
    if not source.is_file():
        source = Path(__file__).parent / "plans" / f"{args.plan}.json"
    if not source.is_file():
        known = ", ".join(sorted(p.stem for p in (Path(__file__).parent / "plans").glob("*.json")))
        raise FilmError(f"no plan file {args.plan}, and no plan of that name (there are: {known})")
    plan = read_json(source)
    if not isinstance(plan, dict) or not isinstance(plan.get("input"), dict):
        raise FilmError(f"{source} is not a plan: it needs an object with an 'input' object (docs/guides/play-and-film.md)")
    # Before any path is made of it: the id names the output folder.
    if not isinstance(plan.get("id"), str) or not PLAN_ID.fullmatch(plan["id"]):
        raise FilmError(f"{source}: 'id' names the output folder: lowercase letters, digits and '-' only")
    if getattr(args, "path", None):
        plan.setdefault("picture", {})["path"] = args.path
    out = Path(args.out).resolve() if args.out else worktree_of(exe) / OUTPUT / plan["id"]
    file = out / "plan-as-played.json"
    if file == source.resolve():
        raise FilmError(f"--out would write the plan as played over {source}. Give another --out.")
    out.mkdir(parents=True, exist_ok=True)
    file.write_text(json.dumps(plan, indent=2) + "\n", encoding="utf-8")
    return file, plan, out


def check(args, exe: Path, plan_file: Path, plan: dict, out: Path) -> bool:
    missing = missing_files(plan, worktree_of(exe) / "OloEditor")
    for entry in missing:
        print(f"  PROBLEM (file) not there: {entry}")
    if missing:
        return False
    return show_report("check (no GPU)", play(exe, plan_file, out / "check", None, args.timeout))


def record_validation(directory: Path, problem: dict | None = None) -> None:
    """Keeps the checks made after the process in its film.json: `complete` says only that every picture
    was taken, so a reader of the files alone could not tell a whole film from one that failed a check."""
    file = directory / "film.json"
    report = read_json(file)
    validation = report.setdefault("validation", {"passed": True, "problems": []})
    if problem is not None:
        validation["problems"].append(problem)
    validation["passed"] = bool(report.get("complete")) and not report.get("problems") and not validation["problems"]
    file.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


def film(args, exe: Path, plan_file: Path, out: Path, label: str, backend: str, baseline: list[dict] | None) -> tuple[bool, Path]:
    path = read_json(plan_file).get("picture", {}).get("path", "Deferred")
    directory = out / f"{label}{backend}_{path}"
    report = play(exe, plan_file, directory, backend, args.timeout)
    good = show_report(directory.name, report)
    # A process failure found only in its exit code is in the returned report, not yet in the file.
    saved = read_json(directory / "film.json")
    if saved.get("problems") != report["problems"]:
        saved["problems"] = report["problems"]
        (directory / "film.json").write_text(json.dumps(saved, indent=2) + "\n", encoding="utf-8")
    record_validation(directory)
    rows = read_rows(directory)
    if baseline is not None and good:
        difference = compare_rows(baseline, rows, OBSERVED)
        print(f"  PROBLEM (capture) the filmed run is not the unfilmed one: {difference}" if difference
              else f"  rows equal the unfilmed run's: {len(rows)}, {compared_state(baseline, rows)}")
        if difference:
            record_validation(directory, {"check": "capture", "message": f"the filmed run is not the unfilmed one: {difference}"})
        good = good and difference is None
    for fact in picture_facts(rows):
        print(f"  {fact}")
    if any(row.get("file") for row in rows) and not args.no_sheet:
        print(f"  look at: {make_sheet(directory)}")
    return good, directory


def command_check(args) -> int:
    exe = find_exe(args)
    return 0 if check(args, exe, *prepare(args, exe)) else 1


def command_run(args) -> int:
    exe = find_exe(args)
    if not args.no_sheet:
        pillow()  # before the GPU is used, not after
    plan_file, plan, out = prepare(args, exe)
    if not check(args, exe, plan_file, plan, out):
        print("Nothing was filmed. Fix the plan first.")
        return 1
    baseline = read_rows(out / "check")
    good = True
    for backend in BACKENDS[args.backend]:
        first = None
        for repeat in range(args.repeat):
            fine, directory = film(args, exe, plan_file, out, f"repeat{repeat + 1}_" if repeat else "", backend, baseline)
            good &= fine
            if first is None:
                first = directory
            elif fine:
                one, other = read_rows(first), read_rows(directory)
                difference = compare_rows(one, other, UNREPEATABLE)
                print(f"  PROBLEM (repeat) {difference}" if difference
                      else f"  rows equal {first.name}'s, the frames' work included, {compared_state(one, other)}")
                if difference:
                    record_validation(directory, {"check": "repeat", "message": f"not as {first.name}: {difference}"})
                good &= difference is None
    print(f"Output: {out}")
    print("The files are complete. Nobody has looked at the pictures yet." if good else "Not complete: see the problems above.")
    return 0 if good else 1


def command_pair(args) -> int:
    if not args.no_sheet:
        pillow()  # before the GPU is used, not after
    good = True
    made = {}
    backend = args.backend
    for side in ("before", "after"):
        exe = Path(getattr(args, side)).resolve()
        if not exe.is_file():
            raise FilmError(f"--{side}: {exe} does not exist")
        args.exe = exe
        if not args.out:
            args.out = str(worktree_of(Path(args.after)) / OUTPUT / "pairs" / Path(args.plan).stem)
        plan_file, plan, out = prepare(args, exe)
        if not check(args, exe, plan_file, plan, out):
            return 1
        fine, made[side] = film(args, exe, plan_file, out, f"{side}_", backend, read_rows(out / "check"))
        good &= fine
    before, after = read_rows(made["before"]), read_rows(made["after"])
    difference = compare_rows(before, after, OBSERVED)
    print(f"the two builds play it differently, from {difference}" if difference
          else f"both builds play it the same: equal rows, {compared_state(before, after)}")
    both = spread_over([(b, a) for b, a in zip(before, after) if b.get("file") and a.get("file")], SHEET_PICTURES // 2)
    if both and not args.no_sheet:
        target = made["after"].parent / f"pair_{backend}.png"
        reports = [read_json(made[side] / "film.json")["build"]["id"] for side in ("before", "after")]
        grid([("before", [(made["before"] / b["file"], caption(b)) for b, _ in both]),
              ("after", [(made["after"] / a["file"], caption(a)) for _, a in both])],
             f"{Path(args.plan).stem}  {backend}  before: {reports[0]}  after: {reports[1]}", target, min(2, len(both)), 640)
        print(f"look at: {target}")
    return 0 if good else 1


def command_compare(args) -> int:
    a, b = Path(args.a), Path(args.b)
    modes = {read_json(directory / "film.json")["mode"] for directory in (a, b)}
    one, other = read_rows(a), read_rows(b)
    difference = compare_rows(one, other, OBSERVED if modes != {"film"} else UNREPEATABLE)
    print(difference or f"equal: {len(one)} rows, {compared_state(one, other)}")
    return 1 if difference or not one else 0


def command_sheet(args) -> int:
    print(make_sheet(Path(args.directory)))
    return 0


# ── A running editor ───────────────────────────────────────────────────────

class LiveEditor:
    """The plan's poses in an editor someone else started (run-oloengine attach -AllowWrites).

    The editor plays with its own scripts and frame rate, so its rows are its own: they are not
    held against the check's. Only the poses are the check's."""

    STEP = 1.0 / 60.0

    def __init__(self, client):
        self.client = client

    def tool(self, name: str, **arguments) -> dict:
        try:
            return self.client.tool(name, **arguments)
        except RuntimeError as error:
            raise FilmError(f"{name}: {error}") from error

    def summary(self) -> dict:
        """The scene's facts. Without the origin the camera would stand in the wrong place without a word."""
        found = self.tool("olo_scene_summary", includeProjectFile=True)
        if found["hasActiveScene"] and "worldOrigin" not in found:
            raise FilmError("the editor's olo_scene_summary has no worldOrigin: the editor is older than this tool. Rebuild OloEditor")
        return found

    def start(self, plan: dict, as_is: bool, project: Path | None) -> None:
        """`project`: the .oloproj the check played, None when the plan names none."""
        summary = self.summary()
        # Before the scene is opened: a scene name is read against the editor's own project.
        opened = summary.get("projectFile")
        if project is not None and (not opened or Path(opened).resolve() != project.resolve()):
            raise FilmError(f"the editor has {f'the project {opened}' if opened else 'no project file'} open, and the plan was checked with "
                            f"{project.resolve()}. Attach the editor to that one")
        if as_is:
            if not summary["isPlaying"]:
                raise FilmError("--as-is films a game that is playing, and the editor is not in Play")
        else:
            scene = plan["input"].get("scene")
            if not scene or not plan.get("project"):
                raise FilmError("an editor can open a plan's scene, not its fixture, save or trace. Load it there and use --as-is, "
                                "or film it windowless with `run`")
            if plan.get("start_instant") is not None or plan.get("pace_level") is not None:
                raise FilmError("start_instant and pace_level drive the clock, which a running editor does not take from outside. Bring the "
                                "game there and use --as-is")
            opened = self.tool("olo_scene_open", path=scene)
            if not opened["ok"]:
                raise FilmError(f"the editor did not open {scene}: {opened['message']}")
            played = self.tool("olo_scene_play")
            if not self.tool("olo_scene_summary")["isPlaying"]:
                raise FilmError(f"the editor did not enter Play: {played.get('message')}")
        paused = self.tool("olo_editor_pause", paused=True)
        if not paused.get("paused"):
            raise FilmError(f"the editor did not pause: {paused}")

    def camera(self, name: str | None) -> str:
        """The id of the playing scene's primary camera, which draws the game's view."""
        page = 0
        candidates = []
        while page is not None:
            listed = self.tool("olo_scene_list_entities", pageSize=200, page=page, **({"namePattern": name} if name else {}))
            candidates += listed["entities"]
            page = listed.get("nextPage")
        # Most cameras are called one: ask those first.
        for entity in sorted(candidates, key=lambda e: "camera" not in e["name"].lower()):
            for component in self.tool("olo_entity_list_fields", entity=entity["id"], component="CameraComponent")["components"]:
                if any(field["field"] == "Primary" and field["value"] is True for field in component["fields"]):
                    # Its transform is then relative to something that moves.
                    parent = entity.get("parent")
                    if parent:
                        raise FilmError(f"the primary camera '{entity['name']}' is attached to the entity {parent}, so it cannot be put at a "
                                        "world position from outside. Film it windowless with `run`, which has a camera of its own")
                    return entity["id"]
        raise FilmError("the playing scene has no primary camera" + (f" named like '{name}'" if name else ""))

    def tick(self) -> int:
        return self.tool("olo_game_state_digest")["simulationTick"]

    def step(self, frames: int) -> None:
        want = self.tick() + frames
        while frames > 0:
            self.tool("olo_editor_step", frames=min(frames, 60))
            frames -= 60
            deadline = time.monotonic() + 120
            while (now := self.tick()) < want - max(frames, 0):
                if time.monotonic() > deadline:
                    raise FilmError(f"the editor stopped stepping at tick {now} (is it minimised?)")
                time.sleep(0.02)
        if now != want:
            raise FilmError(f"the editor is at tick {now}, not {want}: something else is stepping it")

    def pose(self, camera: str, pose: dict) -> None:
        # The camera's own script moved it during the steps. The scene is paused, so
        # this stands until the next ones. The floating origin may have moved too.
        summary = self.summary()
        origin = summary["worldOrigin"]
        # Both writes go into the scene object the film started in, or into none: Play started or
        # stopped in the editor would otherwise split a pose across two scenes (the editor checks it
        # in the same job as the write).
        instance = summary.get("sceneInstance")
        if getattr(self, "scene_instance", None) is None:
            self.scene_instance = instance
        elif instance != self.scene_instance:
            raise FilmError("the editor's scene changed during the film (Play started or stopped, or another scene was opened)")
        guard = {"expectSceneInstance": instance} if instance else {}
        self.tool("olo_entity_set_field", entity=camera, component="TransformComponent", field="Translation",
                  value=[absolute - zero for absolute, zero in zip(pose["position"], origin)], **guard)
        self.tool("olo_entity_set_field", entity=camera, component="TransformComponent", field="Rotation",
                  value=[-math.radians(pose["pitch"]), -math.radians(pose["yaw"]), 0.0], **guard)

    def frame_number(self) -> int:
        return self.tool("olo_perf_snapshot")["renderFrameNumber"]

    def frame(self, before: int) -> tuple[dict, dict]:
        """The work and the times of a frame drawn at the pose, where `before` was the last published frame once the pose was set.

        The editor goes on drawing the paused world, so this need not be the very frame of the screenshot."""
        # The frame after it may have been drawn before the pose, and only the next one publishes it.
        deadline = time.monotonic() + 30
        while (found := self.tool("olo_perf_snapshot"))["renderFrameNumber"] < before + 2:
            if time.monotonic() > deadline:
                raise FilmError("the editor draws no frames, so there are no frame statistics (is it minimised?)")
            time.sleep(0.02)
        return ({"draw_calls": found["drawCalls"], "triangles": found["triangles"], "crowd_members": found.get("crowdMembersSubmitted")},
                {"cpu_ms": found["cpuMs"], "gpu_ms_of_an_earlier_frame": found["gpuMs"]})

    def views(self, columns: list[dict]) -> dict:
        out = {}
        for column in columns:
            row = column.get("row", 0)
            answer = self.tool("olo_game_state_views", view=column["view"], columns=[column["column"]], page=row, pageSize=1)
            out[f"{column['view']}.{column['column']}[{row}]"] = answer["rows"][0][column["column"]] if answer["rows"] else None
        return out


def command_live(args) -> int:
    sys.path.insert(0, str(ROOT / "scripts/perf"))
    from editor_mcp import Client

    if not args.no_sheet:
        pillow()  # before the editor is touched, not after
    exe = find_exe(args)
    plan_file, plan, out = prepare(args, exe)
    if abs(plan.get("step_seconds", LiveEditor.STEP) - LiveEditor.STEP) > 1e-6:
        raise FilmError("the editor steps 1/60 s: film another step size windowless with `run`")
    if not check(args, exe, plan_file, plan, out):
        return 1
    discovery = Path(args.discovery) if args.discovery else Path(tempfile.gettempdir()) / f"oloengine-mcp-{args.port}.json"
    if not discovery.is_file():
        raise FilmError(f"no editor is attached: {discovery} does not exist (run-oloengine: driver.ps1 -Action attach -AllowWrites)")
    editor = LiveEditor(Client(discovery))
    editor.start(plan, args.as_is, worktree_of(exe) / "OloEditor" / plan["project"] if plan.get("project") else None)
    camera = editor.camera(args.camera)
    # Only now: an editor that cannot be filmed leaves the last film alone.
    directory = out / "live"
    fresh_folder(directory)
    (directory / "frames").mkdir()
    first_tick = editor.tick()
    rows = []
    no_digest = None
    for checked in read_rows(out / "check"):
        if checked["picture"] > 0:
            editor.step(plan.get("steps_per_picture", 1))
        editor.pose(camera, checked["camera"])
        # Only after the whole pose: frames published while it was set may show the camera half moved.
        drawn = editor.frame_number()
        # Rendered fresh at the new pose, with the world held.
        shot = editor.tool("olo_screenshot", forceFrame=True, settleFrames=args.settle, maxWidth=min(4096, plan.get("picture", {}).get("width", 1920)),
                           path=f"films/{plan['id']}-{checked['picture']:04}.png")
        if shot.get("stale"):
            raise FilmError(f"picture {checked['picture']}: the editor answered with an old frame (is it minimised?)")
        if shot.get("settleTimedOut"):
            raise FilmError(f"picture {checked['picture']}: the editor did not draw fresh frames at the pose in time, so the picture may be an older one")
        name = f"frames/{checked['picture']:04}.png"
        shutil.move(shot["path"], directory / name)
        work, times = editor.frame(drawn)
        state = editor.tool("olo_game_state_digest")
        if not state["available"]:
            no_digest = state.get("reason", "the editor gives no reason")
        step = state["simulationTick"] - first_tick
        rows.append({"picture": checked["picture"], "step": step, "seconds": step * LiveEditor.STEP,
                     "instant": int(state["instant"]) if "instant" in state else None,
                     "tick": state["simulationTick"], "digest": state.get("digest"), "camera": checked["camera"],
                     "views": editor.views(plan.get("views", [])), "frame": work, "timing": times, "file": name})
    (directory / "rows.jsonl").write_text("".join(json.dumps(row) + "\n" for row in rows), encoding="utf-8")
    log = worktree_of(exe) / "OloEditor/OloEngine.log"
    named = re.search(r"\[RHI\] Backend: (\w+)", log.read_text(encoding="utf-8", errors="replace")) if log.is_file() else None
    notes = ["the lens (fov, near, far) is the game camera's own",
             "frame and timing are of a frame of the same held view, not of the very frame in the picture"]
    if plan.get("hide") or plan.get("picture") or plan.get("interface") is False:
        notes.append("hide, interface and picture settings are the editor's own")
    if plan.get("entities"):
        notes.append("the rows do not say where the plan's entities are")
    if not plan.get("project"):
        notes.append("the plan names no project, so nobody checked that the editor plays the world the poses were checked in")
    report = {"schema_version": 1, "mode": "live", "id": plan["id"], "pictures": len(rows), "pictures_planned": plan["pictures"], "complete": True,
              "backend": named.group(1).lower() if named else "unknown", "path": "as the editor has it", "build": {"id": "the running editor"}, "problems": [],
              "digest": f"none: {no_digest}" if no_digest else "in every row", "notes": notes}
    (directory / "film.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    show_report("live", report)
    if not args.no_sheet:
        print(f"  look at: {make_sheet(directory)}")
    print("The game stays paused where the film ended.")
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)

    def add(name, run, text, plan=True):
        command = commands.add_parser(name, help=text)
        command.set_defaults(run=run)
        if plan:
            command.add_argument("plan", help="a plan file, or the name of one in scripts/film/plans")
            command.add_argument("--out", help=f"output folder (default: {OUTPUT.as_posix()}/<plan id>)")
            command.add_argument("--timeout", type=float, default=1800, help="seconds each process may take (default 1800)")
        return command

    def add_exe(command):
        command.add_argument("--exe", help="the OloEngine-Tests binary to run")
        command.add_argument("--config", default="Release", help="without --exe: build-cached's configuration (default Release)")

    checker = add("check", command_check, "play the plan without a GPU and check files, names and camera")
    add_exe(checker)
    runner = add("run", command_run, "check, film, compare, and make the contact sheet")
    add_exe(runner)
    runner.add_argument("--backend", choices=BACKENDS, default="both")
    runner.add_argument("--repeat", type=int, default=1, help="film each backend this often and compare the rows")
    pair = add("pair", command_pair, "film the plan with two builds, side by side")
    pair.add_argument("--before", required=True, help="OloEngine-Tests of the old build, in its own checkout")
    pair.add_argument("--after", required=True, help="OloEngine-Tests of the new build")
    pair.add_argument("--backend", choices=["opengl", "vulkan"], default="opengl")
    live = add("live", command_live, "take the plan's poses in a running editor, through MCP")
    add_exe(live)
    where = live.add_mutually_exclusive_group(required=True)
    where.add_argument("--port", type=int, help="the editor's MCP port")
    where.add_argument("--discovery", help="its discovery file")
    live.add_argument("--as-is", action="store_true", help="film the game that is playing instead of opening the plan's scene")
    live.add_argument("--camera", help="part of the primary camera's name (default: search all)")
    live.add_argument("--settle", type=int, default=8, help="frames rendered at each pose before its picture (default 8)")
    for command in (runner, pair, live):
        command.add_argument("--no-sheet", action="store_true", help="skip the contact sheet (it needs Pillow)")
    for command in (checker, runner, pair, live):
        command.add_argument("--path", choices=["Forward", "ForwardPlus", "Deferred"], help="render path, in place of the plan's")
    compare = add("compare", command_compare, "compare two runs' rows", plan=False)
    compare.add_argument("a")
    compare.add_argument("b")
    sheet = add("sheet", command_sheet, "make a film's contact sheet again", plan=False)
    sheet.add_argument("directory")

    args = parser.parse_args(argv)
    if getattr(args, "repeat", 1) < 1:
        parser.error("--repeat must be at least 1")
    try:
        return args.run(args)
    except FilmError as error:
        print(f"film: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
