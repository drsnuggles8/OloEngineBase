"""Builds KESTREL's people of the 1950s and later: bodies on the skier's rig, three levels of detail, shared maps (#1748, #2353).

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_people.py -- [Loden ...] [--gear] [--boards] [--stage DIR]

Without names it builds every outfit. --boards writes only the snowboards (../Props/Snowboard). --gear also repaints the sheets of boots, gloves, goggles, skis
and poles, which several outfits share. The first run downloads the CC0 base body once (NOTICE.txt); draped clothes are kept in the same cache.
The clips come from ../Skier. After a change to them run ../Skier/build_skier.py: it puts them into these files
without Blender.
"""

import json
import sys
import tempfile
import time
import warnings
from pathlib import Path

warnings.filterwarnings("ignore", category=DeprecationWarning)
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[2] / "Tools" / "ArtPipeline"))

import bpy  # noqa: E402
import kestrel_people as people  # noqa: E402
import kestrel_people_boards as boards  # noqa: E402
import kestrel_people_hair as strands  # noqa: E402
import kestrel_people_later as later  # noqa: E402
import kestrel_people_later_gear as later_gear  # noqa: E402
import kestrel_people_outfits as outfits  # noqa: E402
import kestrel_people_sheets as sheets  # noqa: E402
import kestrel_people_staff as staff  # noqa: E402
from kestrel_publish import publish  # noqa: E402

WHITE = (1.0, 1.0, 1.0)
RECIPES = {**outfits.OUTFITS, **staff.OUTFITS, **later.OUTFITS, **boards.OUTFITS}  # the day skiers, who works in the resort, the guests of later years, snowboarders


def build(stage: Path, name: str, motion) -> list[str]:
    figure = RECIPES[name]()
    figure.lay("Outfit")
    figure.lay("Head")
    files = people.save(stage, name + "Outfit", figure.bake_sheet("Outfit", figure.looks))
    files += people.save(stage, name + "Head", figure.bake_sheet("Head"))
    colours = {c: {"Outfit": (f"{name}Outfit{c}", f"{name}Outfit", WHITE), "Head": (f"{name}Head", f"{name}Head", WHITE), "Gear": ("SkierGear" + figure.kit, "SkierGear" + figure.kit, WHITE),
                   "Hair": ("HairStrands", "HairStrands", tuple(min(1.0, 1.25 * float(v)) for v in figure.look["hair"]))} for c in figure.looks}
    for k in range(people.LEVELS):
        level = figure.level(k)
        files += people.write_body(stage, name, k, level, motion, colours)
        low = min(float(v["p"][:, 1].min()) for v in level.values())
        size = [round(float(max(v["p"][:, i].max() for v in level.values()) - min(v["p"][:, i].min() for v in level.values())), 3) for i in range(3)]
        print(f"{name}LOD{k}: {sum(len(v['t']) for v in level.values()):,} triangles ({', '.join(f'{s} {len(v['t']):,}' for s, v in level.items())}), size {size}, lowest {low:.3f} m", flush=True)
    return files


def main() -> None:
    started = time.perf_counter()
    bpy.ops.wm.read_factory_settings(use_empty=True)
    argv = sys.argv[sys.argv.index("--") + 1 :] if "--" in sys.argv else []
    staged = Path(argv[argv.index("--stage") + 1]).resolve() if "--stage" in argv else None
    wanted = [a for a in argv if a in RECIPES] or ([] if "--gear" in argv else list(RECIPES))
    if "--boards" in argv:
        with tempfile.TemporaryDirectory(prefix="kestrel-boards-") as scratch:
            stage = staged or Path(scratch)
            stage.mkdir(parents=True, exist_ok=True)
            made = {Path(name).name: content for name, content in boards.models().items()}
            for name, content in made.items():
                (stage / name).write_bytes(content.encode("utf-8") if isinstance(content, str) else content)
            if staged is None:
                print(f"published {len(publish(stage, (HERE / boards.WHERE).resolve(), list(made)))} changed file(s)")
        return
    with tempfile.TemporaryDirectory(prefix="kestrel-people-") as scratch:
        stage = staged or Path(scratch)
        stage.mkdir(parents=True, exist_ok=True)
        motion = people.clips()
        (stage / people.MOTION).write_bytes(motion[0].payload)
        files = [people.MOTION]
        # What several people share is made again when the code it came from has changed.
        record = HERE / sheets.RECORD
        made = json.loads(record.read_text(encoding="utf-8")) if record.is_file() else {}
        stale = [s for s in ["HairStrands", *("SkierGear" + kit for kit in (*outfits.KITS, *later.WORN, *boards.KITS))] if "--gear" in argv or made.get(s) != sheets.digest(s) or not (HERE / f"{s}Color.png").is_file()]
        for sheet in stale:
            if sheet == "HairStrands":
                files += people.save(stage, sheet, strands.sheet(), strands.write_png)
            elif sheet.removeprefix("SkierGear") in later_gear.KITS:
                files += people.save(stage, sheet, later_gear.sheet(sheet.removeprefix("SkierGear")))
            elif sheet.removeprefix("SkierGear") in boards.KITS:
                files += people.save(stage, sheet, boards.sheet(sheet.removeprefix("SkierGear")))
            else:
                files += people.save(stage, sheet, outfits.gear_set(sheet.removeprefix("SkierGear")).bake_sheet("Gear", cells=outfits.gear_cells))
            made[sheet] = sheets.digest(sheet)
            print(f"shared sheet {sheet} made again", flush=True)
        if stale:
            (stage / sheets.RECORD).write_text(json.dumps(made, indent=1, sort_keys=True) + "\n", encoding="utf-8", newline="\n")
            files.append(sheets.RECORD)
        for name in wanted:
            files += build(stage, name, motion)
        if staged is None:
            print(f"published {len(publish(stage, HERE, files))} changed file(s) to {HERE}")
    print(f"generator time {time.perf_counter() - started:.0f} s")


if __name__ == "__main__":
    main()
