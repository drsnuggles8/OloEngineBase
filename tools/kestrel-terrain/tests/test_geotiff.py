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

    # ---- the C++ ReaderRefusesAmbiguousGeoreferencingAndShortBlocks rewrites, on the same seed ----

    def _seed(self) -> bytearray:
        data = bytearray((CORPUS / "tiled_deflate_fp_le.tif").read_bytes())
        read_geotiff(CORPUS / "tiled_deflate_fp_le.tif")  # the unmodified seed reads
        return data

    def _refuses(self, data: bytes, pattern: str) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "x.tif"
            path.write_bytes(bytes(data))
            with self.assertRaisesRegex(GeoTiffError, pattern):
                read_geotiff(path)

    def test_a_repeated_geokey_is_refused(self):
        data = self._seed()
        geographic = bytes([0x00, 0x08, 0x00, 0x00, 0x01, 0x00, 0xE6, 0x10])  # 2048, inline, 1, 4326
        at = data.find(geographic)
        self.assertGreater(at, 0)
        data[at : at + 2] = (1025).to_bytes(2, "little")
        self._refuses(data, "GeoKey 1025 appears twice")

    def test_more_than_one_tiepoint_is_refused(self):
        data = self._seed()
        entry = 10 + 12 * 14
        self.assertEqual(int.from_bytes(data[entry : entry + 2], "little"), 33922)
        data[entry + 4 : entry + 8] = (12).to_bytes(4, "little")
        self._refuses(data, "only a single ModelTiepoint")

    def test_a_short_block_is_refused_before_the_raster_is_allocated(self):
        data = self._seed()
        entry = 10 + 12 * 11
        self.assertEqual(int.from_bytes(data[entry : entry + 2], "little"), 325)
        first = int.from_bytes(data[entry + 8 : entry + 12], "little")
        # The seed's tiles are 16 x 16 (1024 bytes), so even one byte could inflate that far: zero
        # cannot.
        data[first : first + 4] = (0).to_bytes(4, "little")
        self._refuses(data, "block 0 holds 0 bytes")

    def test_a_numeric_nodata_tag_is_refused(self):
        heights = np.zeros((2, 2), dtype=np.float32)
        raster = GeoRaster(heights, 12.0, 47.0, 1 / 3600, 1 / 3600, -32767.0, 2, {})
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "n.tif"
            write_geotiff(path, raster)
            data = bytearray(path.read_bytes())
        count = int.from_bytes(data[8:10], "little")
        entries = [10 + 12 * i for i in range(count)]
        entry = next(e for e in entries if int.from_bytes(data[e : e + 2], "little") == 42113)
        data[entry + 2 : entry + 4] = (1).to_bytes(2, "little")  # ASCII -> BYTE
        self._refuses(data, "not ASCII")

    def test_a_short_header_is_a_geotiff_error(self):
        self._refuses(b"II", "shorter than its header")

    def test_a_finite_nodata_marker_is_held_at_float32_precision(self):
        heights = np.full((2, 2), -9999.1, dtype=np.float32)
        raster = GeoRaster(heights, 12.0, 47.0, 1 / 3600, 1 / 3600, -9999.1, 2, {})
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "p.tif"
            write_geotiff(path, raster)
            back = read_geotiff(path)
        self.assertEqual(back.nodata, float(back.heights[0, 0]), "a float32 sample equals the marker")

    def test_nodata_text_follows_the_engines_grammar_and_float_bound(self):
        from olo_dem.geotiff import TAG_GDAL_NODATA, _nodata

        def read(text):
            return _nodata("t", {TAG_GDAL_NODATA: (text,)}, {TAG_GDAL_NODATA: 2})

        self.assertEqual(read("-32 767"), -32767.0)
        self.assertTrue(np.isnan(read("NAN")))
        self.assertEqual(read("-Infinity"), -np.inf)
        # float32's maximum as tools print it, a hair above the exact value, reads as the maximum.
        self.assertEqual(read("3.4028235e+38"), float(np.finfo(np.float32).max))
        for bad in ("+5", "+-inf", "1e", "3.5e38", "1e400", "1e-400", "1e-46"):
            with self.assertRaises(GeoTiffError, msg=bad):
                read(bad)

    def test_a_subnormal_nodata_marker_round_trips(self):
        # As ElevationImport.EdgeCasesOfTheMarkerTheBoxAndTheKeys: 2^-140 is a float32 subnormal.
        marker = 2.0**-140
        raster = GeoRaster(np.zeros((2, 2), dtype=np.float32), 12.0, 47.0, 1 / 3600, 1 / 3600, marker, 2, {})
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "s.tif"
            write_geotiff(path, raster)
            self.assertEqual(read_geotiff(path).nodata, marker)

    def test_elevations_must_be_metres(self):
        # As ElevationImport.ElevationsMustBeMetresAndTheWriterWritesOnlyWhatReadsBack.
        raster = GeoRaster(np.zeros((8, 8), dtype=np.float32), 12.0, 47.0, 1 / 3600, 1 / 3600)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "v.tif"
            write_geotiff(path, raster)
            written = path.read_bytes()
            entry = written.index(bytes([0x06, 0x08, 0, 0, 1, 0, 0x8E, 0x23]))

            def read_with(key, value):
                patched = bytearray(written)
                patched[entry : entry + 2] = key.to_bytes(2, "little")
                patched[entry + 6 : entry + 8] = value.to_bytes(2, "little")
                path.write_bytes(bytes(patched))
                return read_geotiff(path)

            read_with(4099, 9001)
            read_with(4096, 3855)
            for key, value, message in ((4099, 9002, "vertical unit 9002"), (4096, 6360, "vertical CRS 6360"),
                                        (4096, 32767, "vertical CRS 32767")):
                with self.assertRaisesRegex(GeoTiffError, message):
                    read_with(key, value)

    def test_the_writer_writes_only_what_reads_back_and_crops_are_not_empty(self):
        good = GeoRaster(np.zeros((3, 4), dtype=np.float32), 12.0, 47.0, 1 / 3600, 1 / 3600)
        bad = [
            GeoRaster(good.heights, 12.0, 47.0, float("inf"), 1 / 3600),
            GeoRaster(good.heights, float("inf"), 47.0, 1 / 3600, 1 / 3600),
            GeoRaster(good.heights, 12.0, 47.0, 0.0, 1 / 3600),
            GeoRaster(good.heights, 12.0, 47.0, 1 / 3600, 1 / 3600, None, 3),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            for raster in bad:
                with self.assertRaises(GeoTiffError):
                    write_geotiff(Path(tmp) / "bad.tif", raster)
        with self.assertRaisesRegex(GeoTiffError, "empty"):
            crop(good, 0, 0, -1, 4)
        self.assertEqual(crop(good, 0, 0, 3, 4).heights.shape, (3, 4))


if __name__ == "__main__":
    unittest.main()
