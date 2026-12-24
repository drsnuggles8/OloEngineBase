"""Make the bus that shows where guests arrive (#2209), alone and with an arrow to each side.

    python build_arrival_icon.py

The shape is our own drawing (arrival_bus_shape.png, white on nothing). It gets its colour, a dark outline
and a soft shadow here, at twice the size it has on a screen of 1080 lines. Every picture has the bus in its
middle, so the game places them all alike (ArrivalMarker.cs knows these numbers). A picture keeps its handle
when it is made again: the start scene names it by that. Needs Pillow.

The files are upside down on purpose: an image widget shows a texture that way (UIRenderer::DrawImage; the
Drift menu's backdrop is stored the same). And they are "Linear": the widget's colours are the screen's own, so
nothing may be converted on the way.
"""

import struct
from pathlib import Path

from build_ui_textures import FOLDER, PROJECT, REGISTRY, TEXTURE_2D, handle_of, read_registry
from PIL import Image, ImageChops, ImageDraw, ImageFilter

SIDE = 256
BUS = 152  # pixels wide
OUTLINE = 8
GAP, ARROW = 9, 20  # between the outline and the arrow, and the arrow's length
FINE = 4  # drawn that much larger, then made smaller
AMBER, DARK = (255, 176, 32), (38, 24, 10)
IMPORT = "TextureImportSettings:\n  Version: 2\n  Format: BC7\n  ColorSpace: Linear\n  GenerateMips: true\n"


def shape(way):
    """What is amber: the bus, and the arrow beside it."""
    side = SIDE * FINE
    alpha = Image.open(Path(__file__).with_name("arrival_bus_shape.png")).getchannel("A")
    alpha = alpha.crop(alpha.getbbox())
    width = BUS * FINE
    alpha = alpha.resize((width, round(alpha.height * width / alpha.width)), Image.LANCZOS)
    out = Image.new("L", (side, side), 0)
    out.paste(alpha, ((side - alpha.width) // 2, (side - alpha.height) // 2))
    if way:
        dx, dy = {"Left": (-1, 0), "Right": (1, 0), "Up": (0, -1), "Down": (0, 1)}[way]
        half = (alpha.width if dx else alpha.height) / 2
        foot, tip = half + (OUTLINE + GAP) * FINE, half + (OUTLINE + GAP + ARROW) * FINE
        middle, wide = side / 2, ARROW * FINE * 0.95
        point = lambda along, aside: (middle + dx * along + dy * aside, middle + dy * along + dx * aside)
        ImageDraw.Draw(out).polygon([point(tip, 0), point(foot, wide), point(foot, -wide)], fill=255)
    return out


def picture(way):
    inside = shape(way)
    # A round brush: the outline follows every edge, the windows' too.
    blurred = inside.filter(ImageFilter.GaussianBlur(OUTLINE * FINE * 0.55))
    outline = blurred.point(lambda v: min(255, max(0, (v - 8) * 24)))
    # The windows are dark, not holes with a dark rim: whatever the outside does not reach.
    reached = outline.point(lambda v: 255 if v > 127 else 0)
    ImageDraw.floodfill(reached, (0, 0), 128)
    outline = ImageChops.lighter(outline, reached.point(lambda v: 0 if v == 128 else 255))
    small = lambda image: image.resize((SIDE, SIDE), Image.LANCZOS)
    inside, outline = small(inside), small(outline)
    shadow = Image.new("L", (SIDE, SIDE), 0)
    shadow.paste(outline, (0, 5))
    shadow = shadow.filter(ImageFilter.GaussianBlur(6)).point(lambda v: v * 55 // 100)
    # The dark colour is everywhere, also where nothing shows, so that no edge gets a pale rim when it is made smaller.
    colour = Image.composite(Image.new("RGB", (SIDE, SIDE), AMBER), Image.new("RGB", (SIDE, SIDE), DARK), inside)
    colour.putalpha(Image.composite(Image.new("L", (SIDE, SIDE), 255), shadow, outline))
    return colour


def main():
    entries = read_registry()
    known = {path: handle for handle, _, path in entries}
    for way in ("", "Left", "Right", "Up", "Down"):
        path = f"{FOLDER}/ArrivalBus{way}.png"
        picture(way).transpose(Image.FLIP_TOP_BOTTOM).save(PROJECT / path, optimize=True)
        (PROJECT / f"{path}.oloimport").write_text(IMPORT, encoding="utf-8", newline="\n")
        if path not in known:
            known[path] = handle_of(path, set(known.values()))
            entries.append((known[path], TEXTURE_2D, path))
        print(path, known[path])
    data = struct.pack("<II", 3, len(entries))
    for handle, kind, path in sorted(entries):
        raw = path.encode("utf-8")
        data += struct.pack("<QII", handle, kind, len(raw)) + raw
    REGISTRY.write_bytes(data)


if __name__ == "__main__":
    main()
