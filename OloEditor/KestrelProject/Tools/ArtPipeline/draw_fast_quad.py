"""Draws the sheet of proportions of the fast chairlift for four from fast_quad_numbers.py, as an SVG (#2353). No Blender, no libraries.

    python OloEditor/KestrelProject/Tools/ArtPipeline/draw_fast_quad.py
"""

import math
from pathlib import Path

import fast_quad_numbers as q

OUT = Path(__file__).resolve().parents[2] / "docs" / "content" / "reference" / "fast-chairlift-proportions.svg"
S = 46.0  # pixels to the metre
parts = []


class View:
    """One drawing: its origin on the paper, x to the right, y upwards."""

    def __init__(self, ox, oy, title, above, scale=1.0):
        self.ox, self.oy, self.k = ox, oy, S * scale
        self.text(0, None, title, 17, "start", bold=True, px=(ox - 230, oy - above))

    def p(self, x, y):
        return self.ox + x * self.k, self.oy - y * self.k

    def line(self, points, colour="#222", width=1.6, close=False, fill="none", dash=""):
        at = " ".join(f"{x:.1f},{y:.1f}" for x, y in (self.p(*p) for p in points))
        parts.append(f'<{"polygon" if close else "polyline"} points="{at}" fill="{fill}" stroke="{colour}" stroke-width="{width}" {f"stroke-dasharray={chr(34)}{dash}{chr(34)}" if dash else ""}/>')

    def ring(self, x, y, r, colour="#222", width=1.6, fill="none"):
        cx, cy = self.p(x, y)
        parts.append(f'<circle cx="{cx:.1f}" cy="{cy:.1f}" r="{r * self.k:.1f}" fill="{fill}" stroke="{colour}" stroke-width="{width}"/>')

    def text(self, x, y, words, size=12, anchor="middle", bold=False, px=None, colour="#222"):
        at = px or self.p(x, y)
        parts.append(f'<text x="{at[0]:.1f}" y="{at[1]:.1f}" font-size="{size}" text-anchor="{anchor}" fill="{colour}" {"font-weight=" + chr(34) + "bold" + chr(34) if bold else ""}>{words}</text>')

    def measure(self, a, b, words, off=0.0, upright=False):
        """A dimension line from a to b."""
        self.line([a, b], "#b0402a", 1.0)
        for x, y in (a, b):
            self.line([(x, y - 0.09), (x, y + 0.09)] if not upright else [(x - 0.09, y), (x + 0.09, y)], "#b0402a", 1.0)
        x, y = (a[0] + b[0]) / 2, (a[1] + b[1]) / 2
        self.text(x + (0.12 if upright else 0), y + (0 if upright else 0.12) + off, words, 11, "start" if upright else "middle", colour="#b0402a")

    def person(self, x, y=0.0, sit=False):
        h = 0.92 if sit else 1.75
        self.ring(x, y + h - 0.12, 0.12, "#888", 1.0)
        self.line([(x - 0.2, y), (x - 0.2, y + h - 0.32), (x + 0.2, y + h - 0.32), (x + 0.2, y)], "#888", 1.0, True)


def station_side(v):
    z0, z1 = q.BACK, q.COUPLE_TO
    v.line([(z0 - 1, 0), (z1 + 3, 0)], "#999", 1.2)
    v.line([(z0, q.SKIRT), (z1, q.SKIRT), (z1, q.SHOULDER), (z1 - 0.5, q.RIDGE), (z0 + 0.9, q.RIDGE), (z0, q.SHOULDER)], close=True, fill="#f3e6d8")
    v.line([(z0, q.SHOULDER), (z1, q.SHOULDER)], width=1.0)
    for z in q.COLUMNS:
        v.line([(z - 0.35, 0), (z - 0.35, q.SKIRT), (z + 0.35, q.SKIRT), (z + 0.35, 0)], fill="#dde3e6")
    v.line([(z0, q.ROPE), (z1 + 3, q.ROPE + 0.15)], "#335", 1.2, dash="6 4")
    n = round((q.TYRES_TO - q.SLOW_TO) / q.PITCH)
    for k in range(n):
        v.ring(q.SLOW_TO + q.PITCH * (k + 0.5), q.ROPE + q.PLATE + 0.21, 0.21, "#555", 1.0)
    for z in (0.6, 6.6, 14.0):
        v.line([(z, q.ROPE), (z, q.ROPE + q.TOP), (z + 0.35, q.ROPE + q.SEAT), (z - 0.2, q.ROPE + q.SEAT)], "#c2571a", 2.0)
    v.person(1.9)
    v.measure((z0, -0.45), (z1, -0.45), f"{z1 - z0:.1f} m")
    v.measure((q.SLOW_TO, 5.75), (q.TYRES_TO, 5.75), f"tyres {q.TYRES_TO - q.SLOW_TO:.0f} m: {q.ROPE_SPEED:.0f} to {q.SLOW:.0f} m/s")
    v.measure((-2.4, 5.75), (q.SLOW_TO, 5.75), "chain: 1 m/s")
    v.measure((q.TYRES_TO, 5.75), (q.COUPLE_TO, 5.75), "grip")
    v.measure((-5.4, 0), (-5.4, q.ROPE), f"{q.ROPE:.2f}", upright=True)
    v.measure((-6.4, 0), (-6.4, q.RIDGE), f"{q.RIDGE:.2f}", upright=True)


def station_plan(v):
    h = q.HALF
    v.line([(q.BACK, -q.SIDE), (q.COUPLE_TO, -q.SIDE), (q.COUPLE_TO, q.SIDE), (q.BACK, q.SIDE)], close=True, fill="#f8f2ea")
    turn = [(-h * math.sin(a), h * math.cos(a)) for a in (math.pi * k / 40 for k in range(41))]
    v.line([(q.GUIDE + 1.5, h), *turn, (q.GUIDE + 1.5, -h)], "#335", 1.4)
    v.ring(0, 0, h, "#aaa", 1.0)
    for z in q.COLUMNS:
        v.ring(z, 0, 0.35, fill="#dde3e6")
    chairs = [(z, s, 0) for s in (1, -1) for z in (0.6, 6.6, 14.0)]
    for z, s, _ in chairs:
        v.line([(z - 0.25, s * h - q.FRAME), (z + 0.35, s * h - q.FRAME), (z + 0.35, s * h + q.FRAME), (z - 0.25, s * h + q.FRAME)], "#c2571a", 1.6, True, "#f0c9a8")
    # Guests come from the side, wait at the line and step to the mark; the chair takes them from behind. +X is drawn downwards.
    v.line([(-3.4, -8.0), (-1.9, -5.2), (0.2, -4.35), (2.1, -h)], "#2a7a3a", 2.0, dash="7 4")
    v.ring(2.1, -h, 0.12, "#2a7a3a", 2.0, "#2a7a3a")
    v.text(-3.2, -8.45, "guests, four abreast", 12, "start", colour="#2a7a3a")
    v.text(2.5, -h - 1.45, "boarding", 12, "start", colour="#2a7a3a")
    v.line([(4.3, -4.5), (6.5, -4.5), (6.5, -6.6), (4.3, -6.6)], close=True, fill="#eee")
    v.text(5.4, -5.6, "attendant", 11)
    v.measure((17.9, -h), (17.9, h), f"{q.GAUGE:.2f}", upright=True)


def chair_front(v, hood=False):
    f, top, seat = q.FRAME, q.TOP, q.SEAT
    v.ring(0, 0, 0.03, fill="#222")
    v.line([(0, -0.08), (-0.52, -0.12), (-0.62, -0.35), (-0.40, -0.75), (0, top)], width=4)
    v.line([(-f, seat - 0.05), (-f, top - 0.35), (-f + 0.3, top), (f - 0.3, top), (f, top - 0.35), (f, seat - 0.05)], width=2.6)
    for x in q.PLACES:
        v.line([(x - 0.235, seat), (x - 0.235, seat + 0.46), (x + 0.235, seat + 0.46), (x + 0.235, seat)], "#c2571a", 1.6, True, "#f0c9a8")
        v.person(x, seat, True)
    v.line([(-f, q.BAR_PIVOT[0]), (-f + 0.06, seat + 0.40), (f - 0.06, seat + 0.40), (f, q.BAR_PIVOT[0])], "#444", 2.0)
    v.measure((-f, seat - 0.75), (f, seat - 0.75), f"{2 * f:.2f}")
    v.measure((f + 0.35, 0), (f + 0.35, seat), f"{-seat:.2f}", upright=True)
    v.measure((q.PLACES[2], seat - 0.4), (q.PLACES[3], seat - 0.4), "0.50")


def chair_side(v):
    seat = q.SEAT
    py, pz = q.HOOD_PIVOT
    v.ring(0, 0, 0.03, fill="#222")
    v.line([(0, -0.08), (0.05, q.TOP), (0.42, q.TOP - 0.45), (0.45, seat - 0.05), (-0.12, seat - 0.05)], width=2.6)
    v.line([(0.42, seat + 0.47), (0.36, seat + 0.02), (-0.10, seat + 0.03)], "#c2571a", 4)
    by, bz = q.BAR_PIVOT
    v.line([(bz, by), (-0.26, seat + 0.40), (-0.42, seat - 0.45)], "#444", 2.0)
    a0, a1, turn = q.HOOD_FROM, q.HOOD_TO, q.HOOD_TURN
    arc = lambda by: [(pz, py), *[(pz - q.hood_reach(a0 + (a1 - a0) * k / 24) * math.cos(math.radians(a0 + (a1 - a0) * k / 24 + by)), py + q.hood_reach(a0 + (a1 - a0) * k / 24) * math.sin(math.radians(a0 + (a1 - a0) * k / 24 + by))) for k in range(25)], (pz, py)]  # noqa: E731
    v.line(arc(0), "#2b6f9a", 2.4)
    v.line(arc(turn), "#2b6f9a", 1.4, dash="5 4")
    v.ring(pz, py, 0.05, "#2b6f9a", 2)
    v.text(-0.85, py - 0.45, "hood shut", 11, colour="#2b6f9a", anchor="end")
    v.text(1.32, py + 0.45, "open", 11, colour="#2b6f9a", anchor="start")
    v.line([(-0.9, 0), (0.9, 0)], "#335", 1.4)
    v.text(-0.75, 0.12, "travel", 11)
    v.line([(-0.55, 0.06), (-1.0, 0.06), (-0.9, 0.12)], "#335", 1.2)


def tower(v):
    r, h = q.TOWER_ROPE, q.HALF
    v.line([(-4, 0), (4, 0)], "#999", 1.2)
    v.line([(-0.40, 0.2), (-0.27, r - 0.75), (0.27, r - 0.75), (0.40, 0.2)], close=True, fill="#dde3e6")
    v.line([(-0.9, 0.2), (0.9, 0.2), (0.9, -0.5), (-0.9, -0.5)], close=True, fill="#ddd")
    v.line([(-h, r - 0.62), (h, r - 0.62), (h, r - 0.88), (-h, r - 0.88)], close=True, fill="#dde3e6")
    for s in (-1, 1):
        v.ring(s * h, r, 0.04, fill="#222")
        v.line([(s * 1.05, r - 0.62), (s * 1.75, r + 0.95)], width=2.4)
        v.line([(s * (h - q.FRAME), r + q.SEAT), (s * (h - q.FRAME), r + q.TOP), (s * (h + q.FRAME), r + q.TOP), (s * (h + q.FRAME), r + q.SEAT)], "#c2571a", 1.6, True)
    v.line([(-1.75, r + 0.95), (1.75, r + 0.95)], width=2.4)
    v.person(3.2)
    v.measure((-h, r + 1.35), (h, r + 1.35), f"{q.GAUGE:.2f}")
    v.measure((-3.9, 0), (-3.9, r), f"{r:.0f}, 8 to 18", upright=True)


station_side(View(330, 370, "Station from the side", 325))
station_plan(View(330, 640, "Station from above (guests' side below)", 190))
tower(View(1560, 770, "Tower", 725))
chair_front(View(330, 1190, "Chair from the front", 45, 1.8))
chair_side(View(870, 1190, "Chair from the side", 45, 1.8))
tyres, chain = q.seconds_in_station()
notes = [f"A chair every {q.EVERY:.0f} s ({q.HOURLY:,} guests an hour): {q.SPACING:.0f} m apart on the rope, {q.SLOW * q.EVERY:.0f} m on the chain.",
         f"The tyres slow it by {q.slowing():.1f} m/s² for {tyres:.1f} s; it stays {chain:.0f} s on the chain and gets {tyres:.1f} s to be fast again.",
         "Red: metres. Orange: chairs. Green: the guests' way. Drawn from fast_quad_numbers.py, so it is what the generator builds."]
for k, words in enumerate(notes):
    parts.append(f'<text x="1080" y="{1240 + 24 * k}" font-size="13" fill="#222">{words}</text>')
OUT.write_text('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1840 1640" font-family="Segoe UI, Arial, sans-serif"><rect width="1840" height="1640" fill="#fff"/>' + "\n".join(parts) + "</svg>\n", encoding="utf-8", newline="\n")
print(OUT)
