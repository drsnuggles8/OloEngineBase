// OLO_TEST_LAYER: L6

// The signs on the slopes as the game shows them (#2186): KestrelStart.olo's own valley, a
// rope tow with three runs built through the player's commands, and the markers, signposts and
// ropes that the game puts there by itself. Names of 3, 15 and 40 letters, with umlauts and with
// acute, grave and other accents, are looked at from 3 m and 15 m, from both sides, and from the
// strategy camera.
// Run in its own process with OLO_KESTREL_SIGNS=vulkan or gl. Nothing is shown on screen.
// Writes PNGs into git-ignored OloEditor/assets/tests/visual/signs/.
// OLO_KESTREL_SIGNS_RENAMED=1 shows only the signs from three metres after everything got another name (#2286).
// OLO_KESTREL_SIGNS_COST=1 measures instead: the draws and the time of a frame with and without
// the signs of a resort with a thousand markers and 72 named runs that meet at 60 signposts, all
// of these in range of the camera. A developer GPU only reports a trend.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Names/KestrelNames.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/WinterLook.h"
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
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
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
        // 40 letters: Cote de l'Eveque a la Foret du Pere Noel, with its circumflexes, acute, graves
        // and diaeresis.
        constexpr std::string_view kLong = "C\xC3\xB4te de l'\xC3\x89v\xC3\xAA"
                                           "que \xC3\xA0 la For\xC3\xAAt du P\xC3\xA8re No\xC3\xABl";
        static_assert(std::ranges::count_if(kLong, [](char c)
                                            { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }) == 40);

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

        // Twelve long unbound runs side by side, and at five bends of each a short run that leaves
        // it there: 72 named runs, 60 junctions close together with a signpost each, and about a
        // thousand markers.
        constexpr i32 kLongRuns = 12;
        constexpr i32 kBends = 5;
        constexpr u32 kJunctions = kLongRuns * kBends;
        constexpr Net::Id kFirstNode = 5'000;
        constexpr i32 kMiddleX = -21'500;
        constexpr i32 kMiddleZ = 126'000;
        constexpr i32 kBendStep = 4'000;

        // The posts at the bends, not those where the long runs start.
        bool AtABend(const Signs::Signpost& post)
        {
            return post.Node >= kFirstNode && std::abs(post.Position.z - 0.01f * kMiddleZ) < 0.01f * kBendStep * kBends;
        }

        void AddManyRuns(Scene& scene)
        {
            constexpr std::array<std::string_view, 3> ratings{ "kestrel.piste_rule.eu_blue", "kestrel.piste_rule.eu_red", "kestrel.piste_rule.eu_black" };
            Net::Id node = kFirstNode;
            Net::Id segment = 5'000;
            const auto place = [&](Net::Point at, Net::NodeKind kind)
            {
                Apply(scene, Net::kEditNode, Net::Node{ node, at, kind });
                return node++;
            };
            const auto join = [&](Net::Id from, Net::Point a, Net::Id to, Net::Point b, u32 width, Net::PisteEdit& piste)
            {
                Net::CorridorEdit corridor;
                corridor.Edge = { segment, from, to, 72, 100 };
                corridor.SampleCount = 2;
                corridor.Samples[0] = { a, 0, width };
                corridor.Samples[1] = { b, 0, width };
                Apply(scene, Net::kEditCorridor, corridor);
                piste.Segments[piste.SegmentCount++] = segment++;
            };
            const auto name = [&](Net::PisteEdit& piste, Net::Id key, const std::string& text)
            {
                const auto rating = ratings[static_cast<sizet>(key) % ratings.size()];
                piste.Key = key;
                std::ranges::copy(text, piste.Name.begin());
                std::ranges::copy(rating, piste.Assessed.begin());
                std::ranges::copy(rating, piste.Advertised.begin());
                std::ranges::copy(rating, piste.Current.begin());
                Apply(scene, Net::kEditPiste, piste);
            };
            for (i32 run = 0; run < kLongRuns; ++run)
            {
                const i32 x = kMiddleX + (2 * run - kLongRuns + 1) * 2'250; // 45 m apart
                Net::PisteEdit piste;
                Net::Point at{ x, kMiddleZ - 86'000 };
                Net::Id from = place(at, Net::NodeKind::Access);
                for (i32 bend = 0; bend <= kBends; ++bend)
                {
                    const bool last = bend == kBends;
                    const i32 side = bend % 2 == 0 ? 1 : -1;
                    const Net::Point next = last ? Net::Point{ x, kMiddleZ + 86'000 } : Net::Point{ x + (side > 0 ? 1'000 : 0), kMiddleZ + (bend - kBends / 2) * kBendStep };
                    const Net::Id to = place(next, last ? Net::NodeKind::Access : Net::NodeKind::Junction);
                    join(from, at, to, next, 2'400, piste);
                    at = next;
                    from = to;
                    if (last)
                        continue;
                    // To the outside of the bend, between this run and its neighbour.
                    Net::PisteEdit spur;
                    const Net::Point end{ next.X + side * 2'000, next.Z + 2'500 };
                    join(to, next, place(end, Net::NodeKind::Access), end, 800, spur);
                    name(spur, static_cast<Net::Id>(200 + run * kBends + bend), std::format("Querfahrt {}-{}", run + 1, bend + 1));
                }
                name(piste, static_cast<Net::Id>(100 + run), std::format("Lange Abfahrt {}", run + 1));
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
        // Only the signs from three metres, after everything was given another name in its panel (#2286).
        const bool renamed = Env::IsTruthy("OLO_KESTREL_SIGNS_RENAMED");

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
        // Centimetres to the west and up the slope from the base.
        const auto fromBase = [](i32 west, i32 north)
        { return Net::Point{ FirstDescent::kBase.X - west, FirstDescent::kBase.Z - north }; };
        const u64 meadowRun = site->Records.Last().Id;
        const Net::Id bend = site->Records.Last().Trail.FirstNode + 1;
        ASSERT_NO_FATAL_FAILURE(Build(*scene, Sketch(kShort, "kestrel.piste_rule.eu_red", built->Top, { FirstDescent::kTowTop, fromBase(-4'000, 25'400), fromBase(-4'000, 8'400) })));
        const u64 shortRun = site->Records.Last().Id;
        ASSERT_NO_FATAL_FAILURE(Build(*scene, Sketch(kLong, "kestrel.piste_rule.eu_black", bend, { FirstDescent::kRun[1], fromBase(11'000, 18'400), fromBase(11'000, 4'400) })));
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
        if (renamed)
        {
            const auto rename = [&](u64 record, std::string_view name)
            {
                Names::RenameCommand command;
                command.Record = record;
                std::ranges::copy(name, command.Name.begin());
                Apply(*scene, Names::kRenameCommand, command);
            };
            ASSERT_NO_FATAL_FAILURE(rename(built->Record, "\xC3\x9C" // U umlaut
                                                          "bungslift S\xC3\xBC"
                                                          "d"));
            // As many letters as the panel's field takes: 32.
            ASSERT_NO_FATAL_FAILURE(rename(meadowRun, "Gro\xC3\x9F"
                                                      "glockner Westgipfel Nordbahn"));
            ASSERT_NO_FATAL_FAILURE(rename(shortRun, "B\xC3\xA4"
                                                     "r"));
            ASSERT_NO_FATAL_FAILURE(rename(restaurant, "Zur sch\xC3\xB6nen Aussicht"));
        }

        bool clear = false;
        for (u64 day = kFirstDay; day < kFirstDay + 40 && !clear; ++day)
        {
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, day * kDay + kHour, 0));
            const auto sky = Weather::Sample(*scene, { FirstDescent::Metres(FirstDescent::kBase).x, 0.0f, FirstDescent::Metres(FirstDescent::kBase).y });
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
        // Without signs their presentation does not run either.
        const auto frame = [&](const View& view, bool withSigns = true)
        {
            aim(view);
            WinterLook::Present(*scene, 1.0f / 60.0f); // the simulation's snow on the ground
            LiftVisuals::Present(*scene, lifts, shown, true);
            if (withSigns)
                Signs::Present(*scene, signs, true);
            for (const auto& [id, cable] : lifts.Lines)
            {
                // These are HUD.
                if (auto entity = scene->TryGetEntityWithUUID(OloEngine::UUID(cable.Symbol)))
                {
                    entity->GetComponent<UIImageComponent>().m_IconName.clear();
                    entity->GetComponent<UIPanelComponent>() = {};
                    entity->GetComponent<UIPanelComponent>().m_BackgroundColor.a = 0.0f;
                }
            }
            scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
        };
        // Takes the signs out of the frame, or puts them back. Called between measured blocks only,
        // so that its own time is in neither: what is left of them without is an entity per batch
        // that the renderer steps over.
        std::vector<std::pair<u64, Ref<MeshSource>>> hidden;
        const auto showSigns = [&](bool visible)
        {
            if (visible == hidden.empty())
                return;
            if (visible)
            {
                for (const auto& [owner, mesh] : hidden)
                    scene->TryGetEntityWithUUID(OloEngine::UUID(owner))->GetComponent<InstancedMeshComponent>().MeshSource = mesh;
                hidden.clear();
                return;
            }
            for (const auto& batch : signs.Batches)
            {
                auto& component = scene->TryGetEntityWithUUID(OloEngine::UUID(batch.Owner))->GetComponent<InstancedMeshComponent>();
                hidden.emplace_back(batch.Owner, component.MeshSource);
                component.MeshSource = nullptr;
            }
        };
        const glm::vec3 up(0, 1, 0);
        const View first{ "First", FirstDescent::kOverlook, FirstDescent::OverlookTarget() };
        ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                             { frame(first); }));
        ASSERT_GE(signs.Signs.Posts.Num(), 3);
        ASSERT_FALSE(signs.Signs.Ropes.IsEmpty()) << "the short run is closed";
        ASSERT_TRUE(signs.Library.Paints.IsValid());
        ASSERT_FALSE(signs.Texts.empty());
        std::map<const Material*, std::string> atlases;
        for (const auto& [wording, look] : signs.Texts)
        {
            ASSERT_TRUE(look.Mesh && look.Paint);
            ASSERT_NE(look.Paint, signs.Library.Boards[0].Paint) << "'" << wording.Text << "' was not painted";
            atlases[look.Paint.Raw()] = std::format(" {} x {}", look.Paint->GetAlbedoMap()->GetWidth(), look.Paint->GetAlbedoMap()->GetHeight());
        }
        std::cout << std::format("[Signs] {} {} markers, {} posts, {} rope pieces, {} batches, {} texts, atlases:", *mode, signs.Signs.Markers.Num(),
                                 signs.Signs.Posts.Num(), signs.Signs.Ropes.Num(), signs.Batches.size(), signs.Texts.size());
        for (const auto& [paint, size] : atlases)
            std::cout << size;
        std::cout << '\n';

        if (cost)
        {
            ASSERT_GE(signs.Signs.Markers.Num(), 1000);
            // Over the middle of the junctions, as a player looks at a run.
            glm::vec3 focus(0.0f);
            f32 junctions = 0.0f;
            for (const auto& post : signs.Signs.Posts)
            {
                if (AtABend(post))
                {
                    focus += post.Position;
                    junctions += 1.0f;
                }
            }
            ASSERT_EQ(static_cast<u32>(junctions), kJunctions);
            focus /= junctions;
            const View view{ "Cost", focus + 200.0f * glm::vec3(0.0f, std::sin(1.0f), std::cos(1.0f)), focus };
            const auto handedOver = [&](std::string_view name)
            {
                i32 count = 0;
                for (const auto& batch : signs.Batches)
                {
                    auto owner = scene->TryGetEntityWithUUID(OloEngine::UUID(batch.Owner));
                    if (owner->GetName() == name)
                        count += owner->GetComponent<InstancedMeshComponent>().Instances.Num();
                }
                return count;
            };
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
                    showSigns(arm == 1);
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
            showSigns(true);
            ASSERT_GE(handedOver("Signposts"), static_cast<i32>(kJunctions)) << "the camera is too far from some of the junctions to measure them";
            ASSERT_GE(handedOver("Signpost boards"), 2 * static_cast<i32>(kJunctions));
            EXPECT_GT(draws[1], draws[0]) << "the signs were not drawn";
            const auto begin = std::chrono::steady_clock::now();
            Signs::Layout again;
            ASSERT_TRUE(Signs::BuildLayout(*scene, again));
            const f64 layout = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begin).count();
            std::cout << std::format("[Signs] {} cost: {} markers and {} posts, of these {} and {} near the camera; frame {:.3f} ms without and {:.3f} ms with signs; draws {} and {}; a new layout {:.2f} ms\n",
                                     *mode, signs.Signs.Markers.Num(), signs.Signs.Posts.Num(), handedOver("Piste markers"), handedOver("Signposts"), total[0] / (block * rounds), total[1] / (block * rounds), draws[0], draws[1], layout);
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
        strategy("Resort_Strategy300m", { FirstDescent::Metres(FirstDescent::kBase).x - 23.0f, signs.Signs.Posts[0].Position.y, FirstDescent::Metres(FirstDescent::kBase).y - 144.0f }, 300.0f);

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
        {
            if (!renamed || view.Name.ends_with("_1_3m"))
                ASSERT_NO_FATAL_FAILURE(shoot(view, renamed ? "_Renamed" : ""));
        }
        if (renamed)
            return;
        // The other rendering paths, for one signpost.
        for (const RenderingPath path : { RenderingPath::Forward, RenderingPath::ForwardPlus, RenderingPath::Deferred })
        {
            scene->SetRenderingPath(path);
            SceneTransition::ApplySceneRenderSettings(*scene);
            ASSERT_NO_FATAL_FAILURE(shoot(views[0], std::string("_") + std::string(ToToken(path))));
        }
    }
} // namespace Kestrel::Tests
