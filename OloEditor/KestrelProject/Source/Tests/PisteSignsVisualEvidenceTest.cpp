// OLO_TEST_LAYER: L6

// The signs on the slopes as the game shows them (#2186): KestrelStart.olo's own valley, a
// rope tow with three runs built through the player's commands, and the markers, signposts and
// ropes that the game puts there by itself. Names of 3, 15 and 40 letters are looked at from 3 m
// and 15 m, from both sides, and from the strategy camera.
// Run in its own process with OLO_KESTREL_SIGNS=vulkan or gl. Nothing is shown on screen.
// Writes PNGs into git-ignored OloEditor/assets/tests/visual/signs/.
// OLO_KESTREL_SIGNS_COST=1 measures instead: the draws and the time of a frame with and without
// the signs of a resort with a thousand markers. A developer GPU only reports a trend.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Signs/PisteSigns.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Weather/KestrelWeather.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Debug/RendererProfiler.h"
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;
        using namespace ConstructionFixture;
        namespace Net = PisteNetwork;

        constexpr u64 kDay = 24 * 3600;
        constexpr u64 kHour = 11 * 3600;
        constexpr u64 kFirstDay = 55; // from 6 January 1960: the sun clears the ridge by then
        constexpr int kWarmupFrames = 90;
        constexpr std::string_view kShort = "Alm";
        constexpr std::string_view kUmlaut = "\xC3\x9C" // U umlaut
                                             "bergossene Alm";
        constexpr std::string_view kLong = "Donaudampfschifffahrtsgesellschaftsrinne"; // 40 letters
        static_assert(kLong.size() == 40);

        struct View
        {
            std::string Name;
            glm::vec3 Eye;
            glm::vec3 Target;
        };

        void Rename(Net::TrailCommand& trail, std::string_view name)
        {
            trail.Name.fill('\0');
            std::ranges::copy(name, trail.Name.begin());
        }

        void Build(Scene& scene, Net::TrailCommand trail)
        {
            const auto quote = C::GetTrailPreview(scene, trail);
            ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
            trail.QuotedCost = quote.Cost;
            trail.TerrainSource = quote.Required.TerrainSource;
            trail.ForestSource = quote.Required.ForestSource;
            Apply(scene, Net::kBuildTrail, trail);
        }

        Net::TrailCommand Sketch(std::string_view name, std::string_view rating, Net::Id from, std::initializer_list<Net::Point> points)
        {
            Net::TrailCommand trail;
            trail.Work = ContentRef::FromId("kestrel.work.trail");
            trail.Advertised = ContentRef::FromId(rating);
            trail.From = from;
            for (const auto point : points)
            {
                trail.WidthsCm[trail.Count] = 1'200u;
                trail.Points[trail.Count++] = point;
            }
            Rename(trail, name);
            return trail;
        }

        // Twelve long unbound runs side by side: about a thousand markers.
        void AddManyRuns(Scene& scene)
        {
            constexpr i32 count = 12;
            constexpr i32 pieces = 4;
            constexpr i32 length = 43'000;
            constexpr std::array<std::string_view, 3> ratings{ "kestrel.piste_rule.eu_blue", "kestrel.piste_rule.eu_red", "kestrel.piste_rule.eu_black" };
            Net::Id node = 5'000;
            Net::Id segment = 5'000;
            for (i32 run = 0; run < count; ++run)
            {
                Net::PisteEdit piste;
                piste.Key = static_cast<Net::Id>(100 + run);
                const i32 x = -60'000 + run * 7'000;
                for (i32 i = 0; i <= pieces; ++i)
                {
                    const Net::Point at{ x + (i % 2) * 1'500, 40'000 + i * length };
                    Apply(scene, Net::kEditNode, Net::Node{ node, at, i == 0 || i == pieces ? Net::NodeKind::Access : Net::NodeKind::Junction });
                    if (i > 0)
                    {
                        Net::CorridorEdit corridor;
                        corridor.Edge = { segment, node - 1, node, 72, 100 };
                        corridor.SampleCount = 2;
                        corridor.Samples[0] = { { x + ((i - 1) % 2) * 1'500, 40'000 + (i - 1) * length }, 0, 2'400 };
                        corridor.Samples[1] = { at, 0, 2'400 };
                        Apply(scene, Net::kEditCorridor, corridor);
                        piste.Segments[piste.SegmentCount++] = segment++;
                    }
                    ++node;
                }
                const auto rating = ratings[static_cast<sizet>(run) % ratings.size()];
                std::ranges::copy(std::format("Long run {}", run), piste.Name.begin());
                std::ranges::copy(rating, piste.Assessed.begin());
                std::ranges::copy(rating, piste.Advertised.begin());
                std::ranges::copy(rating, piste.Current.begin());
                Apply(scene, Net::kEditPiste, piste);
            }
        }
    } // namespace

    TEST(KestrelPisteSignsEvidence, NamesOnTheSlopesOfTheStartValley)
    {
        const auto mode = Env::Get("OLO_KESTREL_SIGNS");
        if (!mode || mode->empty())
            GTEST_SKIP() << "Set OLO_KESTREL_SIGNS=vulkan or gl to capture the signs in the start valley";
        ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
        const bool vulkan = *mode == "vulkan";
        const bool cost = Env::IsTruthy("OLO_KESTREL_SIGNS_COST");

        VisualCaptureDevice device;
        ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL signs in the start valley"));

        auto scene = Scene::Create();
        scene->SetRenderingEnabled(false);
        ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
        // The HUD's scripts do not run here, so its canvases would only show placeholders.
        TArray<Entity> canvases;
        for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
            canvases.Add(Entity{ entity, scene.Raw() });
        for (Entity canvas : canvases)
            scene->DestroyEntity(canvas);
        {
            auto sites = scene->GetAllEntitiesWith<KestrelConstructionComponent>();
            ASSERT_NE(sites.begin(), sites.end());
            sites.get<KestrelConstructionComponent>(*sites.begin()).OpeningCapital = 30'000'000;
        }
        scene->PinGameContent();
        auto& start = Clock::Ensure(*scene);
        start.StartYear = 1960;
        start.StartMonth = 1;
        start.StartDay = 6;
        scene->PrepareNewGameWorld({});
        auto& clock = Clock::Ensure(*scene);
        clock.Pacing.Speed = 0;
        clock.StepBudgetMicroseconds = 0;
        scene->OnUpdateRuntime(Timestep{ 0.0f });

        // The first descent's tow and its run, and two more from the top and from the first bend.
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, FirstDescent::kMorning, 0));
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, LiftTool::kBuildCommand, FirstDescent::Tow(*scene)));
        const auto* site = C::Find(*scene);
        const auto built = LiftTool::FindBuilt(*scene, site->Records.Last().Id);
        ASSERT_TRUE(built);
        auto meadow = FirstDescent::Run(*scene, *built);
        Rename(meadow, kUmlaut);
        ASSERT_NO_FATAL_FAILURE(Build(*scene, meadow));
        const u64 meadowRun = site->Records.Last().Id;
        const Net::Id bend = site->Records.Last().Trail.FirstNode + 1;
        ASSERT_NO_FATAL_FAILURE(Build(*scene, Sketch(kShort, "kestrel.piste_rule.eu_red", built->Top, { { 34'200, -207'000 }, { 30'200, -207'000 }, { 30'200, -190'000 } })));
        const u64 shortRun = site->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(Build(*scene, Sketch(kLong, "kestrel.piste_rule.eu_black", bend, { { 38'100, -207'000 }, { 43'000, -200'000 }, { 43'000, -186'000 } })));
        const u64 longRun = site->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kPlace, FirstDescent::Restaurant(*scene)));
        const u64 restaurant = site->Records.Last().Id;
        for (const u64 id : { built->Record, restaurant })
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kTest, C::ObjectCommand{ id }));
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + site->TestDurationSeconds, 0));
        for (const u64 id : { built->Record, restaurant, meadowRun, longRun }) // the short run stays closed
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ id }));
        ASSERT_NE(shortRun, 0u);
        if (cost)
            ASSERT_NO_FATAL_FAILURE(AddManyRuns(*scene));

        bool clear = false;
        for (u64 day = kFirstDay; day < kFirstDay + 40 && !clear; ++day)
        {
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, day * kDay + kHour, 0));
            const auto sky = Weather::Sample(*scene, { 342.0f, 0.0f, -1'816.0f });
            ASSERT_TRUE(sky);
            clear = sky->CloudFraction < 0.2f && Climate::Kind(*sky) == Climate::Precipitation::None;
        }
        ASSERT_TRUE(clear) << "no clear morning in 40 days";
        for (int i = 0; i < 12; ++i)
            scene->OnUpdateRuntime(Timestep{ 1.0f });

        scene->SetGridVisible(false);
        scene->SetWorldAxisHelperVisible(false);
        scene->SetLightGizmosVisible(false);
        scene->SetIs3DModeEnabled(true);
        scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
        Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
        SceneTransition::ApplySceneRenderSettings(*scene);
        scene->SetRenderingEnabled(true);

        Signs::World signs;
        const auto shown = static_cast<f64>(Clock::Now(*scene)) + 1.0;
        LiftVisuals::World lifts;
        Entity camera = scene->GetPrimaryCameraEntity();
        ASSERT_TRUE(camera);
        const auto aim = [&](const View& view)
        {
            auto& transform = camera.GetComponent<TransformComponent>();
            transform.Translation = scene->AbsoluteToRebased(view.Eye);
            transform.SetRotation(glm::quatLookAt(glm::normalize(view.Target - view.Eye), glm::vec3(0, 1, 0)));
        };
        const auto frame = [&](const View& view, bool drawn = true)
        {
            aim(view);
            LiftVisuals::Present(*scene, lifts, shown, true);
            Signs::Present(*scene, signs, true);
            std::vector<std::pair<InstancedMeshComponent*, Ref<MeshSource>>> hidden;
            if (!drawn)
            {
                for (const auto& batch : signs.Batches)
                {
                    auto& component = scene->TryGetEntityWithUUID(OloEngine::UUID(batch.Owner))->GetComponent<InstancedMeshComponent>();
                    hidden.emplace_back(&component, component.MeshSource);
                    component.MeshSource = nullptr;
                }
            }
            for (const auto& [id, cable] : lifts.Lines)
            {
                for (const u64 label : cable.Labels) // these are HUD
                {
                    if (auto entity = scene->TryGetEntityWithUUID(OloEngine::UUID(label)))
                    {
                        entity->GetComponent<UITextComponent>().m_Text.clear();
                        entity->GetComponent<UIPanelComponent>().m_BackgroundColor.a = 0.0f;
                    }
                }
            }
            scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            for (auto& [component, mesh] : hidden)
                component->MeshSource = mesh;
        };
        const glm::vec3 up(0, 1, 0);
        const View first{ "First", { 342.0f, 700.0f, -1'700.0f }, { 342.0f, 600.0f, -1'900.0f } };
        ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                             { frame(first); }));
        ASSERT_GE(signs.Signs.Posts.Num(), 3);
        ASSERT_FALSE(signs.Signs.Ropes.IsEmpty()) << "the short run is closed";
        ASSERT_TRUE(signs.Library.Paints.IsValid());
        ASSERT_TRUE(signs.TextPaint);
        ASSERT_NE(signs.TextPaint, signs.Library.Boards[0].Paint) << "the names were not painted";
        std::cout << std::format("[Signs] {} {} markers, {} posts, {} rope pieces, {} batches, {} texts, atlas {} x {}\n", *mode, signs.Signs.Markers.Num(),
                                 signs.Signs.Posts.Num(), signs.Signs.Ropes.Num(), signs.Batches.size(), signs.Texts.size(),
                                 signs.TextPaint->GetAlbedoMap()->GetWidth(), signs.TextPaint->GetAlbedoMap()->GetHeight());

        if (cost)
        {
            ASSERT_GE(signs.Signs.Markers.Num(), 900);
            // Over the middle of the long runs, as a player looks at a run.
            const auto ground = C::GroundHeight(*scene, { -215.0f, 1'260.0f });
            ASSERT_TRUE(ground);
            const glm::vec3 focus(-215.0f, *ground, 1'260.0f);
            const View view{ "Cost", focus + 220.0f * glm::vec3(0.0f, std::sin(1.0f), std::cos(1.0f)), focus };
            constexpr int block = 240;
            constexpr int rounds = 6;
            std::array<f64, 2> total{};
            std::array<u32, 2> draws{};
            for (int i = 0; i < 2 * kWarmupFrames; ++i)
                ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                     { frame(view); }));
            for (int round = 0; round < rounds; ++round)
            {
                for (const int turn : { 0, 1 })
                {
                    const int arm = (turn + round) % 2; // each arm goes first half of the time
                    for (int i = 0; i < 60; ++i)
                        ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                             { frame(view, arm == 1); }));
                    const auto begin = std::chrono::steady_clock::now();
                    for (int i = 0; i < block; ++i)
                        ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                             { frame(view, arm == 1); }));
                    total[static_cast<sizet>(arm)] += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begin).count();
                    draws[static_cast<sizet>(arm)] = RendererProfiler::GetInstance().GetCurrentFrameData().m_DrawCalls;
                }
            }
            i32 drawn = 0;
            for (const auto& batch : signs.Batches)
                drawn += scene->TryGetEntityWithUUID(OloEngine::UUID(batch.Owner))->GetComponent<InstancedMeshComponent>().Instances.Num();
            const auto begin = std::chrono::steady_clock::now();
            Signs::Layout again;
            ASSERT_TRUE(Signs::BuildLayout(*scene, again));
            const f64 layout = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begin).count();
            std::cout << std::format("[Signs] {} cost: {} markers, {} instances near the camera; frame {:.3f} ms without and {:.3f} ms with signs; draws {} and {}; a new layout {:.2f} ms\n",
                                     *mode, signs.Signs.Markers.Num(), drawn, total[0] / (block * rounds), total[1] / (block * rounds), draws[0], draws[1], layout);
            return;
        }

        std::vector<View> views;
        const auto lookAt = [&](std::string name, glm::vec3 target, glm::vec2 from, f32 distance, f32 eye)
        {
            const glm::vec3 at = target + distance * glm::vec3(from.x, 0.0f, from.y);
            const auto ground = C::GroundHeight(*scene, { at.x, at.z });
            views.push_back({ std::move(name), { at.x, ground.value_or(at.y) + eye, at.z }, target });
        };
        // Every signpost, from where people come and from behind.
        for (const auto& post : signs.Signs.Posts)
        {
            const glm::vec3 boards = post.Position + up * (post.Boards.Num() > 0 ? 0.5f * (post.Boards[0].Height + post.Boards.Last().Height) + 0.09f : 2.0f);
            const auto name = std::format("Post{}", post.Node);
            lookAt(name + "_1_3m", boards, -post.Approach, 3.0f, 1.7f);
            lookAt(name + "_2_3m_Behind", boards, post.Approach, 3.0f, 1.7f);
            lookAt(name + "_3_15m", boards, -post.Approach, 15.0f, 1.7f);
        }
        std::set<Signs::Style> colours;
        for (const auto& marker : signs.Signs.Markers)
        {
            if (!colours.insert(marker.Colour).second)
                continue;
            const glm::vec2 uphill(std::sin(marker.Yaw), std::cos(marker.Yaw));
            const glm::vec3 disc = marker.Position + up * 1.9f;
            const auto name = std::format("Marker{}", marker.Number);
            lookAt(name + "_1_3m", disc, uphill, 3.0f, 1.7f);
            lookAt(name + "_2_15m", disc, uphill, 15.0f, 1.7f);
        }
        const auto& rope = signs.Signs.Ropes[signs.Signs.Ropes.Num() / 2];
        const glm::vec2 before(std::sin(rope.Yaw), std::cos(rope.Yaw));
        lookAt("Rope_1_7m", rope.Position + up * 0.7f, before, 7.0f, 1.7f);
        const auto strategy = [&](std::string name, glm::vec3 focus, f32 distance)
        { views.push_back({ std::move(name), focus + distance * glm::vec3(0.0f, std::sin(1.0f), std::cos(1.0f)), focus }); };
        strategy("Rope_2_Strategy40m", rope.Position, 40.0f);
        strategy("Top_Strategy30m", signs.Signs.Posts[0].Position, 30.0f);
        strategy("Top_Strategy120m", signs.Signs.Posts[0].Position, 120.0f);
        strategy("Resort_Strategy300m", { 365.0f, signs.Signs.Posts[0].Position.y, -1'960.0f }, 300.0f);

        const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/signs";
        const auto shoot = [&](const View& view, const std::string& suffix)
        {
            for (int i = 0; i < kWarmupFrames; ++i)
                ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                     { frame(view); }));
            const auto file = directory / (view.Name + suffix + (vulkan ? "_Vulkan.png" : "_OpenGL.png"));
            const auto pixels = CaptureUIComposite(file);
            ASSERT_FALSE(pixels.empty()) << view.Name;
            const f64 luminance = MeanLuminance(pixels, 0, 0, kCaptureWidth, kCaptureHeight);
            std::cout << "[Signs] " << file.string() << " mean_luminance=" << luminance << '\n';
            EXPECT_GT(luminance, 20.0) << view.Name << " is black";
            EXPECT_LT(luminance, 250.0) << view.Name << " is blown out";
        };
        for (const View& view : views)
            ASSERT_NO_FATAL_FAILURE(shoot(view, ""));
        // The other rendering paths, for one signpost.
        for (const RenderingPath path : { RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred })
        {
            scene->SetRenderingPath(path);
            SceneTransition::ApplySceneRenderSettings(*scene);
            ASSERT_NO_FATAL_FAILURE(shoot(views[0], std::string("_") + std::string(ToToken(path))));
        }
    }
} // namespace Kestrel::Tests
