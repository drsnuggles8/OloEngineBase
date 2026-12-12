"""Parts shared by KESTREL's 1950s resort buildings (#1930): log and boarded walls, windows,
doors, and the Salzburg low-pitched shingle roof weighted with battens and stones.

Every function draws into a kestrel_art.Builder in its current frame, in engine space (metres,
+Y up). A building's pivot is the middle of its footprint at ground level; its bounding box,
roof overhang included, is the `Size` of its Buildings.olocontent definition, which the
validator and KestrelArtPipelineTest hold it to.
"""

from __future__ import annotations

import math

from kestrel_art import Builder

LOG = 0.19  # height of one log course, metres


def log_walls(b: Builder, width: float, depth: float, y0: float, y1: float, material="LarchBoardsDark", overhang=0.16):
    """Blockbau: square-hewn logs, alternating courses crossing and protruding at the corners."""
    courses = max(1, round((y1 - y0) / LOG))
    h = (y1 - y0) / courses
    for k in range(courses):
        y = y0 + h * (k + 0.5)
        long_x = k % 2 == 0
        ext_x = overhang if long_x else 0.0
        ext_z = 0.0 if long_x else overhang
        for z in (-depth / 2 + 0.09, depth / 2 - 0.09):
            b.box((0, y, z), (width + 2 * ext_x, h * 0.985, 0.18), material, bevel=0.025, uv_axes=((0, 1, 0), (1, 0, 0)))
        for x in (-width / 2 + 0.09, width / 2 - 0.09):
            b.box((x, y, 0), (0.18, h * 0.985, depth + 2 * ext_z), material, bevel=0.025, uv_axes=((0, 1, 0), (0, 0, 1)))
    # Moss-and-tar chinking between the logs: one recessed core so no light leaks between courses.
    b.box((0, (y0 + y1) / 2, 0), (width - 0.12, y1 - y0, depth - 0.12), "BlackRubber")


def window(b: Builder, center, facing: str, width=0.7, height=0.8, shutters=True, frame="PaintedSteelCream", shutter="PaintedSteelGreen"):
    """A small casement window on a wall facing +x, -x, +z or -z, with frame, sill and shutters."""
    sign = 1 if facing[0] == "+" else -1
    along_x = facing[1] == "z"  # a window in a z-facing wall spans x
    cx, cy, cz = center

    def at(offset_out, offset_along, offset_up):
        if along_x:
            return (cx + offset_along, cy + offset_up, cz + sign * offset_out)
        return (cx + sign * offset_out, cy + offset_up, cz + offset_along)

    def size(out, along, up):
        return (along, up, out) if along_x else (out, up, along)

    b.box(at(0.0, 0, 0), size(0.06, width, height), "WindowGlass")
    for s in (-1, 1):
        b.box(at(0.03, s * (width / 2 + 0.03), 0), size(0.07, 0.07, height + 0.12), frame, bevel=0.008)
        b.box(at(0.03, 0, s * (height / 2 + 0.03)), size(0.07, width + 0.12, 0.07), frame, bevel=0.008)
    b.box(at(0.03, 0, 0), size(0.05, 0.04, height), frame)  # mullion
    b.box(at(0.08, 0, -height / 2 - 0.08), size(0.16, width + 0.2, 0.05), "LarchBoardsDark", bevel=0.01)  # sill
    if shutters:
        for s in (-1, 1):
            b.box(at(0.06, s * (width * 0.75 + 0.1), 0), size(0.04, width / 2 + 0.02, height + 0.1), shutter, bevel=0.01)
            for k in (-1, 0, 1):
                b.box(at(0.085, s * (width * 0.75 + 0.1), k * height / 3.2), size(0.012, width / 2 - 0.04, 0.03), shutter)


def door(b: Builder, center, facing: str, width=0.9, height=1.9):
    """A planked door with a dark frame and a ledge-and-brace pattern."""
    sign = 1 if facing[0] == "+" else -1
    along_x = facing[1] == "z"
    cx, cy, cz = center

    def at(out, along, up):
        return (cx + along, cy + up, cz + sign * out) if along_x else (cx + sign * out, cy + up, cz + along)

    def size(out, along, up):
        return (along, up, out) if along_x else (out, up, along)

    b.box(at(0, 0, height / 2), size(0.06, width, height), "LarchBoards", bevel=0.01, uv_axes=((1, 0, 0), (0, 1, 0)) if along_x else ((0, 0, 1), (0, 1, 0)))
    for s in (-1, 1):
        b.box(at(0.04, s * (width / 2 + 0.06), height / 2 + 0.06), size(0.1, 0.12, height + 0.12), "LarchBoardsDark", bevel=0.012)
    b.box(at(0.04, 0, height + 0.1), size(0.12, width + 0.24, 0.14), "LarchBoardsDark", bevel=0.012)
    for up in (0.3, height - 0.3):
        b.box(at(0.045, 0, up), size(0.03, width - 0.1, 0.1), "LarchBoardsDark")
    b.tube(at(0.07, width * 0.35, height * 0.5), at(0.12, width * 0.35, height * 0.5), 0.02, "GalvanisedSteel", sides=6)


def stone_roof(b: Builder, half_width: float, half_depth: float, eave_y: float, ridge_y: float, snow=False, rows=3, seed=1, weighted=True):
    """A low-pitched gable roof (ridge along Z) of larch shingles held by battens and stones.

    The Pinzgau and Pongau Legschindeldach: split shingles laid loose, pinned by horizontal
    poles weighted with fieldstones. `snow` swaps in the snow-dusted shingles and stones and adds
    a settled snow layer from which the stones still show.
    """
    shingles = "LarchShinglesSnow" if snow else "LarchShingles"
    stones = "FieldstoneSnow" if snow else "Fieldstone"
    hx, hz = half_width, half_depth
    b.roof_plane((-hx, eave_y, hz), (-hx, eave_y, -hz), (0, ridge_y, -hz), (0, ridge_y, hz), 0.1, shingles, "LarchBoardsDark")
    b.roof_plane((hx, eave_y, -hz), (hx, eave_y, hz), (0, ridge_y, hz), (0, ridge_y, -hz), 0.1, shingles, "LarchBoardsDark")
    b.beam((0, ridge_y + 0.02, -hz - 0.04), (0, ridge_y + 0.02, hz + 0.04), 0.1, 0.16, "LarchBoardsDark")
    # Barge boards along the gable edges.
    for z in (-hz - 0.02, hz + 0.02):
        for sx in (-1, 1):
            b.beam((sx * hx, eave_y - 0.06, z), (0, ridge_y - 0.06, z), 0.2, 0.04, "LarchBoardsDark")
    slope = (ridge_y - eave_y) / hx
    seed_offset = 0
    for sx in (-1, 1) if weighted else ():
        for r in range(rows):
            x = sx * hx * (0.25 + 0.65 * r / max(1, rows - 1))
            y = ridge_y - abs(x) * slope + 0.05
            b.tube((x, y, -hz + 0.1), (x, y, hz - 0.1), 0.055, "LarchBoardsDark", sides=7)
            count = int((2 * hz - 0.4) / 0.55)
            for k in range(count):
                z = -hz + 0.3 + k * (2 * hz - 0.6) / max(1, count - 1)
                seed_offset += 1
                radius = 0.11 + 0.05 * ((seed * 31 + seed_offset * 17) % 7) / 6
                b.rock((x - sx * 0.12, y + radius * 0.35, z), radius, stones, seed * 1000 + seed_offset)
    if snow:
        inset = 0.06
        lift = 0.07
        b.roof_plane((-(hx - inset), eave_y + lift, hz - inset), (-(hx - inset), eave_y + lift, -(hz - inset)),
                     (0, ridge_y + lift, -(hz - inset)), (0, ridge_y + lift, hz - inset), 0.22, "Snow")
        b.roof_plane(((hx - inset), eave_y + lift, -(hz - inset)), ((hx - inset), eave_y + lift, hz - inset),
                     (0, ridge_y + lift, hz - inset), (0, ridge_y + lift, -(hz - inset)), 0.22, "Snow")
        # A rounded cornice of snow hanging at each eave.
        for sx in (-1, 1):
            b.tube((sx * (hx - inset), eave_y + lift - 0.06, -(hz - inset)), (sx * (hx - inset), eave_y + lift - 0.06, hz - inset), 0.1, "Snow", sides=8)


def chimney(b: Builder, x: float, z: float, y0: float, top: float, size=0.55):
    b.box((x, (y0 + top) / 2, z), (size, top - y0, size), "Fieldstone", bevel=0.03)
    b.box((x, top - 0.04, z), (size + 0.12, 0.08, size + 0.12), "Fieldstone", bevel=0.02)


def woodpile(b: Builder, center, length: float, height: float, depth=0.5, seed=3):
    """Split firewood stacked under an eave: rows of short logs seen end-on."""
    cx, cy, cz = center
    rows = max(1, int(height / 0.14))
    per_row = max(1, int(length / 0.15))
    for r in range(rows):
        for k in range(per_row):
            z = cz - length / 2 + (k + 0.5 + 0.5 * (r % 2)) * length / (per_row + 0.5)
            y = cy + 0.07 + r * 0.13
            jitter = ((seed * 13 + r * 7 + k * 3) % 5 - 2) * 0.01
            b.tube((cx - depth / 2, y + jitter, z), (cx + depth / 2, y, z), 0.065, "LarchBoards", sides=6)


def bench(b: Builder, center, length: float, facing="+z"):
    cx, cy, cz = center
    along_x = facing[1] == "z"
    sign = 1 if facing[0] == "+" else -1
    if along_x:
        b.box((cx, cy + 0.44, cz + sign * 0.2), (length, 0.05, 0.32), "LarchBoards", bevel=0.01, uv_axes=((0, 0, 1), (1, 0, 0)))
        for s in (-1, 1):
            b.box((cx + s * (length / 2 - 0.15), cy + 0.21, cz + sign * 0.2), (0.06, 0.42, 0.28), "LarchBoardsDark", bevel=0.008)
    else:
        b.box((cx + sign * 0.2, cy + 0.44, cz), (0.32, 0.05, length), "LarchBoards", bevel=0.01, uv_axes=((1, 0, 0), (0, 0, 1)))
        for s in (-1, 1):
            b.box((cx + sign * 0.2, cy + 0.21, cz + s * (length / 2 - 0.15)), (0.28, 0.42, 0.06), "LarchBoardsDark", bevel=0.008)


def gable_boards(b: Builder, width: float, z: float, wall_top: float, ridge: float, facing: str, material="LarchBoards"):
    """The vertical boarding that closes a gable triangle above the log walls."""
    sign = 1 if facing == "+z" else -1
    pts = [(-width / 2, wall_top, z), (width / 2, wall_top, z), (0, ridge, z)]
    b.poly(pts if sign > 0 else list(reversed(pts)), material)
    # A small vent opening in the gable, framed.
    b.box((0, wall_top + (ridge - wall_top) * 0.45, z + sign * 0.02), (0.3, 0.3, 0.04), "WindowGlass")
    b.box((0, wall_top + (ridge - wall_top) * 0.45, z + sign * 0.03), (0.4, 0.4, 0.02), "LarchBoardsDark")


def pitch_y(x: float, half_width: float, eave_y: float, ridge_y: float) -> float:
    return ridge_y - (ridge_y - eave_y) * abs(x) / half_width


def chalet(b: Builder, size, wall_width: float, wall_depth: float, ground_top: float, wall_top: float, *,
           plinth=0.5, ground="LimePlaster", upper="LarchBoards", stones=False, snow=False, seed=1,
           windows=(), doors=(), chimneys=(), balcony=None):
    """A resort building: stone plinth, plastered ground floor, boarded upper floor or knee wall,
    and a shingle roof (ridge along Z) whose eaves and gables reach the definition's Size exactly.

    `size` is the Buildings.olocontent Size (x, y, z). `windows` and `doors` are (centre, facing)
    pairs; `balcony` is (y, depth) for a boarded balcony along the +z gable.
    """
    sx, sy, sz = size
    hx, hz = sx / 2, sz / 2
    ridge_y = sy - (0.12 if stones else 0.02)
    # The roof passes 15 cm above the wall top at the wall line and runs on to the eave.
    slope = (ridge_y - wall_top - 0.15) / (wall_width / 2)
    eave_y = wall_top + 0.15 - slope * (hx - wall_width / 2)
    b.box((0, plinth / 2, 0), (wall_width + 0.1, plinth, wall_depth + 0.1), "Fieldstone", bevel=0.04)
    b.box((0, (plinth + ground_top) / 2, 0), (wall_width, ground_top - plinth, wall_depth), ground, bevel=0.02)
    if wall_top > ground_top:
        b.box((0, (ground_top + wall_top) / 2, 0), (wall_width + 0.06, wall_top - ground_top, wall_depth + 0.06), upper, bevel=0.01)
        b.box((0, ground_top + 0.04, 0), (wall_width + 0.12, 0.1, wall_depth + 0.12), "LarchBoardsDark", bevel=0.01)
    gable_top = pitch_y(0, hx, eave_y, ridge_y) - 0.12
    for z, facing in ((wall_depth / 2 + 0.03, "+z"), (-wall_depth / 2 - 0.03, "-z")):
        gable_boards(b, wall_width + 0.06, z, wall_top, gable_top, facing, upper)
    stone_roof(b, hx, hz, eave_y, ridge_y, snow=snow, rows=3, seed=seed, weighted=stones)
    for centre, facing, *dims in windows:
        window(b, centre, facing, *(dims or (0.8, 1.0)))
    for centre, facing in doors:
        door(b, centre, facing, width=1.1, height=2.1)
    for x, z in chimneys:
        chimney(b, x, z, wall_top - 0.5, sy - 0.05)
    if balcony:
        y, depth = balcony
        z0 = wall_depth / 2
        b.box((0, y, z0 + depth / 2), (wall_width * 0.8, 0.08, depth), "LarchBoardsDark", bevel=0.01)
        for k in range(int(wall_width * 0.8 / 0.14)):
            x = -wall_width * 0.4 + 0.07 + k * 0.14
            b.box((x, y + 0.5, z0 + depth - 0.03), (0.06, 0.9, 0.025), "LarchBoards", uv_axes=((1, 0, 0), (0, 1, 0)))
        b.box((0, y + 0.97, z0 + depth - 0.03), (wall_width * 0.8, 0.07, 0.08), "LarchBoardsDark", bevel=0.01)
        for x in (-wall_width * 0.4, wall_width * 0.4):
            b.box((x, y + 0.48, z0 + depth - 0.03), (0.08, 1.0, 0.08), "LarchBoardsDark")
    return eave_y, ridge_y


__all__ = [n for n in dir() if not n.startswith("_") and n not in ("math", "annotations", "Builder")]
