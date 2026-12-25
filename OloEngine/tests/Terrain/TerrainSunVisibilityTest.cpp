// OLO_TEST_LAYER: unit

// Where the mountains around a place take its sun away (issue #2173): the sweep that
// carries a ridge's shade along the light, on ground whose answer is known, and on
// the slice valley itself. No GPU.

#include "OloEnginePCH.h"

#include "OloEngine/Terrain/TerrainData.h"
#include "OloEngine/Terrain/TerrainSunVisibility.h"
#include "TestPaths.h"

#include <glm/gtc/constants.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <vector>

using namespace OloEngine;

namespace
{
    constexpr f32 kExtent = 10000.0f;
    constexpr u32 kPosts = 501; // 20 m

    // Direction to a sun at `azimuth` (from +x towards +z) and `elevation`, in degrees.
    glm::vec3 Sun(f32 azimuth, f32 elevation)
    {
        const f32 a = glm::radians(azimuth);
        const f32 e = glm::radians(elevation);
        return { std::cos(e) * std::cos(a), std::sin(e), std::cos(e) * std::sin(a) };
    }

    std::vector<f32> Field(u32 posts, f32 extent, const std::function<f32(f32, f32)>& height)
    {
        std::vector<f32> heights;
        heights.reserve(static_cast<sizet>(posts) * posts);
        for (u32 z = 0; z < posts; ++z)
        {
            for (u32 x = 0; x < posts; ++x)
            {
                const f32 last = static_cast<f32>(posts - 1);
                heights.push_back(height((static_cast<f32>(x) / last - 0.5f) * extent, (static_cast<f32>(z) / last - 0.5f) * extent));
            }
        }
        return heights;
    }

    TerrainSunVisibility::Ground GroundOf(const std::vector<f32>& heights, u32 posts, f32 extent)
    {
        return { heights, posts, extent };
    }

    // The height at which half the sun shows at a place, by bisection.
    f32 HalfHeight(const TerrainSunVisibility& shade, f32 x, f32 z)
    {
        f32 low = -500.0f;
        f32 high = 3000.0f;
        for (i32 i = 0; i < 40; ++i)
        {
            const f32 middle = 0.5f * (low + high);
            (shade.ShareAt({ x, middle, z }) < 0.5f ? low : high) = middle;
        }
        return 0.5f * (low + high);
    }
} // namespace

// A ridge 600 m high across the light, from every side: behind it the shade falls by
// the sun's own slope, and four kilometres on it still ends where it should.
TEST(TerrainSunVisibility, ARidgesShadeFallsWithTheSunsSlopeFromEverySide)
{
    constexpr f32 kRidge = 600.0f;
    for (f32 azimuth = 0.0f; azimuth < 360.0f; azimuth += 22.5f)
    {
        const glm::vec2 toward{ std::cos(glm::radians(azimuth)), std::sin(glm::radians(azimuth)) };
        // 30 m wide on top, so posts 20 m apart cannot miss it.
        const auto heights = Field(kPosts, kExtent, [&](f32 x, f32 z)
                                   { return std::abs(glm::dot(glm::vec2(x, z), toward) - 1000.0f) < 15.0f ? kRidge : 0.0f; });
        const auto shade = TerrainSunVisibility::Compute(GroundOf(heights, kPosts, kExtent), {}, Sun(azimuth, 8.0f));
        for (const f32 behind : { 500.0f, 2000.0f, 4000.0f })
        {
            const glm::vec2 place = toward * (1000.0f - behind);
            const f32 expected = kRidge - behind * std::tan(glm::radians(8.0f)) - TerrainSunVisibility::kReceiverBiasMetres;
            // A post of ground is 20 m wide: 3 m at this slope.
            EXPECT_NEAR(HalfHeight(shade, place.x, place.y), expected, 5.0f) << "sun at " << azimuth << ", " << behind << " m behind";
        }
        const glm::vec2 before = toward * 2500.0f;
        EXPECT_FLOAT_EQ(shade.ShareAt({ before.x, 0.0f, before.y }), 1.0f) << "the sunny side, sun at " << azimuth;
    }
}

TEST(TerrainSunVisibility, TheBorderWidensWithTheDistanceToTheRidge)
{
    const auto heights = Field(kPosts, kExtent, [](f32 x, f32)
                               { return std::abs(x - 4000.0f) < 15.0f ? 900.0f : 0.0f; });
    const auto shade = TerrainSunVisibility::Compute(GroundOf(heights, kPosts, kExtent), {}, Sun(0.0f, 6.0f));
    const auto width = [&shade](f32 x)
    {
        f32 dark = 3000.0f;
        f32 lit = -500.0f;
        for (f32 y = -500.0f; y < 1000.0f; y += 0.5f)
        {
            const f32 share = shade.ShareAt({ x, y, 0.0f });
            if (share > 0.01f)
                dark = std::min(dark, y);
            if (share < 0.99f)
                lit = std::max(lit, y);
        }
        return lit - dark;
    };
    // The disc is 0.54 degrees across: 9.5 m for each kilometre.
    EXPECT_NEAR(width(3000.0f), 9.0f, 3.0f);
    EXPECT_NEAR(width(-2000.0f), 55.0f, 9.0f);
}

TEST(TerrainSunVisibility, OpenGroundAndASlopeInTheSunAreNeverShaded)
{
    for (const f32 slope : { 0.0f, 0.4f })
    {
        // Rises away from the sun, with bumps like a height model's.
        const auto heights = Field(kPosts, kExtent, [slope](f32 x, f32 z)
                                   { return 1000.0f - slope * x + 3.0f * std::sin(x * 0.11f) * std::sin(z * 0.13f); });
        const auto shade = TerrainSunVisibility::Compute(GroundOf(heights, kPosts, kExtent), {}, Sun(0.0f, 9.0f));
        for (u32 z = 0; z < kPosts; z += 7)
        {
            for (u32 x = 0; x < kPosts; x += 7)
            {
                const f32 px = (static_cast<f32>(x) / 500.0f - 0.5f) * kExtent;
                const f32 pz = (static_cast<f32>(z) / 500.0f - 0.5f) * kExtent;
                ASSERT_GT(shade.ShareAt({ px, heights[static_cast<sizet>(z) * kPosts + x], pz }), 0.99f) << px << ", " << pz << ", slope " << slope;
            }
        }
    }
}

// The valley's long evening shade comes from mountains outside the playable square.
TEST(TerrainSunVisibility, ARidgeOutsideTheTerrainShadesIt)
{
    constexpr f32 kWide = 70000.0f;
    constexpr u32 kWidePosts = 1793;
    const auto wide = Field(kWidePosts, kWide, [](f32 x, f32)
                            { return std::abs(x - 8000.0f) < 30.0f ? 1500.0f : 0.0f; });
    const auto flat = Field(kPosts, kExtent, [](f32, f32)
                            { return 0.0f; });
    const auto sun = Sun(0.0f, 5.0f);
    const auto alone = TerrainSunVisibility::Compute(GroundOf(flat, kPosts, kExtent), {}, sun);
    const auto both = TerrainSunVisibility::Compute(GroundOf(flat, kPosts, kExtent), GroundOf(wide, kWidePosts, kWide), sun);
    EXPECT_FLOAT_EQ(alone.ShareAt({ 0.0f, 0.0f, 0.0f }), 1.0f);
    EXPECT_FLOAT_EQ(both.ShareAt({ 0.0f, 0.0f, 0.0f }), 0.0f);
    const f32 expected = 1500.0f - 8000.0f * std::tan(glm::radians(5.0f)) - TerrainSunVisibility::kReceiverBiasMetres;
    EXPECT_NEAR(HalfHeight(both, 0.0f, 0.0f), expected, 5.0f);
    // Across the border of the two fields the same shade goes on.
    EXPECT_NEAR(HalfHeight(both, -4990.0f, 0.0f) - HalfHeight(both, -5010.0f, 0.0f), 20.0f * std::tan(glm::radians(5.0f)), 3.0f);
}

TEST(TerrainSunVisibility, ASunBelowTheHorizonOrOverheadStaysFinite)
{
    const auto heights = Field(101, kExtent, [](f32 x, f32 z)
                               { return 400.0f * std::exp(-(x * x + z * z) / 4.0e6f); });
    for (const auto& sun : { Sun(40.0f, -12.0f), Sun(40.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f) })
    {
        const auto shade = TerrainSunVisibility::Compute(GroundOf(heights, 101, kExtent), {}, sun);
        for (const auto& ceilings : shade.Resample(false, 64))
            ASSERT_TRUE(std::isfinite(ceilings.x) && std::isfinite(ceilings.y) && ceilings.x <= ceilings.y + 0.01f);
    }
    const auto overhead = TerrainSunVisibility::Compute(GroundOf(heights, 101, kExtent), {}, glm::vec3(0.0f, 1.0f, 0.0f));
    EXPECT_FLOAT_EQ(overhead.ShareAt({ 1500.0f, 200.0f, 0.0f }), 1.0f);
}

// The real valley at noon: in December the low sun leaves its northern slopes in the
// shade, in June next to nothing.
TEST(TerrainSunVisibility, TheSliceValleyHasMoreShadeInDecemberThanInJune)
{
    const auto file = std::filesystem::path{ OLO_TEST_EDITOR_ROOT } / "KestrelProject/Assets/Terrain/SliceValley/SliceValley.terrain.json";
    const auto data = TerrainData::LoadResident(file);
    ASSERT_TRUE(data);
    std::vector<f32> heights(data->GetHeightData().begin(), data->GetHeightData().end());
    for (f32& height : heights)
        height *= 1500.0f;
    const u32 posts = data->GetResolution();
    const auto shaded = [&](f32 elevation)
    {
        // South is +z.
        const auto shade = TerrainSunVisibility::Compute({ heights, posts, kExtent }, {}, Sun(90.0f, elevation));
        u32 dark = 0;
        u32 all = 0;
        for (u32 z = 0; z < posts; z += 8)
        {
            for (u32 x = 0; x < posts; x += 8)
            {
                const f32 last = static_cast<f32>(posts - 1);
                const glm::vec3 place{ (static_cast<f32>(x) / last - 0.5f) * kExtent, heights[static_cast<sizet>(z) * posts + x],
                                       (static_cast<f32>(z) / last - 0.5f) * kExtent };
                dark += shade.ShareAt(place) < 0.5f ? 1u : 0u;
                ++all;
            }
        }
        return static_cast<f32>(dark) / static_cast<f32>(all);
    };
    const f32 december = shaded(19.2f);
    const f32 june = shaded(66.1f);
    EXPECT_GT(december, 0.10f);
    EXPECT_LT(december, 0.60f);
    EXPECT_LT(june, 0.005f);
}
