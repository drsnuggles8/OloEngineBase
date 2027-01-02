// OLO_TEST_LAYER: Functional
//
// What takes the light of a cloudy sky from the snow beside it (#2359): houses, lift stations, towers and
// people, and nothing that is not there. The shade itself: AmbientOccluder.* and KestrelCloudyShade.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/SkyShade.h"

#include "OloEngine/Atmosphere/TimeOfDaySystem.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/ScenePresentationOverride.h"

#include <glm/gtc/matrix_transform.hpp>
#include <gtest/gtest.h>

#include <array>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    class KestrelSkyShade : public KestrelSceneTest
    {
    };

    TEST_F(KestrelSkyShade, HousesLiftsAndPeopleStandOnTheSnow)
    {
        LiftVisuals::World lifts;
        EXPECT_TRUE(SkyShade::Collect(*m_Scene, lifts, {}).IsEmpty()) << "a scene without a site";

        auto& site = m_Scene->CreateEntity("Site").AddComponent<KestrelConstructionComponent>();
        Construction::Record hut;
        hut.Id = 1;
        hut.Kind = Construction::Kind::Building;
        hut.Center = { 100.0f, 503.0f, -200.0f };
        hut.Size = { 12.0f, 6.0f, 8.0f };
        hut.TargetHeight = glm::half_pi<f32>(); // a building's heading
        site.Records.Add(hut);
        hut.Id = 2;
        hut.Present = false; // undone
        site.Records.Add(hut);
        hut.Id = 3;
        hut.Present = true;
        hut.Kind = Construction::Kind::Trail;
        site.Records.Add(hut);

        const glm::mat4 tower = glm::translate(glm::mat4(1.0f), { 0.0f, 500.0f, 50.0f });
        lifts.Lines[7].Hides.Add(SkyShade::Tower(tower, 1.48f, 11.0f));
        const std::array<InstanceData, 2> crowd{ InstanceData{ .Transform = glm::translate(glm::mat4(1.0f), { 3.0f, 501.0f, 4.0f }) },
                                                 InstanceData{ .Transform = glm::translate(glm::mat4(1.0f), { 5.0f, 501.0f, 4.0f }) } };
        const std::array<std::span<const InstanceData>, 2> bodies{ std::span<const InstanceData>(crowd), {} };

        const auto all = SkyShade::Collect(*m_Scene, lifts, bodies);
        ASSERT_EQ(all.Num(), 4) << "the hut, the tower and two guests";
        EXPECT_NEAR(all[0].Center.y + all[0].HalfExtents.y, 506.0f, 1e-3f) << "the hut's roof";
        EXPECT_LT(all[0].Center.y - all[0].HalfExtents.y, 500.0f) << "no light under a hut on a slope";
        const glm::mat4 turned = glm::rotate(glm::mat4(1.0f), hut.TargetHeight, { 0.0f, 1.0f, 0.0f });
        EXPECT_NEAR(glm::distance(all[0].AxisX, glm::vec2(turned[0].x, turned[0].z)), 0.0f, 1e-4f) << "the shade turns with the hut";
        EXPECT_NEAR(all[1].Center.y - all[1].HalfExtents.y, 500.0f, 1e-3f) << "a tower stands on the snow";
        EXPECT_NEAR(all[1].Center.y + all[1].HalfExtents.y, 511.0f, 1e-3f);
        EXPECT_LT(all[1].Density, 0.7f) << "the sky shows through a lattice";
        EXPECT_NEAR(all[2].Center.y - all[2].HalfExtents.y, 501.0f, 1e-3f) << "feet on the snow";
        EXPECT_NEAR(all[3].Center.x, 5.0f, 1e-3f);

        // The scene keeps them for the renderer until the next time.
        m_Scene->SetAmbientOccluders(all);
        EXPECT_EQ(m_Scene->GetAmbientOccluders().Num(), 4);
    }

    TEST_F(KestrelSkyShade, OnlyAClosedSkyOfThisGameIsShaded)
    {
        Construction::Record hut;
        hut.Id = 1;
        hut.Present = true;
        hut.Kind = Construction::Kind::Building;
        hut.Size = { 12.0f, 6.0f, 8.0f };
        m_Scene->CreateEntity("Site").AddComponent<KestrelConstructionComponent>().Records.Add(hut);
        Entity sky = m_Scene->CreateEntity("Sky");
        sky.AddComponent<TimeOfDayComponent>();
        auto& weather = sky.AddComponent<WeatherStateComponent>();
        weather.m_BlendedValid = true;
        weather.m_Blended.SunDimming = 0.9f;
        const LiftVisuals::World lifts;

        SkyShade::Present(*m_Scene, lifts, {});
        EXPECT_EQ(TimeOfDaySystem::ClosedSky(*m_Scene), 0.0f) << "another game's clouds change nothing";
        EXPECT_TRUE(m_Scene->GetAmbientOccluders().IsEmpty());

        m_Scene->SetClosedSkyShade(true);
        SkyShade::Present(*m_Scene, lifts, {});
        EXPECT_GT(TimeOfDaySystem::ClosedSky(*m_Scene), 0.99f);
        EXPECT_EQ(m_Scene->GetAmbientOccluders().Num(), 1);

        weather.m_Blended.SunDimming = 0.1f;
        SkyShade::Present(*m_Scene, lifts, {});
        EXPECT_TRUE(m_Scene->GetAmbientOccluders().IsEmpty()) << "a clear day collects nothing";

        // A picture with an overcast sky of its own, taken on that clear day, and the other way round.
        weather.m_PresetOvercast.SunDimming = 0.9f;
        ScenePresentationOverride picture;
        picture.Weather.emplace().State = WeatherStateId::Overcast;
        ASSERT_TRUE(m_Scene->SetPresentationOverride(picture));
        SkyShade::Present(*m_Scene, lifts, {});
        EXPECT_EQ(m_Scene->GetAmbientOccluders().Num(), 1) << "the picture's clouds";
        EXPECT_FLOAT_EQ(weather.m_Blended.SunDimming, 0.1f) << "and the game keeps its own";
        picture.Weather->SunDimming = 0.0f;
        ASSERT_TRUE(m_Scene->SetPresentationOverride(picture));
        weather.m_Blended.SunDimming = 0.9f;
        SkyShade::Present(*m_Scene, lifts, {});
        EXPECT_TRUE(m_Scene->GetAmbientOccluders().IsEmpty()) << "a clear picture on a cloudy day";
        ASSERT_TRUE(m_Scene->SetPresentationOverride(std::nullopt));
        SkyShade::Present(*m_Scene, lifts, {});
        EXPECT_EQ(m_Scene->GetAmbientOccluders().Num(), 1);
    }

    // The module presents every scene that is open, also one that is not this game's.
    TEST_F(KestrelSkyShade, AnotherGamesSceneIsNotAskedFor)
    {
        GuestCrowd::Present(*m_Scene, 0.0f, false);
        EXPECT_FALSE(m_Scene->HasClosedSkyShade()) << "a scene without anything of KESTREL";

        m_Scene->CreateEntity("Site").AddComponent<KestrelConstructionComponent>();
        GuestCrowd::Present(*m_Scene, 0.0f, false);
        EXPECT_TRUE(m_Scene->HasClosedSkyShade()) << "a resort";
    }

    TEST_F(KestrelSkyShade, TheShadeGoesWithItsWorld)
    {
        const std::vector<u8> save = SaveGameSerializer::CaptureSceneState(*m_Scene);
        TArray<AmbientOccluder> boxes;
        boxes.Add({ { 5'000.0f, 10.0f, -3'000.0f }, glm::vec3(2.0f) });
        m_Scene->SetAmbientOccluders(boxes);
        m_Scene->SetClosedSkyShade(true);

        m_Scene->RebaseOrigin({ -4'096.0f, 0.0f, 2'048.0f });
        ASSERT_EQ(m_Scene->GetAmbientOccluders().Num(), 1);
        EXPECT_NEAR(glm::distance(m_Scene->GetAmbientOccluders()[0].Center, glm::vec3(904.0f, 10.0f, -952.0f)), 0.0f, 1e-3f);

        ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*m_Scene, save));
        EXPECT_TRUE(m_Scene->GetAmbientOccluders().IsEmpty()) << "houses of the game before";
        EXPECT_FALSE(m_Scene->HasClosedSkyShade()) << "the loaded game asks for itself";
    }

    TEST_F(KestrelSkyShade, AStationStandsAsItsLineRuns)
    {
        const glm::mat4 frame = glm::rotate(glm::translate(glm::mat4(1.0f), { 10.0f, 500.0f, 20.0f }), glm::half_pi<f32>(), { 0.0f, 1.0f, 0.0f });
        const auto house = SkyShade::Station(frame, BoundingBox({ -4.0f, -2.1f, -3.0f }, { 6.0f, 6.4f, 5.0f }));
        EXPECT_NEAR(glm::distance(house.AxisX, glm::vec2(0.0f, -1.0f)), 0.0f, 1e-4f);
        EXPECT_NEAR(glm::distance(house.HalfExtents, glm::vec3(5.0f, 3.95f, 4.0f)), 0.0f, 1e-3f);
        EXPECT_NEAR(glm::distance(house.Center, glm::vec3(11.0f, 502.45f, 19.0f)), 0.0f, 1e-3f) << "one metre off its post both ways";
    }
} // namespace Kestrel::Tests
