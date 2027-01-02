// OLO_TEST_LAYER: L6

// Headless 1920x1080 captures of where a hut stands well (#2318) on the real start scene: the build tool's line at the
// best and the worst place near the first slope, and a hut with its panel before and after its extension. Run in its own
// process with OLO_KESTREL_HUT_SPOT_VISUAL=gl or vulkan. No window is shown. The PNGs
// (KestrelHutSpot_<Backend>_<View>.png) go to git-ignored OloEditor/assets/tests/visual/; look at them.
// OLO_KESTREL_HUT_SPOT_SCHOOL=1 takes a ski school instead: planned with a practice meadow and without one, and built.

#include "OloEnginePCH.h"

#include "KestrelTestSupport.h"
#include "KestrelVisualCapture.h"

#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionComponent.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Presentation/BuildPreview.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Time/KestrelClockComponent.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Asset/AssetManager.h"
#include "OloEngine/Core/Environment.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    TEST(KestrelHutSpotVisualEvidence, TheToolSaysWhatASpotIsWorthAndAHutIsExtended)
    {
#if OLO_ENABLE_CSHARP_SCRIPTING
        const auto mode = Env::Get("OLO_KESTREL_HUT_SPOT_VISUAL");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_HUT_SPOT_VISUAL=gl or vulkan to capture a hut's spot and its extension";
        const bool vulkan = *mode == "vulkan";
        const std::string backend = vulkan ? "Vulkan" : "OpenGL";

        const std::filesystem::path editorRoot = ProjectDirectory().parent_path();
        struct RestoreCwd
        {
            std::filesystem::path Path = std::filesystem::current_path();
            ~RestoreCwd()
            {
                std::error_code ignored;
                std::filesystem::current_path(Path, ignored);
            }
        } restoreCwd;
        std::filesystem::current_path(editorRoot);

        VisualCaptureDevice device;
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL hut spot capture"));
        ASSERT_TRUE(StartScriptRuntimeOnce());

        auto scene = Scene::Create();
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets" / "Scenes" / "KestrelStart.olo"));
        scene->SetIs3DModeEnabled(true);
        scene->SetRenderingEnabled(false);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        scene->PinGameContent();
        scene->PrepareNewGameWorld(BareJanuary());
        scene->OnRuntimeStart();
        struct StopRuntimeOnExit
        {
            Ref<Scene>& Target;
            ~StopRuntimeOnExit()
            {
                Target->OnRuntimeStop();
            }
        } stopRuntime{ scene };

        auto& clock = *Clock::Find(*scene);
        clock.StepBudgetMicroseconds = 0;
        clock.Pacing.Speed = 0;
        const auto frame = [&]
        { scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); };
        const auto apply = [&](std::string_view command, const auto& payload)
        {
            const auto receipt = scene->GetGameState().Commands.Submit(*scene, command, payload);
            ASSERT_TRUE(receipt.Accepted) << command << ": " << receipt.Reason;
            frame();
            const auto outcome = scene->GetGameState().Commands.GetOutcome(receipt.Id);
            ASSERT_EQ(outcome.Status, GameCommandStatus::Applied) << command << ": " << outcome.Reason;
        };
        frame();
        const u64 noon = 12 * 3'600;
        ASSERT_NO_FATAL_FAILURE(apply(Clock::kAdvanceToCommand, AdvanceToCommand{ noon, 0, 0 }));
        for (u32 i = 0; i < 20'000 && Clock::Now(*scene) < noon; ++i)
            frame();
        ASSERT_EQ(Clock::Now(*scene), noon);

        const bool schools = Env::IsTruthy("OLO_KESTREL_HUT_SPOT_SCHOOL");
        const auto hutAt = [&](glm::vec2 at)
        {
            auto hut = Construction::BuildingAt(ContentRef::FromId(schools ? "kestrel.building.ski_school" : "kestrel.building.hut"), 0, at.x, at.y);
            const auto quote = Construction::QuotePlacement(*scene, hut);
            hut.QuotedCost = quote.Cost;
            hut.Uses = quote.Required;
            return std::pair{ hut, quote };
        };
        ScriptClass checks("Kestrel.UI", "ThemeChecks");
        MonoMethod* prepareStage = checks.GetMethod("PrepareVisualStage", 3);
        MonoMethod* planHut = checks.GetMethod("PlanHut", 4);
        MonoMethod* lookAt = checks.GetMethod("LookAt", 4);
        ASSERT_NE(prepareStage, nullptr);
        ASSERT_NE(planHut, nullptr);
        ASSERT_NE(lookAt, nullptr);
        const auto capture = [&](const char* view, MonoMethod* point, glm::vec3 at, f32 distance, u64 selected)
        {
            i32 theme = 0, stage = selected != 0 ? 8 : 14;
            void* staged[3] = { &selected, &theme, &stage };
            bool threw = false;
            (void)checks.InvokeMethod(nullptr, prepareStage, staged, &threw);
            EXPECT_FALSE(threw) << view;
            void* place[4] = { &at.x, &at.y, &at.z, &distance };
            (void)checks.InvokeMethod(nullptr, point, place, &threw);
            EXPECT_FALSE(threw) << view;
            for (u32 i = 0; i < 1'000 && clock.Rate.SolarHandoff; ++i)
                frame();
            for (int i = 0; i < 60; ++i)
                frame();
            scene->SetRenderingEnabled(true);
            for (int i = 0; i < 90; ++i)
            {
                AssetManager::SyncWithAssetThread();
                device.Frame([&]
                             {
                    Construction::DrawBuildings(*scene); // the game does it itself, a capture has no Application
                    GuestCrowd::Present(*scene, 1.0f / 60.0f, true);
                    WinterLook::Present(*scene, 1.0f / 60.0f);
                    frame(); });
            }
            scene->SetRenderingEnabled(false);
            const auto path = editorRoot / "assets" / "tests" / "visual" / ("KestrelHutSpot_" + backend + "_" + view + ".png");
            std::cout << "[HutSpot] " << path.string() << '\n';
            EXPECT_FALSE(CaptureUIComposite(path).empty()) << view;
        };
        if (schools)
        {
            MonoMethod* planSchool = checks.GetMethod("PlanSchool", 4);
            ASSERT_NE(planSchool, nullptr);
            const auto tech = ContentRef::FromId("kestrel.tech.ski_school");
            ASSERT_NO_FATAL_FAILURE(apply(Research::kResearchCommand, Research::ResearchCommand{ tech, Content::ForScene(*scene)->Find(tech)->GetInteger("ResearchCost").value() }));
            GuestCrowd::Present(*scene, 1.0f / 60.0f, false);
            std::optional<glm::vec3> with, without;
            const glm::vec2 middle = FirstDescent::Metres(FirstDescent::kBase);
            for (f32 out = 20.0f; out <= 600.0f && !(with && without); out += 20.0f)
            {
                for (f32 angle = 0.0f; angle < 6.2f && !(with && without); angle += 0.5f)
                {
                    const glm::vec2 at = middle + out * glm::vec2(std::sin(angle), std::cos(angle));
                    const auto [school, quote] = hutAt(at);
                    if (!quote.Verdict.Accepted || quote.Pads.IsEmpty())
                        continue;
                    const glm::vec3 place(at.x, quote.Pads[0].Level, at.y);
                    const auto practice = BuildPreview::PracticeAt(*scene, school.Definition, place, 0.0f);
                    ASSERT_TRUE(practice.Known);
                    if (practice.Found() && !with)
                        with = place;
                    if (practice.Meadows.empty() && !without)
                        without = place;
                }
            }
            ASSERT_TRUE(with);
            EXPECT_TRUE(without) << "every place in the valley has a meadow";
            capture("Meadow", planSchool, *with, 130.0f, 0);
            if (without)
                capture("NoMeadow", planSchool, *without, 130.0f, 0);
            ASSERT_NO_FATAL_FAILURE(apply(Construction::kPlace, hutAt({ with->x, with->z }).first));
            capture("School", lookAt, *with, 130.0f, Construction::Find(*scene)->Records.Last().Id);
            return;
        }
        glm::vec3 best(0.0f), worst(0.0f);
        i32 most = -1, least = 1'000;
        const glm::vec2 base = FirstDescent::Metres(FirstDescent::kBase);
        for (f32 x = -400.0f; x <= 400.0f; x += 40.0f)
        {
            for (f32 z = -400.0f; z <= 400.0f; z += 40.0f)
            {
                const glm::vec2 at = base + glm::vec2(x, z);
                const auto [hut, quote] = hutAt(at);
                if (!quote.Verdict.Accepted || quote.Pads.IsEmpty())
                    continue;
                const auto spot = Guests::LookAtSpot(*scene, at.x, at.y, 0.0f, quote.Pads[0].Level);
                if (!spot)
                    continue;
                const i32 worth = static_cast<i32>(spot->SunHours() * 100 + spot->View);
                const glm::vec3 place(at.x, quote.Pads[0].Level, at.y);
                if (worth > most)
                {
                    most = worth;
                    best = place;
                }
                if (worth < least)
                {
                    least = worth;
                    worst = place;
                }
            }
        }
        ASSERT_GT(most, least) << "no place differs from another";
        std::cout << "[HutSpot] backend=" << backend << " path=" << ToToken(Renderer3D::GetRendererSettings().Path) << " best " << most << " worst " << least << '\n';

        capture("GoodSpot", planHut, best, 110.0f, 0);
        capture("BadSpot", planHut, worst, 110.0f, 0);

        ASSERT_NO_FATAL_FAILURE(apply(Construction::kPlace, hutAt({ best.x, best.z }).first));
        const u64 hut = Construction::Find(*scene)->Records.Last().Id;
        capture("Hut", lookAt, best, 35.0f, hut);
        ASSERT_NO_FATAL_FAILURE(apply(Construction::kExtend, Construction::ObjectCommand{ hut }));
        capture("HutExtended", lookAt, best, 35.0f, hut);
#else
        GTEST_SKIP() << "C# scripting disabled in this build";
#endif
    }
} // namespace Kestrel::Tests
