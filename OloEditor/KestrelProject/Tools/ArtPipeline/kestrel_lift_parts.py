"""Parts shared by KESTREL's 1950s lift generators (#1930): towers, sheave trains, bullwheels,
carriers and the small station buildings.

Every function draws into a kestrel_art.Builder in its current frame. Conventions, which #1744
(functional lift visuals) and #1741 (the lift tool) rely on and each lift's README repeats:

- A tower's pivot is the middle of its footing at ground level. The line runs along +Z (uphill).
- The rope rests on the sheave trains at x = +/-gauge/2, y = rope_height, z = 0: the attachment
  points. A carrier's pivot is the grip's rope contact point; the carrier hangs along -Y from it.
- A station's pivot is the middle of its footprint at ground level; the bullwheel axis is
  vertical at (0, wheel_height, 0) and the line leaves it along +Z (valley station) or -Z (top).
"""

from __future__ import annotations

import math

from kestrel_art import Builder

STEEL = "PaintedSteelGreen"


def angle_iron(b: Builder, a, c, size=0.08, material=STEEL):
    """A rolled angle section, drawn as two flat legs so its silhouette reads at close range."""
    b.beam(a, c, size, size * 0.18, material)
    b.beam(a, c, size * 0.18, size, material)


def lattice_tower(b: Builder, height: float, base: float, top: float, panels: int, material=STEEL, footing=1.0):
    """A four-legged riveted lattice tower tapering from `base` to `top` (square, metres)."""
    b.box((0, -0.25 + 0.35 / 2, 0), (footing * base + 0.5, 0.6, footing * base + 0.5), "Fieldstone", bevel=0.03)
    corners = [(-1, -1), (1, -1), (1, 1), (-1, 1)]

    def leg(i, y):
        half = (base + (top - base) * (y / height)) / 2
        sx, sz = corners[i]
        return (sx * half, y, sz * half)

    for i in range(4):
        angle_iron(b, leg(i, 0.1), leg(i, height), 0.10, material)
        # Base plate and anchor bolts on the footing.
        x, _, z = leg(i, 0.1)
        b.box((x, 0.37, z), (0.28, 0.03, 0.28), material, bevel=0.006)
    step = height / panels
    for p in range(panels):
        y0, y1 = 0.25 + p * step, min(height, 0.25 + (p + 1) * step)
        for i in range(4):
            j = (i + 1) % 4
            angle_iron(b, leg(i, y0), leg(j, y1), 0.06, material)
            angle_iron(b, leg(j, y0), leg(i, y1), 0.06, material)
            angle_iron(b, leg(i, y1), leg(j, y1), 0.06, material)
    # Maintenance ladder on the downhill face.
    _, _, zb = leg(0, 0)
    for side in (-0.2, 0.2):
        b.tube((side, 0.4, zb - 0.08), (side, height, -top / 2 - 0.08), 0.017, "GalvanisedSteel", sides=6)
    for k in range(int(height / 0.3)):
        y = 0.6 + k * 0.3
        if y >= height:
            break
        z = -(base + (top - base) * (y / height)) / 2 - 0.08
        b.tube((-0.2, y, z), (0.2, y, z), 0.012, "GalvanisedSteel", sides=5, caps=False)


def sheave(b: Builder, center, radius=0.22, width=0.07):
    """One rubber-lined sheave turning about the X axis (the rope runs along Z over its top)."""
    cx, cy, cz = center
    b.torus(center, (1, 0, 0), radius - 0.02, 0.035, "BlackRubber", segments=24, sides=6)
    b.tube((cx - width / 2, cy, cz), (cx + width / 2, cy, cz), radius - 0.05, "PaintedSteelGrey", sides=24)
    b.tube((cx - width, cy, cz), (cx + width, cy, cz), 0.04, "GalvanisedSteel", sides=8)


def sheave_train(b: Builder, center, count=4, pitch=0.55, radius=0.22, support=True):
    """A rocker beam carrying `count` sheaves in line along Z; rope contact on top at `center`."""
    cx, cy, cz = center
    axle_y = cy - radius
    length = (count - 1) * pitch
    for k in range(count):
        z = cz - length / 2 + k * pitch
        sheave(b, (cx, axle_y, z), radius)
    for side in (-0.06, 0.06):
        b.box((cx + side, axle_y, cz), (0.02, 0.16, length + 0.3), STEEL, bevel=0.005)
    if support:
        b.box((cx, axle_y - 0.18, cz), (0.16, 0.2, 0.3), STEEL, bevel=0.01)
    # Rope catcher: a hooked bar outside the train that holds a derailed rope.
    b.beam((cx + 0.14, axle_y + 0.1, cz - length / 2), (cx + 0.14, axle_y + 0.1, cz + length / 2), 0.03, 0.03, "GalvanisedSteel")


def crossarm(b: Builder, height: float, gauge: float, sheaves=4, top=0.8):
    """The tower head: a boxed crossarm with a sheave train under each rope (support towers)."""
    b.box((0, height + 0.15, 0), (gauge + 0.8, 0.3, 0.25), STEEL, bevel=0.01)
    b.beam((-top / 2, height - 0.6, 0), (-gauge / 2 - 0.2, height + 0.05, 0), 0.12, 0.12, STEEL)
    b.beam((top / 2, height - 0.6, 0), (gauge / 2 + 0.2, height + 0.05, 0), 0.12, 0.12, STEEL)
    rope_y = height + 0.3 + 0.12 + 0.22 * 2 + 0.05
    for x in (-gauge / 2, gauge / 2):
        b.box((x, height + 0.38, 0), (0.12, 0.18, 0.12), STEEL, bevel=0.008)
        sheave_train(b, (x, rope_y, 0), count=sheaves)
    return rope_y


def tube_tower(b: Builder, height: float, radius=0.16, material=STEEL):
    """A tapered tubular mast on a stone footing (T-bar and rope tow lines)."""
    b.box((0, 0.05, 0), (1.2, 0.6, 1.2), "Fieldstone", bevel=0.03)
    b.tube((0, 0.35, 0), (0, height, 0), radius * 1.25, material, sides=16, radius_b=radius)
    b.tube((0, 0.35, 0), (0, 0.42, 0), radius * 2.2, material, sides=16)
    for k in range(int(height / 0.35) - 1):
        y = 0.9 + k * 0.35
        if y > height - 0.3:
            break
        b.tube((0, y, -radius - 0.01), (0, y, -radius - 0.2), 0.012, "GalvanisedSteel", sides=5)


def bullwheel(b: Builder, height: float, radius: float, spokes=8):
    """A horizontal spoked bullwheel with its vertical shaft, at the station's pivot."""
    b.torus((0, height, 0), (0, 1, 0), radius, 0.07, STEEL, segments=48, sides=8)
    b.torus((0, height, 0), (0, 1, 0), radius - 0.02, 0.05, "BlackRubber", segments=48, sides=6)
    b.tube((0, height - 0.25, 0), (0, height + 0.25, 0), 0.2, STEEL, sides=16)
    for k in range(spokes):
        a = math.tau * k / spokes
        x, z = math.cos(a) * (radius - 0.05), math.sin(a) * (radius - 0.05)
        b.beam((0, height, 0), (x, height, z), 0.1, 0.05, STEEL)
    b.tube((0, height - 1.6, 0), (0, height + 0.4, 0), 0.09, "GalvanisedSteel", sides=12)


def gable_house(b: Builder, width: float, depth: float, wall: float, pitch_deg: float, overhang=0.5,
                walls="LarchBoards", plinth="Fieldstone", plinth_height=0.8, roof="LarchShingles",
                door_z=None, windows=2, snow=False):
    """A small Alpine gable house centred on the frame origin: ridge along Z, eaves along X sides."""
    b.box((0, plinth_height / 2, 0), (width + 0.08, plinth_height, depth + 0.08), plinth, bevel=0.03)
    b.box((0, plinth_height + (wall - plinth_height) / 2, 0), (width, wall - plinth_height, depth), walls, bevel=0.015)
    rise = math.tan(math.radians(pitch_deg)) * (width / 2 + overhang)
    hx, hz = width / 2 + overhang, depth / 2 + overhang
    eave_y = wall - math.tan(math.radians(pitch_deg)) * overhang
    ridge_y = eave_y + rise
    roof_material = roof + ("Snow" if snow and roof == "LarchShingles" else "")
    # Gable triangles in the wall material.
    for z in (depth / 2, -depth / 2):
        ridge = wall + math.tan(math.radians(pitch_deg)) * (width / 2)
        pts = [(-width / 2, wall, z), (width / 2, wall, z), (0, ridge, z)]
        b.poly(pts if z > 0 else list(reversed(pts)), walls)
    b.roof_plane((-hx, eave_y, hz), (-hx, eave_y, -hz), (0, ridge_y, -hz), (0, ridge_y, hz), 0.12, roof_material, "LarchBoardsDark")
    b.roof_plane((hx, eave_y, -hz), (hx, eave_y, hz), (0, ridge_y, hz), (0, ridge_y, -hz), 0.12, roof_material, "LarchBoardsDark")
    b.beam((0, ridge_y + 0.04, -hz - 0.05), (0, ridge_y + 0.04, hz + 0.05), 0.14, 0.18, "LarchBoardsDark")
    if snow:
        # A settled snow layer on both roof planes, thicker at mid-slope, with a rounded eave lip.
        for sx in (-1, 1):
            depth_snow = 0.22
            b.roof_plane((sx * (hx - 0.05), eave_y + 0.12, hz - 0.05 if sx < 0 else -(hz - 0.05)),
                         (sx * (hx - 0.05), eave_y + 0.12, -(hz - 0.05) if sx < 0 else hz - 0.05),
                         (sx * 0.08, ridge_y + 0.1, -(hz - 0.05) if sx < 0 else hz - 0.05),
                         (sx * 0.08, ridge_y + 0.1, hz - 0.05 if sx < 0 else -(hz - 0.05)), depth_snow, "Snow")
    # Door on the +Z gable end, windows with frames and shutters on the long sides.
    dz = depth / 2 + 0.03 if door_z is None else door_z
    b.box((0, plinth_height + 0.95, dz), (0.95, 1.9, 0.06), "LarchBoardsDark", bevel=0.01)
    b.box((0, plinth_height + 1.95, dz + 0.02), (1.15, 0.12, 0.1), "LarchBoardsDark")
    for k in range(windows):
        z = -depth / 2 + depth * (k + 1) / (windows + 1)
        for sx in (-1, 1):
            x = sx * (width / 2 + 0.02)
            wy = plinth_height + (wall - plinth_height) * 0.55
            b.box((x, wy, z), (0.06, 0.9, 0.75), "WindowGlass")
            b.box((x + sx * 0.02, wy, z), (0.05, 1.02, 0.08), "PaintedSteelCream")
            b.box((x + sx * 0.02, wy, z), (0.05, 0.08, 0.86), "PaintedSteelCream")
            for side in (-1, 1):
                b.box((x + sx * 0.04, wy, z + side * 0.62), (0.04, 1.0, 0.42), "PaintedSteelGreen", bevel=0.008)
    return ridge_y


def chair(b: Builder, seats: int = 1, frame="PaintedSteelCream", slats="LarchBoardsDark"):
    """A fixed-grip chair: grip at the pivot on the rope (along Z), hanger, slatted seat and back.

    One or two seats side by side; the hanger rises from the middle of the seat bench.
    """
    width = 0.58 if seats == 1 else 1.12
    b.box((0, 0.0, 0), (0.12, 0.16, 0.42), "PaintedSteelGrey", bevel=0.015)
    b.tube((0, -0.06, 0), (0, -0.25, 0), 0.03, "PaintedSteelGrey", sides=8)
    b.tube((0, -0.25, 0), (0, -1.70, 0), 0.026 if seats == 1 else 0.032, frame, sides=10)
    b.tube((0, -1.70, 0), (0, -1.88, 0.18), 0.026, frame, sides=10)
    b.tube((0, -1.88, 0.18), (0, -1.90, 0.62), 0.026, frame, sides=10)
    seat_y = -1.92
    half = width / 2 - 0.02
    for x in (-half, half) if seats == 1 else (-half, 0.0, half):
        b.tube((x, seat_y, 0.15), (x, seat_y, 0.62), 0.018, frame, sides=8)
        b.tube((x, seat_y, 0.62), (x, seat_y + 0.55, 0.70), 0.018, frame, sides=8)
    for x in (-half, half):
        b.tube((x, seat_y + 0.25, 0.25), (x, seat_y + 0.25, 0.55), 0.014, frame, sides=6)  # armrests
    b.tube((-half - 0.02, seat_y, 0.62), (half + 0.02, seat_y, 0.62), 0.018, frame, sides=8)
    for k in range(5):
        b.box((0, seat_y + 0.03, 0.18 + k * 0.09), (width, 0.025, 0.075), slats, bevel=0.006)
    for k in range(3):
        t = 0.18 + k * 0.15
        b.box((0, seat_y + 0.08 + t * 0.95, 0.63 + t * 0.14), (width, 0.075, 0.025), slats, bevel=0.006)
    b.tube((0, -1.75, 0.18), (0, -2.35, 0.35), 0.014, frame, sides=6)
    b.tube((-width / 2.6, -2.35, 0.35), (width / 2.6, -2.35, 0.35), 0.014, frame, sides=6)


def t_bar(b: Builder):
    """A T-bar carrier: rope grip, spring box with its recoil cable, and the wooden T."""
    b.box((0, 0.0, 0), (0.12, 0.16, 0.36), "PaintedSteelGrey", bevel=0.015)
    b.tube((0, -0.06, 0), (0, -0.85, 0), 0.07, "PaintedSteelRed", sides=12)  # spring box
    b.tube((0, -0.85, 0), (0, -0.92, 0), 0.05, "PaintedSteelGrey", sides=10)
    b.tube((0, -0.92, 0), (0, -2.55, 0), 0.008, "WireRope", sides=5)  # recoil cable, extended
    b.tube((0, -2.55, 0), (0, -2.95, 0), 0.025, "LarchBoardsDark", sides=8)  # shank
    b.tube((-0.55, -2.97, 0), (0.55, -2.97, 0), 0.035, "LarchBoardsDark", sides=8)  # the T
    for x in (-0.55, 0.55):
        b.tube((x, -2.97, 0), (x * 1.06, -2.97, 0), 0.04, "BlackRubber", sides=8)


def station(b: Builder, gauge: float, wheel_height: float, drive: bool, line: int = 1,
            house: tuple = (3.6, 4.4, 3.0), platform: float = 2.4):
    """A bullwheel station. `line` is +1 when the line leaves along +Z (valley), -1 along -Z (top).

    The valley station carries the drive house; the top station the tension carriage with its
    concrete counterweight and an attendant's shelter.
    """
    radius = gauge / 2
    b.box((0, 0.3, 0), (gauge + 2.8, 0.6, 3.6), "Fieldstone", bevel=0.04)
    b.box((0, 0.62, line * 2.6), (gauge + 2.0, 0.08, platform), "LarchBoardsDark", bevel=0.01)
    for x in (-1.2, 1.2):
        for z in (-1.1, 1.1):
            b.beam((x, 0.6, z), (x * 0.5, wheel_height + 0.5, z * 0.3), 0.16, 0.16, STEEL, bevel=0.008)
    b.box((0, wheel_height + 0.55, 0), (1.6, 0.25, 0.9), STEEL, bevel=0.01)
    bullwheel(b, wheel_height, radius)
    for x in (-(gauge / 2 + 0.9), gauge / 2 + 0.9):
        b.tube((x, 0.66, line * 1.5), (x, 1.7, line * 1.5), 0.03, STEEL, sides=8)
        b.tube((x, 0.66, line * 3.7), (x, 1.7, line * 3.7), 0.03, STEEL, sides=8)
        b.tube((x, 1.7, line * 1.5), (x, 1.7, line * 3.7), 0.03, STEEL, sides=8)
    if drive:
        w, d, h = house
        with b.push((-(gauge / 2 + w / 2 + 1.4), 0, -0.6)):
            gable_house(b, w, d, h, 38, overhang=0.45, windows=1)
            b.tube((w / 2 - 0.1, wheel_height - 1.4, 0.6), (gauge / 2 + w / 2 + 1.4 - 0.2, wheel_height - 1.4, 0.6), 0.12, "PaintedSteelGrey", sides=12)
    else:
        with b.push((0, 0, -line * 3.2)):
            for x in (-0.6, 0.6):
                b.beam((x, 0, -0.5), (x, 5.6, -0.5), 0.16, 0.16, STEEL, bevel=0.008)
                b.beam((x, 0, 0.5), (x, 5.6, 0.5), 0.16, 0.16, STEEL, bevel=0.008)
            b.box((0, 5.7, 0), (1.5, 0.2, 1.3), STEEL, bevel=0.01)
            b.box((0, 2.4, 0), (1.0, 1.6, 0.8), "LimePlaster", bevel=0.04)
            b.tube((0, 5.6, 0.0), (0, 3.2, 0.0), 0.018, "WireRope", sides=6)
            b.tube((0, 5.8, 0), (0, wheel_height, line * 2.9), 0.018, "WireRope", sides=6)
        with b.push((gauge / 2 + 2.6, 0, line * 0.6), yaw=90):
            gable_house(b, 2.6, 3.0, 2.6, 40, overhang=0.35, windows=1)


def drive_shed(b: Builder, width: float, depth: float, pulley_radius: float, pulley_height: float):
    """A rope tow's drive: a boarded shed housing the engine, the big drive pulley outside."""
    gable_house(b, width, depth, 2.4, 35, overhang=0.35, windows=1, plinth_height=0.4)
    b.box((width / 2 + 0.5, pulley_height - 0.3, 0), (0.25, 0.25, 0.25), "PaintedSteelGrey", bevel=0.01)
    b.tube((width / 2 - 0.1, pulley_height, 0), (width / 2 + 0.7, pulley_height, 0), 0.06, "PaintedSteelGrey", sides=10)
    b.torus((width / 2 + 0.7, pulley_height, 0), (1, 0, 0), pulley_radius, 0.06, STEEL, segments=32, sides=8)
    for k in range(6):
        a = math.tau * k / 6
        b.beam((width / 2 + 0.7, pulley_height, 0),
               (width / 2 + 0.7, pulley_height + math.sin(a) * pulley_radius, math.cos(a) * pulley_radius), 0.05, 0.03, STEEL)
