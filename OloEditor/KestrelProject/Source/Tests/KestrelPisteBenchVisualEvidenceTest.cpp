// OLO_TEST_LAYER: L6

// A sample for the owner, before pistes level themselves sideways: one 12 m wide piste across a real 45 % slope, as it
// is, then levelled on the valley's own height field (9.8 m between posts), then on one four times finer. The levelled
// ground is written into the piste's record as a build would do it later; no game code does it yet.
//
// Run in its own process with OLO_KESTREL_BENCH=vulkan or gl. OLO_KESTREL_BENCH_FINE names the .terrain.json of the
// finer field, the same ground with interpolated posts between the real ones; without it that picture is left out.
// The PNGs go to git-ignored OloEditor/assets/tests/visual/piste_bench/. Look at them.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace OloEngine;
        using namespace ConstructionFixture;
        namespace Trails = PisteNetwork;

        // Across the evenest 45 % slope of the valley, falling 12 %. The ground falls towards -x.
        constexpr glm::vec2 kFrom{ 4240.0f, 2950.0f }, kTo{ 4200.0f, 3100.0f };
        constexpr f32 kHalfWidth = 6.0f;
        constexpr f32 kKeptSlope = 0.10f; // across the piste
        constexpr f32 kBank = 1.0f;       // rise over run: 45 degrees
        constexpr f32 kMost = 3.0f;       // metres of cut or fill
        constexpr f32 kRunOut = 20.0f;    // metres at each end

        struct Bench
        {
            C::TerrainDelta Delta;
            f32 Cut = 0.0f, Fill = 0.0f;
            f64 Moved = 0.0;
        };

        // The levelled strip, as the posts of the field can hold it: level is every post of a cell the piste touches.
        Bench Level(const Scene& scene, const TerrainComponent& terrain, glm::vec2 origin)
        {
            const u32 resolution = terrain.m_TerrainData->GetResolution();
            const f32 cell = terrain.m_WorldSizeX / static_cast<f32>(resolution - 1);
            const f32 half = kHalfWidth + 0.7f * cell;
            const glm::vec2 along = glm::normalize(kTo - kFrom), aside(-along.y, along.x);
            const f32 length = glm::length(kTo - kFrom);
            constexpr f32 kReach = 30.0f;
            const glm::vec2 low = (glm::min(kFrom, kTo) - kReach - origin) / cell, high = (glm::max(kFrom, kTo) + kReach - origin) / cell;
            Bench bench;
            auto& delta = bench.Delta;
            delta.X0 = static_cast<u32>(low.x);
            delta.Z0 = static_cast<u32>(low.y);
            delta.Width = static_cast<u32>(high.x) - delta.X0 + 1;
            delta.Depth = static_cast<u32>(high.y) - delta.Z0 + 1;
            for (u32 z = 0; z < delta.Depth; ++z)
            {
                for (u32 x = 0; x < delta.Width; ++x)
                {
                    const glm::vec2 at = origin + cell * glm::vec2(static_cast<f32>(delta.X0 + x), static_cast<f32>(delta.Z0 + z));
                    const f32 forward = glm::dot(at - kFrom, along), side = glm::dot(at - kFrom, aside);
                    const f32 run = std::clamp(forward, 0.0f, length);
                    const f32 height = C::GroundHeight(scene, at).value_or(0.0f);
                    const f32 middle = C::GroundHeight(scene, kFrom + along * run).value_or(0.0f);
                    const f32 inside = std::clamp(side, -half, half);
                    const f32 edge = C::GroundHeight(scene, kFrom + along * run + aside * inside).value_or(0.0f);
                    const f32 level = middle + std::clamp(edge - middle, -kKeptSlope * std::abs(inside), kKeptSlope * std::abs(inside));
                    const f32 bank = kBank * (std::abs(side) - std::abs(inside));
                    f32 offset = std::clamp(height, level - bank, level + bank) - height;
                    const f32 end = std::min(forward, length - forward);
                    offset = std::clamp(offset, -kMost, kMost) * std::clamp(end / kRunOut + 0.5f, 0.0f, 1.0f);
                    bench.Cut = std::max(bench.Cut, -offset);
                    bench.Fill = std::max(bench.Fill, offset);
                    bench.Moved += std::abs(offset) * cell * cell;
                    delta.Offsets.Add(offset / terrain.m_HeightScale);
                }
            }
            return bench;
        }

        TEST(KestrelPisteBenchVisualEvidence, APisteAcrossASteepSlopeLevelledOnTwoHeightFields)
        {
            const auto mode = Env::Get("OLO_KESTREL_BENCH");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_BENCH=vulkan or gl to capture the levelled piste";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const auto fine = Env::Get("OLO_KESTREL_BENCH_FINE");
            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(*mode == "vulkan", "KESTREL piste bench"));

            struct Variant
            {
                std::string Name, Field;
                bool Levelled = false;
            };
            std::vector<Variant> variants{ { "1_AsItIs", "", false }, { "2_TodaysField", "", true } };
            if (fine && !fine->empty())
                variants.push_back({ "3_FinerField", *fine, true });
            for (const Variant& variant : variants)
            {
                SCOPED_TRACE(variant.Name);
                Ref<Scene> scene = Scene::Create();
                scene->SetRenderingEnabled(false);
                ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
                TArray<Entity> canvases;
                for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
                    canvases.Add(Entity{ entity, scene.Raw() });
                for (Entity canvas : canvases)
                    scene->DestroyEntity(canvas);
                Entity parcel = *scene->TryGetEntityWithUUID(OloEngine::UUID(FirstDescent::kParcel));
                auto& terrain = parcel.GetComponent<TerrainComponent>();
                if (!variant.Field.empty())
                    terrain.m_HeightmapPath = variant.Field;
                for (const auto entity : scene->GetAllEntitiesWith<KestrelConstructionComponent>())
                    Entity{ entity, scene.Raw() }.GetComponent<KestrelConstructionComponent>().OpeningCapital = 10'000'000;
                scene->PinGameContent();
                scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = World::MidwinterStart() });
                auto& clock = Clock::Ensure(*scene);
                clock.Pacing.Speed = 0;
                clock.StepBudgetMicroseconds = 0;
                scene->OnUpdateRuntime(Timestep{ 0.0f });
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, 12 * 3600, 0));
                ASSERT_TRUE(terrain.m_TerrainData);
                // A clear day whatever the seed brings.
                auto* weather = Weather::Find(*scene);
                ASSERT_NE(weather, nullptr);
                for (auto* sky : { &weather->Today.Station, &weather->Today.Summit })
                {
                    sky->TemperatureC = -8.0f;
                    sky->PrecipitationMm = 0.0f;
                    sky->CloudFraction = 0.05f;
                    sky->RelativeHumidity = 0.5f;
                    sky->WindMetresPerSecond = 2.0f;
                }

                Trails::TrailCommand trail;
                trail.Work = ContentRef::FromId("kestrel.work.trail");
                for (const glm::vec2 point : { kFrom, kTo })
                {
                    trail.Points[trail.Count] = { static_cast<i32>(point.x * 100.0f), static_cast<i32>(point.y * 100.0f) };
                    trail.WidthsCm[trail.Count++] = static_cast<u32>(kHalfWidth * 200.0f);
                }
                std::ranges::copy(std::string_view("Bench"), trail.Name.begin());
                // The easiest grade the ground as it is allows; the pictures do not depend on it.
                Trails::TrailQuote quote;
                for (const char* grade : { "blue", "red", "black" })
                {
                    trail.Advertised = ContentRef::FromId(std::string("kestrel.piste_rule.eu_") + grade);
                    quote = C::GetTrailPreview(*scene, trail);
                    std::cout << "[Bench] " << variant.Name << " as a " << grade << " piste: " << (quote.Verdict.Accepted ? "accepted" : quote.Verdict.Reason) << '\n';
                    if (quote.Verdict.Accepted)
                        break;
                }
                ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
                trail.QuotedCost = quote.Cost;
                trail.TerrainSource = quote.Required.TerrainSource;
                trail.ForestSource = quote.Required.ForestSource;
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, Trails::kBuildTrail, trail));
                const u64 piste = C::Find(*scene)->Records.Last().Id;
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ piste }));

                // Fixed before the ground moves, so that the pictures share their cameras.
                const glm::vec2 along = glm::normalize(kTo - kFrom), down(-1.0f, 0.0f), middle = 0.5f * (kFrom + kTo);
                const auto over = [&](glm::vec2 at, f32 above)
                { return glm::vec3(at.x, C::GroundHeight(*scene, at).value_or(0.0f) + above, at.y); };
                struct View
                {
                    const char* Name;
                    glm::vec3 Eye, Target;
                };
                const std::array views{
                    View{ "OnThePiste", over(kFrom + along * 25.0f, 4.0f), over(kFrom + along * 75.0f, 0.5f) },
                    View{ "FromBelow", over(middle + down * 75.0f - along * 45.0f, 35.0f), over(middle, 0.0f) },
                    View{ "FromTheBuildView", over(middle + down * 90.0f, 170.0f), over(middle, 0.0f) },
                };

                const glm::vec3 corner = scene->RebasedToAbsolute(parcel.GetComponent<TransformComponent>().Translation);
                const f32 cell = terrain.m_WorldSizeX / static_cast<f32>(terrain.m_TerrainData->GetResolution() - 1);
                if (variant.Levelled)
                {
                    auto bench = Level(*scene, terrain, { corner.x, corner.z });
                    std::cout << "[Bench] " << variant.Name << " posts every " << cell << " m, cut " << bench.Cut << " m, fill " << bench.Fill << " m, moved " << bench.Moved
                              << " m3 over " << glm::length(kTo - kFrom) << " m\n";
                    auto& site = *const_cast<KestrelConstructionComponent*>(C::Find(*scene));
                    std::ranges::find(site.Records, piste, &C::Record::Id)->Terrain.Add(std::move(bench.Delta));
                    site.EffectStamp = C::NextEffectStamp();
                    scene->OnUpdateRuntime(Timestep{ 0.0f });
                }
                // What a skier finds: the slope across the 12 m, edge to edge, along the middle 100 m.
                const glm::vec2 aside(-along.y, along.x);
                f32 worst = 0.0f, sum = 0.0f;
                i32 count = 0;
                for (f32 run = 25.0f; run <= glm::length(kTo - kFrom) - 25.0f; run += 1.0f, ++count)
                {
                    const glm::vec2 at = kFrom + along * run;
                    const f32 tilt = std::abs(C::GroundHeight(*scene, at + aside * kHalfWidth).value_or(0.0f) - C::GroundHeight(*scene, at - aside * kHalfWidth).value_or(0.0f)) / (2.0f * kHalfWidth);
                    worst = std::max(worst, tilt);
                    sum += tilt;
                }
                std::cout << "[Bench] " << variant.Name << " slope across the piste " << 100.0f * sum / static_cast<f32>(count) << " % on average, " << 100.0f * worst << " % at most\n";

                scene->SetGridVisible(false);
                scene->SetWorldAxisHelperVisible(false);
                scene->SetLightGizmosVisible(false);
                scene->SetIs3DModeEnabled(true);
                scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
                Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
                SceneTransition::ApplySceneRenderSettings(*scene);
                scene->SetRenderingEnabled(true);
                Entity camera = scene->GetPrimaryCameraEntity();
                ASSERT_TRUE(camera);
                for (const bool snow : { false, true })
                {
                    for (const View& view : views)
                    {
                        for (int i = 0; i < 90; ++i)
                        {
                            device.Frame([&]
                                         {
                                auto& transform = camera.GetComponent<TransformComponent>();
                                transform.Translation = scene->AbsoluteToRebased(view.Eye);
                                transform.SetRotation(glm::quatLookAt(glm::normalize(view.Target - view.Eye), glm::vec3(0, 1, 0)));
                                if (snow)
                                    WinterLook::Present(*scene, 1.0f / 60.0f);
                                else
                                    scene->GetSnowSettings().Enabled = false;
                                scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
                        }
                        const auto file = ProjectDirectory().parent_path() / "assets/tests/visual/piste_bench" /
                                          (std::string(view.Name) + (snow ? "_Snow_" : "_Bare_") + variant.Name + ".png");
                        const f64 luminance = MeanLuminance(CaptureUIComposite(file), 0, 0, kCaptureWidth, kCaptureHeight);
                        std::cout << "[Bench] " << file.string() << ' ' << luminance << '\n';
                        EXPECT_GT(luminance, 15.0) << view.Name << " is black";
                    }
                }
                scene->SetRenderingEnabled(false);
            }
        }
    } // namespace
} // namespace Kestrel::Tests
