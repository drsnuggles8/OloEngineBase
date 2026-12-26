"""Which sources the maps that several people share were made from (#1748). Standard library only: the file tests use it too.

A person's own maps are made with the person. The shared ones, gear and strands, are made once, and a change to their painter
would otherwise go unnoticed: `shared_sheets.json` beside the maps keeps a digest of the code each one came from."""

from __future__ import annotations

import hashlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
RECORD = "shared_sheets.json"


LATER = ("Seventies", "Nineties", "NinetiesRed", "Teens")  # kits of the guests after 1965 (kestrel_people_later_gear)
BOARDS = ("BoardNineties", "BoardTeens")  # and of the snowboarders (kestrel_people_boards)


def _text(name: str) -> str:
    return (HERE / name).read_text(encoding="utf-8")


def digest(sheet: str) -> str:
    """The digest of the code a shared sheet is made with: `HairStrands`, or `SkierGear` with the name of a kit."""
    if sheet == "HairStrands":
        text = _text("kestrel_people_hair.py").split("# --- the strips")[0]
    elif sheet.removeprefix("SkierGear") in LATER + BOARDS:
        own = ("kestrel_people_boards.py",) if sheet.removeprefix("SkierGear") in BOARDS else ()
        text = "".join(_text(name) for name in (*own, "kestrel_people_later_gear.py", "kestrel_people.py", "kestrel_people_bake.py", "kestrel_people_paint.py", "kestrel_people_wear.py"))
    else:
        recipes = _text("kestrel_people_outfits.py")
        start = recipes.index("KITS = {")
        text = recipes[start : recipes.index("\n\n\n", recipes.index("def gear_set("))]
        text += "".join(_text(name) for name in ("kestrel_people.py", "kestrel_people_bake.py", "kestrel_people_paint.py", "kestrel_people_wear.py"))
    return hashlib.sha256(text.encode()).hexdigest()
