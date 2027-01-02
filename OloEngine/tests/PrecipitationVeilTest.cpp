// OLO_TEST_LAYER: unit
// What heavy snow adds to the picture beyond its flakes (PrecipitationVeil.h, #2308): how much for which
// strength, and that the sheets of falling snow go down the picture as the flakes do.

#include "OloEnginePCH.h"

#include "OloEngine/Precipitation/PrecipitationVeil.h"
#include "OloEngine/Renderer/PostProcessSettings.h"
#include "TestPaths.h"

#include <gtest/gtest.h>
#include <glm/gtc/matrix_transform.hpp>

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>

using namespace OloEngine;

namespace
{
    PrecipitationView Look(const glm::vec3& at, f32 tiltDegrees, f32 yawDegrees = 0.0f)
    {
        const glm::mat4 camera = glm::translate(glm::mat4(1.0f), at) *
                                 glm::mat4_cast(glm::quat(glm::vec3(glm::radians(-tiltDegrees), glm::radians(yawDegrees), 0.0f)));
        return PrecipitationView::FromMatrices(at, glm::inverse(camera), glm::perspective(glm::radians(45.0f), 16.0f / 9.0f, 0.1f, 1000.0f));
    }

    PrecipitationSettings Storm()
    {
        auto settings = PrecipitationSettings::GetDefaultsForType(PrecipitationType::Snow);
        settings.WindDriftLimit = 1.5f;
        settings.FallsDownTheScreen = true;
        settings.SnowFallSpeed = 1.2f;
        settings.StormVeil = 1.0f;
        settings.StormHaze = 2.5f;
        return settings;
    }

    PrecipitationVeil::Moment Blowing(f32 intensity, f32 seconds)
    {
        return { .Intensity = intensity, .WindDirection = glm::vec3(0.0f, 0.0f, -1.0f), .WindSpeed = 20.0f, .Seconds = seconds };
    }

    // How far a sheet moved between two updates, the short way round its period.
    glm::vec2 Way(const PrecipitationVeil& before, const PrecipitationVeil& now, glm::length_t sheet)
    {
        const f32 period = PrecipitationVeil::kPeriod * PrecipitationVeil::CellSize(PrecipitationVeil::kSheetDistance[sheet]);
        glm::vec2 way(now.GetScroll()[2 * sheet] - before.GetScroll()[2 * sheet], now.GetScroll()[2 * sheet + 1] - before.GetScroll()[2 * sheet + 1]);
        return way - period * glm::round(way / period);
    }

    std::string ReadShader(const char* name)
    {
        std::ifstream file(std::filesystem::path(OLO_TEST_EDITOR_ROOT) / "assets/shaders/include" / name);
        EXPECT_TRUE(file) << name;
        std::stringstream source;
        source << file.rdbuf();
        return source.str();
    }
} // namespace

TEST(PrecipitationVeil, ThreeStrengthsAreThreeDifferentPictures)
{
    EXPECT_EQ(PrecipitationVeil::StormShare(0.135f), 0.0f) << "a few flakes stay a few flakes";
    EXPECT_GT(PrecipitationVeil::StormShare(0.5f), 0.15f);
    EXPECT_LT(PrecipitationVeil::StormShare(0.5f), 0.4f);
    EXPECT_FLOAT_EQ(PrecipitationVeil::StormShare(1.0f), 1.0f);
    EXPECT_EQ(PrecipitationVeil::StormShare(std::numeric_limits<f32>::quiet_NaN()), 0.0f);

    const auto view = Look(glm::vec3(0.0f, 100.0f, 0.0f), 40.0f);
    const auto settled = [&](const PrecipitationSettings& settings, f32 intensity)
    {
        PrecipitationVeil veil;
        for (int i = 0; i < 600; ++i)
            veil.Update(settings, view, view, Blowing(intensity, 1.0f / 30.0f));
        return veil;
    };
    const auto few = settled(Storm(), 0.135f);
    const auto steady = settled(Storm(), 0.5f);
    const auto storm = settled(Storm(), 1.0f);
    EXPECT_FALSE(few.IsVisible());
    EXPECT_GT(steady.GetSheets().x, 0.4f) << "a steady snowfall is more than a few flakes";
    EXPECT_GT(storm.GetSheets().x, 1.5f * steady.GetSheets().x);
    EXPECT_GT(storm.GetSheets().y, 5.0f * steady.GetSheets().y) << "the far sheet is the storm's";
    EXPECT_NEAR(storm.GetBanks().w, 2.5f, 0.01f);
    EXPECT_EQ(steady.GetBanks().w, 0.0f) << "the haze of a steady snowfall stays what the scene says";
    EXPECT_EQ(steady.GetBanks().z, 0.0f) << "and its flakes are blurred as they were";

    auto rain = Storm();
    rain.Type = PrecipitationType::Rain;
    EXPECT_FALSE(settled(rain, 1.0f).IsVisible());
    auto plain = Storm();
    plain.StormVeil = 0.0f;
    plain.StormHaze = 0.0f;
    EXPECT_FALSE(settled(plain, 1.0f).IsVisible()) << "a scene that asks for none has none";
}

TEST(PrecipitationVeil, NoSheetClimbsThePictureAtAnyFrameRateTiltOrMovement)
{
    struct Move
    {
        const char* Name;
        glm::vec3 Way; // metres a second
        f32 Tilt;      // degrees a second
    };
    const Move moves[] = { { "still", {}, 0.0f }, { "back", { 0.0f, 0.0f, 200.0f }, 0.0f }, { "forward", { 0.0f, 0.0f, -200.0f }, 0.0f }, { "aside", { 150.0f, 0.0f, 0.0f }, 0.0f }, { "up and back", { 0.0f, 300.0f, 200.0f }, 0.0f }, { "tilting", {}, 35.0f } };
    bool climbsFreely = false;
    for (const bool kept : { true, false })
    {
        auto settings = Storm();
        settings.FallsDownTheScreen = kept;
        for (const auto& move : moves)
        {
            for (const f32 tilt : { 0.0f, 27.0f, 47.0f, 62.0f, 73.0f, 80.0f })
            {
                for (const f32 pictures : { 16.0f, 30.0f, 60.0f })
                {
                    const f32 step = 1.0f / pictures;
                    if (tilt + 8.0f * step * move.Tilt > 85.0f)
                        continue; // over the camera's own head
                    PrecipitationVeil veil;
                    auto before = Look(glm::vec3(1000.0f, 300.0f, -2000.0f), tilt);
                    glm::vec2 inAll(0.0f);
                    for (int i = 1; i <= 8; ++i)
                    {
                        const auto now = Look(glm::vec3(1000.0f, 300.0f, -2000.0f) + move.Way * (step * static_cast<f32>(i)), tilt + move.Tilt * step * static_cast<f32>(i));
                        const auto was = veil;
                        veil.Update(settings, before, now, Blowing(1.0f, step));
                        before = now;
                        for (glm::length_t sheet = 0; sheet < 2; ++sheet)
                        {
                            const glm::vec2 way = Way(was, veil, sheet);
                            if (!kept)
                            {
                                climbsFreely = climbsFreely || way.y > 1e-3f;
                                continue;
                            }
                            EXPECT_LE(way.y, 2e-5f) << move.Name << ", tilt " << tilt << ", " << pictures << " pictures a second, sheet " << sheet;
                            // No farther than half way to the next of the smallest flakes: none is taken for another.
                            if (glm::length(move.Way) < 1.0f)
                                EXPECT_LT(glm::length(way), 0.25f * PrecipitationVeil::CellSize(PrecipitationVeil::kSheetDistance[sheet])) << move.Name << ", tilt " << tilt;
                            inAll += way;
                        }
                    }
                    if (kept && glm::length(move.Way) < 1.0f && tilt < 70.0f)
                        EXPECT_LT(inAll.y, -1e-3f) << move.Name << ", tilt " << tilt << ": it falls";
                }
            }
        }
    }
    EXPECT_TRUE(climbsFreely) << "control: left to the wind and the camera, a sheet climbs";
}

TEST(PrecipitationVeil, NothingMovesInAPauseButWithTheCamera)
{
    const auto view = Look(glm::vec3(0.0f, 500.0f, 0.0f), 47.0f);
    PrecipitationVeil veil;
    for (int i = 0; i < 90; ++i)
        veil.Update(Storm(), view, view, Blowing(1.0f, 1.0f / 30.0f));
    const auto paused = veil;
    auto standing = Blowing(1.0f, 1.0f / 30.0f);
    standing.Standing = true;
    for (int i = 0; i < 1000; ++i)
        veil.Update(Storm(), view, view, standing);
    for (glm::length_t i = 0; i < 4; ++i)
    {
        EXPECT_EQ(veil.GetSheets()[i], paused.GetSheets()[i]);
        EXPECT_EQ(veil.GetScroll()[i], paused.GetScroll()[i]);
        EXPECT_EQ(veil.GetBanks()[i], paused.GetBanks()[i]);
    }

    // A turn to the side sweeps the sheets along, as it does the flakes; the haze lies over the land.
    veil.Update(Storm(), view, Look(glm::vec3(0.0f, 500.0f, 0.0f), 47.0f, 1.0f), standing);
    EXPECT_GT(std::abs(Way(paused, veil, 0).x), 1e-3f);
    EXPECT_EQ(veil.GetBanks().x, paused.GetBanks().x);

    // Weather that begins in a pause is there at once.
    PrecipitationVeil fresh;
    standing.AtOnce = true;
    fresh.Update(Storm(), view, view, standing);
    EXPECT_FLOAT_EQ(fresh.GetSheets().x, 1.0f);
}

TEST(PrecipitationVeil, TheHazeBlowsWithTheWindAndEverythingStaysInItsPeriod)
{
    const auto view = Look(glm::vec3(0.0f), 30.0f);
    PrecipitationVeil veil;
    auto moment = Blowing(1.0f, 1.0f);
    moment.WindDirection = glm::vec3(1.0f, 0.0f, 0.0f);
    veil.Update(Storm(), view, view, moment);
    EXPECT_NEAR(veil.GetBanks().x * PrecipitationVeil::kBankMetres, 20.0f, 0.01f);
    EXPECT_FLOAT_EQ(veil.GetBanks().y, 0.0f);
    moment.WindDirection = glm::vec3(-0.6f, 0.0f, 0.8f);
    for (int i = 0; i < 100'000; ++i)
    {
        veil.Update(Storm(), view, view, moment);
        ASSERT_GE(veil.GetBanks().x, 0.0f);
        ASSERT_LT(veil.GetBanks().x, PrecipitationVeil::kPeriod);
        for (glm::length_t at = 0; at < 4; ++at)
        {
            ASSERT_GE(veil.GetScroll()[at], 0.0f);
            ASSERT_LT(veil.GetScroll()[at], PrecipitationVeil::kPeriod * PrecipitationVeil::CellSize(PrecipitationVeil::kSheetDistance[at / 2]));
        }
    }
}

// A storm comes and goes without a jump, and its flakes are blurred the way they are blown.
TEST(PrecipitationVeil, AStormClosesInStepByStepAndSlantsWithTheWind)
{
    const auto view = Look(glm::vec3(0.0f, 100.0f, 0.0f), 40.0f);
    for (const f32 side : { 1.0f, -1.0f })
    {
        PrecipitationVeil veil;
        auto moment = Blowing(1.0f, 1.0f / 30.0f);
        moment.WindDirection = glm::vec3(side, 0.0f, 0.0f);
        for (const f32 intensity : { 1.0f, 0.0f })
        {
            moment.Intensity = intensity;
            for (int i = 0; i < 900; ++i)
            {
                const auto was = veil;
                veil.Update(Storm(), view, view, moment);
                EXPECT_LT(std::abs(veil.GetBanks().w - was.GetBanks().w), 0.25f) << "a tenth of the haze in a picture";
                EXPECT_LT(std::abs(veil.GetBanks().z - was.GetBanks().z), 0.1f);
            }
            if (intensity > 0.0f)
                EXPECT_GT(side * veil.GetBanks().z, 0.5f) << "blown to the side it is blurred to";
            else
                EXPECT_NEAR(veil.GetBanks().z, 0.0f, 1e-3f);
        }
    }
}

// A seam would jump over the picture when a sheet comes round, and a block that is laid out otherwise
// would read the fog's colours as snow.
TEST(PrecipitationVeil, TheShaderHasTheSamePeriodCellsAndBlock)
{
    const std::string veil = ReadShader("SnowVeil.glsl");
    EXPECT_NE(veil.find("const int SNOW_VEIL_PERIOD = 256;"), std::string::npos);
    EXPECT_FLOAT_EQ(PrecipitationVeil::kPeriod, 256.0f);
    EXPECT_NE(veil.find("const float SNOW_BANK_METRES = 900.0;"), std::string::npos);
    EXPECT_FLOAT_EQ(PrecipitationVeil::kBankMetres, 900.0f);
    EXPECT_NE(veil.find("float cells = distanceToSheet / 1.5;"), std::string::npos);
    EXPECT_FLOAT_EQ(PrecipitationVeil::CellSize(30.0f), 1.5f / 30.0f);

    EXPECT_EQ(offsetof(FogUBOData, SnowSheets), offsetof(FogUBOData, AirParams) + 16u);
    EXPECT_EQ(offsetof(FogUBOData, SnowScroll), offsetof(FogUBOData, SnowSheets) + 16u);
    EXPECT_EQ(offsetof(FogUBOData, SnowBanks), offsetof(FogUBOData, SnowScroll) + 16u);
    EXPECT_EQ(sizeof(FogUBOData), offsetof(FogUBOData, SnowBanks) + 16u);
    const std::string fog = ReadShader("FogCommon.glsl");
    sizet last = 0;
    for (const char* member : { "u_FogAirParams;", "u_FogSnowSheets;", "u_FogSnowScroll;", "u_FogSnowBanks;" })
    {
        const sizet at = fog.find(member);
        ASSERT_NE(at, std::string::npos) << member;
        EXPECT_GT(at, last) << member;
        last = at;
    }
    EXPECT_EQ(fog.find("vec4", last), fog.find("vec4", fog.find("};", last))) << "the block ends with the snow's";
}
