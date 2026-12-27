"""Builds the small cable car of 1950: cabin, doors and carriage. Run headless, see README.md here."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_cable_car_1950_kit as car  # noqa: E402


def cabin(**kw) -> art.Builder:
    b = art.Builder(finish=True)
    car.cabin(b, **kw)
    return b


def door(leaf: int) -> art.Builder:
    """A leaf by itself, where it closes: of the -X side, towards +Z (1) or -Z (-1). Its pivot is the middle of the doorway at the cabin's lowest edge. Turned half
    round it is a leaf of the other side."""
    b = art.Builder(finish=True)
    with b.push((car.HX, -car.FOOT, 0)):
        car.door(b, -1, leaf)
    return b


def carriage() -> art.Builder:
    b = art.Builder(finish=True)
    car.carriage(b)
    return b


if __name__ == "__main__":
    art.run(__file__, {"CableCar1950Cabin": cabin(), "CableCar1950CabinSnow": cabin(snow=0.16), "CableCar1950CabinBody": cabin(doors=False), "CableCar1950DoorA": door(1), "CableCar1950DoorB": door(-1), "CableCar1950Carriage": carriage()})
