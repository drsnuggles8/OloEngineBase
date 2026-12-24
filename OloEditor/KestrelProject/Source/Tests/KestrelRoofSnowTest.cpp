// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// Snow on the roofs of placed buildings (#2165): a building is drawn as its model with snow while snow lies
// where it stands. That is presentation: no digest and no save knows it, and a loaded save shows the right
// roof at once. KestrelArtPipeline holds the models to the buildings' sizes; KestrelRoofsInGame photographs them.

#include "KestrelConstructionTestSupport.h"
#include "KestrelSceneSession.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Simulation/KestrelStateDigest.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Snow/SnowSurfaceMap.h"

#include <gtest/gtest.h>

#include <optional>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        namespace C = Construction;

        Ref<Scene> StartScene()
        {
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            EXPECT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            scene->PinGameContent();
            return scene;
        }

        // Frost, no wind, and this much water falling as snow in the next `hours`.
        void SetWeather(Scene& scene, f32 millimetres, u32 hours)
        {
            auto* weather = Weather::Find(scene);
            ASSERT_NE(weather, nullptr);
            auto& today = weather->Today;
            for (auto* sky : { &today.Station, &today.Summit })
            {
                sky->TemperatureC = -8.0f;
                sky->PrecipitationMm = millimetres;
                sky->CloudFraction = millimetres > 0.0f ? 1.0f : 0.5f;
                sky->WindMetresPerSecond = 0.5f;
            }
            today.PrecipitationStartHour = static_cast<u32>(Clock::Now(scene) % kSecondsPerDay / 3'600);
            today.PrecipitationHours = hours;
        }

        // An hour goes by, as in the running game, and the buildings are drawn.
        void PassAnHour(Scene& scene)
        {
            ASSERT_NO_FATAL_FAILURE(ConstructionFixture::AdvanceTo(scene, (Clock::Now(scene) / 3'600 + 1) * 3'600, 0));
            C::DrawBuildings(scene);
        }

        // The same depth of old snow everywhere.
        void LaySnow(Scene& scene, i32 millimetres)
        {
            auto* field = Snow::Find(scene);
            ASSERT_NE(field, nullptr);
            for (auto& cell : field->Grid.Cells())
            {
                cell.Snow = {};
                cell.Snow.Old = millimetres * cell.Snow.OldDensity;
            }
        }

        // A hut on the first ground beside the base that takes one.
        void PlaceHut(Scene& scene, u64& id)
        {
            const glm::vec2 base = FirstDescent::Metres(FirstDescent::kBase);
            for (f32 aside = 20.0f; aside <= 60.0f; aside += 5.0f)
            {
                auto command = C::BuildingAt(ContentRef::FromId("kestrel.building.hut"), 0, base.x + aside, base.y);
                const auto quote = C::QuotePlacement(scene, command);
                if (!quote.Verdict.Accepted)
                    continue;
                command.QuotedCost = quote.Cost;
                command.Uses = quote.Required;
                ASSERT_NO_FATAL_FAILURE(ConstructionFixture::Apply(scene, C::kPlace, command));
                id = C::Find(scene)->Records.Last().Id;
                return;
            }
            FAIL() << "no ground beside the base takes a hut";
        }
    } // namespace

    TEST(KestrelRoofSnow, ComesWithTheSnowAndGoesWhenLittleIsLeft)
    {
        EXPECT_FALSE(C::KeepsRoofSnow(false, 0.0f));
        EXPECT_FALSE(C::KeepsRoofSnow(false, 0.07f)) << "a dusting is no roof of snow";
        EXPECT_TRUE(C::KeepsRoofSnow(false, 0.09f));
        EXPECT_TRUE(C::KeepsRoofSnow(true, 0.05f)) << "it stays through a thaw's afternoon";
        EXPECT_FALSE(C::KeepsRoofSnow(true, 0.03f));
        EXPECT_LT(C::kRoofSnowUntil, C::kRoofSnowFrom) << "or roofs flicker at the limit";
    }

    TEST(KestrelRoofSnow, FollowsTheSnowAtTheBuildingAndIsNeitherSavedNorDigested)
    {
        ResetWaterSystems();
        auto scene = StartScene();
        scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = World::MidwinterStart() });
        GameModuleHost::GetActive()->StartWorld(*scene);
        auto& clock = Clock::Ensure(*scene);
        clock.Pacing.Speed = 0;
        clock.StepBudgetMicroseconds = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });

        ASSERT_NO_FATAL_FAILURE(LaySnow(*scene, 200));
        u64 hut = 0;
        ASSERT_NO_FATAL_FAILURE(PlaceHut(*scene, hut));
        EXPECT_FALSE(C::HasRoofSnow(*scene, hut)) << "without a window nothing is drawn";
        const auto digest = StateDigest::Compute(*scene);
        C::DrawBuildings(*scene);
        EXPECT_EQ(C::HasRoofSnow(*scene, hut), std::optional(true)) << "placed in the snow it has it from the start";
        EXPECT_EQ(StateDigest::Compute(*scene), digest) << "the simulation knows nothing of it";

        struct Step
        {
            i32 Millimetres;
            bool Roof;
            const char* Why;
        };
        ASSERT_NO_FATAL_FAILURE(SetWeather(*scene, 0.0f, 1));
        for (const auto& [millimetres, roof, why] : { Step{ 50, true, "less, but enough" }, Step{ 30, false, "melted" }, Step{ 65, false, "a dusting" },
                                                      Step{ 110, true, "enough again" }, Step{ 0, false, "bare ground" } })
        {
            SCOPED_TRACE(why);
            ASSERT_NO_FATAL_FAILURE(LaySnow(*scene, millimetres));
            EXPECT_NEAR(Snow::DepthAt(*scene, FirstDescent::Metres(FirstDescent::kBase)), static_cast<f32>(millimetres) * 0.001f, 1e-4f);
            ASSERT_NO_FATAL_FAILURE(PassAnHour(*scene));
            EXPECT_EQ(C::HasRoofSnow(*scene, hut), std::optional(roof));
        }

        // The first snowfall of a winter, hour by hour: the roof turns white once, when enough lies.
        ASSERT_NO_FATAL_FAILURE(SetWeather(*scene, 60.0f, 12));
        const glm::vec3 centre = C::Find(*scene)->Records.Last().Center;
        bool roof = false;
        u32 changes = 0;
        for (u32 hour = 0; hour < 10; ++hour)
        {
            SCOPED_TRACE(hour);
            ASSERT_NO_FATAL_FAILURE(PassAnHour(*scene));
            const f32 depth = Snow::DepthAt(*scene, { centre.x, centre.z });
            const bool expected = C::KeepsRoofSnow(roof, depth);
            EXPECT_EQ(C::HasRoofSnow(*scene, hut), std::optional(expected)) << depth << " m";
            changes += expected != roof ? 1u : 0u;
            roof = expected;
        }
        EXPECT_TRUE(roof) << "ten hours of heavy snowfall";
        EXPECT_EQ(changes, 1u);

        for (const i32 millimetres : { 300, 0 })
        {
            SCOPED_TRACE(millimetres);
            ASSERT_NO_FATAL_FAILURE(LaySnow(*scene, millimetres));
            const auto before = StateDigest::Compute(*scene);
            const auto save = SaveGameSerializer::CaptureSceneState(*scene);
            auto loaded = StartScene();
            ASSERT_TRUE(SaveGameSerializer::RestoreSceneState(*loaded, save));
            const SceneSession session(*loaded);
            EXPECT_EQ(StateDigest::Compute(*loaded), before);
            C::DrawBuildings(*loaded);
            EXPECT_EQ(C::HasRoofSnow(*loaded, hut), std::optional(millimetres > 0)) << "a loaded save shows the right roof at once";
        }
        EXPECT_FALSE(C::HasRoofSnow(*scene, hut + 1'000)) << "no such building";
    }

    // A film (docs/guides/play-and-film.md) has no Application. The systems then draw no
    // building, and the frame hook used to end before the snow: a green valley in January.
    TEST(KestrelRoofSnow, AFilmHasTheBuildingsAndTheSnowFromItsFirstFrame)
    {
        ResetWaterSystems();
        auto scene = StartScene();
        scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = World::MidwinterStart() });
        const auto* module = GameModuleHost::GetActive();
        module->StartWorld(*scene);
        auto& clock = Clock::Ensure(*scene);
        clock.Pacing.Speed = 0;
        clock.StepBudgetMicroseconds = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });
        ASSERT_NO_FATAL_FAILURE(LaySnow(*scene, 200));
        u64 hut = 0;
        ASSERT_NO_FATAL_FAILURE(PlaceHut(*scene, hut));
        const auto digest = StateDigest::Compute(*scene);

        module->PresentFrame(*scene, 1.0f / 60.0f);
        EXPECT_FALSE(C::HasRoofSnow(*scene, hut)) << "the control: a host with neither a window nor its own time draws nothing";
        EXPECT_FALSE(scene->GetSnowSurface());

        const GameModuleHost::ScopedFixedHostTime film;
        module->PresentFrame(*scene, 0.0f);
        EXPECT_EQ(C::HasRoofSnow(*scene, hut), std::optional(true));
        EXPECT_TRUE(scene->GetSnowSurface());
        EXPECT_EQ(StateDigest::Compute(*scene), digest) << "presenting changes no simulation state";
    }
} // namespace Kestrel::Tests
