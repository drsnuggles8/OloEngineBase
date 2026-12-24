"""Cut the UI themes' and the main menu's fonts from their sources (#2095, #2208).

    python build_fonts.py

The engine draws the glyph a character maps to and applies no OpenType features. Alegreya Sans and
Vollkorn map 0-9 to old-style figures, which jump above and below the line in a row of amounts, so
these cuts map them to the lining, tabular figures the same files contain. Vollkorn and
Caveat are variable fonts; their cuts are the bold instances. Jost is variable too: the main menu uses a
medium and a bold instance, and its figures are lining already. Nothing else changes. Sources, unmodified, with
their licences: docs/experience/mockups/2026-12-ui-shapes/fonts/. Needs fonttools.
"""

import shutil
from pathlib import Path

from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont

PROJECT = Path(__file__).resolve().parents[2]
SOURCES = PROJECT / "docs/experience/mockups/2026-12-ui-shapes/fonts"
OUT = PROJECT.parent / "assets/fonts"

# folder, source file, cut, weight of a variable font, whether its figures are replaced
CUTS = [
    ("alegreya-sans", "AlegreyaSans-Medium.ttf", "AlegreyaSans-Medium.ttf", None, True),
    ("alegreya-sans", "AlegreyaSans-Bold.ttf", "AlegreyaSans-Bold.ttf", None, True),
    ("vollkorn", "Vollkorn.ttf", "Vollkorn-Bold.ttf", 700, True),
    ("caveat", "Caveat.ttf", "Caveat-Bold.ttf", 700, False),
    ("patrick-hand", "PatrickHand-Regular.ttf", "PatrickHand-Regular.ttf", None, False),
    ("courier-prime", "CourierPrime-Bold.ttf", "CourierPrime-Bold.ttf", None, False),
    ("jost", "Jost.ttf", "Jost-Medium.ttf", 500, False),
    ("jost", "Jost.ttf", "Jost-Bold.ttf", 700, False),
]


def substitutions(font, tag):
    """The one-to-one glyph replacements of an OpenType feature."""
    table, pairs = font["GSUB"].table, {}
    lookups = {i for record in table.FeatureList.FeatureRecord if record.FeatureTag == tag for i in record.Feature.LookupListIndex}
    for index in sorted(lookups):
        for sub in table.LookupList.Lookup[index].SubTable:
            sub = getattr(sub, "ExtSubTable", sub)
            pairs.update(getattr(sub, "mapping", {}))
    return pairs


def use_lining_figures(font):
    lining, tabular = substitutions(font, "lnum"), substitutions(font, "tnum")
    for table in font["cmap"].tables:
        if not table.isUnicode():
            continue
        for digit in range(ord("0"), ord("9") + 1):
            glyph = table.cmap[digit]
            glyph = lining.get(glyph, glyph)
            table.cmap[digit] = tabular.get(glyph, glyph)
    outline, best = font["glyf"], font.getBestCmap()
    glyphs = [best[digit] for digit in range(ord("0"), ord("9") + 1)]
    widths = {font["hmtx"][glyph][0] for glyph in glyphs}
    tops = [outline[glyph].yMax for glyph in glyphs]
    lows = [outline[glyph].yMin for glyph in glyphs]
    if len(widths) != 1 or max(tops) - min(tops) > 60 or min(lows) < -40:
        raise SystemExit(f"the figures are not lining and tabular: widths {widths}, tops {tops}, lows {lows}")


for folder, source, cut, weight, figures in CUTS:
    font = TTFont(SOURCES / folder / source, recalcTimestamp=False)  # the same bytes every time
    if weight is not None:
        font = instantiateVariableFont(font, {"wght": weight}, updateFontNames=True)
    if figures:
        use_lining_figures(font)
    target = OUT / folder
    target.mkdir(parents=True, exist_ok=True)
    if weight is None and not figures:
        shutil.copyfile(SOURCES / folder / source, target / cut)
    else:
        font.save(target / cut)
    shutil.copyfile(SOURCES / folder / "OFL.txt", target / "OFL.txt")
    print(folder, cut, (target / cut).stat().st_size)
