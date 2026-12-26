"""KESTREL 1950s ticket office (kestrel.building.ticket_office, 10 x 5 x 8 m), plain and under snow.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_ticket_office.py

The building of the three reference assets that set the quality bar (#2147,
OloEditor/KestrelProject/docs/content/asset-quality-standard.md): a small valley office with a limewashed ground floor on
a rubble plinth, a boarded gable, two ticket windows under a shingled canopy, and a deep porch.
"""

import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_alpine_kit as kit  # noqa: E402
import kestrel_art as art  # noqa: E402
import kestrel_village_kit as village  # noqa: E402

W, D = 8.0, 5.4  # walls, metres
BACK = -0.35  # the walls stand back so the porch is deeper than the rear eave
PLINTH, FLOOR = 0.45, 2.60  # top of the stone, foot of the boarding
ROOF = kit.Roof(ridge=4.895, pitch=19.0, half_width=4.93, z0=-3.93, z1=3.93)


def office(snow: bool) -> art.Builder:
    b = art.Builder(finish=True)
    rng = random.Random(1950)
    front, rear = BACK + D / 2, BACK - D / 2
    with b.push((0, 0, BACK)):
        kit.plinth(b, W + 0.10, D + 0.10, PLINTH, seed=3)

    walls = {
        "front": kit.Wall(b, (-W / 2, 0, front), 0, W),
        "right": kit.Wall(b, (W / 2, 0, front), 90, D),
        "back": kit.Wall(b, (W / 2, 0, rear), 180, W),
        "left": kit.Wall(b, (-W / 2, 0, rear), 270, D),
    }
    door = (0.62, PLINTH, 1.62, 2.50)
    hatches = [(2.85, 1.28, 3.75, 2.14), (4.25, 1.28, 5.15, 2.14)]
    side_windows = {"right": [(0.95, 1.22, 1.85, 2.22), (3.45, 1.22, 4.35, 2.22)], "left": [(1.0, 1.22, 1.9, 2.22), (3.4, 1.22, 4.3, 2.22)],
                    "back": [(1.2, 1.22, 2.1, 2.22), (3.75, 1.42, 4.25, 2.12), (5.9, 1.22, 6.8, 2.22)]}
    attic = (3.58, 3.34, 4.42, 4.00)

    with walls["front"] as w:
        village.plaster_wall(b, w, PLINTH, FLOOR + 0.05, [door, *hatches], reveal=0.13, uneven=0.008, cell=0.8, foot=PLINTH)
        kit.board_wall(b, w, FLOOR, lambda x: ROOF.y(x - W / 2) - 0.015, rng, openings=[attic])
        kit.plank_door(b, door[0], door[1], door[2] - door[0], door[3] - door[1], rng, opens="TicketOfficeDoor")
        kit.casement(b, attic[0], attic[1], attic[2] - attic[0], attic[3] - attic[1], "glassCheck", rng, bars=1, reveal=0.05, casing=True)
        for x0, y0, x1, y1 in hatches:
            ticket_window(b, x0, y0, x1 - x0, y1 - y0)
            b.approach("counter", (x0 + 0.05, 0.45, 0.45), (x1 - 0.05, 1.90, 1.90))
        counter_and_canopy(b, rng, 2.50, 5.50, snow)
        b.picture(3.03, 2.798, 1.94, 0.374, 0.077, 0.03, "TrimJoinery:signTickets", "TrimJoinery:stain", margin=0.035)
        for x in (2.62, 5.38):
            kit.lamp(b, x, 2.98)
        notice(b, 5.92, 1.30, 0.62, 0.83, "TrimJoinery:prices")
        notice(b, 6.78, 1.30, 0.86, 0.86, "TrimJoinery:map")
        steps(b, door, snow)
        kit.bench(b, 5.95, 0.0, 0.09, 1.65, rng)
    for name in ("right", "back", "left"):
        with walls[name] as w:
            village.plaster_wall(b, w, PLINTH, FLOOR + 0.05, side_windows[name], reveal=0.13, uneven=0.008, cell=1.4, foot=PLINTH)
            if name == "back":
                kit.board_wall(b, w, FLOOR, lambda x: ROOF.y(x - W / 2) - 0.015, rng)
            else:
                kit.board_wall(b, w, FLOOR, lambda x: ROOF.y(W / 2) - 0.015, rng)
            for x0, y0, x1, y1 in side_windows[name]:
                small = x1 - x0 < 0.6
                kit.casement(b, x0, y0, x1 - x0, y1 - y0, "glassDark" if small else "glassLace", rng, shutters=not small, bars=1 if small else 2)
            if name == "right":
                kit.firewood(b, 2.05, 0.02, 0.10, 1.12, 0.92, rng)

    kit.roof_frame(b, ROOF, W / 2, rear, front, rng)
    kit.shingles(b, ROOF, rng, covered=snow, ridge_boards=not snow)
    kit.snow_guard(b, ROOF, ROOF.length - 0.62, rng)
    kit.chimney(b, 1.9, -1.3, ROOF.y(1.9) - 0.12, 4.99)
    insulators(b, walls["left"], rng)
    if snow:
        under_snow(b, walls, rng)
    b.settle(0.012, seed=8.0, still=[((-9.0, FLOOR - 0.1, -9.0), (9.0, 9.0, 9.0))])
    return b


def ticket_window(b, x, y, width, height):
    """A sash behind a brass grille, with the arched hole money and tickets pass through."""
    d = -0.13
    b.card([(x, y, d + 0.012), (x + width, y, d + 0.012), (x + width, y + height, d + 0.012), (x, y + height, d + 0.012)], "TrimJoinery:glassDark")
    f = 0.06
    for sx in (x + f / 2, x + width - f / 2):
        b.box((sx, y + height / 2, d + 0.04), (f, height, 0.08), "TrimJoinery:cream", bevel=0.007)
    for sy in (y + height - f / 2, y + height * 0.56):
        b.box((x + width / 2, sy, d + 0.04), (width - 2 * f, f, 0.07), "TrimJoinery:cream", bevel=0.007)
    b.box((x + width / 2, y + 0.022, d + 0.04), (width - 2 * f, 0.044, 0.08), "TrimJoinery:cream", bevel=0.007)
    b.box((x + width / 2, y + height * 0.79, d + 0.035), (0.024, height * 0.40, 0.04), "TrimJoinery:cream")
    top, mid = y + height * 0.53, x + width / 2
    for k in range(9):
        sx = x + f + 0.035 + (width - 2 * f - 0.07) * k / 8
        foot = y + 0.05
        if abs(sx - mid) < 0.15:
            foot = y + 0.05 + (0.0225 - (sx - mid) ** 2) ** 0.5 * 1.15 if abs(sx - mid) < 0.149 else foot
        b.tube((sx, foot, d + 0.075), (sx, top, d + 0.075), 0.0055, "TrimJoinery:brass", sides=5, caps=False)
    arch = [(mid - 0.15, y + 0.045, d + 0.075), (mid - 0.14, y + 0.12, d + 0.075), (mid - 0.075, y + 0.20, d + 0.075), (mid + 0.075, y + 0.20, d + 0.075), (mid + 0.14, y + 0.12, d + 0.075), (mid + 0.15, y + 0.045, d + 0.075)]
    b.pipe(arch, 0.008, "TrimJoinery:brass", sides=5, bend=0.05, steps=2)
    c = 0.11
    for sx in (x - c / 2 + 0.012, x + width + c / 2 - 0.012):
        b.box((sx, y + height / 2, 0.016), (c, height + 0.02, 0.036), "TrimJoinery:stain", bevel=0.006)


def counter_and_canopy(b, rng, x0, x1, snow):
    """One oak shelf under both windows on forged brackets, and the shingled lean-to that shelters it."""
    mid, width = (x0 + x1) / 2, x1 - x0
    b.box((mid, 1.245, 0.19), (width - 0.1, 0.055, 0.40), "TrimTimber:brown0", bevel=0.012)
    b.box((mid, 1.20, 0.35), (width - 0.16, 0.05, 0.03), "TrimTimber:dark2", bevel=0.006)
    for x in (x0 + 0.2, mid, x1 - 0.2):
        b.pipe([(x, 0.80, 0.03), (x, 0.92, 0.12), (x, 1.21, 0.33)], 0.012, "TrimJoinery:iron", sides=6, bend=0.12, steps=3)
        b.box((x, 1.00, 0.012), (0.035, 0.46, 0.012), "TrimJoinery:iron", bevel=0.003)
    # Canopy: two rafters on knee braces, a head board, three courses of shingles.
    y0, y1, reach = 2.60, 2.36, 0.86
    for x in (x0 + 0.12, mid, x1 - 0.12):
        b.beam((x, y0 - 0.09, 0.0), (x, y1 - 0.07, reach - 0.05), 0.09, 0.07, kit.HEWN, bevel=0.007)
        b.beam((x, 2.13, 0.02), (x, y1 - 0.02, 0.56), 0.065, 0.06, kit.HEWN, bevel=0.007)
    b.beam((x0 - 0.02, y1 - 0.055, reach - 0.10), (x1 + 0.02, y1 - 0.055, reach - 0.10), 0.09, 0.08, kit.HEWN, bevel=0.008)
    n = 5
    slope = (y1 - y0) / reach
    for k in range(4):
        z0, z1 = reach * k / 4, reach * (k + 1) / 4
        b.poly([(x0, y0 + slope * z0 - 0.012, z0), (x0, y0 + slope * z1 - 0.012, z1), (x1, y0 + slope * z1 - 0.012, z1), (x1, y0 + slope * z0 - 0.012, z0)][::-1], rng.choice(kit.DARK))
    b.poly([(x0, y0 - 0.012, 0), (x0, y1 - 0.012, reach), (x1, y1 - 0.012, reach), (x1, y0 - 0.012, 0)], "ShingleRoof", uv_axes=((1, 0, 0), (0, -slope, -1)))
    for c in range(n):
        za, zb = reach * c / n, reach * (c + 1) / n + 0.03
        cuts = [x0 - 0.05 + (width + 0.1) * k / 6 + (rng.uniform(-0.1, 0.1) if 0 < k < 6 else 0) for k in range(7)]
        for xa, xb in zip(cuts, cuts[1:]):
            butt = 0.026 + rng.uniform(-0.003, 0.007)
            pts = [(xa, y0 + slope * za, za), (xa, y0 + slope * zb + butt, zb), (xb, y0 + slope * zb + butt, zb), (xb, y0 + slope * za, za)]
            low = [(xa, y0 + slope * zb, zb), (xb, y0 + slope * zb, zb)]
            row = c + 3
            v1, v0 = 1 - (row + 0.02) / 12, 1 - (row + 0.98) / 12
            verts = [b.bm.verts.new(art.to_blender(b.world(p))) for p in pts + low]
            for ring, uvs in (([0, 1, 2, 3], [(xa / 2.4, v1), (xa / 2.4, v0), (xb / 2.4, v0), (xb / 2.4, v1)]), ([1, 4, 5, 2], [(xa / 2.4, v0 + 0.006), (xa / 2.4, v0), (xb / 2.4, v0), (xb / 2.4, v0 + 0.006)]),
                              ([0, 4, 1], [(xa / 2.4, v1), (xa / 2.4, v0), (xa / 2.4 + 0.01, v0)]), ([3, 2, 5], [(xb / 2.4, v1), (xb / 2.4 + 0.01, v0), (xb / 2.4, v0)])):
                face = b.bm.faces.new([verts[i] for i in ring])
                b._paint([face], "ShingleRoof")
                b._set_uv(face, {verts[i]: t for i, t in zip(ring, uvs)})
    # Duckboards to stand on, and the iron rails that keep two queues.
    for k in range(9):
        b.box((mid, 0.055, 0.30 + k * 0.125), (width - 0.1, 0.03, 0.095), rng.choice(kit.GREY), bevel=0.005)
    for x in (x0 + 0.35, mid, x1 - 0.35):
        b.box((x, 0.02, 0.80), (0.07, 0.04, 1.12), kit.DARK[0])
        b.box((x, -kit.FOUNDATION / 2, 1.28), (0.09, kit.FOUNDATION, 0.09), kit.HEWN)  # the posts it stands on where the ground falls away
    for x in (x0 + 0.02, mid, x1 - 0.02):
        b.pipe([(x, -kit.FOUNDATION, 0.52), (x, 0.98, 0.52), (x, 0.98, 1.42), (x, -kit.FOUNDATION, 1.42)], 0.021, "TrimJoinery:iron", sides=8, bend=0.12, steps=3)
        b.tube((x, 0.52, 0.52), (x, 0.52, 1.42), 0.014, "TrimJoinery:iron", sides=6, caps=False)


def notice(b, x, y, width, height, picture):
    b.picture(x, y, width, height, 0.034, 0.034, picture, "TrimJoinery:stain", margin=0.045)
    b.plate([(x - 0.09, y + height + 0.05, 0.0), (x + width + 0.09, y + height + 0.05, 0.0), (x + width + 0.09, y + height + 0.025, 0.12), (x - 0.09, y + height + 0.025, 0.12)], (0, 1, 0.2), 0.018, kit.DARK[1], bevel=0.004)


def steps(b, door, snow):
    mid = (door[0] + door[2]) / 2
    for k, (height, z) in enumerate(((0.44, 0.24), (0.29, 0.54), (0.145, 0.84))):
        b.box((mid, (height - kit.FOUNDATION) / 2, z), (1.52 + 0.10 * k, height + kit.FOUNDATION, 0.34), "RubbleStone", bevel=0.022)
        b.box((mid, height - 0.022, z + 0.012), (1.58 + 0.10 * k, 0.05, 0.36), "RubbleStone", bevel=0.014)
        if snow:
            wide = 0.77 + 0.05 * k
            kit.snow_film(b, mid - wide, mid + wide, z - (0.10 if k else 0.17), z + 0.185, height + 0.001, 4.0 + k * 5, cover=0.60, lanes=((mid, 0.32),), step=0.062, thick=0.014)
    b.pipe([(door[2] + 0.36, -kit.FOUNDATION, 0.94), (door[2] + 0.36, 0.98, 0.94), (door[2] + 0.36, 1.32, 0.10), (door[2] + 0.36, 1.32, 0.0)], 0.018, "TrimJoinery:iron", sides=7, bend=0.10, steps=2)


def insulators(b, wall, rng):
    """The supply comes in on two porcelain insulators under the eave, as it did before cables were buried."""
    with wall:
        for k, x in enumerate((0.42, 0.66)):
            y = 3.05
            b.pipe([(x, y - 0.14, 0.03), (x, y - 0.14, 0.17), (x, y, 0.17)], 0.011, "TrimJoinery:iron", sides=6, bend=0.05, steps=2)
            b.lathe((x, y, 0.17), (0, 1, 0), [(0.0, -0.01), (0.042, -0.005), (0.030, 0.03), (0.044, 0.045), (0.028, 0.075), (0.032, 0.095), (0.0, 0.108)], "TrimJoinery:white", segments=12)


def under_snow(b, walls, rng):
    kit.snow_roof(b, ROOF, 0.27, seed=4.2, holes=[(1.9, -1.3, 0.42)])
    kit.icicles(b, ROOF, rng)
    kit.snow_cap(b, 1.52, 2.28, -1.68, -0.92, 4.985, 0.17, 1.1, n=8)
    with walls["front"]:
        slope = (2.36 - 2.60) / 0.86
        kit.snow_cap(b, 2.44, 5.56, 0.02, 0.90, 2.635, 0.11, 2.2, tilt=slope, n=9)  # sheltered by the roof: thin enough to leave the sign clear
        kit.snow_cap(b, 5.83, 7.72, 0.0, 0.10, 2.195, 0.05, 5.0)
        kit.snow_cap(b, 5.98, 7.57, 0.08, 0.42, 0.466, 0.10, 3.1)
        for x in (2.52, 4.0, 5.48):
            kit.snow_cap(b, x - 0.02, x + 0.02, 0.62, 1.32, 0.995, 0.035, 0.6, over=0.008)

    def drift(side, x):
        """Knee-high against the walls nobody uses; trodden down before the door, the windows and the bench."""
        if side != "front":
            return {"right": 0.48, "back": 0.70, "left": 0.52}[side]
        return 0.04 + 0.30 * kit.smooth01((0.35 - x) / 0.35) + 0.40 * kit.smooth01((x - 7.55) / 0.45)

    kit.snow_bank(b, (-W / 2, BACK - D / 2, W / 2, BACK + D / 2), (-5.0, -4.0, 5.0, 4.0), drift, 2.0)
    for name in ("right", "back", "left"):
        with walls[name]:
            for wx in {"right": (0.95, 3.45), "left": (1.0, 3.4), "back": (1.2, 5.9)}[name]:
                kit.sill_snow(b, wx, wx + 0.90, 1.22, wx)
            if name == "right":
                kit.snow_cap(b, 2.04, 3.18, 0.10, 0.46, 0.985, 0.13, 2.7)


if __name__ == "__main__":
    art.run(__file__, kit.door_parts(office(snow=False), "TicketOffice", "TicketOfficeDoor") | kit.door_parts(office(snow=True), "TicketOffice", "TicketOfficeDoor", snow="Snow"))
