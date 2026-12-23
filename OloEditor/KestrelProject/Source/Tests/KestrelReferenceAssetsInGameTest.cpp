// OLO_TEST_LAYER: L6

// The three reference assets of #2147 as the game shows them: the ticket office (plain and
// under snow), the single chairlift and the ski racks in KestrelStart.olo's own valley, with its
// terrain, conifers, sky, late-morning winter sun and the default graphics preset. For the owner's
// judgement of the assets, and for how they meet level and sloping ground, so the frames are
// written as rendered.
// Run in its own process with OLO_KESTREL_INGAME=vulkan or gl.
// Writes PNGs into git-ignored OloEditor/assets/tests/visual/ingame/.
// OLO_KESTREL_INGAME_LIFT=t_bar or double_chair builds that lift instead (#2150) and takes only its
// views, on either backend.
//
// The lifts, one from level ground and a short one of the same type on the slope (#2175), and the
// ticket offices are built through the player's commands, and the game places and draws the lifts'
// stations. This test's own are the snow-covered office and the racks, which nothing in the game places.
//
// The base lies in the mountain's shadow around noon until late February: on 7 March at 11:00 the
// sun stands 35 degrees high, 17 above the ridge.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Weather/KestrelWeather.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/ModelImporter.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"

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

        constexpr u64 kDay = 24 * 3600;
        constexpr u64 kHour = 11 * 3600;
        constexpr u64 kFirstDay = 55;        // from 6 January 1960
        constexpr f32 kStrategyPitch = 1.0f; // StrategyBuildMode's start camera
        constexpr int kWarmupFrames = 90;    // sky bake, terrain pages, clouds and foliage settle

        constexpr glm::vec2 kLiftBottom{ 341.0f, -1791.0f };
        constexpr glm::vec2 kLiftTop{ 461.0f, -2266.0f };
        // Level ground on the valley floor, a few steps from the lift.
        constexpr glm::vec2 kOffice{ 351.0f, -1776.0f };
        constexpr glm::vec2 kSnowyOffice{ 367.0f, -1776.0f };
        // The slope above them, about 9 degrees: half of what the game lets a building stand on.
        constexpr glm::vec2 kSlopeOffice{ 372.0f, -1822.0f };
        constexpr glm::vec2 kSlopeSnowyOffice{ 390.0f, -1822.0f };
        // A second lift, 60 m beside the first: the first one's top station stands among trees.
        constexpr glm::vec2 kSlopeBottom{ 412.0f, -1822.0f };
        constexpr glm::vec2 kSlopeTop{ 442.0f, -1941.0f };

        struct View
        {
            std::string Name;
            glm::vec3 Eye;
            glm::vec3 Target;
        };

        struct LiftKind
        {
            std::string_view Key;
            const char* Name; // of its pictures
            std::string_view Type;
            f32 Corridor; // LiftTypes.olocontent, CorridorHalfWidthMetres
        };
        constexpr std::array<LiftKind, 3> kLiftKinds{ {
            { "single_chair", "SingleChair", "kestrel.lift.single_chair", 3.0f },
            { "t_bar", "TBar", "kestrel.lift.t_bar", 3.0f },
            { "double_chair", "DoubleChair", "kestrel.lift.double_chair", 3.5f },
        } };

        KestrelConstructionComponent& WritableSite(Scene& scene)
        {
            auto sites = scene.GetAllEntitiesWith<KestrelConstructionComponent>();
            return sites.get<KestrelConstructionComponent>(*sites.begin());
        }

        // A static model as the game draws a building: a mesh with its import settings' LOD chain.
        void PlaceModel(Scene& scene, EditorAssetManager& assets, const std::string& file, glm::vec3 position, f32 yaw)
        {
            const auto handle = assets.GetAssetHandleFromFilePath(file);
            ASSERT_NE(static_cast<u64>(handle), 0u) << file;
            const auto model = AssetManager::GetAsset<MeshSource>(handle);
            ASSERT_TRUE(model) << file;
            auto entity = scene.CreateEntity(std::filesystem::path(file).stem().string());
            auto& transform = entity.GetComponent<TransformComponent>();
            transform.Translation = scene.AbsoluteToRebased(position);
            transform.SetRotation(glm::angleAxis(yaw, glm::vec3(0, 1, 0)));
            entity.AddComponent<MeshComponent>(model);
            (void)ModelImporter::EnsureAutoLODGroup(entity);
        }

        TEST(KestrelReferenceAssetsInGame, StartValleyInWinterSun)
        {
            const auto mode = Env::Get("OLO_KESTREL_INGAME");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_INGAME=vulkan or gl to capture the reference assets in the start valley";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const bool vulkan = *mode == "vulkan";
            const std::string wanted = Env::Get("OLO_KESTREL_INGAME_LIFT").value_or("single_chair");
            const auto kind = std::ranges::find(kLiftKinds, std::string_view(wanted), &LiftKind::Key);
            ASSERT_NE(kind, kLiftKinds.end()) << wanted;
            const bool reference = kind == kLiftKinds.begin();

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL reference assets in the start valley"));

            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            // The HUD's scripts do not run here, so its canvases would only show placeholders.
            TArray<Entity> canvases;
            for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
                canvases.Add(Entity{ entity, scene.Raw() });
            for (Entity canvas : canvases)
                scene->DestroyEntity(canvas);
            ASSERT_NE(C::Find(*scene), nullptr) << "KestrelStart.olo has no construction site";
            WritableSite(*scene).OpeningCapital = 30'000'000;

            scene->PinGameContent();
            // Chairlifts can be researched from 1955.
            auto& start = Clock::Ensure(*scene);
            start.StartYear = 1960;
            start.StartMonth = 1;
            start.StartDay = 6;
            scene->PrepareNewGameWorld({});
            auto& clock = Clock::Ensure(*scene);
            clock.Pacing.Speed = 0;
            clock.StepBudgetMicroseconds = 0;
            scene->OnUpdateRuntime(Timestep{ 0.0f });

            // Build as a player would: research, place, test, open.
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 }));
            const auto content = GameModuleHost::GetActiveContent();
            ASSERT_TRUE(content && content->Database);
            for (const std::string_view tech : { "kestrel.tech.t_bar", "kestrel.tech.chairlift", "kestrel.tech.double_chairlift" })
            {
                const auto* definition = content->Database->Find(tech);
                ASSERT_NE(definition, nullptr) << tech;
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, Research::kResearchCommand,
                                              Research::ResearchCommand{ ContentRef::FromId(tech), definition->GetInteger("ResearchCost").value() }));
            }
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, FirstDescent::kMorning, 0));
            const auto build = [&](glm::vec2 from, glm::vec2 to, u64& record)
            {
                auto line = Shaped(*scene, C::Kind::Lift, kind->Type, { from, to }, kind->Corridor);
                const auto quote = C::QuotePlacement(*scene, line);
                ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
                line.Uses = quote.Required;
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, LiftTool::kBuildCommand, line));
                record = C::Find(*scene)->Records.Last().Id;
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kTest, C::ObjectCommand{ record }));
            };
            u64 lift = 0, slopeLift = 0;
            ASSERT_NO_FATAL_FAILURE(build(kLiftBottom, kLiftTop, lift));
            ASSERT_NO_FATAL_FAILURE(build(kSlopeBottom, kSlopeTop, slopeLift));
            std::array<glm::vec3, 4> offices{};
            const std::array sites{ kOffice, kSnowyOffice, kSlopeOffice, kSlopeSnowyOffice };
            const auto* office = content->Database->Find("kestrel.building.ticket_office");
            ASSERT_NE(office, nullptr);
            for (sizet i = 0; i < sites.size(); ++i)
            {
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kPlace, C::BuildingAt(ContentRef::FromId("kestrel.building.ticket_office"), office->GetInteger("Cost").value(), sites[i].x, sites[i].y)));
                const auto& record = C::Find(*scene)->Records.Last();
                offices[i] = record.Center - glm::vec3(0.0f, record.Size.y * 0.5f, 0.0f);
            }
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + C::Find(*scene)->TestDurationSeconds, 0));
            for (const u64 record : { lift, slopeLift })
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ record }));

            // The first clear morning from late winter on, in the campaign's own weather, with the lift running.
            const auto running = [&]()
            {
                const auto* lifts = Lifts::Find(*scene);
                return lifts && lifts->Operated.Num() == 2 && std::ranges::all_of(lifts->Operated, [&](const auto& operated)
                                                                                  { return Lifts::StatusOf(*scene, operated).State == Lifts::LiftState::Running; });
            };
            bool clear = false;
            f32 cloud = 1.0f;
            for (u64 day = kFirstDay; day < kFirstDay + 40 && !clear; ++day)
            {
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, day * kDay + kHour, 0));
                const auto sky = Weather::Sample(*scene, offices[0]);
                ASSERT_TRUE(sky);
                cloud = sky->CloudFraction;
                clear = cloud < 0.2f && Climate::Kind(*sky) == Climate::Precipitation::None && running();
            }
            ASSERT_TRUE(clear) << "no clear morning with a running lift in 40 days";
            // The shown sun follows a time jump at a capped pace, and the weather blends in.
            for (int i = 0; i < 12; ++i)
                scene->OnUpdateRuntime(Timestep{ 1.0f });
            ASSERT_EQ(Clock::Now(*scene) % kDay, kHour);
            ASSERT_FALSE(clock.Rate.SolarHandoff);
            const auto date = Calendar::DateOf(Clock::Now(*scene), Clock::ConfigOf(clock));
            std::cout << "[InGame] " << date.Year << '-' << date.Month << '-' << date.Day << " 11:00 cloud=" << cloud << '\n';

            // The racks beside the plain office and in front of the snowy one.
            const auto groundAt = [&](f32 x, f32 z)
            {
                const auto ground = C::GroundHeight(*scene, { x, z });
                EXPECT_TRUE(ground) << x << ", " << z;
                return ground.value_or(0.0f);
            };
            const auto onGround = [&](f32 x, f32 z, f32 above = 0.0f)
            { return glm::vec3(x, groundAt(x, z) + above, z); };
            const glm::vec3 rack = onGround(kOffice.x - 7.2f, kOffice.y + 3.0f);
            const std::string models = "Assets/Models/";
            ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, models + "Buildings/TicketOffice/TicketOffice.gltf", offices[0], 0.0f));
            ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, models + "Buildings/TicketOffice/TicketOfficeSnow.gltf", offices[1], 0.0f));
            ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, models + "Buildings/TicketOffice/TicketOffice.gltf", offices[2], 0.0f));
            ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, models + "Buildings/TicketOffice/TicketOfficeSnow.gltf", offices[3], 0.0f));
            ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, models + "Props/SkiRack/SkiRack.gltf", rack, 0.0f));
            ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, models + "Props/SkiRack/SkiRack.gltf", onGround(kSnowyOffice.x + 7.2f, kSnowyOffice.y + 3.0f), 0.0f));

            const auto layout = C::LiftLineOf(*scene, lift);
            ASSERT_TRUE(layout);
            ASSERT_GE(layout->Supports.Num(), 3);
            const auto supportAt = [&](const LiftLine::Support& support, f32 above)
            {
                const auto p = layout->PointAt(support.Distance);
                return glm::vec3(static_cast<f32>(p.x), static_cast<f32>(support.Ground) + above, static_cast<f32>(p.y));
            };
            const glm::vec3 valley = supportAt(layout->Supports[0], 0.0f);
            const glm::vec3 top = supportAt(layout->Supports.Last(), 0.0f);
            const auto& firstTower = layout->Supports[1];
            const glm::vec3 tower = supportAt(firstTower, 0.0f);
            const glm::vec3 towerHead = supportAt(firstTower, static_cast<f32>(firstTower.Height));
            for (const auto& support : layout->Supports)
                std::cout << "[InGame] support at " << support.Distance << " m, ground " << support.Ground << ", rope " << support.Height << " m\n";

            const auto strategy = [](glm::vec3 focus, f32 distance)
            { return focus + distance * glm::vec3(0.0f, std::sin(kStrategyPitch), std::cos(kStrategyPitch)); };
            const auto beside = [&](glm::vec3 at, f32 dx, f32 dz, f32 above)
            { return onGround(at.x + dx, at.z + dz, above); };
            // One instant for every frame, so a camera can wait beside a chair: the first one uphill
            // of the valley station, where the rope still runs low.
            const auto shown = static_cast<f64>(Clock::Now(*scene)) + 1.0;
            LiftVisuals::World lifts;
            LiftVisuals::Present(*scene, lifts, shown, true);
            ASSERT_EQ(lifts.Lines.size(), 2u);
            ASSERT_NO_FATAL_FAILURE(CheckLiftModels(*scene, lifts));
            for (const auto& [record, cable] : lifts.Lines)
            {
                for (const auto& station : cable.Stations)
                {
                    ASSERT_FALSE(station.Wheel.IsEmpty()) << "the game draws the station models, with a wheel that turns";
                    EXPECT_NEAR(station.Origin.y, groundAt(station.Origin.x, station.Origin.z), 0.05f) << "each stands on the ground under its wheel";
                }
            }
            // Both stations of the second lift do stand on a slope: metres of fall over the 8 m a station covers.
            const auto& slopeLine = lifts.Lines.at(slopeLift);
            std::array<glm::vec3, 2> slope{};
            for (sizet end = 0; end < slope.size(); ++end)
            {
                slope[end] = slopeLine.Stations[end].Origin;
                const glm::vec2 up(glm::normalize(kSlopeTop - kSlopeBottom));
                const f32 fall = groundAt(slope[end].x + 4.0f * up.x, slope[end].z + 4.0f * up.y) - groundAt(slope[end].x - 4.0f * up.x, slope[end].z - 4.0f * up.y);
                std::cout << "[InGame] slope " << (end == 0 ? "valley" : "top") << " station at " << slope[end].x << ", " << slope[end].z << ", ground " << slope[end].y
                          << ", falls " << fall << " m in 8\n";
                if (end == 0)
                    EXPECT_GT(fall, 0.6f) << "this is the picture of a station on a slope";
            }
            glm::vec3 chair(0.0f);
            f32 nearest = 1.0e9f;
            for (const auto& grip : lifts.Lines.at(lift).Grips)
            {
                const f32 along = glm::distance(glm::vec2(grip[3].x, grip[3].z), glm::vec2(valley.x, valley.z));
                if (along > 9.0f && along < nearest)
                {
                    nearest = along;
                    chair = glm::vec3(grip[3]) - glm::vec3(0.0f, 1.2f, 0.0f);
                }
            }
            ASSERT_LT(nearest, 40.0f);
            const glm::vec3 up(0, 1, 0);
            const glm::vec3 middle = 0.5f * (valley + offices[1]);
            std::vector<View> views{
                { "Wide_AllTogether", beside(offices[0], 20.0f, 31.0f, 5.0f), middle + up * 3.0f },
                { "TicketOffice_1_EyeHeight", beside(offices[0], 4.0f, 10.0f, 1.7f), offices[0] + up * 2.1f },
                { "TicketOffice_2_20m", beside(offices[0], 9.0f, 17.0f, 5.0f), offices[0] + up * 2.0f },
                { "TicketOffice_3_StrategyCamera", strategy(offices[0], 80.0f), offices[0] },
                { "TicketOfficeSnow_1_EyeHeight", beside(offices[1], 4.0f, 10.0f, 1.7f), offices[1] + up * 2.1f },
                { "TicketOfficeSnow_2_20m", beside(offices[1], 9.0f, 17.0f, 5.0f), offices[1] + up * 2.0f },
                { "TicketOfficeSnow_3_StrategyCamera", strategy(offices[1], 80.0f), offices[1] },
                { "SingleChair_1_ValleyStation_EyeHeight", beside(valley, 8.0f, 7.0f, 1.7f), valley + up * 2.3f },
                { "SingleChair_1_ValleyStation_UphillSide", beside(valley, 5.0f, -10.0f, 1.7f), valley + up * 2.0f },
                { "SingleChair_1_Chair_EyeHeight", beside(chair, 4.5f, 1.5f, 1.7f), chair },
                { "SingleChair_1_Tower_EyeHeight", beside(tower, 12.0f, 20.0f, 1.7f), tower + up * 9.0f },
                { "SingleChair_1_TowerHead", towerHead + glm::vec3(6.0f, 1.0f, 7.0f), towerHead - up * 0.6f },
                { "SingleChair_1_TopStation_EyeHeight", beside(top, 8.0f, 8.0f, 1.7f), top + up * 2.3f },
                { "SingleChair_2_Line_25m", beside(valley, -12.0f, 19.0f, 6.0f), valley + up * 5.0f + glm::vec3(3.0f, 0, -20.0f) },
                { "SingleChair_3_StrategyCamera", strategy(0.5f * (valley + top), 260.0f), 0.5f * (valley + top) },
                { "SkiRack_1_EyeHeight", beside(rack, 1.0f, 3.6f, 1.7f), rack + up * 0.9f },
                { "SkiRack_2_15m", beside(rack, 5.0f, 14.0f, 3.5f), rack + up * 1.0f },
                { "SkiRack_3_StrategyCamera", strategy(rack, 80.0f), rack },
                { "Slope_TicketOffice", beside(offices[2], 9.0f, 14.0f, 1.7f), offices[2] + up * 1.4f },
                { "Slope_TicketOfficeSnow", beside(offices[3], -9.0f, 14.0f, 1.7f), offices[3] + up * 1.4f },
                { "Slope_ValleyStation", beside(slope[0], 7.0f, 13.0f, 1.7f), slope[0] + glm::vec3(1.0f, 1.4f, 0.0f) },
                { "Slope_ValleyStation_Side", beside(slope[0], 13.0f, 1.0f, 1.7f), slope[0] + up * 1.8f },
                { "Slope_TopStation", beside(slope[1], 8.0f, 8.0f, 1.7f), slope[1] + up * 2.0f },
                { "StartCamera", glm::vec3(362.0f, 570.0f, -1666.0f), glm::vec3(362.0f, 570.0f, -1666.0f) - strategy(glm::vec3(0.0f), 1.0f) },
            };

            if (!reference)
            {
                const std::string name = kind->Name;
                views = { { name + "_1_Carrier_EyeHeight", beside(chair, 4.5f, 1.5f, 1.7f), chair },
                          { name + "_1_Tower_EyeHeight", beside(tower, 12.0f, 20.0f, 1.7f), tower + up * (0.6f * static_cast<f32>(firstTower.Height)) },
                          { name + "_1_TowerHead", towerHead + glm::vec3(6.0f, 1.0f, 7.0f), towerHead - up * 0.6f },
                          { name + "_2_Line_25m", beside(valley, -12.0f, 19.0f, 6.0f), valley + up * 5.0f + glm::vec3(3.0f, 0, -20.0f) },
                          { name + "_1_ValleyStation_EyeHeight", beside(valley, 8.0f, 7.0f, 1.7f), valley + up * 2.3f },
                          { name + "_1_TopStation_EyeHeight", beside(top, 8.0f, 8.0f, 1.7f), top + up * 2.3f },
                          { name + "_Slope_ValleyStation", beside(slope[0], 7.0f, 13.0f, 1.7f), slope[0] + glm::vec3(1.0f, 1.4f, 0.0f) },
                          { name + "_Slope_ValleyStation_Side", beside(slope[0], 13.0f, 1.0f, 1.7f), slope[0] + up * 1.8f },
                          { name + "_Slope_TopStation", beside(slope[1], 8.0f, 8.0f, 1.7f), slope[1] + up * 2.0f } };
            }

            scene->SetGridVisible(false);
            scene->SetWorldAxisHelperVisible(false);
            scene->SetLightGizmosVisible(false);
            scene->SetIs3DModeEnabled(true);
            scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
            Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
            // What the runtime does when it opens a scene: its own render settings, then the
            // project's quality tier.
            SceneTransition::ApplySceneRenderSettings(*scene);
            scene->SetRenderingEnabled(true);

            const auto& post = Renderer3D::GetPostProcessSettings();
            std::cout << "[InGame] preset=" << QualityPresetToString(Project::GetActive()->GetConfig().QualityTiering.Preset)
                      << " path=" << ToToken(Renderer3D::GetRendererSettings().Path) << " exposure=" << post.Exposure
                      << " autoExposure=" << post.AutoExposureEnabled << '\n';

            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/ingame";
            const auto frame = [&](const View& view)
            {
                auto& transform = camera.GetComponent<TransformComponent>();
                transform.Translation = scene->AbsoluteToRebased(view.Eye);
                transform.SetRotation(glm::quatLookAt(glm::normalize(view.Target - view.Eye), glm::vec3(0, 1, 0)));
                LiftVisuals::Present(*scene, lifts, shown, true);
                // The labels are HUD.
                for (const auto& [id, cable] : lifts.Lines)
                {
                    for (const u64 label : cable.Labels)
                    {
                        auto entity = scene->TryGetEntityWithUUID(OloEngine::UUID(label));
                        if (!entity)
                            continue;
                        entity->GetComponent<UITextComponent>().m_Text.clear();
                        entity->GetComponent<UIPanelComponent>().m_BackgroundColor.a = 0.0f;
                    }
                }
                scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            };
            for (const View& view : views)
            {
                for (int i = 0; i < kWarmupFrames; ++i)
                    ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                         { frame(view); }));
                const auto file = directory / (view.Name + (vulkan ? "_Vulkan.png" : "_OpenGL.png"));
                const auto pixels = CaptureUIComposite(file);
                ASSERT_FALSE(pixels.empty()) << view.Name;
                const f64 luminance = MeanLuminance(pixels, 0, 0, kCaptureWidth, kCaptureHeight);
                std::cout << "[InGame] " << file.string() << " mean_luminance=" << luminance << '\n';
                EXPECT_GT(luminance, 20.0) << view.Name << " is black";
                EXPECT_LT(luminance, 250.0) << view.Name << " is blown out";
            }
        }
    } // namespace
} // namespace Kestrel::Tests
