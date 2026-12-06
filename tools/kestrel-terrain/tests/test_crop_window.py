"""Offline tests of build_terrain.crop_window: the crop must hold every post the importer samples.

    python -m unittest discover -s tools/kestrel-terrain/tests
"""

from __future__ import annotations

import math
import sys
import unittest
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))

import build_terrain  # noqa: E402
from olo_dem.geotiff import GeoRaster  # noqa: E402

ARCSECOND = 1.0 / 3600.0


def raster(origin_lon: float, origin_lat: float, rows: int, cols: int) -> GeoRaster:
    return GeoRaster(np.zeros((rows, cols), dtype=np.float32), origin_lon, origin_lat, ARCSECOND, ARCSECOND)


class CropWindow(unittest.TestCase):
    def test_the_north_edge_centre_between_samples_is_inside(self):
        # A 10025 m east extent once put no sample on the north edge's centre, which sits at row
        # 49.9999998 here, and a resolution-1025 import samples it.
        dem = raster(12.6, 47.418861684943856, 1000, 1000)
        row0, _, _, _ = build_terrain.crop_window(dem, 47.36, 12.6801, 10025.0, 10000.0, 0)
        lat, _ = build_terrain.tangent_plane_to_geodetic(47.36, 12.6801, 0.0, 5000.0)
        self.assertLess(dem.row_of_lat(lat), 50.0)
        self.assertEqual(row0, 49)

    def test_the_window_holds_a_dense_outline_at_every_latitude(self):
        for centre_lat in (-60.0, -10.0, 0.0, 47.36, 75.0):
            dem = raster(11.8, centre_lat + 0.4, 3000, 3000)
            row0, col0, rows, cols = build_terrain.crop_window(dem, centre_lat, 12.0, 10025.0, 9975.0, 0)
            rows_seen, cols_seen = [], []
            for k in range(4001):
                t = k / 4000 - 0.5
                for east, north in ((t * 10025.0, 4987.5), (t * 10025.0, -4987.5), (5012.5, t * 9975.0),
                                    (-5012.5, t * 9975.0)):
                    lat, lon = build_terrain.tangent_plane_to_geodetic(centre_lat, 12.0, east, north)
                    rows_seen.append(dem.row_of_lat(lat))
                    cols_seen.append(dem.col_of_lon(lon))
            with self.subTest(centre_lat=centre_lat):
                self.assertEqual(row0, math.floor(min(rows_seen)))
                self.assertEqual(col0, math.floor(min(cols_seen)))
                self.assertGreaterEqual(row0 + rows - 1, max(rows_seen))
                self.assertGreaterEqual(col0 + cols - 1, max(cols_seen))

    def test_a_box_across_the_antimeridian_is_cropped_in_the_rasters_domain(self):
        dem = raster(179.9, 47.5, 1000, 720)  # 179.9 .. 180.1
        row0, col0, rows, cols = build_terrain.crop_window(dem, 47.4, 180.0, 10000.0, 10000.0, 2)
        self.assertGreater(col0, 0)
        self.assertLess(col0 + cols, 720)
        self.assertAlmostEqual(col0 + 0.5 * (cols - 1), 360.0, delta=1.0)


if __name__ == "__main__":
    unittest.main()
