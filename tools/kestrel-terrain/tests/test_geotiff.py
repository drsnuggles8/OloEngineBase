"""Offline tests of olo_dem.geotiff: it must refuse what the engine's reader refuses.

    python -m unittest discover -s tools/kestrel-terrain/tests

The shared fixtures live in the engine's GeoTIFF fuzz corpus, so the C++ reader's tests
(OloEngine/tests/Terrain/ElevationImportTest.cpp) read the same bytes.
"""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))

from olo_dem.geotiff import GeoRaster, GeoTiffError, crop, read_geotiff, write_geotiff  # noqa: E402

CORPUS = HERE.parents[2] / "OloEngine" / "tests" / "Fuzzing" / "corpus" / "geotiff"


class GeoTiffParity(unittest.TestCase):
    def test_a_deflate_block_that_inflates_too_far_is_refused(self):
        # ElevationImport.ReaderRefusesADeflateBlockThatInflatesTooFar reads the same file.
        with self.assertRaisesRegex(GeoTiffError, "decodes to"):
            read_geotiff(CORPUS / "overlong_deflate_strip.tif")

    def test_the_glo30_style_seeds_read_identically(self):
        seeds = [read_geotiff(CORPUS / name) for name in
                 ("strip_float32_point.tif", "tiled_deflate_fp_le.tif", "tiled_deflate_fp_be.tif")]
        for other in seeds[1:]:
            np.testing.assert_array_equal(other.heights, seeds[0].heights)
            self.assertAlmostEqual(other.origin_lat, seeds[0].origin_lat, places=12)
            self.assertAlmostEqual(other.origin_lon, seeds[0].origin_lon, places=12)

    def test_write_then_read_keeps_samples_and_position(self):
        heights = (800.0 + np.arange(12, dtype=np.float32).reshape(3, 4)).astype(np.float32)
        raster = GeoRaster(heights, 12.6125, 47.4061, 1 / 3600, 1 / 3600, -32767.0, 2, {})
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "r.tif"
            write_geotiff(path, raster)
            back = read_geotiff(path)
        np.testing.assert_array_equal(back.heights, heights)
        self.assertEqual(back.nodata, -32767.0)
        self.assertAlmostEqual(back.origin_lon, raster.origin_lon, places=12)

    def test_a_tag_count_is_refused_from_its_header(self):
        # As ElevationImport.ReaderRefusesTagCountsBeforeDecodingThem: the first IFD entry of the
        # little-endian seed is ImageWidth; a count of 100 000 is refused before unpacking.
        data = bytearray((CORPUS / "tiled_deflate_fp_le.tif").read_bytes())
        self.assertEqual(data[10] | (data[11] << 8), 256)
        data[14:18] = (100000).to_bytes(4, "little")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "huge.tif"
            path.write_bytes(bytes(data))
            with self.assertRaisesRegex(GeoTiffError, "declares 100000 values"):
                read_geotiff(path)

    def test_a_crop_owns_its_samples(self):
        heights = np.arange(12, dtype=np.float32).reshape(3, 4)
        source = GeoRaster(heights.copy(), 12.0, 47.0, 1 / 3600, 1 / 3600, None, 2, {})
        window = crop(source, 1, 0, 2, 4)  # a full-width window: the slice is already contiguous
        window.heights[0, 0] = -1.0
        self.assertEqual(source.heights[1, 0], 4.0)


if __name__ == "__main__":
    unittest.main()
