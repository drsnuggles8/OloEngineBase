// OLO_TEST_LAYER: L6

// Level ground under a ticket office and every lift type's stations (#2157), in
// KestrelStart.olo's own valley: the slope as it was, then with the buildings on it, with and
// without snow, on every rendering path. The measured check is geometric: under each wall and deck
// the drawn height field, which is what the frame shows, is within 2 cm of the floor.
// Run in its own process with OLO_KESTREL_LEVEL=vulkan or gl.
// Writes PNGs into git-ignored OloEditor/assets/tests/visual/level_ground/.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/FirstDescent.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Terrain/Foliage/FoliagePlacement.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <glm/gtc/matrix_transform.hpp>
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

        constexpr int kWarmupFrames = 90; // sky, terrain pages and foliage settle

        struct LiftSite
        {
            std::string_view Type;
            glm::vec2 Bottom;
            glm::vec2 Top;
        };
        // Parallel lines up the slope east of the First Descent, far enough apart that each
        // station has its own terrace. The stations' ground slopes 14 to 45 %.
        constexpr std::array<LiftSite, 4> kLifts{ {
            { "kestrel.lift.rope_tow", { 322.0f, -1816.0f }, { 322.0f, -2070.0f } },
            { "kestrel.lift.t_bar", { 392.0f, -1822.0f }, { 392.0f, -2070.0f } },
            { "kestrel.lift.single_chair", { 428.0f, -1850.0f }, { 428.0f, -2080.0f } },
            { "kestrel.lift.double_chair", { 462.0f, -1816.0f }, { 462.0f, -1955.0f } },
        } };
        constexpr glm::vec2 kOffice{ 366.0f, -1822.0f };

        struct View
        {
            std::string Name;
            glm::vec3 Eye;
            glm::vec3 Target;
        };

        TEST(KestrelLevelGroundVisualEvidence, BuildingsAndStationsStandOnTheSlope)
        {
            const auto mode = Env::Get("OLO_KESTREL_LEVEL");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_LEVEL=vulkan or gl to capture the level ground";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const bool vulkan = *mode == "vulkan";
            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL level ground"));

            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            // The HUD's scripts do not run here, so its canvases would only show placeholders.
            TArray<Entity> canvases;
            for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
                canvases.Add(Entity{ entity, scene.Raw() });
            for (Entity canvas : canvases)
                scene->DestroyEntity(canvas);
            auto sites = scene->GetAllEntitiesWith<KestrelConstructionComponent>();
            ASSERT_NE(sites.begin(), sites.end());
            sites.get<KestrelConstructionComponent>(*sites.begin()).OpeningCapital = 10'000'000;
            scene->PinGameContent();
            auto& start = Clock::Ensure(*scene);
            start.StartYear = 1960;
            start.StartMonth = 1;
            scene->PrepareNewGameWorld({});
            auto& clock = Clock::Ensure(*scene);
            clock.Pacing.Speed = 0;
            clock.StepBudgetMicroseconds = 0;
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            const auto content = GameModuleHost::GetActiveContent();
            ASSERT_TRUE(content && content->Database);
            for (const std::string_view tech : { "kestrel.tech.t_bar", "kestrel.tech.chairlift", "kestrel.tech.double_chairlift" })
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, Research::kResearchCommand,
                                              Research::ResearchCommand{ ContentRef::FromId(tech), content->Database->Find(tech)->GetInteger("ResearchCost").value() }));
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, 11 * 3600, 0));

            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/level_ground";
            const std::string backend = vulkan ? "Vulkan" : "OpenGL";
            const auto ground = [&](glm::vec2 at)
            { return C::GroundHeight(*scene, at).value_or(0.0f); };
            const auto onGround = [&](glm::vec2 at, f32 above)
            { return glm::vec3(at.x, ground(at) + above, at.y); };
            const auto lookAt = [&](std::string name, glm::vec2 at, glm::vec2 from, f32 eye)
            { return View{ std::move(name), onGround(at + from, eye), onGround(at, 1.5f) }; };
            const glm::vec2 stationView{ 15.0f, 13.0f };
            // Fixed before anything is built, so both captures share their cameras.
            std::vector<View> views{
                lookAt("TicketOffice_FromBelow", kOffice, { 13.0f, 17.0f }, 2.5f),
                lookAt("TicketOffice_FromAbove", kOffice, { -13.0f, -16.0f }, 4.0f),
                lookAt("TicketOffice_AcrossTheSlope", kOffice, { 21.0f, 0.0f }, 3.0f),
            };
            for (const auto& lift : kLifts)
            {
                const std::string type(lift.Type.substr(std::string_view("kestrel.lift.").size()));
                views.push_back(lookAt(type + "_BottomStation", lift.Bottom, stationView, 3.0f));
                views.push_back(lookAt(type + "_TopStation", lift.Top, stationView, 4.0f));
            }
            views.push_back({ "Strategy", onGround({ 430.0f, -1720.0f }, 90.0f), onGround({ 430.0f, -1860.0f }, 0.0f) });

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
            LiftVisuals::World lifts;
            const auto shown = static_cast<f64>(Clock::Now(*scene)) + 1.0;
            const auto capture = [&](const View& view, const std::string& variant)
            {
                for (int i = 0; i < kWarmupFrames; ++i)
                {
                    device.Frame([&]()
                                 {
                        auto& transform = camera.GetComponent<TransformComponent>();
                        transform.Translation = scene->AbsoluteToRebased(view.Eye);
                        transform.SetRotation(glm::quatLookAt(glm::normalize(view.Target - view.Eye), glm::vec3(0, 1, 0)));
                        LiftVisuals::Present(*scene, lifts, shown, true);
                        scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); });
                }
                const auto file = directory / ("LevelGround" + variant + "_" + backend + "_" + std::string(ToToken(Renderer3D::GetRendererSettings().Path)) + "_" + view.Name + ".png");
                auto pixels = CaptureUIComposite(file);
                const f64 luminance = MeanLuminance(pixels, 0, 0, kCaptureWidth, kCaptureHeight);
                std::cout << "[LevelGround] " << file.filename().string() << " mean_luminance=" << luminance << '\n';
                EXPECT_GT(luminance, 15.0) << view.Name << " is black";
                EXPECT_LT(luminance, 250.0) << view.Name << " is blown out";
                return pixels;
            };

            // The path the first captures after the build use, so that only the ground differs.
            Renderer3D::GetRendererSettings().Path = RenderingPath::Deferred;
            Renderer3D::ApplyRendererSettings();
            std::vector<std::vector<u8>> before;
            for (const View& view : views)
                before.push_back(capture(view, "Off"));

            // The game's own tree layers on the ground the stations will use.
            const auto treesAtStations = [&]()
            {
                auto parcel = *scene->TryGetEntityWithUUID(OloEngine::UUID(FirstDescent::kParcel));
                const auto& terrain = parcel.GetComponent<TerrainComponent>();
                const auto& layers = parcel.GetComponent<FoliageComponent>().m_Layers;
                const glm::vec3 absolute = scene->RebasedToAbsolute(parcel.GetComponent<TransformComponent>().Translation);
                const auto masks = FoliagePlacement::SnapshotMasks(terrain.m_Material.get(), terrain.m_TerrainData.get());
                std::array<i32, kLifts.size() * 2> trees{};
                for (i32 layer = 0; layer < layers.Num(); ++layer)
                {
                    TArray<FoliagePlacement::Placement> placed;
                    FoliagePlacement::GenerateLayer(layers[layer], static_cast<u32>(layer), terrain.m_TerrainData->GetHeightData(), terrain.m_TerrainData->GetResolution(),
                                                    masks, terrain.m_WorldSizeX, terrain.m_WorldSizeZ, terrain.m_HeightScale, placed);
                    for (const auto& tree : placed)
                    {
                        const glm::vec2 at(tree.m_Row.PositionScale.x + absolute.x, tree.m_Row.PositionScale.z + absolute.z);
                        for (sizet i = 0; i < kLifts.size(); ++i)
                        {
                            trees[2 * i] += glm::distance(at, kLifts[i].Bottom) < 4.0f;
                            trees[2 * i + 1] += glm::distance(at, kLifts[i].Top) < 4.0f;
                        }
                    }
                }
                return trees;
            };
            const auto treesBefore = treesAtStations();

            auto office = C::BuildingAt(ContentRef::FromId("kestrel.building.ticket_office"), 0, kOffice.x, kOffice.y);
            const auto price = C::QuotePlacement(*scene, office);
            ASSERT_TRUE(price.Verdict.Accepted) << price.Verdict.Reason;
            office.QuotedCost = price.Cost;
            office.Uses = price.Required;
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kPlace, office));
            {
                const auto& record = C::Find(*scene)->Records[0];
                const glm::vec3 floor = record.Center - glm::vec3(0.0f, 0.5f * record.Size.y, 0.0f);
                ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, "Assets/Models/Buildings/TicketOffice/TicketOffice.gltf", floor, 0.0f));
            }
            std::cout << "[LevelGround] ticket office cost=" << price.Cost << " earthworks=" << price.Earthworks << " cut=" << price.Pads[0].Cut
                      << " fill=" << price.Pads[0].Fill << " moved=" << price.Pads[0].Moved << " level_size=" << price.Pads[0].Size.x << 'x' << price.Pads[0].Size.y << '\n';
            for (const auto& lift : kLifts)
            {
                auto line = Shaped(*scene, C::Kind::Lift, lift.Type, { lift.Bottom, lift.Top }, kLiftCorridor);
                const auto quote = C::QuotePlacement(*scene, line);
                ASSERT_TRUE(quote.Verdict.Accepted) << lift.Type << ": " << quote.Verdict.Reason;
                line.Uses = quote.Required;
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, LiftTool::kBuildCommand, line));
                std::cout << "[LevelGround] " << lift.Type << " cost=" << quote.Cost << " earthworks=" << quote.Earthworks << " clearing=" << quote.Clearing << " cut=" << quote.Pads[0].Cut << '/'
                          << quote.Pads[1].Cut << " fill=" << quote.Pads[0].Fill << '/' << quote.Pads[1].Fill << '\n';
            }

            const auto treesAfter = treesAtStations();
            i32 cut = 0;
            for (sizet i = 0; i < treesAfter.size(); ++i)
            {
                std::cout << "[LevelGround] " << kLifts[i / 2].Type << (i % 2 ? " top" : " bottom") << " trees within 4 m: " << treesBefore[i] << " -> " << treesAfter[i] << '\n';
                EXPECT_EQ(treesAfter[i], 0);
                cut += treesBefore[i];
            }
            EXPECT_GT(cut, 0) << "no station stands in the forest: these pictures show no clearing";

            // What the frame draws under every wall and deck, from the renderer's own field.
            const auto& records = C::Find(*scene)->Records;
            const auto expectLevel = [&](glm::vec2 at, glm::vec2 size, f32 floor, std::string_view name)
            {
                const auto& terrain = scene->TryGetEntityWithUUID(OloEngine::UUID(FirstDescent::kParcel))->GetComponent<TerrainComponent>();
                const auto& origin = scene->TryGetEntityWithUUID(OloEngine::UUID(FirstDescent::kParcel))->GetComponent<TransformComponent>().Translation;
                f32 gap = 0.0f;
                for (f32 z = -0.5f * size.y; z <= 0.5f * size.y; z += 0.5f)
                {
                    for (f32 x = -0.5f * size.x; x <= 0.5f * size.x; x += 0.5f)
                    {
                        const glm::vec3 absolute = scene->RebasedToAbsolute(origin);
                        const f32 drawn = terrain.m_TerrainData->GetHeightAt((at.x + x - absolute.x) / terrain.m_WorldSizeX, (at.y + z - absolute.z) / terrain.m_WorldSizeZ) *
                                          terrain.m_HeightScale;
                        gap = std::max(gap, std::abs(drawn + absolute.y - floor));
                    }
                }
                std::cout << "[LevelGround] " << name << " largest gap or rise " << gap << " m\n";
                EXPECT_LT(gap, 0.02f) << name;
            };
            expectLevel(kOffice, { records[0].Size.x, records[0].Size.z }, records[0].Center.y - 0.5f * records[0].Size.y, "ticket office");
            for (sizet i = 0; i < kLifts.size(); ++i)
            {
                const auto& record = records[static_cast<i32>(i) + 1];
                expectLevel(kLifts[i].Bottom, glm::vec2(6.0f), record.Supports[0].Ground, kLifts[i].Type);
                expectLevel(kLifts[i].Top, glm::vec2(6.0f), record.Supports.Last().Ground, kLifts[i].Type);
            }

            for (const auto path : { RenderingPath::Deferred, RenderingPath::ForwardPlus, RenderingPath::Forward })
            {
                Renderer3D::GetRendererSettings().Path = path;
                Renderer3D::ApplyRendererSettings();
                for (const bool snow : { false, true })
                {
                    auto& settings = scene->GetSnowSettings();
                    settings.Enabled = snow;
                    settings.HeightStart = -1000.0f;
                    settings.HeightFull = -999.0f;
                    for (sizet i = 0; i < views.size(); ++i)
                    {
                        // The other paths repeat the views that show both sides of a wall and a deck.
                        if (path != RenderingPath::Deferred && i > 3)
                            continue;
                        const auto after = capture(views[i], snow ? "Snow" : "");
                        if (path == RenderingPath::Deferred && !snow)
                            std::cout << "[LevelGround] " << views[i].Name << " differing_pixels=" << DifferingPixels(before[i], after) << '\n';
                    }
                }
            }
        }
    } // namespace
} // namespace Kestrel::Tests
