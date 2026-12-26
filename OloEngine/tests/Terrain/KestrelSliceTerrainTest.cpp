// OLO_TEST_LAYER: unit
#include "OloEnginePCH.h"
#include <gtest/gtest.h>

#include "../TestTempDir.h"

#include "OloEngine/Build/GameBuildPipeline.h"
#include "OloEngine/Containers/Array.h"
#include "OloEngine/Project/Project.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/Entity.h"
#include "OloEngine/Scene/Scene.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/TerrainGround.h"
#include "OloEngine/Terrain/Import/ElevationImport.h"
#include "OloEngine/Terrain/Import/GeoTiff.h"
#include "OloEngine/Terrain/TerrainData.h"
#include "TestPaths.h"

#include <nlohmann/json.hpp>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <numbers>
#include <regex>
#include <span>
#include <sstream>
#include <string>
#include <vector>

// =============================================================================
// KESTREL's vertical-slice mountain (issue #1732): the committed GLO-30 crop,
// the terrain height map the engine importer made from it, the start scene
// that places it at true scale, and the attribution the licence requires.
//
//   * the height map is reproducible: importing the committed crop with the
//     recipe's settings gives it back, to the 16-bit step;
//   * it is the source: at GLO-30 posts inside the box, at the summit and at
//     the valley floor, it holds the crop's heights within 1 m;
//   * the start scene places it 10 x 10 km, metre for metre, under the
//     strategy camera's terrain ray, and a packaged build ships it;
//   * the credits data carries the licence's notice and disclaimer verbatim.
//
// tools/kestrel-terrain/build_terrain.py --check fetches the SHA-256-pinned
// source tile and runs CropsTheSourceTile, which proves the committed crop is
// the engine's byte-exact crop of it; this file takes it from there.
// Classification: unit (CPU only; reads the committed project files).
// =============================================================================

namespace OloEngine::Tests
{
    namespace fs = std::filesystem;

    namespace
    {
        // Copernicus DEM GLO-30 licence, Article 6(b) and 6(c), quoted from
        // License-COPDEM-30.pdf (see docs/guides/real-terrain-import.md).
        constexpr std::string_view kModifiedDataNotice =
            "produced using Copernicus WorldDEM-30 \xC2\xA9 DLR e.V. 2010-2014 and \xC2\xA9 Airbus Defence and Space GmbH "
            "2014-2018 provided under COPERNICUS by the European Union and ESA; all rights reserved";
        constexpr std::string_view kLiabilityDisclaimer =
            "The organisations in charge of the Copernicus programme by law or by delegation do not incur any liability "
            "for any use of the Copernicus WorldDEM-30";

        [[nodiscard]] fs::path ProjectDir()
        {
            return fs::path{ OLO_TEST_EDITOR_ROOT } / "KestrelProject";
        }
        [[nodiscard]] fs::path TerrainDir()
        {
            return ProjectDir() / "Assets" / "Terrain" / "SliceValley";
        }

        struct Recipe
        {
            ElevationImportSettings Import;
            f32 BaseMetres = 0.0f;
            f32 HeightScaleMetres = 0.0f;
            f32 NorthOffsetDegrees = 0.0f;
            bool MirrorAzimuth = false;
            fs::path Crop;
            u32 MarginPosts = 0;
            u32 TileColumns = 0; // the source tile's grid, as the recipe records it
            u32 TileRows = 0;
            PostWindow Window; // as the recipe records it
            fs::path Heightmap;
            std::string HeightmapContentPath; // as a scene stores it
        };

        [[nodiscard]] Recipe LoadRecipe()
        {
            std::ifstream in(TerrainDir() / "SliceValley.terrain.json");
            EXPECT_TRUE(in.good()) << "recipe missing";
            const nlohmann::json j = nlohmann::json::parse(in);
            Recipe r;
            const auto& imp = j.at("Import");
            r.Import.CentreLatDeg = imp.at("CentreLatDeg").get<f64>();
            r.Import.CentreLonDeg = imp.at("CentreLonDeg").get<f64>();
            r.NorthOffsetDegrees = imp.at("NorthOffsetDegrees").get<f32>();
            r.MirrorAzimuth = imp.at("MirrorAzimuth").get<bool>();
            r.Import.ExtentEastMetres = imp.at("ExtentEastMetres").get<f64>();
            r.Import.ExtentNorthMetres = imp.at("ExtentNorthMetres").get<f64>();
            r.Import.Resolution = imp.at("Resolution").get<u32>();
            const std::string filter = imp.at("Filter").get<std::string>();
            EXPECT_TRUE(filter == "CatmullRom" || filter == "Bilinear") << filter;
            r.Import.Filter = filter == "Bilinear" ? ElevationResampleFilter::Bilinear : ElevationResampleFilter::CatmullRom;
            r.BaseMetres = j.at("Terrain").at("BaseElevationMetres").get<f32>();
            r.HeightScaleMetres = j.at("Terrain").at("HeightScaleMetres").get<f32>();
            const auto& gameplay = j.at("Crops").at("Gameplay");
            r.Crop = TerrainDir() / gameplay.at("File").get<std::string>();
            r.MarginPosts = gameplay.at("MarginPosts").get<u32>();
            r.TileColumns = j.at("Source").at("Columns").get<u32>();
            r.TileRows = j.at("Source").at("Rows").get<u32>();
            const auto& window = gameplay.at("Window");
            r.Window = PostWindow{ window.at("Row").get<u32>(), window.at("Column").get<u32>(), window.at("Rows").get<u32>(),
                                   window.at("Columns").get<u32>() };
            const std::string heightmap = j.at("Terrain").at("Heightmap").get<std::string>();
            r.Heightmap = TerrainDir() / heightmap;
            r.HeightmapContentPath = "Assets/Terrain/SliceValley/SliceValley.terrain.json";
            return r;
        }

        // The committed crop. An LFS pointer instead of the data says so.
        [[nodiscard]] bool LoadCrop(const Recipe& r, GeoRaster& out)
        {
            FString error;
            if (!ReadGeoTiff(r.Crop, out, error))
            {
                ADD_FAILURE() << error.ToView() << " (an unfetched Git LFS pointer reads as 'not a TIFF': git lfs pull)";
                return false;
            }
            return true;
        }

        // The committed height map, in metres.
        [[nodiscard]] bool LoadHeightmapMetres(const Recipe& r, TArray<f32>& metres, u32& resolution)
        {
            if (!TerrainData::DecodeHeightmapFile(r.Heightmap.string(), metres, resolution))
                return false;
            for (f32& h : metres)
                h = r.BaseMetres + h * r.HeightScaleMetres;
            return true;
        }

        // A lower bound on the crop posts inside the box less `insetMetres` on
        // each side: a span of L metres holds at least floor(L / spacing)
        // posts along an axis, one fewer allowing for the box's slight
        // rotation against the post grid, with the WGS 84 radii at the centre
        // for the spacing. A check that covers fewer has lost posts, whatever
        // the box (a 201 m box has 35 inside a 20 m inset; this asks for 24).
        [[nodiscard]] u32 MinPostsInside(const Recipe& r, const GeoRaster& crop, f64 insetMetres)
        {
            constexpr f64 a = 6378137.0;
            constexpr f64 f = 1.0 / 298.257223563;
            const f64 e2 = f * (2.0 - f);
            const f64 phi = r.Import.CentreLatDeg * std::numbers::pi / 180.0;
            const f64 w = std::sqrt(1.0 - e2 * std::sin(phi) * std::sin(phi));
            const f64 rad = std::numbers::pi / 180.0;
            const f64 northSpacing = crop.PixelLatDeg * rad * a * (1.0 - e2) / (w * w * w);
            const f64 eastSpacing = crop.PixelLonDeg * rad * (a / w) * std::cos(phi);
            const auto along = [](f64 span, f64 spacing)
            { return std::max(0.0, std::floor(std::max(0.0, span) / spacing) - 1.0); };
            const f64 posts = along(r.Import.ExtentEastMetres - 2.0 * insetMetres, eastSpacing) *
                              along(r.Import.ExtentNorthMetres - 2.0 * insetMetres, northSpacing);
            return static_cast<u32>(std::min(posts, 1.0e9));
        }

        // Catmull-Rom on the terrain's own node grid, written here rather than
        // borrowed from the importer: the post check must not share its code.
        [[nodiscard]] f64 SampleGrid(const TArray<f32>& h, u32 n, f64 fx, f64 fy)
        {
            const auto at = [&](i64 x, i64 y)
            {
                x = std::clamp<i64>(x, 0, n - 1);
                y = std::clamp<i64>(y, 0, n - 1);
                return static_cast<f64>(h[static_cast<sizet>(y) * n + static_cast<sizet>(x)]);
            };
            const auto cubic = [](f64 p0, f64 p1, f64 p2, f64 p3, f64 t)
            { return p1 + 0.5 * t * (p2 - p0 + t * (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3 + t * (3.0 * (p1 - p2) + p3 - p0))); };
            const i64 x0 = static_cast<i64>(std::floor(fx));
            const i64 y0 = static_cast<i64>(std::floor(fy));
            const f64 tx = fx - x0;
            const f64 ty = fy - y0;
            f64 rows[4];
            for (int k = 0; k < 4; ++k)
                rows[k] = cubic(at(x0 - 1, y0 - 1 + k), at(x0, y0 - 1 + k), at(x0 + 1, y0 - 1 + k), at(x0 + 2, y0 - 1 + k), tx);
            return cubic(rows[0], rows[1], rows[2], rows[3], ty);
        }

        // The start scene's terrain entity, as authored.
        [[nodiscard]] YAML::Node StartSceneTerrainEntity()
        {
            const YAML::Node root = YAML::LoadFile((ProjectDir() / "Assets" / "Scenes" / "KestrelStart.olo").string());
            YAML::Node found;
            bool any = false;
            for (const auto& entity : root["Entities"])
            {
                if (entity["TerrainComponent"])
                {
                    EXPECT_FALSE(any) << "the start scene has more than one terrain";
                    found.reset(entity);
                    any = true;
                }
            }
            EXPECT_TRUE(any) << "KestrelStart.olo has no terrain";
            return found;
        }
    } // namespace

    namespace
    {
        // A window as the recipe writes it, so a mismatch reads as the fix.
        [[nodiscard]] std::string Describe(const PostWindow& w)
        {
            return std::format("{{ \"Row\": {}, \"Column\": {}, \"Rows\": {}, \"Columns\": {} }}", w.Row, w.Column, w.Rows,
                               w.Columns);
        }
    } // namespace

    // The engine's crop window for the recipe's box is the window the recipe
    // records. Needs only the source tile's grid: its size is in the recipe
    // (CropsTheSourceTile checks it against the tile), and its origin comes
    // back from the committed crop, whose first post is the tile's (Row,
    // Column) post.
    TEST(KestrelSliceTerrain, TheRecipesCropWindowIsTheEnginesWindow)
    {
        const Recipe r = LoadRecipe();
        GeoRaster crop;
        ASSERT_TRUE(LoadCrop(r, crop));
        GeoRaster tileGrid; // the grid only: CropWindowForBox reads no samples
        tileGrid.Width = r.TileColumns;
        tileGrid.Height = r.TileRows;
        tileGrid.PixelLonDeg = crop.PixelLonDeg;
        tileGrid.PixelLatDeg = crop.PixelLatDeg;
        tileGrid.OriginLonDeg = crop.OriginLonDeg - static_cast<f64>(r.Window.Column) * crop.PixelLonDeg;
        tileGrid.OriginLatDeg = crop.OriginLatDeg + static_cast<f64>(r.Window.Row) * crop.PixelLatDeg;
        PostWindow window;
        FString error;
        ASSERT_TRUE(CropWindowForBox(tileGrid, r.Import, r.MarginPosts, window, error)) << error.ToView();
        EXPECT_EQ(Describe(window), Describe(r.Window));
        EXPECT_EQ(crop.Width, r.Window.Columns);
        EXPECT_EQ(crop.Height, r.Window.Rows);
    }

    // Crops the SHA-256-pinned source tile with the engine and writes the
    // committed crop (OLO_KESTREL_TERRAIN_CROP=write) or requires it to be
    // byte-identical (=check). Run by tools/kestrel-terrain/build_terrain.py,
    // which fetches the tile and verifies its hash; skipped otherwise.
    TEST(KestrelSliceTerrain, CropsTheSourceTile)
    {
        const char* source = std::getenv("OLO_KESTREL_TERRAIN_SOURCE");
        const char* modeText = std::getenv("OLO_KESTREL_TERRAIN_CROP");
        if (source == nullptr || modeText == nullptr)
            GTEST_SKIP() << "run tools/kestrel-terrain/build_terrain.py, which fetches the source tile, to crop it";
        const std::string_view mode = modeText;
        ASSERT_TRUE(mode == "write" || mode == "check") << "OLO_KESTREL_TERRAIN_CROP is '" << mode << "'";

        const Recipe r = LoadRecipe();
        GeoRaster tile;
        FString error;
        ASSERT_TRUE(ReadGeoTiff(fs::path(source), tile, error)) << error.ToView();
        EXPECT_EQ(tile.Width, r.TileColumns) << "the recipe's Source.Columns";
        EXPECT_EQ(tile.Height, r.TileRows) << "the recipe's Source.Rows";
        PostWindow window;
        ASSERT_TRUE(CropWindowForBox(tile, r.Import, r.MarginPosts, window, error)) << error.ToView();
        std::cout << "[ KESTREL ] crop window " << Describe(window) << "\n";
        // Before anything is written: a crop that disagrees with its recipe
        // must not replace the committed one.
        ASSERT_EQ(Describe(window), Describe(r.Window)) << "copy the crop window above into the recipe's Crop.Window";
        GeoRaster crop;
        ASSERT_TRUE(CropRaster(tile, window, crop, error)) << error.ToView();
        // The import must find every post it reads in the crop: a margin too
        // small for the filter's reach fails here, before a crop is written.
        ImportedElevation trial;
        ASSERT_TRUE(ImportElevation(crop, r.Import, trial, error))
            << error.ToView() << " (raise the recipe's Crop.MarginPosts)";

        const fs::path target = mode == "write" ? r.Crop : TempFile("SliceValley_GLO30_Crop.tif");
        ASSERT_TRUE(WriteGeoTiff(target, crop, error)) << error.ToView();
        if (mode == "check")
        {
            const auto bytes = [](const fs::path& path)
            {
                std::ifstream in(path, std::ios::binary);
                return std::vector<char>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            };
            const std::vector<char> committed = bytes(r.Crop);
            constexpr std::string_view lfsPointer = "version https://git-lfs";
            ASSERT_FALSE(committed.size() >= lfsPointer.size() &&
                         std::string_view(committed.data(), lfsPointer.size()) == lfsPointer)
                << r.Crop.filename().string() << " is an unfetched Git LFS pointer: git lfs pull";
            EXPECT_TRUE(bytes(target) == committed) << r.Crop.filename().string() << " is not the engine's crop of the "
                                                                                     "source tile";
        }
        else
        {
            std::cout << "[ KESTREL ] wrote " << r.Crop.generic_string() << " (" << crop.Width << " x " << crop.Height
                      << " posts)\n";
        }
    }

    // Regenerates the committed height map from the committed crop. Run by
    // tools/kestrel-terrain/build_terrain.py; skipped otherwise.
    TEST(KestrelSliceTerrain, ExportsTheHeightmapFromTheCommittedCrop)
    {
        const char* flag = std::getenv("OLO_KESTREL_TERRAIN_EXPORT");
        if (flag == nullptr || flag[0] != '1')
            GTEST_SKIP() << "set OLO_KESTREL_TERRAIN_EXPORT=1 (or run tools/kestrel-terrain/build_terrain.py) to "
                            "regenerate KestrelProject/Assets/Terrain/SliceValley/SliceValley_Height.png";

        const Recipe r = LoadRecipe();
        GeoRaster crop;
        ASSERT_TRUE(LoadCrop(r, crop));
        ImportedElevation imported;
        FString error;
        ASSERT_TRUE(ImportElevation(crop, r.Import, imported, error)) << error.ToView();
        // Printed before normalising: a new box's range is read here, then
        // set in the recipe's Terrain block (tools/kestrel-terrain/README.md).
        std::cout << "[ KESTREL ] imported " << imported.Resolution << "^2, " << imported.MinMetres << " .. "
                  << imported.MaxMetres << " m\n";
        TArray<f32> normalised;
        ASSERT_TRUE(NormaliseElevation(imported, r.BaseMetres, r.HeightScaleMetres, normalised, error)) << error.ToView();
        ASSERT_TRUE(WriteHeightmapPng16(r.Heightmap, imported.Resolution, normalised, error)) << error.ToView();
        std::cout << "[ KESTREL ] wrote " << r.Heightmap.generic_string() << "\n";
    }

    TEST(KestrelSliceTerrain, TheHorizonStandsWhereGlo30HasIt)
    {
        const char* westFile = std::getenv("OLO_KESTREL_TERRAIN_SOURCE");
        const char* eastFile = std::getenv("OLO_KESTREL_TERRAIN_EAST");
        const char* mode = std::getenv("OLO_KESTREL_TERRAIN_CROP");
        if (!westFile || !eastFile || !mode)
            GTEST_SKIP() << "run tools/kestrel-terrain/build_terrain.py with both verified GLO-30 sources";
        const Recipe r = LoadRecipe();
        std::ifstream in(TerrainDir() / "SliceValley.terrain.json");
        const auto horizon = nlohmann::json::parse(in).at("Crops").at("Horizon");
        const auto radius = horizon.at("RadiusTiles").get<i32>();
        const auto resolution = horizon.at("TileResolution").get<u32>();
        ASSERT_EQ(radius, 3);
        ASSERT_EQ(resolution, 257u);
        ASSERT_EQ(horizon.at("Directory").get<std::string>(), "Horizon");
        const auto folder = TerrainDir() / "Horizon";
        const u32 width = static_cast<u32>(radius * 2 + 1);
        auto settings = r.Import;
        settings.ApplyCurvature = horizon.at("ApplyCurvature").get<bool>();
        ASSERT_TRUE(settings.ApplyCurvature);
        settings.ExtentEastMetres *= width;
        settings.ExtentNorthMetres *= width;
        settings.Resolution = width * (resolution - 1) + 1;
        FString error;
        ImportedElevation field;
        {
            GeoRaster west, east, mosaic;
            ASSERT_TRUE(ReadGeoTiff(fs::path(westFile), west, error)) << error.ToView();
            ASSERT_TRUE(ReadGeoTiff(fs::path(eastFile), east, error)) << error.ToView();
            ASSERT_TRUE(MosaicEast(west, east, mosaic, error)) << error.ToView();
            ASSERT_TRUE(ImportElevation(mosaic, settings, field, error)) << error.ToView();
        }
        std::cout << "[ KESTREL ] curved horizon " << field.Resolution << "^2, " << field.MinMetres << " .. "
                  << field.MaxMetres << " m\n";
        // The tiles are the finer survey's (build_form.py), which has no forest on it.
        // Two independent sources, projected by two programs: a mountain in the wrong
        // place or upside down cannot agree like this.
        std::vector<f32> differences;
        for (i32 z = -radius; z <= radius; ++z)
            for (i32 x = -radius; x <= radius; ++x)
            {
                if (x == 0 && z == 0)
                    continue;
                ImportedElevation tile;
                ASSERT_TRUE(ExtractElevationTile(field, width, static_cast<u32>(x + radius), static_cast<u32>(z + radius),
                                                 tile, error))
                    << error.ToView();
                TArray<f32> heights;
                ASSERT_TRUE(NormaliseElevation(tile, r.BaseMetres - r.HeightScaleMetres, 4.0f * r.HeightScaleMetres,
                                               heights, error))
                    << error.ToView();
                const auto file = folder / std::format("tile_{}_{}.png", x, z);
                TArray<f32> decoded;
                u32 actual = 0;
                ASSERT_TRUE(TerrainData::DecodeHeightmapFile(file.string(), decoded, actual)) << file;
                ASSERT_EQ(actual, resolution);
                for (i32 i = 0; i < heights.Num(); ++i)
                    differences.push_back(std::abs(decoded[i] - heights[i]) * 4.0f * r.HeightScaleMetres);
            }
        std::ranges::sort(differences);
        const f32 middle = differences[differences.size() / 2];
        const f32 most = differences[differences.size() * 99 / 100];
        std::cout << "[ KESTREL ] horizon against GLO-30: median " << middle << " m, 99th percentile " << most << " m\n";
        EXPECT_LT(middle, 12.0f);
        EXPECT_LT(most, 60.0f);
    }

    TEST(KestrelSliceTerrain, CommittedHeightmapIsTheImportOfTheCommittedCrop)
    {
        const Recipe r = LoadRecipe();
        GeoRaster crop;
        ASSERT_TRUE(LoadCrop(r, crop));
        ImportedElevation imported;
        FString error;
        ASSERT_TRUE(ImportElevation(crop, r.Import, imported, error)) << error.ToView();
        TArray<f32> normalised;
        ASSERT_TRUE(NormaliseElevation(imported, r.BaseMetres, r.HeightScaleMetres, normalised, error)) << error.ToView();

        TArray<f32> committed;
        u32 resolution = 0;
        ASSERT_TRUE(TerrainData::DecodeHeightmapFile(r.Heightmap.string(), committed, resolution));
        ASSERT_EQ(resolution, r.Import.Resolution);
        ASSERT_EQ(committed.Num(), normalised.Num());
        // One 16-bit step: a compiler's last-bit difference may round one
        // sample the other way, and nothing more.
        u32 off = 0;
        for (sizet k = 0; k < static_cast<sizet>(committed.Num()); ++k)
        {
            if (std::abs(committed[k] - normalised[k]) > 1.0f / 65535.0f + 1.0e-7f)
                ++off;
        }
        EXPECT_EQ(off, 0u) << "the committed height map is not what the importer makes of the committed crop: rerun "
                              "tools/kestrel-terrain/build_terrain.py";
    }

    TEST(KestrelSliceTerrain, SummitAndValleyMatchTheSourceCropWithinOneMetre)
    {
        const Recipe r = LoadRecipe();
        GeoRaster crop;
        ASSERT_TRUE(LoadCrop(r, crop));
        TArray<f32> metres;
        u32 n = 0;
        ASSERT_TRUE(LoadHeightmapMetres(r, metres, n));
        const f64 ex = r.Import.ExtentEastMetres;
        const f64 ez = r.Import.ExtentNorthMetres;

        // Every GLO-30 post inside the box (two terrain nodes in from its
        // edge, where the check's own interpolation has full support).
        const f64 inset = 2.0 * std::max(ex, ez) / (n - 1);
        f64 worst = 0.0;
        u32 checked = 0;
        u32 summitCol = 0, summitRow = 0, valleyCol = 0, valleyRow = 0;
        f32 summit = -1.0e9f, valley = 1.0e9f;
        for (u32 row = 0; row < crop.Height; ++row)
        {
            for (u32 col = 0; col < crop.Width; ++col)
            {
                const f64 lat = crop.OriginLatDeg - row * crop.PixelLatDeg;
                const f64 lon = crop.OriginLonDeg + col * crop.PixelLonDeg;
                const glm::dvec2 en = GeodeticToTangentPlane(r.Import.CentreLatDeg, r.Import.CentreLonDeg, lat, lon);
                if (std::abs(en.x) > 0.5 * ex - inset || std::abs(en.y) > 0.5 * ez - inset)
                    continue;
                const f32 post = crop.At(col, row);
                if (post > summit)
                {
                    summit = post;
                    summitCol = col;
                    summitRow = row;
                }
                if (post < valley)
                {
                    valley = post;
                    valleyCol = col;
                    valleyRow = row;
                }
                const f64 fx = (en.x / ex + 0.5) * (n - 1);
                const f64 fy = (0.5 - en.y / ez) * (n - 1);
                const f64 terrain = SampleGrid(metres, n, fx, fy);
                worst = std::max(worst, std::abs(terrain - post));
                ++checked;
                if (std::abs(terrain - post) > 1.0)
                    ADD_FAILURE() << "post (" << col << ", " << row << ") at " << lat << " N, " << lon << " E: source "
                                  << post << " m, terrain " << terrain << " m";
            }
        }
        ASSERT_GT(checked, 0u) << "the box is too small for this check (tools/kestrel-terrain/README.md)";
        ASSERT_GE(checked, MinPostsInside(r, crop, inset)) << "the check lost the box's posts";
        std::cout << "[ KESTREL ] " << checked << " posts, worst |terrain - source| = " << worst << " m; summit "
                  << summit << " m, valley " << valley << " m\n";

        // The summit and the valley floor by name, as the acceptance asks.
        for (const auto& [col, row, what] : { std::tuple{ summitCol, summitRow, "summit" }, std::tuple{ valleyCol, valleyRow, "valley" } })
        {
            const glm::dvec2 en = GeodeticToTangentPlane(r.Import.CentreLatDeg, r.Import.CentreLonDeg,
                                                         crop.OriginLatDeg - row * crop.PixelLatDeg,
                                                         crop.OriginLonDeg + col * crop.PixelLonDeg);
            const f64 terrain = SampleGrid(metres, n, (en.x / ex + 0.5) * (n - 1), (0.5 - en.y / ez) * (n - 1));
            EXPECT_NEAR(terrain, crop.At(col, row), 1.0) << what;
        }
        // And the terrain's own extremes are the source's, not an overshoot.
        const auto [lo, hi] = std::minmax_element(metres.begin(), metres.end());
        EXPECT_NEAR(*hi, summit, 1.0) << "the terrain's highest node";
        EXPECT_LT(*lo, valley + 1.0f) << "the terrain's lowest node";
    }

    TEST(KestrelSliceTerrain, TheRuntimeSurfaceHoldsTheSummitAndValleyWithinOneMetre)
    {
        // The check above holds the IMPORT to the source (the amendment's
        // "import correctness"), on the interpolating surface the importer
        // defines. The game's height queries sample the 9.8 m grid
        // bilinearly instead (TerrainData::SampleHeight; Jolt's collision
        // field triangulates the same samples and is not measured here), and
        // between nodes that surface cuts the corners of a sharp ridge. So this samples it with the runtime's own function:
        // the summit and the valley floor within 1 m, every post within
        // 2.5 m, and fewer than 0.2 % of posts past 1 m (measured 2026-12-05:
        // worst 1.98 m, 176 of 153 425 posts, all on ridges and gullies
        // narrower than two grid cells).
        const Recipe r = LoadRecipe();
        GeoRaster crop;
        ASSERT_TRUE(LoadCrop(r, crop));
        TArray<f32> normalised;
        u32 n = 0;
        ASSERT_TRUE(TerrainData::DecodeHeightmapFile(r.Heightmap.string(), normalised, n));
        const f64 ex = r.Import.ExtentEastMetres;
        const f64 ez = r.Import.ExtentNorthMetres;
        const auto runtimeHeight = [&](f64 east, f64 north)
        {
            const f32 nx = static_cast<f32>(east / ex + 0.5);
            const f32 nz = static_cast<f32>(0.5 - north / ez);
            return static_cast<f64>(r.BaseMetres) + static_cast<f64>(r.HeightScaleMetres) *
                                                        TerrainData::SampleHeight(normalised, n, nx, nz);
        };

        f64 worst = 0.0;
        u32 checked = 0;
        u32 overOneMetre = 0;
        f32 summit = -1.0e9f, valley = 1.0e9f;
        f64 summitRuntime = 0.0, valleyRuntime = 0.0;
        for (u32 row = 0; row < crop.Height; ++row)
        {
            for (u32 col = 0; col < crop.Width; ++col)
            {
                const glm::dvec2 en = GeodeticToTangentPlane(r.Import.CentreLatDeg, r.Import.CentreLonDeg,
                                                             crop.OriginLatDeg - row * crop.PixelLatDeg,
                                                             crop.OriginLonDeg + col * crop.PixelLonDeg);
                if (std::abs(en.x) > 0.5 * ex - 20.0 || std::abs(en.y) > 0.5 * ez - 20.0)
                    continue;
                const f32 post = crop.At(col, row);
                const f64 terrain = runtimeHeight(en.x, en.y);
                const f64 error = std::abs(terrain - post);
                worst = std::max(worst, error);
                overOneMetre += error > 1.0 ? 1u : 0u;
                ++checked;
                if (post > summit)
                {
                    summit = post;
                    summitRuntime = terrain;
                }
                if (post < valley)
                {
                    valley = post;
                    valleyRuntime = terrain;
                }
            }
        }
        ASSERT_GT(checked, 0u) << "the box is too small for this check (tools/kestrel-terrain/README.md)";
        ASSERT_GE(checked, MinPostsInside(r, crop, 20.0)) << "the check lost the box's posts";
        std::cout << "[ KESTREL ] runtime surface: " << checked << " posts, worst " << worst << " m, " << overOneMetre
                  << " past 1 m; summit " << summitRuntime << " vs " << summit << ", valley " << valleyRuntime << " vs "
                  << valley << '\n';
        EXPECT_NEAR(summitRuntime, summit, 1.0) << "the summit, as the game samples it";
        EXPECT_NEAR(valleyRuntime, valley, 1.0) << "the valley floor, as the game samples it";
        EXPECT_LT(worst, 2.5);
        EXPECT_LT(static_cast<f64>(overOneMetre), 0.002 * checked);
    }

    TEST(KestrelSliceTerrain, StartScenePlacesTheValleyAtTrueScale)
    {
        const Recipe r = LoadRecipe();
        const YAML::Node entity = StartSceneTerrainEntity();
        ASSERT_TRUE(entity.IsMap()) << "KestrelStart.olo has no terrain";
        const YAML::Node terrain = entity["TerrainComponent"];
        EXPECT_EQ(terrain["HeightmapPath"].as<std::string>(""), r.HeightmapContentPath);
        EXPECT_FALSE(terrain["ProceduralEnabled"].as<bool>(false)) << "a procedural recipe would be ignored, and misleading";
        EXPECT_NEAR(terrain["WorldSizeX"].as<f64>(0.0), r.Import.ExtentEastMetres, 1.0e-3);
        EXPECT_NEAR(terrain["WorldSizeZ"].as<f64>(0.0), r.Import.ExtentNorthMetres, 1.0e-3);
        EXPECT_NEAR(terrain["HeightScale"].as<f32>(0.0f), r.HeightScaleMetres, 1.0e-3f);
        EXPECT_TRUE(terrain["CollisionEnabled"].as<bool>(true));
        const YAML::Node geo = entity["KestrelGeoReferenceComponent"];
        ASSERT_TRUE(geo.IsMap());
        EXPECT_DOUBLE_EQ(geo["LatitudeDegrees"].as<f64>(), r.Import.CentreLatDeg);
        EXPECT_DOUBLE_EQ(geo["LongitudeDegrees"].as<f64>(), r.Import.CentreLonDeg);
        EXPECT_FLOAT_EQ(geo["BaseElevationMetres"].as<f32>(), r.BaseMetres);
        EXPECT_FLOAT_EQ(geo["NorthOffsetDegrees"].as<f32>(), r.NorthOffsetDegrees);
        EXPECT_EQ(geo["MirrorAzimuth"].as<bool>(), r.MirrorAzimuth);

        // Centred on the origin with world Y = 0 at the recipe's base
        // elevation, so a sample's elevation is Y + BaseElevationMetres.
        const auto t = entity["TransformComponent"]["Translation"].as<std::vector<f64>>();
        ASSERT_EQ(t.size(), 3u);
        EXPECT_NEAR(t[0], -0.5 * r.Import.ExtentEastMetres, 1.0e-3);
        EXPECT_NEAR(t[1], 0.0, 1.0e-3);
        EXPECT_NEAR(t[2], -0.5 * r.Import.ExtentNorthMetres, 1.0e-3);
        const auto scale = entity["TransformComponent"]["Scale"].as<std::vector<f64>>();
        ASSERT_EQ(scale.size(), 3u);
        for (const f64 axis : scale)
            EXPECT_DOUBLE_EQ(axis, 1.0) << "a scaled entity is not true scale";

        // StrategyBuildMode finds the terrain by name and casts its terrain
        // rays down from GroundTop: the whole relief must sit under it.
        const std::string tag = entity["TagComponent"]["Tag"].as<std::string>("");
        std::ifstream cs(ProjectDir() / "Assets" / "Scripts" / "Source" / "StrategyBuildMode.cs");
        std::stringstream text;
        text << cs.rdbuf();
        const std::string source = text.str();
        EXPECT_NE(source.find("FindEntityByName(\"" + tag + "\")"), std::string::npos)
            << "StrategyBuildMode no longer finds the terrain entity '" << tag << "'";
        std::smatch m;
        ASSERT_TRUE(std::regex_search(source, m, std::regex(R"(GroundTop\s*=\s*([0-9.]+))")));
        EXPECT_LT(r.HeightScaleMetres, std::stof(m[1].str())) << "the summit would be above the strategy camera's terrain ray";
    }

    // The form's rock, scree and open ground go to layers by name (#2173). A renamed
    // layer is only an error in the log, and the mountain silently looks as before.
    TEST(KestrelSliceTerrain, EverySceneOnTheValleyHasTheLayersItsFormNames)
    {
        const auto recipe = TerrainRecipe::Read(TerrainDir() / "SliceValley.terrain.json");
        ASSERT_TRUE(recipe && recipe->Form && recipe->Form->Ground);
        u32 valleys = 0;
        for (const char* folder : { "Assets/Scenes", "Benchmarks" })
        {
            for (const auto& file : fs::directory_iterator(ProjectDir() / folder))
            {
                if (file.path().extension() != ".olo")
                    continue;
                for (const auto& entity : YAML::LoadFile(file.path().string())["Entities"])
                {
                    const YAML::Node terrain = entity["TerrainComponent"];
                    if (!terrain || !terrain["HeightmapPath"].as<std::string>("").ends_with("SliceValley.terrain.json"))
                        continue;
                    ++valleys;
                    std::vector<std::string> layers;
                    for (const auto& layer : terrain["Layers"])
                        layers.push_back(layer["Name"].as<std::string>());
                    for (const std::string& name : { recipe->Form->RockLayer, recipe->Form->ScreeLayer, recipe->Form->Ground->TurfLayer })
                        EXPECT_EQ(std::ranges::count(layers, name), 1) << file.path() << " has no ground layer named '" << name << "'";
                }
            }
        }
        EXPECT_GE(valleys, 4u) << "the start, the stress and the two benchmark scenes";
    }

    TEST(KestrelSliceTerrain, StartSceneTerrainRoundTripsAndDecodesHeadless)
    {
        const Recipe r = LoadRecipe();
        YAML::Node only;
        only["Scene"] = "KestrelTerrainOnly";
        only["Version"] = SceneSerializer::CurrentVersion;
        only["Entities"].push_back(StartSceneTerrainEntity());
        YAML::Emitter emitter;
        emitter << only;

        auto first = Scene::Create();
        ASSERT_TRUE(SceneSerializer(first).DeserializeFromYAML(emitter.c_str()));
        auto view = first->GetAllEntitiesWith<TerrainComponent>();
        ASSERT_EQ(view.size(), 1u);
        Entity authored{ *view.begin(), first.get() };
        const TerrainComponent& a = authored.GetComponent<TerrainComponent>();

        auto second = Scene::Create();
        ASSERT_TRUE(SceneSerializer(second).DeserializeFromYAML(SceneSerializer(first).SerializeToYAML()));
        auto view2 = second->GetAllEntitiesWith<TerrainComponent>();
        ASSERT_EQ(view2.size(), 1u);
        Entity reloaded{ *view2.begin(), second.get() };
        const TerrainComponent& b = reloaded.GetComponent<TerrainComponent>();
        EXPECT_TRUE(a == b) << "the terrain changed on save / reload";
        ASSERT_TRUE(authored.HasComponent<FoliageComponent>());
        ASSERT_TRUE(reloaded.HasComponent<FoliageComponent>());
        const auto& forest = authored.GetComponent<FoliageComponent>();
        EXPECT_TRUE(forest == reloaded.GetComponent<FoliageComponent>());
        auto benchmark = Scene::Create();
        ASSERT_TRUE(SceneSerializer(benchmark).Deserialize(ProjectDir() / "Benchmarks" / "Forest.olo"));
        auto plants = benchmark->GetAllEntitiesWith<FoliageComponent>();
        ASSERT_EQ(plants.size(), 1u);
        Entity fixture{ *plants.begin(), benchmark.get() };
        auto copy = fixture.GetComponent<FoliageComponent>();
        for (auto& layer : copy.m_Layers)
        {
            for (auto* path : { &layer.MeshPath, &layer.NormalMapPath, &layer.ThicknessMapPath })
            {
                const std::filesystem::path file(path->ToStdString());
                ASSERT_EQ(*file.begin(), "KestrelProject");
                *path = file.lexically_relative("KestrelProject").generic_string();
            }
        }
        // The benchmark measures the trees, not the rock; the ground cover grows only around a camera on foot.
        FoliageComponent trees = forest;
        EXPECT_GT(trees.m_Layers.RemoveAll([](const FoliageLayer& layer)
                                           { return layer.CoverRadius > 0.0f; }),
                  0)
            << "the start valley has lost its ground cover";
        EXPECT_GT(trees.m_Layers.RemoveAll([](const FoliageLayer& layer)
                                           { return !layer.FollowsForest; }),
                  0)
            << "the start valley has lost its rock";
        ASSERT_GT(trees.m_Layers.Num(), 0);
        EXPECT_TRUE(trees == copy) << "the benchmark no longer represents the start scene";
        EXPECT_EQ(b.m_HeightmapPath, r.HeightmapContentPath);
        EXPECT_FLOAT_EQ(reloaded.GetComponent<TransformComponent>().Translation.x, static_cast<f32>(-0.5 * r.Import.ExtentEastMetres));

        // The path the physics height field and the navmesh read (#1559),
        // resolved against the KESTREL project. Mounted, not opened:
        // Kestrel.oloproj names the native game module, which this binary is
        // not linked with, so Project::Load refuses it (#1731); resolving
        // "Assets/..." needs only the project directory and asset folder.
        ProjectConfig kestrel;
        kestrel.Name = "KESTREL terrain";
        kestrel.AssetDirectory = "Assets";
        ASSERT_TRUE(Project::NewInMemory(ProjectDir(), kestrel));
        TArray<f32> scratch;
        std::span<const f32> heights;
        u32 resolution = 0;
        ASSERT_TRUE(Scene::CpuTerrainHeights(b, scratch, heights, resolution));
        EXPECT_EQ(resolution, r.Import.Resolution);
        ASSERT_EQ(heights.size(), static_cast<sizet>(resolution) * resolution);
    }

    TEST(KestrelSliceTerrain, HeadlessGradeIsAtomicAndReachesFutureBorderTiles)
    {
        auto scene = Scene::Create();
        auto entity = scene->CreateEntity("Massif");
        auto& terrain = entity.AddComponent<TerrainComponent>();
        terrain.m_HeightmapPath = (TerrainDir() / "SliceValley.terrain.json").string();
        terrain.m_WorldSizeX = terrain.m_WorldSizeZ = 10000.0f;
        terrain.m_HeightScale = 1500.0f;
        const std::array<f32, 2> grade{ 0.75f, 0.6f };
        ASSERT_TRUE(scene->EditTerrainHeights(entity, 0, 0, 2, 1, grade));
        const auto data = terrain.m_TerrainData;
        ASSERT_TRUE(data && data->GetRecipe());
        ASSERT_EQ(data->GetResolution(), 1025u);
        EXPECT_FALSE(data->GetGPUHeightmap());
        const auto revision = data->GetHeightRevision();
        const std::array<f32, 2> invalid{ 0.1f, std::numeric_limits<f32>::quiet_NaN() };
        EXPECT_FALSE(scene->EditTerrainHeights(entity, 0, 0, 2, 1, invalid));
        EXPECT_FALSE(scene->EditTerrainHeights(entity, 1024, 0, 2, 1, grade));
        EXPECT_FALSE(scene->EditTerrainHeights(entity, 0, 0, 2, 2, grade));
        EXPECT_FALSE(scene->EditTerrainHeights(entity, 0, 0, ~0u, 1, grade));
        EXPECT_EQ(data->GetHeightRevision(), revision);
        const TerrainGroundSampler ground(*scene);
        EXPECT_FLOAT_EQ(ground.HeightAt(0, 0).value_or(-1), 1125.0f);
        EXPECT_GT(ground.SlopeDegreesAt(0, 0).value_or(0.0f), 0.0f);
        EXPECT_FALSE(ground.HeightAt(-1, -1));
        EXPECT_FALSE(ground.SlopeDegreesAt(-1, -1));

        for (const auto& [x, z] : { std::pair{ -1, 0 }, std::pair{ 0, -1 }, std::pair{ -1, -1 } })
        {
            TerrainTile tile;
            tile.GridX = x;
            tile.GridZ = z;
            ASSERT_TRUE(tile.LoadHorizon((data->GetRecipe()->HorizonDirectory / TerrainRecipe::TileName(x, z)).string(), data->GetRecipe()->TileResolution));
            ASSERT_TRUE(tile.MatchCentreBorder(*data));
            EXPECT_FALSE(tile.MatchCentreBorder(*data)) << "an unchanged edge must not trigger another upload";
            EXPECT_FLOAT_EQ(tile.GetTerrainData()->GetHeightAt(static_cast<f32>(-x), static_cast<f32>(-z)), grade[0]);
        }
    }

    TEST(KestrelSliceTerrain, AGradeBetweenCoarsePostsReachesEverySideOfTheHorizon)
    {
        auto data = TerrainData::LoadResident(TerrainDir() / "SliceValley.terrain.json");
        ASSERT_TRUE(data && data->GetRecipe());
        constexpr u32 post = 8; // midway between the first two coarse samples
        const u32 last = data->GetResolution() - 1;
        for (const auto& [x, z] : { std::pair{ -1, 0 }, std::pair{ 1, 0 }, std::pair{ 0, -1 }, std::pair{ 0, 1 } })
        {
            TerrainTile tile;
            tile.GridX = x;
            tile.GridZ = z;
            tile.HeightScale = 1500.0f;
            ASSERT_TRUE(tile.LoadHorizon((data->GetRecipe()->HorizonDirectory / TerrainRecipe::TileName(x, z)).string(), data->GetRecipe()->TileResolution));
            ASSERT_TRUE(tile.MatchCentreBorder(*data));
            const u32 col = x == 0 ? post : (x > 0 ? last : 0);
            const u32 row = z == 0 ? post : (z > 0 ? last : 0);
            const std::array<f32, 1> grade{ 1.0f };
            ASSERT_TRUE(data->ReplaceRegion(col, row, 1, 1, grade));
            ASSERT_TRUE(tile.MatchCentreBorder(*data));
            const auto edge = tile.CentreEdgeMetres();
            ASSERT_EQ(edge.size(), last + 1);
            EXPECT_FLOAT_EQ(edge[post], 1500.0f);
            for (u32 i = 0; i <= last; ++i)
            {
                const u32 sample = (z == 0 ? i : row) * (last + 1) + (x == 0 ? i : col);
                EXPECT_TRUE(Math::BitwiseEqual(edge[i], data->GetHeightData()[sample] * tile.HeightScale));
            }
            // TerrainHorizonMesh.TheRimCarriesEveryPostOfThePlayableSquare follows the edge into the mesh.
        }
    }

    TEST(KestrelSliceTerrain, AResidentRecipeNeedsNoHorizonAssets)
    {
        const auto file = TempFile("local.terrain.json");
        fs::copy_file(LoadRecipe().Heightmap, file.parent_path() / "centre.png", fs::copy_options::overwrite_existing);
        std::ofstream(file) << R"({"Terrain":{"Heightmap":"centre.png"}})";
        auto data = TerrainData::LoadResident(file);
        ASSERT_TRUE(data && data->GetRecipe());
        EXPECT_EQ(data->GetRecipe()->Radius, 0);
        EXPECT_TRUE(data->GetRecipe()->HorizonDirectory.empty());
        EXPECT_EQ(data->GetResolution(), 1025u);
        EXPECT_FALSE(data->GetGPUHeightmap());
    }

    TEST(KestrelSliceTerrain, RecipeRejectsMissingFieldsUnsafePathsAndOversizedHorizons)
    {
        const auto file = TempFile("malformed.terrain.json");
        std::ifstream input(TerrainDir() / "SliceValley.terrain.json");
        const auto valid = nlohmann::json::parse(input);
        const auto rejected = [&](const nlohmann::json& recipe)
        {
            std::ofstream(file) << recipe;
            return !TerrainRecipe::Read(file).has_value();
        };
        EXPECT_TRUE(rejected(nlohmann::json::object()));
        for (const char* path : { "../bad.png", "bad\\bad.png", "/bad.png", "C:bad.png", "recursive.terrain.json" })
        {
            auto recipe = valid;
            recipe["Terrain"]["Heightmap"] = path;
            EXPECT_TRUE(rejected(recipe)) << path;
        }
        for (const i32 radius : { -1, 0, 5, std::numeric_limits<i32>::max() })
        {
            auto recipe = valid;
            recipe["Crops"]["Horizon"]["RadiusTiles"] = radius;
            EXPECT_TRUE(rejected(recipe));
        }
        auto wrongShape = valid;
        wrongShape["Crops"]["Horizon"]["TileResolution"] = 64;
        EXPECT_TRUE(rejected(wrongShape));
        // A 257-post horizon and 1,025-post centre both land every
        // geometry control point on a source post. An even grid cannot.
        const auto image = file.parent_path() / "centre.png";
        const u32 n = 256;
        TArray<f32> heights;
        heights.Init(0.5f, n * n);
        FString error;
        ASSERT_TRUE(WriteHeightmapPng16(image, n, heights, error));
        auto uneven = valid;
        uneven["Terrain"]["Heightmap"] = "centre.png";
        std::ofstream(file) << uneven;
        EXPECT_FALSE(TerrainData::LoadResident(file));
        u32 resolution = 0;
        EXPECT_FALSE(TerrainData::DecodeHeightmapFile(file.string(), heights, resolution));
    }

    TEST(KestrelSliceTerrain, TheGameBuildShipsTheHeightmap)
    {
        const Recipe r = LoadRecipe();
        const fs::path scenePath = fs::path("Assets") / "Scenes" / "KestrelStart.olo";
        const fs::path stagingProject = TempDir("terrain-only-project");
        const fs::path package = TempDir("package");
        YAML::Node only;
        only["Entities"].push_back(StartSceneTerrainEntity());
        fs::create_directories((stagingProject / scenePath).parent_path());
        {
            std::ofstream out(stagingProject / scenePath);
            out << only;
            ASSERT_TRUE(out.good());
        }

        sizet copied = 0;
        std::vector<std::string> unresolved;
        std::string error;
        ASSERT_TRUE(StageSceneReferencedContent({ stagingProject / scenePath }, ProjectDir(), "Assets",
                                                fs::path{ OLO_TEST_EDITOR_ROOT }, package, copied, unresolved, error))
            << error;
        EXPECT_TRUE(unresolved.empty()) << (unresolved.empty() ? std::string{} : unresolved.front());

        TArray<f32> fromPackage;
        TArray<f32> fromProject;
        u32 packagedResolution = 0;
        u32 projectResolution = 0;
        ASSERT_TRUE(TerrainData::DecodeHeightmapFile((package / r.HeightmapContentPath).string(), fromPackage, packagedResolution))
            << "the packaged build lacks " << r.HeightmapContentPath;
        ASSERT_TRUE(TerrainData::DecodeHeightmapFile(r.Heightmap.string(), fromProject, projectResolution));
        ASSERT_EQ(packagedResolution, projectResolution);
        const auto packaged = TerrainRecipe::Read(package / r.HeightmapContentPath);
        ASSERT_TRUE(packaged);
        ASSERT_EQ(packaged->Radius, 3);
        ASSERT_TRUE(packaged->Forest);
        EXPECT_EQ(packaged->Forest->Seed, 1734u);
        EXPECT_TRUE(packaged->Forest->FollowsTerrain);
        EXPECT_NEAR(packaged->Forest->Weight({ 5000, 5000 }), 0.0f, 1e-6f);
        EXPECT_GT(packaged->Forest->CasterDistance, 0.0f);
        for (const auto& layer : only["Entities"][0]["FoliageComponent"]["Layers"])
            EXPECT_TRUE(fs::is_regular_file(package / layer["MeshPath"].as<std::string>()));
        for (i32 z = -3; z <= 3; ++z)
            for (i32 x = -3; x <= 3; ++x)
            {
                if (x == 0 && z == 0)
                    continue;
                const auto file = packaged->HorizonDirectory / TerrainRecipe::TileName(x, z);
                EXPECT_TRUE(fs::is_regular_file(file)) << file;
                const auto form = packaged->HorizonDirectory / TerrainRecipe::FormName(x, z);
                EXPECT_TRUE(!packaged->HorizonForm || fs::is_regular_file(form)) << form;
                const auto cover = packaged->HorizonDirectory / TerrainRecipe::CoverName(x, z);
                EXPECT_TRUE(fs::is_regular_file(cover)) << cover;
            }
        ASSERT_TRUE(packaged->Form && packaged->HorizonForm);
        EXPECT_TRUE(fs::is_regular_file(packaged->Form->Relief)) << packaged->Form->Relief;
        EXPECT_TRUE(fs::is_regular_file(packaged->Form->Shares)) << packaged->Form->Shares;
        ASSERT_TRUE(packaged->Form->Ground);
        for (const auto* file : { &packaged->Form->Ground->Cover, &packaged->Form->Ground->Fields, &packaged->Form->Ground->Slopes })
            EXPECT_TRUE(fs::is_regular_file(*file)) << *file;
        ASSERT_EQ(fromPackage.Num(), fromProject.Num());
        EXPECT_EQ(std::memcmp(fromPackage.GetData(), fromProject.GetData(), static_cast<sizet>(fromPackage.Num()) * sizeof(f32)), 0)
            << "the packaged height map is not the project's";

        // The licence's notice and disclaimer ship beside the data (Article
        // 6(b) and 6(c)), even before a credits screen shows them.
        const fs::path notice = package / "Assets" / "Terrain" / "SliceValley" / "NOTICE.txt";
        std::ifstream in(notice);
        std::stringstream text;
        text << in.rdbuf();
        EXPECT_NE(text.str().find(kModifiedDataNotice), std::string::npos) << notice.generic_string() << " was not staged";
        EXPECT_NE(text.str().find(kLiabilityDisclaimer), std::string::npos) << notice.generic_string();
    }

    TEST(KestrelSliceTerrain, EveryCreditedDataNoticeShipsWithThePackage)
    {
        const auto project = ProjectDir();
        const auto package = TempDir("kestrel-credit-notices");
        sizet copied = 0;
        std::string error;
        ASSERT_TRUE(StageProjectRuntimeAssets(project / "Assets", package / "Assets", copied, error)) << error;

        std::vector<fs::path> scenes;
        for (const auto& entry : fs::recursive_directory_iterator(project / "Assets" / "Scenes"))
        {
            if (entry.is_regular_file() && entry.path().extension() == ".olo")
                scenes.push_back(entry.path());
        }
        ASSERT_FALSE(scenes.empty());
        std::vector<std::string> unresolved;
        ASSERT_TRUE(StageSceneReferencedContent(scenes, project, "Assets", fs::path{ OLO_TEST_EDITOR_ROOT },
                                                package, copied, unresolved, error))
            << error;

        const YAML::Node credits = YAML::LoadFile((package / "Assets" / "Credits" / "Credits.yaml").string());
        sizet verified = 0;
        for (const auto& entry : credits["Attributions"])
        {
            if (!entry["Data"])
                continue;
            const auto relative = fs::path(entry["Data"].as<std::string>());
            SCOPED_TRACE(relative.generic_string());
            std::ifstream original(project / relative, std::ios::binary);
            std::ifstream staged(package / relative, std::ios::binary);
            ASSERT_TRUE(original);
            ASSERT_TRUE(staged);
            const std::string contents{ std::istreambuf_iterator<char>(original), {} };
            EXPECT_FALSE(contents.empty());
            EXPECT_EQ((std::string{ std::istreambuf_iterator<char>(staged), {} }), contents);
            ++verified;
        }
        EXPECT_GT(verified, 0u);
    }

    TEST(KestrelSliceTerrain, CreditsCarryTheLicenceNoticeVerbatim)
    {
        const YAML::Node credits = YAML::LoadFile((ProjectDir() / "Assets" / "Credits" / "Credits.yaml").string());
        bool found = false;
        for (const auto& entry : credits["Attributions"])
        {
            if (entry["Notice"].as<std::string>("") != kModifiedDataNotice)
                continue;
            found = true;
            EXPECT_EQ(entry["Disclaimer"].as<std::string>(""), kLiabilityDisclaimer);
            EXPECT_FALSE(entry["LicenceUrl"].as<std::string>("").empty());
        }
        EXPECT_TRUE(found) << "Credits.yaml lacks the GLO-30 Article 6(b) notice, word for word";

        // The same words in the engine guide and beside the data.
        for (const fs::path& doc : { fs::path{ OLO_TEST_EDITOR_ROOT } / ".." / "docs" / "guides" / "real-terrain-import.md",
                                     TerrainDir() / "NOTICE.txt" })
        {
            std::ifstream in(doc);
            std::stringstream text;
            text << in.rdbuf();
            EXPECT_NE(text.str().find(kModifiedDataNotice), std::string::npos) << doc.generic_string();
            EXPECT_NE(text.str().find(kLiabilityDisclaimer), std::string::npos) << doc.generic_string();
        }
    }
} // namespace OloEngine::Tests
