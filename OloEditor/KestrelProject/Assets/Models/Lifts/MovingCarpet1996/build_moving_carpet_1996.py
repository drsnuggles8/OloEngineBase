"""Builds the moving carpet of 1996: three pieces, their belts, the flap, and what stands beside. Run headless, see README.md here."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_moving_carpet_kit as carpet  # noqa: E402


def made(part, *args, **kw) -> art.Builder:
    b = art.Builder(finish=True)
    part(b, *args, **kw)
    return b


def belt(z0: float, z1: float) -> art.Builder:
    """A belt by itself: its pivot is its underside at the piece's joint."""
    b = art.Builder(finish=True)
    with b.push((0, -carpet.BELT_FOOT, 0)):
        carpet.belt(b, z0, z1)
    return b


if __name__ == "__main__":
    pieces = {
        "Lower": (carpet.lower, 0.050), "Middle": (carpet.middle, 0.050), "Upper": (carpet.upper, 0.050),
        "Cabinet": (carpet.cabinet, 0.110), "StopPost": (carpet.stop_post, 0.050), "Board": (carpet.board, 0.110),
    }
    parts = {f"MovingCarpet1996{name}": made(part) for name, (part, _) in pieces.items()}
    parts.update({f"MovingCarpet1996{name}Snow": made(part, snow=depth) for name, (part, depth) in pieces.items()})
    # The game moves a belt uphill by up to PITCH: that much more lies hidden under the lower plate, and is free under the upper one.
    parts["MovingCarpet1996BeltLower"] = belt(carpet.ENTRY - 0.30, 0.0)
    parts["MovingCarpet1996BeltMiddle"] = belt(0.0, carpet.PIECE)
    parts["MovingCarpet1996BeltUpper"] = belt(0.0, carpet.EXIT + 0.05)
    parts["MovingCarpet1996Flap"] = made(carpet.flap)
    art.run(__file__, parts)
