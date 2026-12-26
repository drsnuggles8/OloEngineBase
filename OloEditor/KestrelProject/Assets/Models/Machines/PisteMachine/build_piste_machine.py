"""KESTREL piste machine of about 1979: the machine, its blade and its tiller, clean and after a night's work.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_piste_machine.py

See README.md beside this file for sources, joints and how it is used.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_piste_machine_kit as piste  # noqa: E402


def made(part, *args, **kw) -> art.Builder:
    b = art.Builder(finish=True)
    part(b, *args, **kw)
    return b


def together(snow: float = 0.0) -> art.Builder:
    """Machine, blade and tiller as they work, for looking at (dry_run.py, previews). The game puts its three parts together the same way."""
    b = art.Builder(finish=True)
    piste.machine(b, snow)
    with b.push((0, 0, piste.BLADE_AT)):
        piste.blade(b, snow)
    with b.push((0, 0, piste.TILLER_AT)):
        piste.tiller(b, snow)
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


if __name__ == "__main__":
    art.run(__file__, {
        "PisteMachine": made(piste.machine),
        "PisteMachineSnow": made(piste.machine, 0.10),
        "PisteMachineBlade": made(piste.blade),
        "PisteMachineBladeSnow": made(piste.blade, 0.10),
        "PisteMachineTiller": made(piste.tiller),
        "PisteMachineTillerSnow": made(piste.tiller, 0.07),
    })
