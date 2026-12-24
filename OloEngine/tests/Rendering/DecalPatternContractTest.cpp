// OLO_TEST_LAYER: L1
//
// The CPU mirror of OloEditor/assets/shaders/include/DecalPattern.glsl (#2207): the class patterns
// of a terrain data overlay, drawn in the pixels of the frame. These tests pin what a player can
// tell apart: every pattern has marks of its own, they are fine and evenly spaced at any distance
// (nothing here depends on the world), their share of the frame does not change with its height,
// and a mark never hides its class's colour. A counted text guard ties the mirror to the shader.

#include "OloEnginePCH.h"

#include "OloEngine/Terrain/TerrainDataOverlay.h"

#include <gtest/gtest.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace OloEngine::Tests
{
    namespace
    {
        namespace fs = std::filesystem;

        // ── The mirror (keep in step with DecalPattern.glsl) ──
        constexpr f32 kLeastPeriod = 5.0f, kLine = 0.18f, kDot = 0.32f, kStrength = 0.45f, kLightenBelow = 0.2f;

        glm::vec2 Pixel(glm::vec2 frameUV, glm::vec2 frameSize, f32 projectionYScale)
        {
            return glm::vec2(frameUV.x, projectionYScale < 0.0f ? frameUV.y : 1.0f - frameUV.y) * frameSize;
        }

        f32 Period(f32 period, f32 frameHeight)
        {
            return std::max(period * frameHeight / 1080.0f, kLeastPeriod);
        }

        f32 Offset(f32 at, f32 period)
        {
            return std::abs(at - period * std::floor(at / period + 0.5f));
        }

        f32 LineCoverage(f32 at, f32 period, f32 width)
        {
            return std::clamp(0.5f + width * 0.5f - Offset(at, period), 0.0f, 1.0f);
        }

        f32 Mark(TerrainOverlayPattern pattern, glm::vec2 pixel, f32 period)
        {
            const f32 width = std::max(period * kLine, 1.0f);
            const f32 diagonal = LineCoverage((pixel.x + pixel.y) * 0.70710678f, period, width);
            const f32 antiDiagonal = LineCoverage((pixel.x - pixel.y) * 0.70710678f, period, width);
            switch (pattern)
            {
                case TerrainOverlayPattern::Diagonal:
                    return diagonal;
                case TerrainOverlayPattern::AntiDiagonal:
                    return antiDiagonal;
                case TerrainOverlayPattern::CrossHatch:
                    return std::max(diagonal, antiDiagonal);
                case TerrainOverlayPattern::Dots:
                    return std::clamp(0.5f + std::max(period * kDot, 1.5f) * 0.5f - glm::length(glm::vec2(Offset(pixel.x, period), Offset(pixel.y, period))),
                                      0.0f, 1.0f);
                case TerrainOverlayPattern::Horizontal:
                    return LineCoverage(pixel.y, period, width);
                case TerrainOverlayPattern::Vertical:
                    return LineCoverage(pixel.x, period, width);
                case TerrainOverlayPattern::Solid:
                case TerrainOverlayPattern::Count:
                    break;
            }
            return 0.0f;
        }

        glm::vec4 Patterned(glm::vec4 color, f32 mark)
        {
            const f32 strength = mark * kStrength;
            const glm::vec3 rgb(color);
            const bool dark = glm::dot(rgb, glm::vec3(0.2126f, 0.7152f, 0.0722f)) < kLightenBelow;
            return { dark ? glm::mix(rgb, glm::vec3(1.0f), strength) : rgb * (1.0f - strength), color.a > 0.0f ? glm::mix(color.a, 1.0f, strength * 0.5f) : 0.0f };
        }

        constexpr auto kPatterns = static_cast<u32>(TerrainOverlayPattern::Count);
        const f32 kSpacing = TerrainOverlayPresentation{}.PatternPeriod;

        // The marks in a square of the frame, row by row from its top left.
        std::vector<f32> Tile(TerrainOverlayPattern pattern, u32 side, f32 period)
        {
            std::vector<f32> marks;
            marks.reserve(static_cast<sizet>(side) * side);
            for (u32 y = 0; y < side; ++y)
                for (u32 x = 0; x < side; ++x)
                    marks.push_back(Mark(pattern, glm::vec2(x, y) + 0.5f, period));
            return marks;
        }

        f32 Mean(const std::vector<f32>& values)
        {
            f64 sum = 0.0;
            for (const f32 value : values)
                sum += value;
            return static_cast<f32>(sum / static_cast<f64>(values.size()));
        }

        fs::path FindShader(std::string_view relative)
        {
            fs::path candidate = fs::current_path();
            for (int depth = 0; depth < 6; ++depth)
            {
                for (const fs::path& prefix : { fs::path("OloEditor"), fs::path() })
                {
                    const fs::path path = candidate / prefix / "assets" / "shaders" / fs::path(relative);
                    if (fs::exists(path))
                        return path;
                }
                if (!candidate.has_parent_path() || candidate == candidate.parent_path())
                    break;
                candidate = candidate.parent_path();
            }
            return {};
        }

        std::string ReadText(const fs::path& path)
        {
            std::ifstream file(path);
            std::stringstream buffer;
            buffer << file.rdbuf();
            return buffer.str();
        }

        sizet Count(std::string_view text, std::string_view needle)
        {
            sizet count = 0;
            for (sizet at = text.find(needle); at != std::string_view::npos; at = text.find(needle, at + needle.size()))
                ++count;
            return count;
        }
    } // namespace

    TEST(DecalPattern, EveryPatternHasItsOwnMarksAndSolidHasNone)
    {
        std::set<std::vector<f32>> tiles;
        for (u32 p = 0; p < kPatterns; ++p)
        {
            const auto pattern = static_cast<TerrainOverlayPattern>(p);
            const auto tile = Tile(pattern, 64, Period(kSpacing, 1080.0f));
            tiles.insert(tile);
            const f32 covered = Mean(tile);
            if (pattern == TerrainOverlayPattern::Solid)
            {
                EXPECT_FLOAT_EQ(covered, 0.0f);
            }
            else
            {
                EXPECT_GT(covered, 0.05f) << DescribePattern(pattern) << " can be seen";
                EXPECT_LT(covered, 0.4f) << DescribePattern(pattern) << " leaves the class colour in charge";
            }
        }
        EXPECT_EQ(tiles.size(), static_cast<sizet>(kPatterns));
    }

    // The complaint this answers: dots 15 m wide every 59 m. Whatever the camera looks at, no square
    // of 16 pixels at 1080 lines is without a mark, and no mark is more than a few pixels across.
    TEST(DecalPattern, MarksAreFineAndEvenAcrossTheFrame)
    {
        for (const f32 height : { 720.0f, 1080.0f, 2160.0f })
        {
            const f32 period = Period(kSpacing, height);
            const auto side = static_cast<u32>(std::ceil(16.0f * height / 1080.0f));
            for (u32 p = 1; p < kPatterns; ++p)
            {
                const auto pattern = static_cast<TerrainOverlayPattern>(p);
                for (const glm::vec2 corner : { glm::vec2(0.0f), glm::vec2(1001.0f, 333.0f), glm::vec2(517.0f, 640.0f) })
                {
                    f32 most = 0.0f;
                    for (u32 y = 0; y < side; ++y)
                        for (u32 x = 0; x < side; ++x)
                            most = std::max(most, Mark(pattern, corner + glm::vec2(x, y) + 0.5f, period));
                    EXPECT_GT(most, 0.5f) << DescribePattern(pattern) << " at " << height << " lines";
                }
            }
            EXPECT_LE(period * kDot, 0.004f * height) << "a dot is a dot";
        }
    }

    // 1080 and 2160 lines show the same picture, so the legend's marks match on every screen.
    TEST(DecalPattern, APatternCoversTheSameShareAtEveryResolution)
    {
        for (u32 p = 1; p < kPatterns; ++p)
        {
            const auto pattern = static_cast<TerrainOverlayPattern>(p);
            const f32 hd = Mean(Tile(pattern, 180, Period(kSpacing, 1080.0f))), uhd = Mean(Tile(pattern, 360, Period(kSpacing, 2160.0f)));
            EXPECT_NEAR(hd, uhd, 0.04f) << DescribePattern(pattern);
        }
        EXPECT_FLOAT_EQ(Period(kSpacing, 200.0f), kLeastPeriod) << "a small frame keeps marks apart";
    }

    // Frame uv runs up on OpenGL and down on Vulkan. "/" rises to the right on both.
    TEST(DecalPattern, ADiagonalRisesToTheRightOnBothBackends)
    {
        const glm::vec2 size(640.0f, 360.0f);
        const f32 period = Period(kSpacing, 1080.0f);
        const auto at = [&](glm::vec2 fromTopLeft, bool vulkan)
        {
            const glm::vec2 uv = fromTopLeft / size;
            return Pixel(vulkan ? uv : glm::vec2(uv.x, 1.0f - uv.y), size, vulkan ? -1.7f : 1.7f);
        };
        for (const bool vulkan : { false, true })
        {
            f32 along = 0.0f, across = 0.0f;
            for (u32 i = 0; i < 200; ++i)
            {
                const glm::vec2 from(40.5f + static_cast<f32>(i % 20), 60.5f + static_cast<f32>(i / 20));
                const f32 here = Mark(TerrainOverlayPattern::Diagonal, at(from, vulkan), period);
                along += std::abs(here - Mark(TerrainOverlayPattern::Diagonal, at(from + glm::vec2(3.0f, -3.0f), vulkan), period));
                across += std::abs(here - Mark(TerrainOverlayPattern::Diagonal, at(from + glm::vec2(3.0f, 3.0f), vulkan), period));
            }
            EXPECT_LT(along, 0.01f) << (vulkan ? "Vulkan" : "OpenGL");
            EXPECT_GT(across, 10.0f) << (vulkan ? "Vulkan" : "OpenGL");
        }
    }

    // Marks change the class colour enough to be seen and leave it recognisable, on a light class and a dark one.
    TEST(DecalPattern, AMarkShiftsTheClassColourAndNeverReplacesIt)
    {
        for (const glm::vec3 color : { glm::vec3(0.98f, 0.42f, 0.1f), glm::vec3(0.05f), glm::vec3(0.27f, 0.23f, 0.86f), glm::vec3(0.99f, 0.8f, 0.23f) })
        {
            const glm::vec4 plain(color, 0.5f);
            const glm::vec4 none = Patterned(plain, 0.0f), full = Patterned(plain, 1.0f);
            EXPECT_LT(glm::distance(none, plain), 1e-6f);
            const f32 shift = glm::distance(glm::vec3(full), color);
            EXPECT_GT(shift, 0.1f);
            EXPECT_LT(shift, 0.8f);
            EXPECT_GT(full.a, plain.a);
        }
        EXPECT_FLOAT_EQ(Patterned(glm::vec4(1.0f, 0.0f, 0.0f, 0.0f), 1.0f).a, 0.0f) << "a mark never covers uncovered ground";
    }

    // The mirror above is this shader's math, and both composited decal shaders draw it once.
    TEST(DecalPattern, TheMirrorMatchesTheShader)
    {
        const fs::path include = FindShader("include/DecalPattern.glsl");
        ASSERT_FALSE(include.empty()) << "DecalPattern.glsl not found from " << fs::current_path();
        const std::string text = ReadText(include);
        for (const std::string_view line : {
                 "const float OLO_DECAL_PATTERN_LEAST_PERIOD = 5.0;",
                 "const float OLO_DECAL_PATTERN_LINE = 0.18;",
                 "const float OLO_DECAL_PATTERN_DOT = 0.32;",
                 "const float OLO_DECAL_PATTERN_STRENGTH = 0.45;",
                 "const float OLO_DECAL_PATTERN_LIGHTEN_BELOW = 0.2;",
                 "const int OLO_DECAL_PATTERN_DIAGONAL = 1;",
                 "const int OLO_DECAL_PATTERN_ANTI_DIAGONAL = 2;",
                 "const int OLO_DECAL_PATTERN_CROSS_HATCH = 3;",
                 "const int OLO_DECAL_PATTERN_DOTS = 4;",
                 "const int OLO_DECAL_PATTERN_HORIZONTAL = 5;",
                 "const int OLO_DECAL_PATTERN_VERTICAL = 6;",
                 "return int(alpha * 255.0 + 0.5) & 7;",
                 "return vec2(frameUV.x, projectionYScale < 0.0 ? frameUV.y : 1.0 - frameUV.y) * frameSize;",
                 "return max(period * frameHeight / 1080.0, OLO_DECAL_PATTERN_LEAST_PERIOD);",
                 "return abs(at - period * floor(at / period + 0.5));",
                 "return clamp(0.5 + width * 0.5 - oloDecalPatternOffset(at, period), 0.0, 1.0);",
                 "float width = max(period * OLO_DECAL_PATTERN_LINE, 1.0);",
                 "float diagonal = oloDecalPatternLine((pixel.x + pixel.y) * 0.70710678, period, width);",
                 "float antiDiagonal = oloDecalPatternLine((pixel.x - pixel.y) * 0.70710678, period, width);",
                 "return clamp(0.5 + max(period * OLO_DECAL_PATTERN_DOT, 1.5) * 0.5 - length(offset), 0.0, 1.0);",
                 "return oloDecalPatternLine(pixel.y, period, width);",
                 "return oloDecalPatternLine(pixel.x, period, width);",
                 "float strength = mark * OLO_DECAL_PATTERN_STRENGTH;",
                 "vec3 marked = dark ? mix(color.rgb, vec3(1.0), strength) : color.rgb * (1.0 - strength);",
                 "return vec4(marked, color.a > 0.0 ? mix(color.a, 1.0, strength * 0.5) : 0.0);",
             })
        {
            EXPECT_EQ(Count(text, line), 1u) << "the shader line the mirror copies: " << line;
        }
        // The shader's pattern numbers are the enum's.
        static_assert(static_cast<u8>(TerrainOverlayPattern::Diagonal) == 1 && static_cast<u8>(TerrainOverlayPattern::AntiDiagonal) == 2 &&
                      static_cast<u8>(TerrainOverlayPattern::CrossHatch) == 3 && static_cast<u8>(TerrainOverlayPattern::Dots) == 4 &&
                      static_cast<u8>(TerrainOverlayPattern::Horizontal) == 5 && static_cast<u8>(TerrainOverlayPattern::Vertical) == 6 &&
                      kTerrainOverlayPatternMask == 7);
        // An overlay is a transparent decal: these two shaders draw it, on every rendering path.
        for (const std::string_view shader : { "Decal.glsl", "Decal_OIT.glsl" })
        {
            const fs::path path = FindShader(shader);
            ASSERT_FALSE(path.empty()) << shader;
            const std::string source = ReadText(path);
            EXPECT_EQ(Count(source, "if (u_DecalParams.w > 0.0)"), 1u) << shader << ": a plain decal's alpha is only opacity";
            EXPECT_EQ(Count(source, "oloDecalPatternCode(texelFetch(u_DecalAlbedo, patternTexel, 0).a)"), 1u) << shader;
            EXPECT_EQ(Count(source, "oloDecalPatternPixel(screenUV, frameSize, u_Projection[1][1])"), 1u) << shader;
            EXPECT_EQ(Count(source, "oloDecalPatterned("), 1u) << shader;
        }
    }
} // namespace OloEngine::Tests
