"""Builds the two towers of the small cable car of 1950, bare and after a night's snow. Run headless, see README.md here."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "Tools" / "ArtPipeline"))

import kestrel_art as art  # noqa: E402
import kestrel_cable_car_1950_tower as towers  # noqa: E402

LOW, HIGH = (16.0, 2.25, 8), (24.0, 3.00, 10)  # the rope over the ground, half the feet's distance, panels


def tower(measures, snow: float = 0.0) -> art.Builder:
    b = art.Builder(finish=True)
    towers.tower(b, *measures, snow=snow)
    return b


if __name__ == "__main__":
    art.run(__file__, {
        "CableCar1950Tower16": tower(LOW),
        "CableCar1950Tower16Snow": tower(LOW, 0.15),
        "CableCar1950Tower24": tower(HIGH),
        "CableCar1950Tower24Snow": tower(HIGH, 0.15),
    })
