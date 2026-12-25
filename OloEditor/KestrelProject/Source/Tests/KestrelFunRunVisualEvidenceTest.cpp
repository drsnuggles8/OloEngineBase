// OLO_TEST_LAYER: L6

// The toboggan run as the game shows it (#2185), in KestrelStart.olo's own valley: the slope before,
// the run built, people on it, its finish and hut, on a clear winter day, and the evening.
// Run in its own process with OLO_KESTREL_FUNRUN=vulkan or gl. Nothing is shown on screen.
// Writes PNGs into git-ignored OloEditor/assets/tests/visual/fun_run/.
// OLO_KESTREL_FUNRUN_FILM=1 writes numbered frames at the watch speed instead, 15 a second.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelFunRunTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Weather/KestrelWeather.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"

#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <cmath>
#include <format>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;
        using namespace ConstructionFixture;
        namespace F = FunRuns;

        constexpr int kWarmupFrames = 60; // sky, terrain pages and foliage settle

        struct View
        {
            std::string Name;
            glm::vec3 Eye{ 0.0f };
            glm::vec3 Target{ 0.0f };
        };
    } // namespace

    TEST(KestrelFunRunEvidence, ARunInTheStartValley)
    {
        const auto mode = Env::Get("OLO_KESTREL_FUNRUN");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_FUNRUN=vulkan or gl to capture the toboggan run";
        ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
        const bool vulkan = *mode == "vulkan";
        const bool film = !Env::Get("OLO_KESTREL_FUNRUN_FILM").value_or("").empty();
        VisualCaptureDevice device;
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL toboggan run"));

        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        // The HUD's scripts do not run here, so its canvases would only show placeholders.
        TArray<Entity> canvases;
        for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
            canvases.Add(Entity{ entity, scene.Raw() });
        for (Entity canvas : canvases)
            scene->DestroyEntity(canvas);
        scene->PinGameContent();
        scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = Kestrel::World::MidwinterStart() });
        auto& clock = Clock::Ensure(*scene);
        clock.Pacing.Speed = 0;
        clock.StepBudgetMicroseconds = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });

        scene->SetGridVisible(false);
        scene->SetWorldAxisHelperVisible(false);
        scene->SetLightGizmosVisible(false);
        scene->SetIs3DModeEnabled(true);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        SceneTransition::ApplySceneRenderSettings(*scene);
        Entity camera = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(camera);
        const auto frame = [&](const View& view, f32 step)
        {
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = scene->AbsoluteToRebased(view.Eye);
            transform.SetRotation(glm::quatLookAt(glm::normalize(view.Target - view.Eye), glm::vec3(0, 1, 0)));
            GuestCrowd::Present(*scene, step, true);
            WinterLook::Present(*scene, step); // the simulation's snow on the ground
            scene->OnUpdateRuntime(Timestep{ step });
        };
        const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/fun_run";
        const std::string backend = vulkan ? "Vulkan" : "OpenGL";
        const auto shoot = [&](const View& view, const std::string& variant = "")
        {
            for (int i = 0; i < kWarmupFrames; ++i)
                device.Frame([&]()
                             { frame(view, 1.0f / 60.0f); });
            const auto file = directory / ("FunRun" + variant + "_" + backend + "_" + view.Name + ".png");
            auto pixels = CaptureUIComposite(file);
            const f64 luminance = MeanLuminance(pixels, 0, 0, kCaptureWidth, kCaptureHeight);
            std::cout << "[FunRun] " << file.filename().string() << " mean_luminance=" << luminance << '\n';
            EXPECT_GT(luminance, 5.0) << view.Name << " is black";
            EXPECT_LT(luminance, 250.0) << view.Name << " is blown out";
            return pixels;
        };

        // Orders and time pass without a picture: a step that renders outside a frame would leave the
        // far trees' atlas empty on Vulkan.
        const auto order = [&](std::string_view name, const auto& payload)
        {
            scene->SetRenderingEnabled(false);
            Apply(*scene, name, payload);
            scene->SetRenderingEnabled(true);
        };
        const auto advance = [&](u64 when)
        {
            scene->SetRenderingEnabled(false);
            AdvanceTo(*scene, when, 0);
            scene->SetRenderingEnabled(true);
        };

        // The first pictures come before anything is built, as in the game.
        const auto command = ValleyRun(*scene);
        const auto quote = C::GetRunPreview(*scene, command);
        ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
        const auto& laid = quote.Laid.Line;
        const auto on = [&](i32 step, f32 above)
        {
            const auto& at = laid[std::clamp(step, 0, laid.Num() - 1)];
            return glm::vec3(static_cast<f32>(at.X), static_cast<f32>(at.Height), static_cast<f32>(at.Z)) * 0.01f + glm::vec3(0.0f, above, 0.0f);
        };
        const auto strategy = [&](std::string name, glm::vec3 focus, f32 distance)
        { return View{ std::move(name), focus + distance * glm::vec3(0.0f, std::sin(0.7f), std::cos(0.7f)), focus }; };
        const i32 last = laid.Num() - 1;
        const auto curve = std::ranges::find_if(quote.Laid.Pieces, [&](const F::Piece& piece)
                                                { return piece.Kind == F::PieceKind::Curve && piece.First > last / 2; });
        ASSERT_NE(curve, quote.Laid.Pieces.end());
        const i32 bend = (curve->First + curve->Last) / 2;
        const auto waves = std::ranges::find(quote.Laid.Pieces, F::PieceKind::Waves, &F::Piece::Kind);
        ASSERT_NE(waves, quote.Laid.Pieces.end());
        const std::vector<View> views{
            strategy("Strategy600m", on(last / 2, 0.0f), 600.0f),
            strategy("Curve_Strategy60m", on(bend, 0.0f), 60.0f),
            { "Curve_EyeHeight", on(bend + 14, 1.8f), on(bend, 0.6f) },
            { "Waves_EyeHeight", on(waves->Last + 8, 2.2f), on(waves->First, 0.2f) },
            strategy("Finish_Strategy45m", on(last, 0.0f), 45.0f),
            { "Start_EyeHeight", on(9, 2.4f), on(0, 0.8f) },
        };
        scene->SetRenderingEnabled(true);
        for (int i = 0; i < 4; ++i)
            device.Frame([&]()
                         { frame(views[0], 1.0f / 60.0f); });

        ASSERT_NO_FATAL_FAILURE(order(F::kBuild, command));
        const u64 id = C::Find(*scene)->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(order(C::kTest, C::ObjectCommand{ id }));
        ASSERT_NO_FATAL_FAILURE(advance((Clock::Now(*scene) + C::Find(*scene)->TestDurationSeconds + 59) / 60 * 60));
        ASSERT_NO_FATAL_FAILURE(order(C::kOpen, C::ObjectCommand{ id }));
        // A clear day on which people come.
        u64 today = 0;
        for (u64 day = Clock::Now(*scene) / kSecondsPerDay + 1, end = day + 40; day < end && today == 0; ++day)
        {
            ASSERT_NO_FATAL_FAILURE(advance(day * kSecondsPerDay + 11 * 3'600 + 600));
            const auto sky = Weather::Sample(*scene, { on(0, 0.0f).x, 0.0f, on(0, 0.0f).z });
            ASSERT_TRUE(sky);
            const auto census = Guests::CensusOf(*Guests::Find(*scene));
            if (sky->CloudFraction < 0.25f && Climate::Kind(*sky) == Climate::Precipitation::None && census.AtRuns > 20)
                today = day * kSecondsPerDay;
        }
        ASSERT_NE(today, 0u) << "no clear day with people on the run in 40 days";
        std::cout << "[FunRun] people at the run: " << Guests::CensusOf(*Guests::Find(*scene)).AtRuns << '\n';

        if (film)
        {
            // The last stretch, in the open: from beside the finish up to the last bend.
            const View view{ "Film", on(last, 7.0f) + glm::vec3(16.0f, 0.0f, 10.0f), on(last - 24, 1.0f) };
            for (int i = 0; i < kWarmupFrames; ++i)
                device.Frame([&]()
                             { frame(view, 1.0f / 60.0f); });
            ASSERT_NO_FATAL_FAILURE(order(Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
            for (u32 i = 0; i < 450; ++i)
            {
                device.Frame([&]()
                             { frame(view, 1.0f / 15.0f); });
                ASSERT_FALSE(CaptureUIComposite(directory / "film" / std::format("{:05}.png", i)).empty());
            }
            return;
        }

        // The light of a new hour takes a few seconds to settle.
        for (int i = 0; i < 2 * kWarmupFrames; ++i)
            device.Frame([&]()
                         { frame(views[0], 1.0f / 60.0f); });
        for (const View& view : views)
            shoot(view);
        // Close to somebody on a sled, and to a pair on the way up.
        const auto portrait = [&](Guests::Activity act, std::string name)
        {
            for (u32 minute = 0; minute < 30; ++minute)
            {
                for (const auto& guest : Guests::Find(*scene)->Present)
                {
                    if (guest.Act != act || guest.Since + 20 > Clock::Now(*scene) || guest.WakeAt < Clock::Now(*scene) + 20)
                        continue;
                    const u64 serial = guest.Id & ~Lifts::kGuestRiderBit;
                    for (int i = 0; i < 4; ++i)
                        device.Frame([&]()
                                     { frame(views[1], 1.0f / 60.0f); });
                    for (const auto& body : GuestCrowd::Members(*scene))
                    {
                        for (const auto& member : body)
                        {
                            if (member.StableID != serial)
                                continue;
                            const glm::vec3 at = scene->RebasedToAbsolute(glm::vec3(member.Transform[3]));
                            const glm::vec3 ahead = glm::normalize(glm::vec3(member.Transform[2]));
                            const glm::vec3 side(ahead.z, 0.0f, -ahead.x);
                            // From the bed ahead of a rider, clear of the walls; from beside somebody on foot.
                            const bool rides = act == Guests::Activity::Sledding;
                            const glm::vec3 eye = rides ? 4.5f * ahead + 0.6f * side + glm::vec3(0.0f, 2.2f, 0.0f) : 4.0f * ahead + 3.0f * side + glm::vec3(0.0f, 1.8f, 0.0f);
                            shoot({ name, at + eye, at + glm::vec3(0.0f, 0.6f, 0.0f) });
                            return;
                        }
                    }
                }
                ASSERT_NO_FATAL_FAILURE(advance(Clock::Now(*scene) / 60 * 60 + 60));
            }
            ADD_FAILURE() << "nobody for " << name;
        };
        portrait(Guests::Activity::Sledding, "Rider_Close");
        portrait(Guests::Activity::OnFoot, "Climber_Close");

        const RenderingPath authored = scene->GetRenderingPath();
        for (const RenderingPath path : { RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred })
        {
            scene->SetRenderingPath(path);
            SceneTransition::ApplySceneRenderSettings(*scene);
            shoot(views[1], "_" + std::string(ToToken(path)));
        }
        scene->SetRenderingPath(authored);
        SceneTransition::ApplySceneRenderSettings(*scene);

        ASSERT_NO_FATAL_FAILURE(advance(today + 16 * 3'600 + 45 * 60));
        shoot(views[1], "Evening");
        const auto with = shoot(views[4], "Evening");
        // The same second without the run.
        ASSERT_NO_FATAL_FAILURE(order(C::kClose, C::ObjectCommand{ id }));
        ASSERT_NO_FATAL_FAILURE(order(C::kDemolish, C::ObjectCommand{ id }));
        const u64 differing = DifferingPixels(shoot(views[4], "OffEvening"), with);
        std::cout << "[FunRun] differing_pixels=" << differing << '\n';
        EXPECT_GT(differing, 20'000u) << "the run is not in the picture";
    }
} // namespace Kestrel::Tests
