"""KESTREL fan snow gun of the late 1970s: the turning head, a carriage on wheels and a tower, bare and after a night's work.

    blender -b --factory-startup --offline-mode --python-exit-code 1 --python build_snow_fan.py

See README.md beside this file for sources, pivots and how the parts go together.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_fan_gun_kit as fan  # noqa: E402


def made(part, *args, **kw) -> art.Builder:
    b = art.Builder(finish=True)
    part(b, *args, **kw)
    return b


def turned(carrier: str, degrees: float) -> art.Builder:
    """The head alone, on its carrier's ring and turned: for Tools/ArtPipeline/dry/touching.py."""
    b = art.Builder(finish=True)
    b.push((0, fan.CARRIERS[carrier][1], 0), degrees)
    fan.head(b)
    b.pop()
    return b


def spun(degrees: float) -> art.Builder:
    """The fan at its place in the head, turned: for Tools/ArtPipeline/dry/touching.py."""
    import math

    a = math.radians(degrees)
    b = art.Builder(finish=True)
    b.push_axes(fan.FAN_AT, (1, 0, 0), (0, fan.C, -fan.S))
    b.push_axes((0, 0, 0), (math.cos(a), math.sin(a), 0), (-math.sin(a), math.cos(a), 0))
    fan.blades(b)
    b.pop()
    b.pop()
    return b


if __name__ == "__main__":
    import json

    (Path(__file__).parent / "snow_fan_points.json").write_text(json.dumps(fan.points(), indent=1) + "\n", encoding="utf-8", newline="\n")
    art.run(__file__, {
        "SnowFanHead": made(fan.head),
        "SnowFanHeadIced": made(fan.head, 0.09),
        "SnowFanBlades": made(fan.blades),
        "SnowFanCarriage": made(fan.carriage),
        "SnowFanCarriageSnow": made(fan.carriage, 0.08),
        "SnowFanTower": made(fan.tower),
        "SnowFanTowerSnow": made(fan.tower, 0.08),
    })
