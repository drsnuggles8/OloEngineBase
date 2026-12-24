// OLO_TEST_LAYER: unit

// The evening behind the main menu (#2208): a function of the time alone, that never shows an edge
// of its picture and keeps the lift on its ropes and the snow on the screen.

#include "OloEnginePCH.h"

#ifdef OLO_PLATFORM_WINDOWS
#include "KestrelTestSupport.h"
#include "Kestrel/Playtest/MenuBackdrop.h"
#include "Kestrel/Playtest/MenuFiles.h"
#include "Kestrel/Playtest/MenuTheme.h"

#include <glm/glm.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>

namespace Kestrel::Tests
{
    using namespace OloEngine;
    using Menu::Backdrop;

    TEST(KestrelMenuBackdrop, ThePictureCoversEveryScreenAtEveryMoment)
    {
        for (const glm::vec2 screen : { glm::vec2(1920, 1080), glm::vec2(3840, 2160), glm::vec2(1280, 1024), glm::vec2(3440, 1440), glm::vec2(1080, 1920) })
        {
            glm::vec2 before{ 0.0f };
            for (f64 seconds = 0.0; seconds < 400.0; seconds += 0.5)
            {
                const auto picture = Backdrop::PictureAt(screen, seconds);
                const glm::vec2 end = picture.Min + picture.Size;
                ASSERT_LE(std::max(picture.Min.x, picture.Min.y), 0.0f) << screen.x << 'x' << screen.y << " at " << seconds;
                ASSERT_GE(end.x, screen.x) << screen.x << 'x' << screen.y << " at " << seconds;
                ASSERT_GE(end.y, screen.y) << screen.x << 'x' << screen.y << " at " << seconds;
                ASSERT_NEAR(picture.Size.x / picture.Size.y, 16.0f / 9.0f, 1e-3f) << "the mountain is stretched";
                // Slow, also where the drift turns round: under a hundredth of the screen a second.
                if (seconds > 0.0)
                    ASSERT_LT(glm::length(picture.Min - before), 0.005f * glm::length(screen)) << "a jump at " << seconds;
                before = picture.Min;
            }
        }
        EXPECT_GT(Backdrop::PictureAt({ 1920, 1080 }, 90.0).Size.x, Backdrop::PictureAt({ 1920, 1080 }, 0.0).Size.x + 1.0f) << "it does not move";
    }

    TEST(KestrelMenuBackdrop, TheLiftRunsUpOneRopeAndDownTheOther)
    {
        const auto now = Backdrop::ChairsAt(1000.0);
        const auto later = Backdrop::ChairsAt(1001.0);
        u32 up = 0;
        u32 down = 0;
        for (u32 i = 0; i < Backdrop::kChairsPerRope; ++i)
        {
            for (const auto* chairs : { &now, &later })
            {
                for (const u32 at : { i, Backdrop::kChairsPerRope + i })
                {
                    const auto& chair = (*chairs)[at];
                    // The open slope in Evening.jpg: valley station lower left, top station upper right.
                    ASSERT_TRUE(chair.At.x > 0.72f && chair.At.x < 0.92f && chair.At.y > 0.51f && chair.At.y < 0.89f) << chair.At.x << ' ' << chair.At.y;
                    ASSERT_TRUE(chair.Size > 0.5f && chair.Size <= 1.0f);
                }
            }
            // One chair of each rope is past its station and starts again.
            up += later[i].At.y < now[i].At.y ? 1u : 0u;
            down += later[Backdrop::kChairsPerRope + i].At.y > now[Backdrop::kChairsPerRope + i].At.y ? 1u : 0u;
        }
        EXPECT_GE(up, Backdrop::kChairsPerRope - 1);
        EXPECT_GE(down, Backdrop::kChairsPerRope - 1);
    }

    TEST(KestrelMenuBackdrop, TheSnowFallsAndStaysOnTheScreen)
    {
        u32 falling = 0;
        for (u32 i = 0; i < Backdrop::kFlakes; ++i)
        {
            for (const f64 seconds : { 0.0, 21.4, 3600.0, 86'400.0 })
            {
                const auto flake = Backdrop::FlakeAt(i, 1920.0f, seconds);
                ASSERT_TRUE(flake.At.x >= -20.0f && flake.At.x <= 1940.0f && flake.At.y >= -20.0f && flake.At.y <= 1100.0f) << flake.At.x << ' ' << flake.At.y;
                ASSERT_TRUE(flake.Radius >= 0.8f && flake.Radius <= 5.2f);
                ASSERT_TRUE(flake.Alpha > 0.0f && flake.Alpha <= 0.75f);
                const auto same = Backdrop::FlakeAt(i, 1920.0f, seconds);
                ASSERT_FLOAT_EQ(same.At.y, flake.At.y) << "one moment, one picture";
            }
            falling += Backdrop::FlakeAt(i, 1920.0f, 10.1).At.y > Backdrop::FlakeAt(i, 1920.0f, 10.0).At.y ? 1u : 0u;
        }
        // At most a few pass the lower edge in that tenth of a second and start at the top.
        EXPECT_GE(falling, Backdrop::kFlakes - 8);
    }

    TEST(KestrelMenuBackdrop, ItsFilesAndItsLetteringAreThere)
    {
        for (const char* const name : { "Evening.jpg", "Shade.png", "Poster.jpg" })
            EXPECT_FALSE(Menu::MenuFile(name).empty()) << name;
        EXPECT_TRUE(Menu::MenuFile("NoSuchPicture.jpg").empty());
        const auto& front = Menu::FrontTheme();
        for (const auto font : { front.DisplayFont, front.BodyFont })
            EXPECT_TRUE(std::filesystem::is_regular_file(ProjectDirectory().parent_path() / font)) << font;
        EXPECT_FALSE(Menu::IsThemeKey(front.Key)) << "the main menu's style is not a theme the player can choose";
    }
} // namespace Kestrel::Tests
#endif
