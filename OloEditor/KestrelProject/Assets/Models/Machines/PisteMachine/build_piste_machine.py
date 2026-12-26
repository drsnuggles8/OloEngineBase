"""KESTREL piste machine of about 1979: the machine, its blade and its tiller, clean and after a night's work.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_piste_machine.py

See README.md beside this file for sources, joints and how it is used.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_piste_machine_kit as piste  # noqa: E402
import kestrel_vehicle_kit as kit  # noqa: E402


def made(part, *args, **kw) -> art.Builder:
    b = kit.VehicleBuilder()
    part(b, *args, **kw)
    return b


def together(snow: float = 0.0, trail: bool = False) -> art.Builder:
    """Machine, blade and tiller as they work, for looking at (dry_run.py, previews). The game puts its three parts together the same way."""
    b = kit.VehicleBuilder()
    piste.machine(b, snow)
    with b.push((0, 0, piste.BLADE_AT)):
        piste.blade(b, snow)
    with b.push((0, 0, piste.TILLER_AT)):
        piste.tiller(b, snow)
    piste.rams(b, piste.BLADE_RAMS, piste.BLADE_AT)
    piste.rams(b, piste.TILLER_RAMS, piste.TILLER_AT)
    if trail:
        piste.trail(b)
    return b


def without_cab() -> art.Builder:
    """Everything a lifted tool could touch; the body itself needs Blender and is measured by its lower edge (piste.SILL)."""
    b = art.Builder(finish=True)
    piste.tracks(b)
    piste.running_gear(b)
    piste.linkage(b)
    piste.rear_hitch(b)
    b.box((0, piste.SILL + 0.35, 0.46), (2.36, 0.70, 3.92), piste.FRAME)
    return b


def lifted(tool, degrees: float) -> art.Builder:
    """Blade or tiller in the machine's frame, lifted `degrees` about its joint: for Tools/ArtPipeline/dry/touching.py."""
    import math

    front = tool is piste.blade
    at, high = (piste.BLADE_AT, piste.BLADE_JOINT) if front else (piste.TILLER_AT, piste.TILLER_JOINT)
    a = math.radians(degrees if front else -degrees)
    b = art.Builder(finish=True)
    up = (0, math.cos(a), -math.sin(a))
    with b.push((0, high, at)), b.push_axes((0, 0, 0), (1, 0, 0), up), b.push((0, -high, 0)):
        tool(b)
    return b


def moving() -> dict:
    """Where the turning parts sit, for whoever drives the machine: written beside the models as piste_machine_moving.json. Metres, the machine's frame."""
    line, normals = piste.track_line()
    mid = (piste.TRACK_IN + piste.TRACK_OUT) / 2
    r = lambda *v: [round(q, 4) for q in v]  # noqa: E731
    return {
        "TrackMiddleX": round(mid, 4),
        "TrackLink": {"Places": [r(y, z, ny, nz) for (z, y), (nz, ny) in zip(line, normals)], "Columns": ["y", "z", "out y", "out z"]},
        "Wheel": {"X": r(*(mid + x for x in piste.LANES)), "Y": piste.AXLE, "Z": list(piste.ROAD), "Radius": piste.WHEEL},
        "DriveWheel": {"Y": piste.SPROCKET[1], "Z": piste.SPROCKET[0], "Radius": piste.SPROCKET[2]},
        "Idler": {"Y": piste.IDLER[1], "Z": piste.IDLER[0], "Radius": piste.IDLER[2]},
        "Blade": {"Z": piste.BLADE_AT, "JointY": piste.BLADE_JOINT, "Lift": [0, 24], "RamOnMachine": piste.BLADE_RAMS[0], "RamOnTool": piste.BLADE_RAMS[1]},
        "Tiller": {"Z": piste.TILLER_AT, "JointY": piste.TILLER_JOINT, "Lift": [0, 36], "RamOnMachine": piste.TILLER_RAMS[0], "RamOnTool": piste.TILLER_RAMS[1], "ShaftY": piste.SHAFT_AT[0], "ShaftZ": piste.SHAFT_AT[1]},
    }


def import_settings(name: str) -> str:
    """How coarser levels are made. The cars' limit (0.01) ended the machine's chain at 35,000 triangles; at 0.25 it goes down to 9,700 in five levels, and its panels move by no
    more than 13 to 19 cm in the first two. Tools and turning parts have nothing behind them and go on as far as they can."""
    whole = name in ("PisteMachine", "PisteMachineSnow", "PisteMachineBody", "PisteMachineBodySnow")
    return art.MESH_IMPORT_SETTINGS + ("    MaxStepError: 0.25\n" if whole else "")


if __name__ == "__main__":
    import json

    (Path(__file__).parent / "piste_machine_moving.json").write_text(json.dumps(moving(), indent=1) + "\n", encoding="utf-8", newline="\n")
    kit.run(__file__, {
        "PisteMachine": made(piste.machine),
        "PisteMachineSnow": made(piste.machine, 0.10),
        "PisteMachineBody": made(piste.machine, still=False),
        "PisteMachineBodySnow": made(piste.machine, 0.10, still=False),
        "PisteMachineTrackLink": made(piste.link),
        "PisteMachineWheel": made(piste.wheel),
        "PisteMachineDriveWheel": made(piste.drive_wheel),
        "PisteMachineIdler": made(piste.idler),
        "PisteMachineBlade": made(piste.blade),
        "PisteMachineBladeSnow": made(piste.blade, 0.10),
        "PisteMachineTiller": made(piste.tiller),
        "PisteMachineTillerSnow": made(piste.tiller, 0.07),
        "PisteMachineTillerBody": made(piste.tiller, still=False),
        "PisteMachineTillerBodySnow": made(piste.tiller, 0.07, still=False),
        "PisteMachineTillerShaft": made(piste.shaft),
        "PisteMachineRamBarrel": made(piste.ram_barrel),
        "PisteMachineRamRod": made(piste.ram_rod),
    }, {}, import_settings)
