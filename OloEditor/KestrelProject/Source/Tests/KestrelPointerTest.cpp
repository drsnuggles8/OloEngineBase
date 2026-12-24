// OLO_TEST_LAYER: unit

// KESTREL's mouse pointers (#2205): every shape of every theme can be seen on snow and on a dark
// panel, is told apart without colour, points at the pixel it says and is drawn, not enlarged, for
// each display scaling. Writes KestrelPointers.png, the sheet a person looks at.

#include "OloEnginePCH.h"

#include "Kestrel/Presentation/PointerShapes.h"
#include "KestrelTestSupport.h"

#include <gtest/gtest.h>
#include <stb_image/stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        constexpr std::array<const char*, Pointers::kShapes> kNames{ "Select", "Build", "NotAllowed", "Drag", "Turn" };
        constexpr glm::vec3 kSnow{ 0.914f, 0.941f, 0.965f };
        constexpr glm::vec3 kDarkPanel{ 0.133f, 0.188f, 0.239f };

        [[nodiscard]] glm::vec4 PixelOf(const PointerPicture& picture, const u32 x, const u32 y)
        {
            const u8* at = picture.Pixels.GetData() + (static_cast<sizet>(y) * picture.Width + x) * 4;
            return glm::vec4(at[0], at[1], at[2], at[3]) / 255.0f;
        }

        [[nodiscard]] f32 Luminance(const glm::vec3& colour)
        {
            return glm::dot(colour, glm::vec3(0.2126f, 0.7152f, 0.0722f));
        }

        template<typename Visit>
        void ForEachPixel(const PointerPicture& picture, Visit visit)
        {
            for (u32 y = 0; y < picture.Height; ++y)
            {
                for (u32 x = 0; x < picture.Width; ++x)
                    visit(x, y, PixelOf(picture, x, y));
            }
        }

        // Pixels on the edge of the picture's parts, neither clear nor solid.
        [[nodiscard]] u32 SoftPixels(const PointerPicture& picture)
        {
            u32 count = 0;
            ForEachPixel(picture, [&count](u32, u32, const glm::vec4& pixel)
                         { count += pixel.a > 0.05f && pixel.a < 0.95f ? 1u : 0u; });
            return count;
        }
    } // namespace

    TEST(KestrelPointer, EveryPointerShowsOnSnowAndOnADarkPanelAndPointsWhereItSays)
    {
        for (const auto& theme : Menu::Themes())
        {
            for (u32 shape = 0; shape < Pointers::kShapes; ++shape)
            {
                const std::string name = std::string(theme.Key) + " " + kNames[shape];
                for (const f32 scale : { 1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 4.0f })
                {
                    const auto picture = Pointers::Paint(theme, static_cast<Pointers::Shape>(shape), scale);
                    ASSERT_TRUE(picture.IsUsable()) << name << " at " << scale;
                    EXPECT_EQ(picture.Width, static_cast<u32>(std::lround(32.0f * scale)));
                    f32 tip = 0.0f;
                    for (i32 y = std::max(0, picture.HotSpot.y - 1); y <= picture.HotSpot.y + 1; ++y)
                    {
                        for (i32 x = std::max(0, picture.HotSpot.x - 1); x <= picture.HotSpot.x + 1; ++x)
                            tip = std::max(tip, PixelOf(picture, static_cast<u32>(x), static_cast<u32>(y)).a);
                    }
                    EXPECT_GT(tip, 0.9f) << name << " at " << scale << ": nothing is drawn where it points";
                }
                const auto picture = Pointers::Paint(theme, static_cast<Pointers::Shape>(shape), 1.0f);
                u32 onSnow = 0;
                u32 onDark = 0;
                ForEachPixel(picture, [&](u32, u32, const glm::vec4& pixel)
                             {
                    if (pixel.a < 0.8f)
                        return;
                    const f32 light = Luminance(glm::vec3(pixel));
                    onSnow += std::abs(light - Luminance(kSnow)) > 0.35f ? 1u : 0u;
                    onDark += std::abs(light - Luminance(kDarkPanel)) > 0.35f ? 1u : 0u; });
                EXPECT_GT(onSnow, 60u) << name;
                EXPECT_GT(onDark, 60u) << name;
                // Drawn for the scaling: its soft edge grows with its outline. An enlarged picture's
                // would grow with its area, four times over.
                const auto large = Pointers::Paint(theme, static_cast<Pointers::Shape>(shape), 2.0f);
                EXPECT_LT(SoftPixels(large), 3.5f * static_cast<f32>(SoftPixels(picture))) << name;
            }
        }
    }

    TEST(KestrelPointer, TheShapesAreToldApartWithoutColour)
    {
        for (const auto& theme : Menu::Themes())
        {
            const auto grey = [&theme](const u32 shape)
            {
                std::vector<f32> pixels;
                ForEachPixel(Pointers::Paint(theme, static_cast<Pointers::Shape>(shape), 1.0f), [&pixels](u32, u32, const glm::vec4& pixel)
                             { pixels.push_back(glm::mix(0.5f, Luminance(glm::vec3(pixel)), pixel.a)); });
                return pixels;
            };
            for (u32 a = 0; a < Pointers::kShapes; ++a)
            {
                for (u32 b = a + 1; b < Pointers::kShapes; ++b)
                {
                    const auto first = grey(a);
                    const auto second = grey(b);
                    ASSERT_EQ(first.size(), second.size());
                    u32 different = 0;
                    for (sizet i = 0; i < first.size(); ++i)
                        different += std::abs(first[i] - second[i]) > 0.2f ? 1u : 0u;
                    EXPECT_GT(different, 60u) << theme.Key << ": " << kNames[a] << " and " << kNames[b];
                }
            }
        }
    }

    TEST(KestrelPointer, TheEngineGetsThePlayersThemeOnce)
    {
        const auto themes = Menu::Themes();
        Pointers::Follow(themes[1]);
        EXPECT_TRUE(GamePointer::HasPictures());
        GamePointer::Show(static_cast<u32>(Pointers::Shape::Turn));
        EXPECT_EQ(GamePointer::GetShown(), 4u) << "all five are registered";
        Pointers::Follow(themes[2]);
        EXPECT_EQ(GamePointer::GetShown(), 4u) << "another theme keeps the shape that shows";
        Pointers::Clear();
        EXPECT_FALSE(GamePointer::HasPictures());
        Pointers::Follow(themes[2]);
        EXPECT_TRUE(GamePointer::HasPictures()) << "and it comes back after the shell closed";
        Pointers::Clear();
    }

    // Evidence for a person: every theme's pointers at 100, 150 and 200 %, on snow and on a panel.
    TEST(KestrelPointer, WritesTheSheet)
    {
        constexpr u32 cell = 72;
        constexpr std::array<f32, 3> scales{ 1.0f, 1.5f, 2.0f };
        const auto themes = Menu::Themes();
        const u32 width = cell * Pointers::kShapes * static_cast<u32>(scales.size());
        const u32 height = cell * 2 * static_cast<u32>(themes.size());
        std::vector<u8> sheet(static_cast<sizet>(width) * height * 3);
        for (u32 row = 0; row < height / cell; ++row)
        {
            const glm::vec3 ground = row % 2 == 0 ? kSnow : kDarkPanel;
            for (u32 column = 0; column < width / cell; ++column)
            {
                const auto picture = Pointers::Paint(themes[row / 2], static_cast<Pointers::Shape>(column % Pointers::kShapes),
                                                     scales[column / Pointers::kShapes]);
                for (u32 y = 0; y < cell; ++y)
                {
                    for (u32 x = 0; x < cell; ++x)
                    {
                        glm::vec3 colour = ground;
                        if (x >= 4 && y >= 4 && x - 4 < picture.Width && y - 4 < picture.Height)
                        {
                            const glm::vec4 pixel = PixelOf(picture, x - 4, y - 4);
                            colour = glm::mix(ground, glm::vec3(pixel), pixel.a);
                        }
                        const sizet at = (static_cast<sizet>(row * cell + y) * width + column * cell + x) * 3;
                        for (glm::length_t channel = 0; channel < 3; ++channel)
                            sheet[at + static_cast<sizet>(channel)] = static_cast<u8>(std::lround(colour[channel] * 255.0f));
                    }
                }
            }
        }
        const auto path = RepositoryRoot() / "OloEditor" / "assets" / "tests" / "visual" / "KestrelPointers.png";
        std::filesystem::create_directories(path.parent_path());
        ASSERT_NE(stbi_write_png(path.string().c_str(), static_cast<int>(width), static_cast<int>(height), 3, sheet.data(), static_cast<int>(width * 3)), 0);
    }
} // namespace Kestrel::Tests
