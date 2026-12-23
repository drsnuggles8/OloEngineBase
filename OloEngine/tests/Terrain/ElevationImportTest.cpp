// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "../TestTempDir.h"

#include "OloEngine/Containers/Array.h"
#include "OloEngine/Terrain/Import/ElevationImport.h"
#include "OloEngine/Terrain/Import/GeoTiff.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Math/Math.h"
#include "TestPaths.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <numbers>
#include <span>
#include <string>
#include <vector>

// =============================================================================
// Real-world elevation import (issue #1732): GeoTIFF in, metric height field
// out. A synthetic DEM with a known analytic surface stands in for a GLO-30
// tile, so every height the importer produces is checked against the truth at
// the latitude / longitude its node lies on. The real crop is checked in
// KestrelSliceTerrainTest.cpp.
// =============================================================================

namespace OloEngine::Tests
{
    namespace
    {
        constexpr f64 kArcSecond = 1.0 / 3600.0;
        constexpr f64 kCentreLat = 47.36;
        constexpr f64 kCentreLon = 12.68;

        // The analytic mountain, in tangent-plane metres about the centre: a
        // valley floor near 900 m tilting up to the south, and a 1400 m rise
        // 2 km east and 1.5 km north of the centre (north-east, so a flipped
        // axis moves it into the wrong quadrant).
        constexpr f64 kSummitEast = 2000.0;
        constexpr f64 kSummitNorth = 1500.0;
        constexpr f64 kFloor = 900.0;
        constexpr f64 kSummitRise = 1400.0;

        [[nodiscard]] f64 TruthAt(f64 east, f64 north)
        {
            const f64 de = east - kSummitEast;
            const f64 dn = north - kSummitNorth;
            const f64 peak = kSummitRise * std::exp(-(de * de + dn * dn) / (2.0 * 1300.0 * 1300.0));
            return kFloor + peak - 0.02 * north + 40.0 * std::sin(east / 900.0);
        }

        [[nodiscard]] f64 TruthAtLatLon(f64 lat, f64 lon)
        {
            const glm::dvec2 en = GeodeticToTangentPlane(kCentreLat, kCentreLon, lat, lon);
            return TruthAt(en.x, en.y);
        }

        // A GLO-30-shaped raster: 1 arc-second posts around the centre, by
        // default wide enough for a 10 km box plus the resampling margin.
        [[nodiscard]] GeoRaster MakeSyntheticDem(u32 width = 520, u32 height = 360)
        {
            GeoRaster dem;
            dem.Width = width;
            dem.Height = height;
            dem.PixelLonDeg = kArcSecond;
            dem.PixelLatDeg = kArcSecond;
            dem.OriginLonDeg = kCentreLon - 0.5 * (width - 1) * kArcSecond;
            dem.OriginLatDeg = kCentreLat + 0.5 * (height - 1) * kArcSecond;
            dem.Samples.SetNumUninitialized(static_cast<TArray<f32>::SizeType>(static_cast<sizet>(width) * height));
            for (u32 r = 0; r < height; ++r)
            {
                for (u32 c = 0; c < width; ++c)
                {
                    const f64 lat = dem.OriginLatDeg - r * dem.PixelLatDeg;
                    const f64 lon = dem.OriginLonDeg + c * dem.PixelLonDeg;
                    dem.Samples[static_cast<sizet>(r) * width + c] = static_cast<f32>(TruthAtLatLon(lat, lon));
                }
            }
            return dem;
        }

        [[nodiscard]] ElevationImportSettings TenKilometreBox(u32 resolution = 513)
        {
            ElevationImportSettings s;
            s.CentreLatDeg = kCentreLat;
            s.CentreLonDeg = kCentreLon;
            s.ExtentEastMetres = 10000.0;
            s.ExtentNorthMetres = 10000.0;
            s.Resolution = resolution;
            return s;
        }

        // ── A tiled, DEFLATE-compressed, floating-point-predicted GeoTIFF:
        //    the encoding every GLO-30 tile uses, built byte by byte so the
        //    reader's decode path is pinned without a downloaded fixture. ──
        struct TiffBuilder
        {
            bool Little = true;
            std::vector<u8> Bytes;

            void U16(u16 v)
            {
                Bytes.push_back(static_cast<u8>(Little ? v : v >> 8));
                Bytes.push_back(static_cast<u8>(Little ? v >> 8 : v));
            }
            void U32(u32 v)
            {
                for (int b = 0; b < 4; ++b)
                    Bytes.push_back(static_cast<u8>(v >> (Little ? 8 * b : 8 * (3 - b))));
            }
            void F64(f64 d)
            {
                const u64 v = std::bit_cast<u64>(d);
                for (int b = 0; b < 8; ++b)
                    Bytes.push_back(static_cast<u8>(v >> (Little ? 8 * b : 8 * (7 - b))));
            }
            void Patch16(sizet at, u16 v)
            {
                Bytes[at] = static_cast<u8>(Little ? v : v >> 8);
                Bytes[at + 1] = static_cast<u8>(Little ? v >> 8 : v);
            }
            void Patch32(sizet at, u32 v)
            {
                for (int b = 0; b < 4; ++b)
                    Bytes[at + b] = static_cast<u8>(v >> (Little ? 8 * b : 8 * (3 - b)));
            }
        };

        [[nodiscard]] std::vector<u8> EncodeGlo30Style(const GeoRaster& dem, bool little, u32 tile, bool pixelIsArea,
                                                       u16 modelType = 2, u32 tileLength = 0)
        {
            const u32 tileW = tile;
            const u32 tileH = tileLength == 0 ? tile : tileLength;
            const u32 across = (dem.Width + tileW - 1) / tileW;
            const u32 down = (dem.Height + tileH - 1) / tileH;
            std::vector<std::vector<u8>> blocks;
            for (u32 ty = 0; ty < down; ++ty)
            {
                for (u32 tx = 0; tx < across; ++tx)
                {
                    std::vector<u8> raw(static_cast<sizet>(tileW) * tileH * 4, 0);
                    for (u32 r = 0; r < tileH; ++r)
                    {
                        // Byte planes, most significant first, then a running
                        // difference over the whole row (TIFF Tech Note 3).
                        u8* row = raw.data() + static_cast<sizet>(r) * tileW * 4;
                        for (u32 c = 0; c < tileW; ++c)
                        {
                            const u32 x = tx * tileW + c;
                            const u32 y = ty * tileH + r;
                            const f32 v = (x < dem.Width && y < dem.Height) ? dem.At(x, y) : 0.0f;
                            const u32 bits = std::bit_cast<u32>(v);
                            for (u32 b = 0; b < 4; ++b)
                                row[static_cast<sizet>(b) * tileW + c] = static_cast<u8>(bits >> (8 * (3 - b)));
                        }
                        for (u32 i = tileW * 4 - 1; i > 0; --i)
                            row[i] = static_cast<u8>(row[i] - row[i - 1]);
                    }
                    uLongf size = compressBound(static_cast<uLong>(raw.size()));
                    std::vector<u8> packed(size);
                    EXPECT_EQ(compress2(packed.data(), &size, raw.data(), static_cast<uLong>(raw.size()), 6), Z_OK);
                    packed.resize(size);
                    blocks.push_back(std::move(packed));
                }
            }

            struct Entry
            {
                u16 Tag;
                u16 Type; // 3 SHORT, 4 LONG, 12 DOUBLE
                std::vector<u32> Ints;
                std::vector<f64> Reals;
            };
            const u32 tileCount = across * down;
            const u32 rasterType = pixelIsArea ? 1u : 2u;
            f64 tieLon = dem.OriginLonDeg;
            f64 tieLat = dem.OriginLatDeg;
            if (pixelIsArea)
            {
                tieLon -= 0.5 * dem.PixelLonDeg;
                tieLat += 0.5 * dem.PixelLatDeg;
            }
            std::vector<u32> sizes;
            for (const auto& b : blocks)
                sizes.push_back(static_cast<u32>(b.size()));
            const std::vector<Entry> entries = {
                { 256, 3, { dem.Width }, {} },
                { 257, 3, { dem.Height }, {} },
                { 258, 3, { 32 }, {} },
                { 259, 3, { 8 }, {} },
                { 262, 3, { 1 }, {} },
                { 277, 3, { 1 }, {} },
                { 284, 3, { 1 }, {} },
                { 317, 3, { 3 }, {} },
                { 322, 3, { tileW }, {} },
                { 323, 3, { tileH }, {} },
                { 324, 4, std::vector<u32>(tileCount, 0), {} },
                { 325, 4, sizes, {} },
                { 339, 3, { 3 }, {} },
                { 33550, 12, {}, { dem.PixelLonDeg, dem.PixelLatDeg, 0.0 } },
                { 33922, 12, {}, { 0.0, 0.0, 0.0, tieLon, tieLat, 0.0 } },
                { 34735, 3, { 1, 1, 0, 3, 1024, 0, 1, modelType, 1025, 0, 1, rasterType, 2048, 0, 1, 4326 }, {} },
            };

            TiffBuilder t;
            t.Little = little;
            t.Bytes = { static_cast<u8>(little ? 'I' : 'M'), static_cast<u8>(little ? 'I' : 'M') };
            t.U16(42);
            t.U32(8);
            t.U16(static_cast<u16>(entries.size()));
            std::vector<sizet> slots;
            for (const auto& e : entries)
            {
                t.U16(e.Tag);
                t.U16(e.Type);
                t.U32(static_cast<u32>(e.Type == 12 ? e.Reals.size() : e.Ints.size()));
                slots.push_back(t.Bytes.size());
                t.U32(0);
            }
            t.U32(0); // no next IFD

            sizet tileOffsetsAt = 0;
            for (sizet i = 0; i < entries.size(); ++i)
            {
                const Entry& e = entries[i];
                const sizet count = e.Type == 12 ? e.Reals.size() : e.Ints.size();
                const sizet unit = e.Type == 3 ? 2 : (e.Type == 4 ? 4 : 8);
                const sizet size = unit * count;
                if (size <= 4)
                {
                    if (e.Type == 3)
                        t.Patch16(slots[i], static_cast<u16>(e.Ints[0]));
                    else
                        t.Patch32(slots[i], e.Ints[0]);
                    continue;
                }
                if (t.Bytes.size() % 2)
                    t.Bytes.push_back(0);
                t.Patch32(slots[i], static_cast<u32>(t.Bytes.size()));
                if (e.Tag == 324)
                    tileOffsetsAt = t.Bytes.size();
                for (u32 v : e.Ints)
                {
                    if (e.Type == 3)
                        t.U16(static_cast<u16>(v));
                    else
                        t.U32(v);
                }
                for (f64 d : e.Reals)
                    t.F64(d);
            }
            for (u32 k = 0; k < tileCount; ++k)
            {
                if (tileCount == 1)
                    t.Patch32(slots[10], static_cast<u32>(t.Bytes.size()));
                else
                    t.Patch32(tileOffsetsAt + 4 * k, static_cast<u32>(t.Bytes.size()));
                t.Bytes.insert(t.Bytes.end(), blocks[k].begin(), blocks[k].end());
            }
            return t.Bytes;
        }
    } // namespace

    // ── Geodesy ──

    TEST(ElevationImport, EastMosaicFiltersAcrossTheJoinAndRefusesMisalignment)
    {
        const auto whole = MakeSyntheticDem();
        GeoRaster west, east, joined;
        FString error;
        ASSERT_TRUE(CropRaster(whole, { 0, 0, 360, 260 }, west, error));
        ASSERT_TRUE(CropRaster(whole, { 0, 260, 360, 260 }, east, error));
        ASSERT_TRUE(MosaicEast(west, east, joined, error)) << error.ToView();
        ImportedElevation reference, mosaic;
        ASSERT_TRUE(ImportElevation(whole, TenKilometreBox(33), reference, error));
        ASSERT_TRUE(ImportElevation(joined, TenKilometreBox(33), mosaic, error));
        EXPECT_EQ(reference.HeightsMetres, mosaic.HeightsMetres);
        east.NoData = east.At(0, 179);
        ASSERT_TRUE(MosaicEast(west, east, joined, error));
        EXPECT_FALSE(ImportElevation(joined, TenKilometreBox(33), mosaic, error));
        east.OriginLonDeg += 0.5 * east.PixelLonDeg;
        EXPECT_FALSE(MosaicEast(west, east, joined, error));
        east.OriginLonDeg -= 1.5 * east.PixelLonDeg;
        EXPECT_FALSE(MosaicEast(west, east, joined, error));
    }

    TEST(ElevationImport, HorizonFallsBelowTheTangentPlaneAndSharesEveryBoundaryPost)
    {
        auto flat = MakeSyntheticDem(65, 65);
        flat.PixelLatDeg = flat.PixelLonDeg = 0.02;
        flat.OriginLatDeg = kCentreLat + 32 * flat.PixelLatDeg;
        flat.OriginLonDeg = kCentreLon - 32 * flat.PixelLonDeg;
        flat.Samples.Init(1000.0f, 65 * 65);
        auto settings = TenKilometreBox(129);
        settings.ExtentEastMetres = settings.ExtentNorthMetres = 60000.0;
        settings.ApplyCurvature = true;
        ImportedElevation field, left, right, south;
        FString error;
        ASSERT_TRUE(ImportElevation(flat, settings, field, error)) << error.ToView();
        EXPECT_NEAR(field.HeightsMetres[64 * 129 + 64], 1000.0f, 0.001f);
        // d^2/(2R) at 30 km. WGS84 radii vary with latitude and azimuth.
        EXPECT_NEAR(field.HeightsMetres[64], 1000.0 - 30'000.0 * 30'000.0 / (2 * 6'371'000.0), 0.5);
        EXPECT_NEAR(field.HeightsMetres[64 * 129], field.HeightsMetres[64], 0.5f);
        ASSERT_TRUE(ExtractElevationTile(field, 2, 0, 0, left, error));
        ASSERT_TRUE(ExtractElevationTile(field, 2, 1, 0, right, error));
        ASSERT_TRUE(ExtractElevationTile(field, 2, 0, 1, south, error));
        ASSERT_EQ(left.Resolution, 65u);
        for (u32 k = 0; k < 65; ++k)
        {
            EXPECT_TRUE(Math::BitwiseEqual(left.HeightsMetres[k * 65 + 64], right.HeightsMetres[k * 65]));
            EXPECT_TRUE(Math::BitwiseEqual(left.HeightsMetres[64 * 65 + k], south.HeightsMetres[k]));
        }
        EXPECT_FALSE(ExtractElevationTile(field, 0, 0, 0, left, error));
        EXPECT_FALSE(ExtractElevationTile(field, 3, 0, 0, left, error));
        EXPECT_FALSE(ExtractElevationTile(field, 2, 2, 1, left, error));
    }

    TEST(ElevationImport, TangentPlaneRoundTripsToMillimetres)
    {
        for (const glm::dvec2 en : { glm::dvec2{ 0.0, 0.0 }, glm::dvec2{ 5000.0, 5000.0 }, glm::dvec2{ -5000.0, 2000.0 },
                                     glm::dvec2{ 3000.0, -5000.0 } })
        {
            const glm::dvec2 latLon = TangentPlaneToGeodetic(kCentreLat, kCentreLon, en.x, en.y);
            const glm::dvec2 back = GeodeticToTangentPlane(kCentreLat, kCentreLon, latLon.x, latLon.y);
            EXPECT_NEAR(back.x, en.x, 0.005) << "east " << en.x << " north " << en.y;
            EXPECT_NEAR(back.y, en.y, 0.005) << "east " << en.x << " north " << en.y;
        }
    }

    TEST(ElevationImport, OneArcSecondIsTheEllipsoidsDistanceAtThisLatitude)
    {
        // Meridional radius M and prime-vertical radius N of WGS 84 at 47.36 N:
        // one arc-second north is M * pi / 648000 metres, one east is
        // N * cos(lat) * pi / 648000. A sphere would miss both by ~0.3 %.
        const f64 a = 6378137.0;
        const f64 f = 1.0 / 298.257223563;
        const f64 e2 = f * (2.0 - f);
        const f64 phi = kCentreLat * std::numbers::pi / 180.0;
        const f64 w = std::sqrt(1.0 - e2 * std::sin(phi) * std::sin(phi));
        const f64 northPerArcSec = a * (1.0 - e2) / (w * w * w) * std::numbers::pi / 648000.0;
        const f64 eastPerArcSec = a / w * std::cos(phi) * std::numbers::pi / 648000.0;

        const glm::dvec2 north = GeodeticToTangentPlane(kCentreLat, kCentreLon, kCentreLat + kArcSecond, kCentreLon);
        const glm::dvec2 east = GeodeticToTangentPlane(kCentreLat, kCentreLon, kCentreLat, kCentreLon + kArcSecond);
        EXPECT_NEAR(north.y, northPerArcSec, 0.001);
        EXPECT_NEAR(north.x, 0.0, 0.001);
        EXPECT_NEAR(east.x, eastPerArcSec, 0.001);
        EXPECT_NEAR(north.y, 30.89, 0.02) << "a GLO-30 post spacing north-south at 47.36 N";
        EXPECT_NEAR(east.x, 20.97, 0.02) << "a GLO-30 post spacing east-west at 47.36 N";
    }

    // ── The import: the acceptance's synthetic GeoTIFF ──

    TEST(ElevationImport, SummitAndValleyHeightsMatchTheSourceWithinOneMetre)
    {
        const GeoRaster dem = MakeSyntheticDem();
        ImportedElevation out;
        FString error;
        ASSERT_TRUE(ImportElevation(dem, TenKilometreBox(1025), out, error)) << error.ToView();
        ASSERT_EQ(out.Resolution, 1025u);
        ASSERT_EQ(out.HeightsMetres.Num(), 1025 * 1025);

        // Every 37th node, the corners and the summit's node: each must land
        // within 1 m of the truth AT THE NODE'S OWN latitude / longitude.
        const u32 n = out.Resolution;
        f64 worst = 0.0;
        const auto check = [&](u32 i, u32 j)
        {
            const f64 east = (static_cast<f64>(i) / (n - 1) - 0.5) * 10000.0;
            const f64 north = (0.5 - static_cast<f64>(j) / (n - 1)) * 10000.0;
            const glm::dvec2 latLon = TangentPlaneToGeodetic(kCentreLat, kCentreLon, east, north);
            const f64 truth = TruthAtLatLon(latLon.x, latLon.y);
            const f64 got = out.HeightsMetres[static_cast<sizet>(j) * n + i];
            worst = std::max(worst, std::abs(got - truth));
            EXPECT_NEAR(got, truth, 1.0) << "node (" << i << ", " << j << ")";
        };
        for (u32 j = 0; j < n; j += 37)
            for (u32 i = 0; i < n; i += 37)
                check(i, j);
        for (const auto& [i, j] : { std::pair{ 0u, 0u }, std::pair{ n - 1, 0u }, std::pair{ 0u, n - 1 }, std::pair{ n - 1, n - 1 } })
            check(i, j);

        // The summit: the highest imported node is the truth's summit, in the
        // north-east quadrant (row 0 is north, column 0 west).
        sizet top = 0;
        for (sizet k = 1; k < static_cast<sizet>(out.HeightsMetres.Num()); ++k)
        {
            if (out.HeightsMetres[k] > out.HeightsMetres[top])
                top = k;
        }
        const u32 topRow = static_cast<u32>(top / n);
        const u32 topCol = static_cast<u32>(top % n);
        check(topCol, topRow);
        EXPECT_GT(topCol, n / 2) << "the summit lies east of the centre";
        EXPECT_LT(topRow, n / 2) << "the summit lies north of the centre";
        const f64 summitEast = (static_cast<f64>(topCol) / (n - 1) - 0.5) * 10000.0;
        const f64 summitNorth = (0.5 - static_cast<f64>(topRow) / (n - 1)) * 10000.0;
        EXPECT_NEAR(summitEast, kSummitEast, 150.0);
        EXPECT_NEAR(summitNorth, kSummitNorth, 150.0);
        EXPECT_FLOAT_EQ(out.MaxMetres, out.HeightsMetres[top]);
        EXPECT_LT(worst, 1.0);
    }

    TEST(ElevationImport, BilinearReadsThePostANodeLandsOn)
    {
        // A tiny box centred on post (31, 20): both nodes lie within half a
        // millimetre of it, so bilinear returns that post's height.
        const GeoRaster dem = MakeSyntheticDem(64, 64);
        ElevationImportSettings s;
        s.CentreLatDeg = dem.OriginLatDeg - 20.0 * dem.PixelLatDeg;
        s.CentreLonDeg = dem.OriginLonDeg + 31.0 * dem.PixelLonDeg;
        s.ExtentEastMetres = 0.001;
        s.ExtentNorthMetres = 0.001;
        s.Resolution = 2;
        s.Filter = ElevationResampleFilter::Bilinear;
        ImportedElevation out;
        FString error;
        ASSERT_TRUE(ImportElevation(dem, s, out, error)) << error.ToView();
        for (f32 h : out.HeightsMetres)
            EXPECT_NEAR(h, dem.At(31, 20), 1.0e-3f);
    }

    // Between posts, bilinear weighs the four around a node: every node of a
    // 9 x 9 import over a 200 m box is checked against an independent
    // bilinear of the synthetic DEM's posts, and some nodes sit well inside a
    // cell, where the nearest post differs (nearest-neighbour would fail).
    TEST(ElevationImport, BilinearWeighsTheFourPostsAroundANode)
    {
        const GeoRaster dem = MakeSyntheticDem(64, 64);
        ElevationImportSettings s;
        s.CentreLatDeg = dem.OriginLatDeg - 31.3 * dem.PixelLatDeg;
        s.CentreLonDeg = dem.OriginLonDeg + 30.6 * dem.PixelLonDeg;
        s.ExtentEastMetres = 200.0;
        s.ExtentNorthMetres = 200.0;
        s.Resolution = 9;
        s.Filter = ElevationResampleFilter::Bilinear;
        ImportedElevation out;
        FString error;
        ASSERT_TRUE(ImportElevation(dem, s, out, error)) << error.ToView();
        u32 insideACell = 0;
        for (u32 j = 0; j < 9; ++j)
        {
            for (u32 i = 0; i < 9; ++i)
            {
                const glm::dvec2 ll = TangentPlaneToGeodetic(s.CentreLatDeg, s.CentreLonDeg, (i / 8.0 - 0.5) * 200.0,
                                                             (0.5 - j / 8.0) * 200.0);
                const f64 fx = dem.ColumnOf(ll.y);
                const f64 fy = dem.RowOf(ll.x);
                const u32 x0 = static_cast<u32>(std::floor(fx));
                const u32 y0 = static_cast<u32>(std::floor(fy));
                const f64 tx = fx - x0;
                const f64 ty = fy - y0;
                const f64 expected = (1 - tx) * (1 - ty) * dem.At(x0, y0) + tx * (1 - ty) * dem.At(x0 + 1, y0) +
                                     (1 - tx) * ty * dem.At(x0, y0 + 1) + tx * ty * dem.At(x0 + 1, y0 + 1);
                const f32 got = out.HeightsMetres[static_cast<sizet>(j) * 9 + i];
                EXPECT_NEAR(got, expected, 1.0e-3) << "node (" << i << ", " << j << ")";
                if (tx > 0.25 && tx < 0.75 && ty > 0.25 && ty < 0.75)
                {
                    ++insideACell;
                    const f32 nearest = dem.At(static_cast<u32>(std::lround(fx)), static_cast<u32>(std::lround(fy)));
                    EXPECT_GT(std::abs(got - nearest), 1.0e-2f) << "the nearest post would pass here";
                }
            }
        }
        EXPECT_GT(insideACell, 0u) << "no node lies inside a cell";
    }

    TEST(ElevationImport, CatmullRomIsSmootherThanBilinearBetweenPosts)
    {
        // Upsampling 30 m posts to ~10 m: bilinear leaves a slope crease at
        // every post, Catmull-Rom does not. Measured as the largest second
        // difference along a row through the summit's latitude band.
        const GeoRaster dem = MakeSyntheticDem();
        ImportedElevation smooth;
        ImportedElevation linear;
        FString error;
        ASSERT_TRUE(ImportElevation(dem, TenKilometreBox(1025), smooth, error)) << error.ToView();
        ElevationImportSettings s = TenKilometreBox(1025);
        s.Filter = ElevationResampleFilter::Bilinear;
        ASSERT_TRUE(ImportElevation(dem, s, linear, error)) << error.ToView();

        const auto worstCurvature = [](const ImportedElevation& e, u32 row)
        {
            f64 worst = 0.0;
            const sizet base = static_cast<sizet>(row) * e.Resolution;
            for (u32 i = 1; i + 1 < e.Resolution; ++i)
            {
                const f64 c = static_cast<f64>(e.HeightsMetres[base + i - 1]) - 2.0 * e.HeightsMetres[base + i] +
                              e.HeightsMetres[base + i + 1];
                worst = std::max(worst, std::abs(c));
            }
            return worst;
        };
        const u32 row = 360;
        EXPECT_LT(worstCurvature(smooth, row), 0.5 * worstCurvature(linear, row));
    }

    TEST(ElevationImport, FromLatLonBoxSpansTheBoxOnTheTangentPlane)
    {
        const ElevationImportSettings s =
            ElevationImportSettings::FromLatLonBox(47.3150, 12.6140, 47.4050, 12.7460, 257);
        // The centre sits a hair off the mid latitude (where the plane puts
        // both parallels equally far; LatLonBoxesReachTheirEdges pins that).
        EXPECT_NEAR(s.CentreLatDeg, 47.36, 1.0e-6);
        EXPECT_NEAR(s.CentreLonDeg, 12.68, 1.0e-12);
        // 0.09 deg of latitude and 0.132 deg of longitude at 47.36 N: the
        // meridian arc M * dphi and the parallel arc N * cos(phi) * dlambda.
        // Over 5 km the plane and the arc differ by under a millimetre.
        const f64 a = 6378137.0;
        const f64 f = 1.0 / 298.257223563;
        const f64 e2 = f * (2.0 - f);
        const f64 phi = kCentreLat * std::numbers::pi / 180.0;
        const f64 w = std::sqrt(1.0 - e2 * std::sin(phi) * std::sin(phi));
        const f64 meridional = a * (1.0 - e2) / (w * w * w);
        const f64 primeVertical = a / w;
        EXPECT_NEAR(s.ExtentNorthMetres, meridional * 0.09 * std::numbers::pi / 180.0, 0.5);
        EXPECT_NEAR(s.ExtentEastMetres, primeVertical * std::cos(phi) * 0.132 * std::numbers::pi / 180.0, 0.05);
        EXPECT_EQ(s.Resolution, 257u);
    }

    TEST(ElevationImport, ABoxAcrossTheAntimeridianSamplesTheRastersOwnLongitudes)
    {
        // A raster running 179.9 .. 180.1 E: east of 180 the tangent plane
        // maps back to -179.99, which must be read as 180.01.
        GeoRaster dem;
        dem.Width = 721;
        dem.Height = 360;
        dem.PixelLonDeg = kArcSecond;
        dem.PixelLatDeg = kArcSecond;
        dem.OriginLonDeg = 179.9;
        dem.OriginLatDeg = -16.95; // Fiji's latitude band
        dem.Samples.SetNumUninitialized(static_cast<TArray<f32>::SizeType>(static_cast<sizet>(dem.Width) * dem.Height));
        for (u32 r = 0; r < dem.Height; ++r)
            for (u32 c = 0; c < dem.Width; ++c)
                dem.Samples[static_cast<sizet>(r) * dem.Width + c] = static_cast<f32>(100.0 + 0.1 * c); // rises eastward
        const ElevationImportSettings s = ElevationImportSettings::FromLatLonBox(-17.0, 179.95, -16.98, -179.95, 33);
        EXPECT_NEAR(s.CentreLonDeg, 180.0, 1.0e-9) << "the box centres on the antimeridian";
        EXPECT_GT(s.ExtentEastMetres, 10000.0) << "0.1 deg east-west, not 359.9";
        EXPECT_LT(s.ExtentEastMetres, 11000.0);
        // A swapped pair (meant 12 .. 13 E) is not an antimeridian box: it
        // keeps a negative extent, and the import refuses it.
        const ElevationImportSettings swapped = ElevationImportSettings::FromLatLonBox(47.0, 13.0, 47.1, 12.0, 33);
        EXPECT_LT(swapped.ExtentEastMetres, 0.0);
        ImportedElevation out;
        FString error;
        ASSERT_TRUE(ImportElevation(dem, s, out, error)) << error.ToView();
        // West edge at post 180 (179.95 E), east edge at post 540 (-179.95 = 180.05 E).
        EXPECT_NEAR(out.HeightsMetres[0], 100.0 + 0.1 * 180.0, 0.05);
        EXPECT_NEAR(out.HeightsMetres[out.Resolution - 1], 100.0 + 0.1 * 540.0, 0.05);
    }

    // ── Refusals: nothing padded, clamped or filled ──

    TEST(ElevationImport, ABoxThatLeavesTheRasterIsRefused)
    {
        const GeoRaster dem = MakeSyntheticDem(200, 200); // ~4 x 6 km: too small for 10 km
        ImportedElevation out;
        FString error;
        EXPECT_FALSE(ImportElevation(dem, TenKilometreBox(), out, error));
        EXPECT_NE(error.ToView().find("leaves the DEM"), std::string_view::npos) << error.ToView();
    }

    TEST(ElevationImport, ANoDataPostUnderTheBoxIsRefused)
    {
        GeoRaster dem = MakeSyntheticDem();
        dem.NoData = -32767.0f;
        dem.Samples[static_cast<sizet>(180) * dem.Width + 260] = -32767.0f; // the centre
        ImportedElevation out;
        FString error;
        EXPECT_FALSE(ImportElevation(dem, TenKilometreBox(), out, error));
        EXPECT_NE(error.ToView().find("no-data"), std::string_view::npos) << error.ToView();

        dem.NoData.reset();
        dem.Samples[static_cast<sizet>(180) * dem.Width + 260] = std::numeric_limits<f32>::quiet_NaN();
        EXPECT_FALSE(ImportElevation(dem, TenKilometreBox(), out, error)) << "a NaN post is no-data without a tag too";
    }

    TEST(ElevationImport, NormaliseRefusesARangeThatClipsTheSummit)
    {
        ImportedElevation e;
        e.Resolution = 2;
        e.HeightsMetres = { 900.0f, 1000.0f, 1500.0f, 2300.0f };
        e.MinMetres = 900.0f;
        e.MaxMetres = 2300.0f;
        TArray<f32> normalised;
        FString error;
        EXPECT_FALSE(NormaliseElevation(e, 800.0f, 1400.0f, normalised, error)) << "2300 m is above 800 + 1400";
        EXPECT_NE(error.ToView().find("2300.00"), std::string_view::npos) << error.ToView();
        ASSERT_TRUE(NormaliseElevation(e, 800.0f, 1500.0f, normalised, error)) << error.ToView();
        EXPECT_NEAR(normalised[0], 100.0f / 1500.0f, 1.0e-7f);
        EXPECT_NEAR(normalised[3], 1.0f, 1.0e-7f);
    }

    // ── The file formats ──

    TEST(ElevationImport, Png16RoundTripsThroughTheTerrainDecoder)
    {
        const GeoRaster dem = MakeSyntheticDem();
        ImportedElevation out;
        FString error;
        ASSERT_TRUE(ImportElevation(dem, TenKilometreBox(257), out, error)) << error.ToView();
        TArray<f32> normalised;
        // The synthetic surface spans about 760-2310 m.
        ASSERT_TRUE(NormaliseElevation(out, 700.0f, 1700.0f, normalised, error)) << error.ToView();
        const std::filesystem::path png = TempFile("elevation.png");
        ASSERT_TRUE(WriteHeightmapPng16(png, out.Resolution, normalised, error)) << error.ToView();

        TArray<f32> decoded;
        u32 resolution = 0;
        ASSERT_TRUE(TerrainData::DecodeHeightmapFile(png.string(), decoded, resolution));
        ASSERT_EQ(resolution, out.Resolution);
        ASSERT_EQ(decoded.Num(), normalised.Num()) << "a shape regression must fail here, not read past the array";
        f64 worstMetres = 0.0;
        for (sizet k = 0; k < static_cast<sizet>(decoded.Num()); ++k)
        {
            EXPECT_NEAR(decoded[k], normalised[k], 0.5f / 65535.0f + 1.0e-7f);
            worstMetres = std::max(worstMetres, std::abs((700.0 + 1700.0 * decoded[k]) - out.HeightsMetres[k]));
        }
        EXPECT_LT(worstMetres, 0.02) << "16 bits over a 1700 m range quantise to 2.6 cm steps, 1.3 cm at worst";
        // Row 0 is north: the summit (north-east) lands in the top-right quarter.
        const u32 n = resolution;
        f32 topRight = 0.0f;
        f32 bottomLeft = 0.0f;
        for (u32 j = 0; j < n / 2; ++j)
            for (u32 i = n / 2; i < n; ++i)
                topRight = std::max(topRight, decoded[static_cast<sizet>(j) * n + i]);
        for (u32 j = n / 2; j < n; ++j)
            for (u32 i = 0; i < n / 2; ++i)
                bottomLeft = std::max(bottomLeft, decoded[static_cast<sizet>(j) * n + i]);
        EXPECT_GT(topRight, bottomLeft + 0.5f);
    }

    TEST(ElevationImport, GeoTiffWriteThenReadKeepsEverySampleAndThePosition)
    {
        GeoRaster dem = MakeSyntheticDem(37, 23);
        dem.NoData = -32767.0f;
        const std::filesystem::path file = TempFile("dem.tif");
        FString error;
        ASSERT_TRUE(WriteGeoTiff(file, dem, error)) << error.ToView();
        GeoRaster back;
        ASSERT_TRUE(ReadGeoTiff(file, back, error)) << error.ToView();
        EXPECT_EQ(back.Width, dem.Width);
        EXPECT_EQ(back.Height, dem.Height);
        EXPECT_DOUBLE_EQ(back.OriginLonDeg, dem.OriginLonDeg);
        EXPECT_DOUBLE_EQ(back.OriginLatDeg, dem.OriginLatDeg);
        EXPECT_DOUBLE_EQ(back.PixelLonDeg, dem.PixelLonDeg);
        EXPECT_DOUBLE_EQ(back.PixelLatDeg, dem.PixelLatDeg);
        ASSERT_TRUE(back.NoData.has_value());
        EXPECT_FLOAT_EQ(*back.NoData, -32767.0f);
        ASSERT_EQ(back.Samples.Num(), dem.Samples.Num());
        EXPECT_EQ(std::memcmp(back.Samples.GetData(), dem.Samples.GetData(), static_cast<sizet>(dem.Samples.Num()) * 4), 0);
    }

    TEST(ElevationImport, ReadsTheGlo30EncodingInEitherByteOrderAndRasterType)
    {
        // 3 x 2 tiles of 64 (the last column and row partial), DEFLATE with
        // the floating-point predictor, as every GLO-30 tile is stored.
        const GeoRaster dem = MakeSyntheticDem(150, 100);
        for (const bool little : { true, false })
        {
            for (const bool area : { false, true })
            {
                SCOPED_TRACE(std::string(little ? "little-endian" : "big-endian") + (area ? ", PixelIsArea" : ", PixelIsPoint"));
                const std::vector<u8> bytes = EncodeGlo30Style(dem, little, 64, area);
                GeoRaster back;
                FString error;
                ASSERT_TRUE(ReadGeoTiff(std::span<const u8>(bytes), back, error)) << error.ToView();
                ASSERT_EQ(back.Width, dem.Width);
                ASSERT_EQ(back.Height, dem.Height);
                // Pixel centres, whichever the file's raster type.
                EXPECT_NEAR(back.OriginLonDeg, dem.OriginLonDeg, 1.0e-12);
                EXPECT_NEAR(back.OriginLatDeg, dem.OriginLatDeg, 1.0e-12);
                ASSERT_EQ(back.Samples.Num(), dem.Samples.Num());
                EXPECT_EQ(std::memcmp(back.Samples.GetData(), dem.Samples.GetData(), static_cast<sizet>(dem.Samples.Num()) * 4), 0);
            }
        }
    }

    TEST(ElevationImport, ReaderRefusesWhatItCannotPlace)
    {
        const GeoRaster dem = MakeSyntheticDem(40, 40);
        const std::vector<u8> bytes = EncodeGlo30Style(dem, true, 32, false);
        GeoRaster back;
        FString error;
        ASSERT_TRUE(ReadGeoTiff(std::span<const u8>(bytes), back, error)) << error.ToView();

        // Truncated: the last tile is cut off.
        const std::vector<u8> cut(bytes.begin(), bytes.end() - 10);
        EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(cut), back, error));
        // Not a TIFF at all.
        const std::vector<u8> junk = { 'P', 'K', 3, 4, 0, 0, 0, 0, 0, 0 };
        EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(junk), back, error));
        // A projected model (GTModelType 1, e.g. UTM metres) is refused, not
        // misread as degrees.
        const std::vector<u8> projected = EncodeGlo30Style(dem, true, 32, false, 1);
        EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(projected), back, error));
        EXPECT_NE(error.ToView().find("geographic"), std::string_view::npos) << error.ToView();
    }

    TEST(ElevationImport, ReaderRefusesTilesTheImageCannotNeed)
    {
        // A tile may exceed a small image (GDAL writes 256 x 256 tiles for
        // any raster), but only up to 512: a tiny image cannot make the
        // reader allocate a large tile buffer. A side that is not a multiple
        // of 16 is off-spec but readable, as GDAL reads it.
        const GeoRaster dem = MakeSyntheticDem(20, 20);
        GeoRaster back;
        FString error;
        const std::vector<u8> gdalDefault = EncodeGlo30Style(dem, true, 256, false);
        ASSERT_TRUE(ReadGeoTiff(std::span<const u8>(gdalDefault), back, error)) << error.ToView();
        ASSERT_EQ(back.Samples.Num(), dem.Samples.Num());
        EXPECT_EQ(std::memcmp(back.Samples.GetData(), dem.Samples.GetData(), static_cast<sizet>(dem.Samples.Num()) * 4), 0);
        const std::vector<u8> tooBig = EncodeGlo30Style(dem, true, 528, false);
        EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(tooBig), back, error));
        EXPECT_NE(error.ToView().find("tag 322"), std::string_view::npos) << "refused for its tile width: " << error.ToView();
        const std::vector<u8> offSpec = EncodeGlo30Style(dem, true, 24, false);
        ASSERT_TRUE(ReadGeoTiff(std::span<const u8>(offSpec), back, error)) << error.ToView();
        ASSERT_EQ(back.Samples.Num(), dem.Samples.Num());
        EXPECT_EQ(std::memcmp(back.Samples.GetData(), dem.Samples.GetData(), static_cast<sizet>(dem.Samples.Num()) * 4), 0);
    }

    TEST(ElevationImport, ReaderBoundsAPaddedTileByTheImagesArea)
    {
        GeoRaster back;
        FString error;
        // A 1 x 1 raster in GDAL's default 256 x 256 tile reads.
        const GeoRaster single = MakeSyntheticDem(1, 1);
        const std::vector<u8> padded = EncodeGlo30Style(single, true, 256, false);
        ASSERT_TRUE(ReadGeoTiff(std::span<const u8>(padded), back, error)) << error.ToView();
        // A 2000 x 16 strip of an image: tile 2000 wide is within the width,
        // 512 tall is within the padded side, but 2000 x 512 is past both the
        // image's rounded area (2000 x 16) and 512^2, so its buffer is refused.
        const GeoRaster strip = MakeSyntheticDem(2000, 16);
        const std::vector<u8> wide = EncodeGlo30Style(strip, true, 2000, false, 2, 512);
        EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(wide), back, error));
        EXPECT_NE(error.ToView().find("malformed tile size 2000x512"), std::string_view::npos) << error.ToView();
        const std::vector<u8> fitting = EncodeGlo30Style(strip, true, 2000, false, 2, 16);
        EXPECT_TRUE(ReadGeoTiff(std::span<const u8>(fitting), back, error)) << error.ToView();
    }

    TEST(ElevationImport, ReaderRefusesATileOverTheSampleCeilingFromItsHeader)
    {
        // A 2^25 x 1 image with 2^25 x 16 tiles: both tile sides are within
        // their bounds and the tile equals the image's rounded-up area, but it
        // holds 2^29 samples, so only the 2^28 tile ceiling refuses it. No
        // pixel data can back such a file, so the header of a small valid file
        // is rewritten (entries sorted by tag: 256 at byte 10, 257 at 22, 322
        // at 106, 323 at 118), and the refusal must come before any block is
        // looked at.
        const GeoRaster dem = MakeSyntheticDem(20, 20);
        std::vector<u8> bytes = EncodeGlo30Style(dem, true, 32, false);
        const auto setLong = [&bytes](sizet entry, u16 expectTag, u32 value)
        {
            ASSERT_EQ(bytes[entry] | (bytes[entry + 1] << 8), expectTag);
            bytes[entry + 2] = 4; // LONG
            bytes[entry + 3] = 0;
            for (int b = 0; b < 4; ++b)
                bytes[entry + 8 + b] = static_cast<u8>(value >> (8 * b));
        };
        setLong(10, 256, 1u << 25);  // ImageWidth
        setLong(22, 257, 1);         // ImageLength
        setLong(106, 322, 1u << 25); // TileWidth
        setLong(118, 323, 16);       // TileLength
        GeoRaster back;
        FString error;
        EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(bytes), back, error));
        EXPECT_NE(error.ToView().find("malformed tile size 33554432x16"), std::string_view::npos) << error.ToView();
    }

    TEST(ElevationImport, ReaderRefusesTagCountsBeforeDecodingThem)
    {
        // The width entry is the IFD's first (tags are sorted): its count sits
        // at bytes 14..17 of a little-endian file. A count of 100 000 must be
        // refused from the entry header, before any value is decoded, and a
        // second entry claiming the same tag is refused as a duplicate.
        const GeoRaster dem = MakeSyntheticDem(20, 20);
        const std::vector<u8> valid = EncodeGlo30Style(dem, true, 32, false);
        ASSERT_EQ(valid[10] | (valid[11] << 8), 256) << "the first IFD entry is ImageWidth";
        GeoRaster back;
        FString error;
        std::vector<u8> huge = valid;
        const u32 count = 100000;
        for (int b = 0; b < 4; ++b)
            huge[14 + b] = static_cast<u8>(count >> (8 * b));
        EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(huge), back, error));
        EXPECT_NE(error.ToView().find("declares 100000 values"), std::string_view::npos) << error.ToView();
        std::vector<u8> twice = valid;
        twice[22] = 0x00; // second entry: ImageLength (257) becomes ImageWidth (256)
        twice[23] = 0x01;
        EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(twice), back, error));
        EXPECT_NE(error.ToView().find("appears twice"), std::string_view::npos) << error.ToView();
    }

    TEST(ElevationImport, ReaderRefusesAmbiguousGeoreferencingAndShortBlocks)
    {
        // A small valid tiled file, rewritten three ways. Entries are sorted by
        // tag, so ModelTiepoint (33922) is the 15th IFD entry and
        // TileByteCounts (325) the 12th.
        const GeoRaster dem = MakeSyntheticDem(40, 40); // four 32 x 32 tiles
        const std::vector<u8> valid = EncodeGlo30Style(dem, true, 32, false);
        const auto u16At = [&valid](sizet at)
        { return static_cast<u32>(valid[at] | (valid[at + 1] << 8)); };
        const auto u32At = [&valid](sizet at)
        { return static_cast<u32>(valid[at] | (valid[at + 1] << 8) | (valid[at + 2] << 16) | (valid[at + 3] << 24)); };
        GeoRaster back;
        FString error;
        ASSERT_TRUE(ReadGeoTiff(std::span<const u8>(valid), back, error)) << error.ToView();

        // 1. The GeographicType key (2048) rewritten as a second RasterType
        //    (1025): the order of two raster types must not decide the grid.
        std::vector<u8> twiceKey = valid;
        const u8 geographic[] = { 0x00, 0x08, 0x00, 0x00, 0x01, 0x00, 0xE6, 0x10 }; // 2048, inline, 1, 4326
        auto at = std::search(twiceKey.begin(), twiceKey.end(), std::begin(geographic), std::end(geographic));
        ASSERT_NE(at, twiceKey.end());
        at[0] = 0x01;
        at[1] = 0x04; // 1025
        EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(twiceKey), back, error));
        EXPECT_NE(error.ToView().find("GeoKey 1025 appears twice"), std::string_view::npos) << error.ToView();

        // 2. Two tiepoints (count 12): the reader places one, so it refuses more.
        const sizet tieEntry = 10 + 12 * 14;
        ASSERT_EQ(u16At(tieEntry), 33922u);
        std::vector<u8> twoTies = valid;
        twoTies[tieEntry + 4] = 12;
        EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(twoTies), back, error));
        EXPECT_NE(error.ToView().find("only a single ModelTiepoint"), std::string_view::npos) << error.ToView();

        // 3. Tile 0 declares 1 byte while the others more than cover the image:
        //    refused from the layout, before the raster is allocated.
        const sizet countsEntry = 10 + 12 * 11;
        ASSERT_EQ(u16At(countsEntry), 325u);
        std::vector<u8> shortTile = valid;
        const sizet firstCount = u32At(countsEntry + 8);
        shortTile[firstCount] = 1;
        shortTile[firstCount + 1] = 0;
        shortTile[firstCount + 2] = 0;
        shortTile[firstCount + 3] = 0;
        EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(shortTile), back, error));
        EXPECT_NE(error.ToView().find("block 0 holds 1 bytes"), std::string_view::npos) << error.ToView();
    }

    TEST(ElevationImport, ElevationsMustBeMetresAndTheWriterWritesOnlyWhatReadsBack)
    {
        FString error;
        const GeoRaster dem = MakeSyntheticDem(8, 8);
        const std::filesystem::path file = TempFile("vertical-keys.tif");
        ASSERT_TRUE(WriteGeoTiff(file, dem, error)) << error.ToView();
        std::vector<u8> written;
        {
            std::ifstream in(file, std::ios::binary);
            written.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        // The writer's GeoKey entry (2054, 0, 1, 9102) becomes a vertical key:
        // the angular unit then defaults to degrees, so only the new key differs.
        const std::array<u8, 8> angularUnits{ 0x06, 0x08, 0, 0, 1, 0, 0x8E, 0x23 };
        const auto entry = std::search(written.begin(), written.end(), angularUnits.begin(), angularUnits.end());
        ASSERT_NE(entry, written.end());
        const auto withKey = [&](u16 key, u16 value)
        {
            std::vector<u8> bytes = written;
            const auto at = static_cast<sizet>(entry - written.begin());
            bytes[at] = static_cast<u8>(key);
            bytes[at + 1] = static_cast<u8>(key >> 8);
            bytes[at + 6] = static_cast<u8>(value);
            bytes[at + 7] = static_cast<u8>(value >> 8);
            return bytes;
        };
        GeoRaster back;
        EXPECT_TRUE(ReadGeoTiff(std::span<const u8>(withKey(4099, 9001)), back, error)) << error.ToView(); // metres
        EXPECT_TRUE(ReadGeoTiff(std::span<const u8>(withKey(4096, 3855)), back, error)) << error.ToView(); // EGM2008
        EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(withKey(4099, 9002)), back, error));                  // feet
        EXPECT_NE(error.ToView().find("vertical unit 9002"), std::string_view::npos) << error.ToView();
        EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(withKey(4096, 6360)), back, error)); // NAVD88 in US feet
        EXPECT_NE(error.ToView().find("vertical CRS 6360"), std::string_view::npos) << error.ToView();
        EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(withKey(4096, 32767)), back, error)) << "user-defined, no unit";

        // The writer refuses what no reader would take back.
        GeoRaster bad = dem;
        bad.PixelLonDeg = std::numeric_limits<f64>::infinity();
        EXPECT_FALSE(WriteGeoTiff(TempFile("inf-pixel.tif"), bad, error));
        bad = dem;
        bad.OriginLatDeg = std::numeric_limits<f64>::quiet_NaN();
        EXPECT_FALSE(WriteGeoTiff(TempFile("nan-origin.tif"), bad, error));
    }

    TEST(ElevationImport, EdgeCasesOfTheMarkerTheBoxAndTheKeys)
    {
        FString error;
        // float32's largest value as the no-data marker survives a write / read.
        GeoRaster dem = MakeSyntheticDem(8, 8);
        dem.NoData = std::numeric_limits<f32>::max();
        const std::filesystem::path file = TempFile("max-nodata.tif");
        ASSERT_TRUE(WriteGeoTiff(file, dem, error)) << error.ToView();
        GeoRaster back;
        ASSERT_TRUE(ReadGeoTiff(file, back, error)) << error.ToView();
        ASSERT_TRUE(back.NoData.has_value());
        EXPECT_FLOAT_EQ(*back.NoData, std::numeric_limits<f32>::max());

        // A float subnormal marker (2^-140) survives too.
        dem.NoData = std::ldexp(1.0f, -140);
        const std::filesystem::path subnormalFile = TempFile("subnormal-nodata.tif");
        ASSERT_TRUE(WriteGeoTiff(subnormalFile, dem, error)) << error.ToView();
        ASSERT_TRUE(ReadGeoTiff(subnormalFile, back, error)) << error.ToView();
        ASSERT_TRUE(back.NoData.has_value());
        EXPECT_TRUE(Math::BitwiseEqual(*back.NoData, std::ldexp(1.0f, -140)));

        // A -0.0 post under a marker of 0 is no-data.
        GeoRaster zeros = MakeSyntheticDem();
        zeros.NoData = 0.0f;
        zeros.Samples[static_cast<sizet>(180) * zeros.Width + 260] = -0.0f;
        ImportedElevation out;
        EXPECT_FALSE(ImportElevation(zeros, TenKilometreBox(), out, error));
        EXPECT_NE(error.ToView().find("no-data"), std::string_view::npos) << error.ToView();

        // A box spanning nearly 360 degrees is refused, not folded into a
        // small box around Greenwich.
        const ElevationImportSettings wide = ElevationImportSettings::FromLatLonBox(-0.01, -179.99, 0.01, 179.99, 8);
        EXPECT_TRUE(std::isnan(wide.ExtentEastMetres));
        EXPECT_FALSE(ImportElevation(MakeSyntheticDem(), wide, out, error));

        // A latitude past a pole does not exist: NaN extents, refused.
        EXPECT_TRUE(std::isnan(ElevationImportSettings::FromLatLonBox(85.0, 10.0, 95.0, 11.0, 8).ExtentNorthMetres));

        // A structural tag must be BYTE, SHORT or LONG: an SSHORT width is refused.
        {
            std::vector<u8> signedWidth = EncodeGlo30Style(MakeSyntheticDem(20, 20), true, 32, false);
            ASSERT_EQ(signedWidth[10] | (signedWidth[11] << 8), 256);
            signedWidth[12] = 8; // SSHORT
            EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(signedWidth), back, error));
            EXPECT_NE(error.ToView().find("tag 256"), std::string_view::npos) << error.ToView();
        }

        // A vertical mapping (tiepoint model Z = 100) is refused: the importer
        // would read stored values as metres. The tiepoint is the 15th entry.
        {
            std::vector<u8> vertical = EncodeGlo30Style(MakeSyntheticDem(20, 20), true, 32, false);
            const sizet tieEntry = 10 + 12 * 14;
            ASSERT_EQ(vertical[tieEntry] | (vertical[tieEntry + 1] << 8), 33922);
            const sizet tieAt = static_cast<sizet>(vertical[tieEntry + 8] | (vertical[tieEntry + 9] << 8) |
                                                   (vertical[tieEntry + 10] << 16) | (vertical[tieEntry + 11] << 24));
            const u64 hundred = std::bit_cast<u64>(100.0);
            for (int b = 0; b < 8; ++b)
                vertical[tieAt + 5 * 8 + b] = static_cast<u8>(hundred >> (8 * b)); // model Z
            EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(vertical), back, error));
            EXPECT_NE(error.ToView().find("vertical"), std::string_view::npos) << error.ToView();
        }

        // Tiles that decode far more than the image (a one-column image in
        // 512 x 16 tiles) are refused before any block is decoded, and a
        // caller's sample budget bounds a tile as well as the raster.
        {
            const GeoRaster column = MakeSyntheticDem(1, 2048); // 128 tiles decode 2^20 samples for 2048
            const std::vector<u8> padded = EncodeGlo30Style(column, true, 512, false, 2, 16);
            EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(padded), back, error));
            EXPECT_NE(error.ToView().find("decode"), std::string_view::npos) << error.ToView();
            // A 1 x 1 raster in a 256 x 256 tile: the raster fits any budget,
            // so only the tile check can refuse it, one sample short.
            const std::vector<u8> oneInATile = EncodeGlo30Style(MakeSyntheticDem(1, 1), true, 256, false);
            EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(oneInATile), back, error, 256 * 256 - 1));
            EXPECT_NE(error.ToView().find("tile"), std::string_view::npos) << error.ToView();
            EXPECT_TRUE(ReadGeoTiff(std::span<const u8>(oneInATile), back, error, 256 * 256)) << error.ToView();
        }

        // The RasterType key with a count of 2 is refused, not read.
        std::vector<u8> bytes = EncodeGlo30Style(MakeSyntheticDem(20, 20), true, 32, false);
        const u8 rasterType[] = { 0x01, 0x04, 0x00, 0x00, 0x01, 0x00, 0x02, 0x00 }; // 1025, inline, 1, Point
        auto at = std::search(bytes.begin(), bytes.end(), std::begin(rasterType), std::end(rasterType));
        ASSERT_NE(at, bytes.end());
        at[4] = 2;
        EXPECT_FALSE(ReadGeoTiff(std::span<const u8>(bytes), back, error));
        EXPECT_NE(error.ToView().find("one inline value"), std::string_view::npos) << error.ToView();
    }

    TEST(ElevationImport, ReaderRefusesADeflateBlockThatInflatesTooFar)
    {
        // A fuzz-corpus fixture: a strip whose DEFLATE stream inflates to 16
        // bytes more than its rows.
        const std::filesystem::path fixture = std::filesystem::path{ OLO_TEST_EDITOR_ROOT } / ".." / "OloEngine" / "tests" /
                                              "Fuzzing" / "corpus" / "geotiff" / "overlong_deflate_strip.tif";
        ASSERT_TRUE(std::filesystem::exists(fixture)) << fixture.generic_string();
        GeoRaster back;
        FString error;
        EXPECT_FALSE(ReadGeoTiff(fixture, back, error));
        EXPECT_NE(error.ToView().find("does not inflate to"), std::string_view::npos) << error.ToView();
    }

    TEST(ElevationImport, ReaderSurvivesCorruptedFiles)
    {
        // A deterministic slice of what FuzzGeoTiff does, run on every PR and
        // under the sanitizer jobs: flip a few bytes of a valid GLO-30-style
        // file, anywhere (header, IFD, offsets, compressed tiles). The reader
        // must refuse or accept; an accepted raster must be whole.
        const GeoRaster dem = MakeSyntheticDem(48, 40);
        u64 state = 0x2545F4914F6CDD1DULL;
        const auto next = [&state]()
        {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            return state;
        };
        u32 accepted = 0;
        for (const bool little : { true, false })
        {
            const std::vector<u8> valid = EncodeGlo30Style(dem, little, 16, false);
            for (int iteration = 0; iteration < 1500; ++iteration)
            {
                std::vector<u8> bytes = valid;
                const int flips = 1 + static_cast<int>(next() % 4);
                for (int f = 0; f < flips; ++f)
                {
                    // Half the flips land in the first 256 bytes, where the
                    // header and IFD live.
                    const sizet limit = (next() & 1) ? std::min<sizet>(256, bytes.size()) : bytes.size();
                    bytes[next() % limit] = static_cast<u8>(next());
                }
                if (next() % 8 == 0)
                    bytes.resize(next() % bytes.size());
                GeoRaster back;
                FString error;
                if (ReadGeoTiff(std::span<const u8>(bytes), back, error))
                {
                    ++accepted;
                    ASSERT_EQ(static_cast<sizet>(back.Samples.Num()), static_cast<sizet>(back.Width) * back.Height);
                }
                else
                {
                    EXPECT_FALSE(error.IsEmpty()) << "a refusal says why";
                }
            }
        }
        EXPECT_GT(accepted, 0u) << "some flips land in sample bytes and must still read";
    }

    namespace
    {
        // A 1 arc-second grid with no samples: CropWindowForBox reads only the grid.
        [[nodiscard]] GeoRaster ArcSecondGrid(f64 originLon, f64 originLat, u32 width, u32 height)
        {
            GeoRaster grid;
            grid.Width = width;
            grid.Height = height;
            grid.OriginLonDeg = originLon;
            grid.OriginLatDeg = originLat;
            grid.PixelLonDeg = 1.0 / 3600.0;
            grid.PixelLatDeg = 1.0 / 3600.0;
            return grid;
        }

        [[nodiscard]] ElevationImportSettings Box(f64 lat, f64 lon, f64 east, f64 north)
        {
            ElevationImportSettings s;
            s.CentreLatDeg = lat;
            s.CentreLonDeg = lon;
            s.ExtentEastMetres = east;
            s.ExtentNorthMetres = north;
            s.Resolution = 1025;
            return s;
        }
    } // namespace

    TEST(ElevationImport, CropWindowHoldsEveryPositionTheBoxSamples)
    {
        FString error;
        PostWindow w;
        // A 10025 m east extent once put no outline sample on the north edge's
        // centre, which sits at row 49.9999998 here; a 1025-node import samples it.
        const GeoRaster grid = ArcSecondGrid(12.6, 47.418861684943856, 1000, 1000);
        ASSERT_TRUE(CropWindowForBox(grid, Box(47.36, 12.6801, 10025.0, 10000.0), 0, w, error)) << error.ToView();
        EXPECT_LT(grid.RowOf(TangentPlaneToGeodetic(47.36, 12.6801, 0.0, 5000.0).x), 50.0);
        EXPECT_EQ(w.Row, 49u);

        // Against a dense outline at five latitudes, both hemispheres: the
        // window is the outline's floor / ceiling, no looser.
        for (const f64 lat : { -60.0, -10.0, 0.0, 47.36, 75.0 })
        {
            SCOPED_TRACE(lat);
            const GeoRaster g = ArcSecondGrid(11.8, lat + 0.4, 3000, 3000);
            ASSERT_TRUE(CropWindowForBox(g, Box(lat, 12.0, 10025.0, 9975.0), 0, w, error)) << error.ToView();
            f64 minRow = 1e9, maxRow = -1e9, minCol = 1e9, maxCol = -1e9;
            for (u32 k = 0; k <= 4000; ++k)
            {
                const f64 t = static_cast<f64>(k) / 4000.0 - 0.5;
                for (const glm::dvec2 p : { glm::dvec2{ t * 10025.0, 4987.5 }, glm::dvec2{ t * 10025.0, -4987.5 },
                                            glm::dvec2{ 5012.5, t * 9975.0 }, glm::dvec2{ -5012.5, t * 9975.0 } })
                {
                    const glm::dvec2 ll = TangentPlaneToGeodetic(lat, 12.0, p.x, p.y);
                    minRow = std::min(minRow, g.RowOf(ll.x));
                    maxRow = std::max(maxRow, g.RowOf(ll.x));
                    minCol = std::min(minCol, g.ColumnOf(ll.y));
                    maxCol = std::max(maxCol, g.ColumnOf(ll.y));
                }
            }
            EXPECT_EQ(w.Row, static_cast<u32>(std::floor(minRow)));
            EXPECT_EQ(w.Column, static_cast<u32>(std::floor(minCol)));
            EXPECT_EQ(w.Row + w.Rows - 1, static_cast<u32>(std::ceil(maxRow)));
            EXPECT_EQ(w.Column + w.Columns - 1, static_cast<u32>(std::ceil(maxCol)));
        }

        // Across the antimeridian, in the raster's own longitude domain.
        const GeoRaster seam = ArcSecondGrid(179.9, 47.5, 720, 1000); // 179.9 .. 180.1
        ASSERT_TRUE(CropWindowForBox(seam, Box(47.4, 180.0, 10000.0, 10000.0), 2, w, error)) << error.ToView();
        EXPECT_NEAR(w.Column + 0.5 * (w.Columns - 1), 360.0, 1.0);

        // A box (with its margin) past the raster, or an unusable box, is refused.
        EXPECT_FALSE(CropWindowForBox(grid, Box(47.36, 12.6801, 10025.0, 10000.0), 60, w, error));
        EXPECT_NE(error.ToView().find("outside"), std::string_view::npos) << error.ToView();
        EXPECT_FALSE(CropWindowForBox(grid, Box(47.36, 12.6801, -1.0, 10000.0), 0, w, error));
        EXPECT_FALSE(CropWindowForBox(grid, Box(47.36, 12.6801, 250000.0, 10000.0), 0, w, error)) << "past 200 km";
        EXPECT_FALSE(CropWindowForBox(grid, Box(89.5, 12.6801, 10000.0, 10000.0), 0, w, error)) << "near the pole";
    }

    // A lat/lon box's edges land on the meridians and parallels it names, as
    // the importer maps them; repeating an import with its own settings, and
    // normalising heights in place, both work.
    TEST(ElevationImport, LatLonBoxesReachTheirEdgesAndAliasedCallsWork)
    {
        for (const auto& [south, west, north, east] : { std::array<f64, 4>{ -0.5, -0.89, 0.5, 0.89 },
                                                        std::array<f64, 4>{ 47.31, 12.61, 47.41, 12.75 },
                                                        std::array<f64, 4>{ 69.9, 179.9, 70.1, -179.9 } })
        {
            SCOPED_TRACE(north);
            const ElevationImportSettings s = ElevationImportSettings::FromLatLonBox(south, west, north, east, 65);
            const auto lonAt = [&](f64 x)
            {
                const f64 lon = TangentPlaneToGeodetic(s.CentreLatDeg, s.CentreLonDeg, x, 0.0).y;
                return lon > 180.0 ? lon - 360.0 : lon;
            };
            EXPECT_NEAR(lonAt(0.5 * s.ExtentEastMetres), east, 1e-9);
            EXPECT_NEAR(lonAt(-0.5 * s.ExtentEastMetres), west, 1e-9);
            EXPECT_NEAR(TangentPlaneToGeodetic(s.CentreLatDeg, s.CentreLonDeg, 0.0, 0.5 * s.ExtentNorthMetres).x, north, 1e-9);
            EXPECT_NEAR(TangentPlaneToGeodetic(s.CentreLatDeg, s.CentreLonDeg, 0.0, -0.5 * s.ExtentNorthMetres).x, south, 1e-9);
        }

        const GeoRaster dem = MakeSyntheticDem();
        ImportedElevation out;
        FString error;
        ASSERT_TRUE(ImportElevation(dem, TenKilometreBox(65), out, error)) << error.ToView();
        const TArray<f32> first = out.HeightsMetres;
        ASSERT_TRUE(ImportElevation(dem, out.Settings, out, error)) << error.ToView();
        EXPECT_TRUE(out.HeightsMetres == first) << "the same settings import the same heights";

        // The near-pole box a doubling search once overshot past the pole.
        const ElevationImportSettings polar = ElevationImportSettings::FromLatLonBox(88.1037143863, 12.0, 89.8762807296, 12.5, 65);
        ASSERT_TRUE(std::isfinite(polar.ExtentNorthMetres));
        EXPECT_LE(polar.ExtentNorthMetres, 200000.0);
        EXPECT_NEAR(TangentPlaneToGeodetic(polar.CentreLatDeg, polar.CentreLonDeg, 0.0, 0.5 * polar.ExtentNorthMetres).x,
                    89.8762807296, 1e-9);

        TArray<f32> expected;
        ASSERT_TRUE(NormaliseElevation(out, 0.0f, 3000.0f, expected, error)) << error.ToView();
        ASSERT_TRUE(NormaliseElevation(out, 0.0f, 3000.0f, out.HeightsMetres, error)) << error.ToView();
        EXPECT_TRUE(out.HeightsMetres == expected) << "normalised in place";

        // The range comes from the samples, not stale extrema.
        ImportedElevation edited;
        edited.HeightsMetres = { 900.0f, 2000.0f };
        edited.MinMetres = 900.0f;
        edited.MaxMetres = 2300.0f; // stale
        TArray<f32> normalised;
        EXPECT_TRUE(NormaliseElevation(edited, 800.0f, 1400.0f, normalised, error)) << error.ToView();
        edited.HeightsMetres[1] = 2300.0f;
        EXPECT_FALSE(NormaliseElevation(edited, 800.0f, 1400.0f, normalised, error));
    }

    TEST(ElevationImport, CropRasterCopiesPostsAndMovesTheOrigin)
    {
        GeoRaster dem = MakeSyntheticDem(40, 30);
        dem.NoData = -32767.0f;
        GeoRaster crop;
        FString error;
        ASSERT_TRUE(CropRaster(dem, PostWindow{ 5, 7, 10, 12 }, crop, error)) << error.ToView();
        ASSERT_EQ(crop.Width, 12u);
        ASSERT_EQ(crop.Height, 10u);
        for (u32 r = 0; r < crop.Height; ++r)
        {
            for (u32 c = 0; c < crop.Width; ++c)
                EXPECT_EQ(std::bit_cast<u32>(crop.At(c, r)), std::bit_cast<u32>(dem.At(c + 7, r + 5)));
        }
        EXPECT_DOUBLE_EQ(crop.OriginLonDeg, dem.OriginLonDeg + 7 * dem.PixelLonDeg);
        EXPECT_DOUBLE_EQ(crop.OriginLatDeg, dem.OriginLatDeg - 5 * dem.PixelLatDeg);
        ASSERT_TRUE(crop.NoData.has_value());
        EXPECT_FLOAT_EQ(*crop.NoData, -32767.0f);
        EXPECT_FALSE(CropRaster(dem, PostWindow{ 25, 7, 10, 12 }, crop, error)) << "past the last row";
        EXPECT_FALSE(CropRaster(dem, PostWindow{ 0, 0, 0, 12 }, crop, error)) << "empty";
        GeoRaster gridOnly = dem;
        gridOnly.Samples = TArray<f32>{};
        EXPECT_FALSE(CropRaster(gridOnly, PostWindow{ 5, 7, 10, 12 }, crop, error)) << "a grid without samples";
    }
} // namespace OloEngine::Tests
