// OLO_TEST_LAYER: L1
//
// The terrain data overlay's CPU half (#1754): banding a scalar field into
// classes, painting a run's corridor into a class field, and baking the field
// into the image the decal projects. The rendered half is
// TerrainDataOverlayEvidenceTest.
#include "OloEnginePCH.h"

#include "OloEngine/Terrain/TerrainDataOverlay.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <set>
#include <string>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        TerrainOverlayLegend TwoClassLegend(TerrainOverlayPattern first, TerrainOverlayPattern second)
        {
            TerrainOverlayLegend legend;
            legend.Title = "Test";
            legend.Classes.Add({ "Gentle", glm::vec3(1.0f, 0.0f, 0.0f), first });
            legend.Classes.Add({ "Steep", glm::vec3(0.0f, 1.0f, 1.0f), second });
            return legend;
        }

        struct Texel
        {
            u8 R, G, B, A;
        };

        Texel At(const TerrainOverlayImage& image, u32 x, u32 y)
        {
            const auto i = static_cast<i32>((y * image.Width + x) * 4);
            return { image.Rgba[i], image.Rgba[i + 1], image.Rgba[i + 2], image.Rgba[i + 3] };
        }

        u8 Alpha(f32 opacity)
        {
            return static_cast<u8>(std::lround(opacity * 255.0f));
        }
    } // namespace

    TEST(TerrainDataOverlay, ScalarBandsAreUpperBoundInclusiveAndNonFiniteIsNoData)
    {
        const std::array<f32, 6> values{ 0.0f, 25.0f, 25.5f, 40.0f, 200.0f, std::numeric_limits<f32>::quiet_NaN() };
        const std::array<f32, 3> bounds{ 25.0f, 40.0f, 100.0f };
        const TerrainOverlayField field = ClassifyScalarField(3, 2, values, bounds);
        ASSERT_TRUE(field.IsValid());
        EXPECT_EQ(field.At(0, 0), 0);
        EXPECT_EQ(field.At(1, 0), 0) << "a value equal to a band's upper bound belongs to that band";
        EXPECT_EQ(field.At(2, 0), 1);
        EXPECT_EQ(field.At(0, 1), 1);
        EXPECT_EQ(field.At(1, 1), 3) << "above every bound is the last class";
        EXPECT_EQ(field.At(2, 1), kTerrainOverlayNoData);
    }

    TEST(TerrainDataOverlay, ScalarBandsRefuseBadBoundsAndSizes)
    {
        const std::array<f32, 4> values{ 1.0f, 2.0f, 3.0f, 4.0f };
        const std::array<f32, 2> descending{ 40.0f, 25.0f };
        const std::array<f32, 2> infinite{ 25.0f, std::numeric_limits<f32>::infinity() };
        const std::array<f32, 1> one{ 2.0f };
        EXPECT_FALSE(ClassifyScalarField(2, 2, values, descending).IsValid());
        EXPECT_FALSE(ClassifyScalarField(2, 2, values, infinite).IsValid());
        EXPECT_FALSE(ClassifyScalarField(3, 2, values, one).IsValid()) << "values must cover width x height";
        EXPECT_TRUE(ClassifyScalarField(2, 2, values, one).IsValid());
    }

    TEST(TerrainDataOverlay, ResamplingIsBilinearBetweenCellCentres)
    {
        // A 2 x 1 ramp 0 -> 10, resampled to 4 x 1: centres at source 0, 0.25, 0.75, 1 (clamped ends).
        const std::array<f32, 2> ramp{ 0.0f, 10.0f };
        const TArray<f32> wide = ResampleScalarField(ramp, 2, 1, 4, 1);
        ASSERT_EQ(wide.Num(), 4);
        EXPECT_FLOAT_EQ(wide[0], 0.0f);
        EXPECT_FLOAT_EQ(wide[1], 2.5f);
        EXPECT_FLOAT_EQ(wide[2], 7.5f);
        EXPECT_FLOAT_EQ(wide[3], 10.0f);
        // No data spreads to what is interpolated from it, so it is never banded as a value.
        const std::array<f32, 2> gap{ 1.0f, std::numeric_limits<f32>::quiet_NaN() };
        const TArray<f32> holes = ResampleScalarField(gap, 2, 1, 4, 1);
        EXPECT_FLOAT_EQ(holes[0], 1.0f);
        EXPECT_FALSE(std::isfinite(holes[1]));
        EXPECT_EQ(ResampleScalarField(ramp, 3, 1, 4, 1).Num(), 0) << "values must cover width x height";
    }

    TEST(TerrainDataOverlay, AStripPaintsCellsWithinItsTaperedWidth)
    {
        TerrainOverlayField field = TerrainOverlayField::Empty(20, 10);
        // From (2, 5) to (18, 5), one cell wide at the start and three at the end.
        PaintStrip(field, { 2.0f, 5.0f }, { 18.0f, 5.0f }, 1.0f, 3.0f, 7);
        EXPECT_EQ(field.At(2, 5), 7);
        EXPECT_EQ(field.At(10, 5), 7);
        EXPECT_EQ(field.At(2, 7), kTerrainOverlayNoData) << "two cells off the narrow end lies outside one cell's half width";
        EXPECT_EQ(field.At(17, 7), 7) << "two cells off the wide end lies inside three cells' half width";
        EXPECT_EQ(field.At(0, 5), kTerrainOverlayNoData) << "the strip stops a half width past its end";
        // A later strip paints over an earlier one; a strip off the field changes nothing.
        PaintStrip(field, { 10.0f, 0.0f }, { 10.0f, 10.0f }, 0.5f, 0.5f, 2);
        EXPECT_EQ(field.At(10, 5), 2);
        const TArray<u8> before = field.Classes;
        PaintStrip(field, { -50.0f, -50.0f }, { -40.0f, -40.0f }, 2.0f, 2.0f, 9);
        PaintStrip(field, { 1.0f, 1.0f }, { std::numeric_limits<f32>::quiet_NaN(), 1.0f }, 2.0f, 2.0f, 9);
        ASSERT_EQ(field.Classes.Num(), before.Num());
        for (i32 i = 0; i < before.Num(); ++i)
            EXPECT_EQ(field.Classes[i], before[i]) << "cell " << i;
    }

    TEST(TerrainDataOverlay, AStripKeepsItsWidthUnderANonUniformMetric)
    {
        // Cells 2 m wide along x and 1 m along z (a terrain scaled 2:1). A strip 4 m
        // wide (half width 2 m) must cover 2 cells across x and 4 cells across z.
        const glm::mat2 metres(glm::vec2(2.0f, 0.0f), glm::vec2(0.0f, 1.0f));
        TerrainOverlayField alongZ = TerrainOverlayField::Empty(40, 40);
        PaintStrip(alongZ, { 20.0f, 2.0f }, { 20.0f, 38.0f }, 2.0f, 2.0f, 1, metres);
        i32 across = 0;
        for (u32 x = 0; x < 40; ++x)
            across += alongZ.At(x, 20) == 1 ? 1 : 0;
        EXPECT_EQ(across, 2) << "a strip along z is 4 m = 2 cells of 2 m across";

        TerrainOverlayField alongX = TerrainOverlayField::Empty(40, 40);
        PaintStrip(alongX, { 2.0f, 20.0f }, { 38.0f, 20.0f }, 2.0f, 2.0f, 1, metres);
        across = 0;
        for (u32 z = 0; z < 40; ++z)
            across += alongX.At(20, z) == 1 ? 1 : 0;
        EXPECT_EQ(across, 4) << "a strip along x is 4 m = 4 cells of 1 m across";
    }

    TEST(TerrainDataOverlay, BakeColoursEachClassWithItsPatternAndOutlinesBoundaries)
    {
        // Left half class 0 (solid red), right half class 1 (cyan diagonal stripes).
        TerrainOverlayField field = TerrainOverlayField::Empty(4, 4);
        for (u32 y = 0; y < 4; ++y)
            for (u32 x = 0; x < 4; ++x)
                field.Classes[static_cast<i32>(y * 4 + x)] = x < 2 ? 0 : 1;
        TerrainOverlayBakeSettings settings;
        settings.Resolution = 64;
        settings.PatternPeriod = 8;
        settings.PatternWidth = 2;
        settings.OutlineWidth = 1;
        const TerrainOverlayImage image =
            BakeTerrainOverlay(field, TwoClassLegend(TerrainOverlayPattern::Solid, TerrainOverlayPattern::Diagonal), settings);
        ASSERT_EQ(image.Width, 64u);
        ASSERT_EQ(image.Rgba.Num(), 64 * 64 * 4);

        // Solid red: every interior texel is the class colour, sRGB-encoded (1.0 -> 255).
        std::set<u8> leftAlphas;
        for (u32 y = 4; y < 60; ++y)
        {
            for (u32 x = 4; x < 28; ++x)
            {
                const Texel t = At(image, x, y);
                EXPECT_EQ(t.R, 255);
                EXPECT_EQ(t.G, 0);
                leftAlphas.insert(t.A);
            }
        }
        EXPECT_EQ(leftAlphas, std::set<u8>{ Alpha(settings.Opacity) }) << "a solid class has no pattern marks";

        // Diagonal stripes on the right: marks where (x + y) % period < width, darker and more opaque.
        u32 marks = 0;
        for (u32 y = 4; y < 60; ++y)
        {
            for (u32 x = 36; x < 60; ++x)
            {
                const Texel t = At(image, x, y);
                const bool mark = (x + y) % settings.PatternPeriod < settings.PatternWidth;
                EXPECT_EQ(t.A, mark ? Alpha(settings.MarkOpacity) : Alpha(settings.Opacity)) << x << "," << y;
                EXPECT_EQ(t.B < 255, mark) << "a mark darkens the class colour at " << x << "," << y;
                marks += mark ? 1u : 0u;
            }
        }
        EXPECT_GT(marks, 0u);

        // The boundary between the classes (texels 31 | 32) is outlined on both sides.
        for (const u32 x : { 31u, 32u })
        {
            const Texel t = At(image, x, 20);
            EXPECT_EQ(t.A, Alpha(settings.OutlineOpacity)) << x;
            EXPECT_LT(t.R, 80) << x;
            EXPECT_LT(t.B, 80) << x;
        }
        // ... and so is the field's edge, where the terrain is uncovered beyond it.
        EXPECT_EQ(At(image, 0, 20).A, Alpha(settings.OutlineOpacity));
    }

    TEST(TerrainDataOverlay, NoDataAndUnknownClassesLeaveTheTerrainUncovered)
    {
        TerrainOverlayField field = TerrainOverlayField::Empty(2, 1);
        field.Classes[0] = 5; // the legend has two classes; cell 1 stays NoData
        TerrainOverlayBakeSettings settings;
        settings.Resolution = 16;
        const TerrainOverlayImage image =
            BakeTerrainOverlay(field, TwoClassLegend(TerrainOverlayPattern::Solid, TerrainOverlayPattern::Solid), settings);
        ASSERT_EQ(image.Width, 16u);
        for (i32 i = 3; i < image.Rgba.Num(); i += 4)
            EXPECT_EQ(image.Rgba[i], 0) << "texel " << i / 4;
    }

    TEST(TerrainDataOverlay, UncoveredTexelsCarryTheNearestClassColourAtZeroAlpha)
    {
        // One covered cell in a 4 x 1 field: every uncovered texel keeps alpha 0, but
        // takes that class's base colour (not the dark outline at its edge), so
        // filtering and mips never blend it with black.
        TerrainOverlayField field = TerrainOverlayField::Empty(4, 1);
        field.Classes[0] = 0;
        TerrainOverlayBakeSettings settings;
        settings.Resolution = 16;
        const TerrainOverlayImage image =
            BakeTerrainOverlay(field, TwoClassLegend(TerrainOverlayPattern::Solid, TerrainOverlayPattern::Solid), settings);
        const Texel uncovered = At(image, 15, 8);
        EXPECT_EQ(uncovered.A, 0);
        EXPECT_EQ(uncovered.R, 255) << "an uncovered texel carries the red class colour";
        EXPECT_EQ(uncovered.G, 0);
    }

    TEST(TerrainDataOverlay, RowZeroIsTheTerrainsLowZEdge)
    {
        // Row 0 of the field (z = 0) is class 0 (red), row 1 is class 1 (cyan):
        // the image's first rows are red, its last rows cyan.
        TerrainOverlayField field = TerrainOverlayField::Empty(1, 2);
        field.Classes[0] = 0;
        field.Classes[1] = 1;
        TerrainOverlayBakeSettings settings;
        settings.Resolution = 16;
        settings.OutlineWidth = 0;
        const TerrainOverlayImage image =
            BakeTerrainOverlay(field, TwoClassLegend(TerrainOverlayPattern::Solid, TerrainOverlayPattern::Solid), settings);
        EXPECT_EQ(At(image, 8, 2).R, 255);
        EXPECT_EQ(At(image, 8, 13).B, 255);
    }

    TEST(TerrainDataOverlay, EveryPatternHasItsOwnMarksAndName)
    {
        // Colour-independent cues: no two patterns mark the same texels, and each has a distinct name.
        TerrainOverlayField field = TerrainOverlayField::Empty(1, 1);
        field.Classes[0] = 0;
        TerrainOverlayBakeSettings settings;
        settings.Resolution = 24;
        settings.PatternPeriod = 6;
        settings.PatternWidth = 2;
        settings.OutlineWidth = 0;
        std::set<std::vector<u8>> masks;
        std::set<std::string> names;
        for (u32 p = 0; p < static_cast<u32>(TerrainOverlayPattern::Count); ++p)
        {
            TerrainOverlayLegend legend;
            legend.Classes.Add({ "Only", glm::vec3(0.5f), static_cast<TerrainOverlayPattern>(p) });
            const TerrainOverlayImage image = BakeTerrainOverlay(field, legend, settings);
            std::vector<u8> mask;
            for (i32 i = 3; i < image.Rgba.Num(); i += 4)
                mask.push_back(image.Rgba[i]);
            masks.insert(mask);
            names.insert(std::string(DescribePattern(static_cast<TerrainOverlayPattern>(p))));
        }
        EXPECT_EQ(masks.size(), static_cast<sizet>(TerrainOverlayPattern::Count));
        EXPECT_EQ(names.size(), static_cast<sizet>(TerrainOverlayPattern::Count));
    }

    TEST(TerrainDataOverlay, MarksOnADarkClassAreLighterSoThePatternStillShows)
    {
        TerrainOverlayField field = TerrainOverlayField::Empty(1, 1);
        field.Classes[0] = 0;
        TerrainOverlayLegend legend;
        legend.Classes.Add({ "Black", glm::vec3(0.05f), TerrainOverlayPattern::Horizontal });
        TerrainOverlayBakeSettings settings;
        settings.Resolution = 16;
        settings.PatternPeriod = 4;
        settings.PatternWidth = 1;
        settings.OutlineWidth = 0;
        const TerrainOverlayImage image = BakeTerrainOverlay(field, legend, settings);
        const Texel mark = At(image, 8, 8);  // y % 4 == 0: a mark
        const Texel plain = At(image, 8, 9); // between marks
        EXPECT_GT(mark.R, plain.R + 60) << "a mark on a near-black class must be clearly lighter";
    }

    TEST(TerrainDataOverlay, BakeRefusesAnInvalidFieldOrSettings)
    {
        const TerrainOverlayLegend legend = TwoClassLegend(TerrainOverlayPattern::Solid, TerrainOverlayPattern::Solid);
        EXPECT_EQ(BakeTerrainOverlay({}, legend).Width, 0u);
        const TerrainOverlayField field = TerrainOverlayField::Empty(2, 2);
        TerrainOverlayBakeSettings settings;
        settings.PatternWidth = settings.PatternPeriod;
        EXPECT_EQ(BakeTerrainOverlay(field, legend, settings).Width, 0u);
        settings = {};
        settings.Resolution = 0;
        EXPECT_EQ(BakeTerrainOverlay(field, legend, settings).Width, 0u);
        // Clamping keeps a NaN a NaN: a non-finite setting or colour is refused.
        settings = {};
        settings.Opacity = std::numeric_limits<f32>::quiet_NaN();
        EXPECT_EQ(BakeTerrainOverlay(field, legend, settings).Width, 0u);
        settings = {};
        TerrainOverlayLegend nan = legend;
        nan.Classes[0].Color.r = std::numeric_limits<f32>::infinity();
        EXPECT_EQ(BakeTerrainOverlay(field, nan, settings).Width, 0u);
    }

    // A count past the array's i32 index is refused, never wrapped.
    TEST(TerrainDataOverlay, FieldsTooLargeToIndexAreRefused)
    {
        EXPECT_FALSE(TerrainOverlayField::Empty(46341, 46341).IsValid());
        const std::array<f32, 1> one{ 1.0f };
        EXPECT_TRUE(ResampleScalarField(one, 1, 1, 65536, 65536).IsEmpty());
        EXPECT_EQ(ResampleScalarField(one, 1, 1, 4, 4).Num(), 16) << "a representable size still resamples";
    }

    // The outline is the same at any width: a field half one class, half another, with a
    // width wider than the field outlines every covered texel.
    TEST(TerrainDataOverlay, AWideOutlineCoversEveryTexelWithinItsWidth)
    {
        const TerrainOverlayLegend legend = TwoClassLegend(TerrainOverlayPattern::Solid, TerrainOverlayPattern::Solid);
        TerrainOverlayField field = TerrainOverlayField::Empty(2, 1);
        field.Classes[0] = 0;
        field.Classes[1] = 1;
        TerrainOverlayBakeSettings settings;
        settings.Resolution = 16;
        settings.OutlineWidth = 4;
        TerrainOverlayImage image = BakeTerrainOverlay(field, legend, settings);
        ASSERT_EQ(image.Width, 16u);
        const auto outlined = [&](u32 x, u32 y)
        { return image.Rgba[static_cast<i32>((y * 16 + x) * 4 + 3)] == static_cast<u8>(std::lround(settings.OutlineOpacity * 255.0f)); };
        // Row 8: x 4..7 are within 4 of the class change at x 8, x 0..3 within 4 of the edge.
        EXPECT_TRUE(outlined(7, 8) && outlined(4, 8) && outlined(0, 8));
        EXPECT_TRUE(outlined(8, 8) && outlined(11, 8)) << "both sides of the change";
        settings.OutlineWidth = 1024;
        image = BakeTerrainOverlay(field, legend, settings);
        ASSERT_EQ(image.Width, 16u);
        for (u32 x = 0; x < 16; ++x)
            EXPECT_TRUE(outlined(x, 8)) << "texel " << x << " lies within a width wider than the field";
    }

    // A game that draws a few runs on a mountain bakes and uploads the runs (#1861): the
    // crop's image is, texel for texel, the part of the whole field's image at its region,
    // in both of the default bake's styles, for a field of any shape and texels per cell.
    TEST(TerrainDataOverlay, ACropBakesTheWholeFieldsTexelsWhereTheFieldIsCovered)
    {
        const TerrainOverlayLegend legend = TwoClassLegend(TerrainOverlayPattern::CrossHatch, TerrainOverlayPattern::Diagonal);
        for (const glm::uvec2 cells : { glm::uvec2(256, 256), glm::uvec2(2400, 2400), glm::uvec2(1024, 256), glm::uvec2(250, 97), glm::uvec2(1733, 2560) })
        {
            SCOPED_TRACE(std::to_string(cells.x) + " x " + std::to_string(cells.y));
            const glm::vec2 unit = glm::vec2(cells) / 256.0f;
            const f32 width = std::min(unit.x, unit.y);
            TerrainOverlayField field = TerrainOverlayField::Empty(cells.x, cells.y);
            ASSERT_TRUE(PaintStrip(field, glm::vec2(90.0f, 60.0f) * unit, glm::vec2(130.0f, 95.0f) * unit, 5.0f * width, 3.0f * width, 0));
            ASSERT_TRUE(PaintStrip(field, glm::vec2(130.0f, 95.0f) * unit, glm::vec2(120.0f, 110.0f) * unit, 3.0f * width, 6.0f * width, 1));
            // A strip one cell high keeps the height the whole image gives it.
            for (u32 x = cells.x * 100 / 256; x < cells.x * 120 / 256; ++x)
                field.Classes[static_cast<i32>(cells.y * 50 / 256 * cells.x + x)] = 1;
            const TerrainOverlayImage whole = BakeTerrainOverlay(field, legend);
            const TerrainOverlayCrop crop = CropTerrainOverlay(field);
            const TerrainOverlayImage part = BakeTerrainOverlay(field, legend, crop.Settings);
            ASSERT_GT(part.Width, 0u);
            ASSERT_LT(part.Width * 2, whole.Width) << "a small picture for a small shape";
            const auto left = static_cast<u32>(std::lround(crop.Region.Min.x * static_cast<f32>(whole.Width)));
            const auto top = static_cast<u32>(std::lround(crop.Region.Min.y * static_cast<f32>(whole.Height)));
            EXPECT_EQ(static_cast<u32>(std::lround(crop.Region.Max.x * static_cast<f32>(whole.Width))), left + part.Width);
            EXPECT_EQ(static_cast<u32>(std::lround(crop.Region.Max.y * static_cast<f32>(whole.Height))), top + part.Height);
            u32 wrong = 0, covered = 0, coveredWhole = 0;
            for (u32 y = 0; y < part.Height; ++y)
            {
                for (u32 x = 0; x < part.Width; ++x)
                {
                    const Texel a = At(part, x, y), b = At(whole, left + x, top + y);
                    wrong += a.R != b.R || a.G != b.G || a.B != b.B || a.A != b.A ? 1u : 0u;
                    covered += a.A > 0 ? 1u : 0u;
                }
            }
            for (i32 i = 3; i < whole.Rgba.Num(); i += 4)
                coveredWhole += whole.Rgba[i] > 0 ? 1u : 0u;
            EXPECT_EQ(wrong, 0u);
            EXPECT_GT(covered, 0u);
            EXPECT_EQ(covered, coveredWhole) << "nothing the field covers is left outside the crop";
        }
    }

    TEST(TerrainDataOverlay, ACropKeepsAMostlyCoveredFieldAndShrinksAnEmptyOne)
    {
        TerrainOverlayField field = TerrainOverlayField::Empty(256, 256);
        const TerrainOverlayLegend legend = TwoClassLegend(TerrainOverlayPattern::Solid, TerrainOverlayPattern::Diagonal);
        const TerrainOverlayImage none = BakeTerrainOverlay(field, legend, CropTerrainOverlay(field).Settings);
        EXPECT_GT(none.Width, 0u);
        EXPECT_LE(none.Width, 64u) << "nothing to draw costs next to nothing";
        std::ranges::fill(field.Classes, u8{ 0 });
        const TerrainOverlayCrop whole = CropTerrainOverlay(field);
        EXPECT_FLOAT_EQ(whole.Region.Min.x, 0.0f);
        EXPECT_FLOAT_EQ(whole.Region.Min.y, 0.0f);
        EXPECT_FLOAT_EQ(whole.Region.Max.x, 1.0f);
        EXPECT_FLOAT_EQ(whole.Region.Max.y, 1.0f);
        EXPECT_EQ(BakeTerrainOverlay(field, legend, whole.Settings).Width, DefaultTerrainOverlayBakeSettings(field).Resolution);

        // A shape in the far corner stays inside the field.
        TerrainOverlayField corner = TerrainOverlayField::Empty(250, 250);
        corner.Classes.Last() = 1;
        const TerrainOverlayCrop end = CropTerrainOverlay(corner);
        const TerrainOverlayImage last = BakeTerrainOverlay(corner, legend, end.Settings);
        ASSERT_GT(last.Width, 0u);
        EXPECT_LT(last.Width, 256u);
        EXPECT_FLOAT_EQ(end.Region.Max.x, 1.0f);
        EXPECT_FLOAT_EQ(end.Region.Max.y, 1.0f);
        EXPECT_GT(At(last, last.Width - 1, last.Height - 1).A, 0);
        EXPECT_EQ(BakeTerrainOverlay({}, legend, CropTerrainOverlay({}).Settings).Width, 0u);

        // A window past the image's edge is refused, not read.
        TerrainOverlayBakeSettings outside = end.Settings;
        outside.WindowOrigin.x += 1;
        EXPECT_EQ(BakeTerrainOverlay(corner, legend, outside).Width, 0u);
        outside.WindowOrigin = glm::uvec2(std::numeric_limits<u32>::max());
        EXPECT_EQ(BakeTerrainOverlay(corner, legend, outside).Width, 0u);
    }
} // namespace OloEngine::Tests
