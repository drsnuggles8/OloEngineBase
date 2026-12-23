// OLO_TEST_LAYER: L6

// The three reference assets of #2147 as the game shows them: the ticket office (plain and
// under snow), the single chairlift and the ski racks in KestrelStart.olo's own valley, with its
// terrain, conifers, sky, late-morning winter sun and the default graphics preset. For the owner's
// judgement of the assets, and for how they meet level and sloping ground, so the frames are
// written as rendered.
// Run in its own process with OLO_KESTREL_INGAME=vulkan or gl.
// Writes PNGs into git-ignored OloEditor/assets/tests/visual/ingame/.
// OLO_KESTREL_INGAME_LIFT=t_bar or double_chair builds that lift instead (#2150) and takes only its
// views, on either backend; its stations stay the game's boxes.
//
// KestrelVillageInGame is the second case: ski school, Gasthof, church, farmhouses and a hay barn under snow in
// the same valley, which the game does not place yet. It reads the same variable; run one case at a time.
//
// The lift and the ticket offices are built through the player's commands. Two things are this
// test's own, because the game does not draw them yet (#1744): the two station models, which
// replace the game's box stations here, with the rope lowered to their wheel height; and the
// snow-covered office and the racks, which nothing in the game places.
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
#include "OloEngine/Renderer/Instancing/InstancedMeshComponent.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/ModelImporter.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Terrain/Foliage/Forest.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <span>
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
        constexpr u64 kFirstDay = 55; // from 6 January 1960
        // The wheel height of the two station models (Assets/Models/Lifts/README.md). The lift type
        // carries its rope into the game's box stations at 5 m.
        constexpr f32 kStationWheelMetres = 3.2f;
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
        constexpr glm::vec2 kSlopeStation{ 412.0f, -1822.0f }; // the lift's own top station stands among trees

        struct View
        {
            std::string Name;
            glm::vec3 Eye;
            glm::vec3 Target;
            f32 FovDegrees = 0.0f; // vertical; 0 keeps the game camera's own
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

        // KestrelStart.olo at the start of a game in January 1960, paused, without its HUD: the HUD's scripts do
        // not run here, so its canvases would only show placeholders.
        void OpenStartValley(Scene& scene, u64 capital)
        {
            scene.SetRenderingEnabled(false);
            ASSERT_TRUE(SceneSerializer(Ref<Scene>(&scene)).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            TArray<Entity> canvases;
            for (const auto entity : scene.GetAllEntitiesWith<UICanvasComponent>())
                canvases.Add(Entity{ entity, &scene });
            for (Entity canvas : canvases)
                scene.DestroyEntity(canvas);
            ASSERT_NE(C::Find(scene), nullptr) << "KestrelStart.olo has no construction site";
            WritableSite(scene).OpeningCapital = static_cast<Ledger::Money>(capital);

            scene.PinGameContent();
            // Chairlifts can be researched from 1955.
            auto& start = Clock::Ensure(scene);
            start.StartYear = 1960;
            start.StartMonth = 1;
            start.StartDay = 6;
            scene.PrepareNewGameWorld({});
            auto& clock = Clock::Ensure(scene);
            clock.Pacing.Speed = 0;
            clock.StepBudgetMicroseconds = 0;
            scene.OnUpdateRuntime(Timestep{ 0.0f });
        }

        // The first clear morning from late winter on, in the campaign's own weather, on which `ready` holds.
        template<typename Ready>
        void WaitForAClearMorning(Scene& scene, glm::vec3 where, Ready&& ready)
        {
            bool clear = false;
            f32 cloud = 1.0f;
            for (u64 day = kFirstDay; day < kFirstDay + 40 && !clear; ++day)
            {
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(scene, day * kDay + kHour, 0));
                const auto sky = Weather::Sample(scene, where);
                ASSERT_TRUE(sky);
                cloud = sky->CloudFraction;
                clear = cloud < 0.2f && Climate::Kind(*sky) == Climate::Precipitation::None && ready();
            }
            ASSERT_TRUE(clear) << "no clear morning in 40 days";
            // The shown sun follows a time jump at a capped pace, and the weather blends in.
            for (int i = 0; i < 12; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f });
            ASSERT_EQ(Clock::Now(scene) % kDay, kHour);
            const auto& clock = Clock::Ensure(scene);
            ASSERT_FALSE(clock.Rate.SolarHandoff);
            const auto date = Calendar::DateOf(Clock::Now(scene), Clock::ConfigOf(clock));
            std::cout << "[InGame] " << date.Year << '-' << date.Month << '-' << date.Day << " 11:00 cloud=" << cloud << '\n';
        }

        // One picture per view, as the runtime shows the scene: its own render settings, then the project's quality
        // tier. `present` runs before every frame.
        template<typename Present>
        void TakePictures(Scene& scene, VisualCaptureDevice& device, bool vulkan, const std::vector<View>& views, Present&& present)
        {
            scene.SetGridVisible(false);
            scene.SetWorldAxisHelperVisible(false);
            scene.SetLightGizmosVisible(false);
            scene.SetIs3DModeEnabled(true);
            scene.OnViewportResize(kCaptureWidth, kCaptureHeight);
            Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
            SceneTransition::ApplySceneRenderSettings(scene);
            scene.SetRenderingEnabled(true);

            const auto& post = Renderer3D::GetPostProcessSettings();
            std::cout << "[InGame] preset=" << QualityPresetToString(Project::GetActive()->GetConfig().QualityTiering.Preset)
                      << " path=" << ToToken(Renderer3D::GetRendererSettings().Path) << " exposure=" << post.Exposure
                      << " autoExposure=" << post.AutoExposureEnabled << '\n';

            Entity camera = scene.GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            auto& lens = camera.GetComponent<CameraComponent>().Camera;
            const f32 gameFov = lens.GetPerspectiveVerticalFOV();
            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/ingame";
            for (const View& view : views)
            {
                lens.SetPerspectiveVerticalFOV(view.FovDegrees > 0.0f ? glm::radians(view.FovDegrees) : gameFov);
                for (int i = 0; i < kWarmupFrames; ++i)
                {
                    ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                         {
                                                             auto& transform = camera.GetComponent<TransformComponent>();
                                                             transform.Translation = scene.AbsoluteToRebased(view.Eye);
                                                             transform.SetRotation(glm::quatLookAt(glm::normalize(view.Target - view.Eye), glm::vec3(0, 1, 0)));
                                                             present();
                                                             scene.OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); }));
                }
                const auto file = directory / (view.Name + (vulkan ? "_Vulkan.png" : "_OpenGL.png"));
                const auto pixels = CaptureUIComposite(file);
                ASSERT_FALSE(pixels.empty()) << view.Name;
                const f64 luminance = MeanLuminance(pixels, 0, 0, kCaptureWidth, kCaptureHeight);
                std::cout << "[InGame] " << file.string() << " mean_luminance=" << luminance << '\n';
                EXPECT_GT(luminance, 20.0) << view.Name << " is black";
                EXPECT_LT(luminance, 250.0) << view.Name << " is blown out";
            }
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
            ASSERT_NO_FATAL_FAILURE(OpenStartValley(*scene, 30'000'000));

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
            auto line = Shaped(*scene, C::Kind::Lift, kind->Type, { kLiftBottom, kLiftTop }, kind->Corridor);
            const auto quote = C::QuotePlacement(*scene, line);
            ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
            line.Uses = quote.Required;
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, LiftTool::kBuildCommand, line));
            const u64 lift = C::Find(*scene)->Records.Last().Id;
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kTest, C::ObjectCommand{ lift }));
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
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ lift }));

            // The first clear morning from late winter on, with the lift running.
            const auto running = [&]()
            {
                const auto* lifts = Lifts::Find(*scene);
                return lifts && lifts->Operated.Num() == 1 && Lifts::StatusOf(*scene, lifts->Operated[0]).State == Lifts::LiftState::Running;
            };
            ASSERT_NO_FATAL_FAILURE(WaitForAClearMorning(*scene, offices[0], running));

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

            const glm::vec3 slopeStation = onGround(kSlopeStation.x, kSlopeStation.y);
            ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, models + "Lifts/SingleChair/SingleChairValleyStation.gltf", slopeStation, glm::pi<f32>()));

            // The lift's station models, with the rope brought to their wheels.
            for (auto& record : WritableSite(*scene).Records)
            {
                if (record.Id != lift || !reference)
                    continue;
                record.Supports[0].Height = kStationWheelMetres;
                record.Supports.Last().Height = kStationWheelMetres;
            }
            const auto layout = C::LiftLineOf(*scene, lift);
            ASSERT_TRUE(layout);
            ASSERT_GE(layout->Supports.Num(), 3);
            const auto heading = static_cast<f32>(layout->Heading());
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
            if (reference)
            {
                ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, models + "Lifts/SingleChair/SingleChairValleyStation.gltf", valley, heading));
                ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, models + "Lifts/SingleChair/SingleChairTopStation.gltf", top, heading));
            }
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
            ASSERT_EQ(lifts.Lines.size(), 1u);
            glm::vec3 chair(0.0f);
            f32 nearest = 1.0e9f;
            for (const auto& grip : lifts.Lines.begin()->second.Grips)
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
                { "Slope_ValleyStation", beside(slopeStation, 7.0f, 13.0f, 1.7f), slopeStation + glm::vec3(1.0f, 1.4f, 0.0f) },
                { "StartCamera", glm::vec3(362.0f, 570.0f, -1666.0f), glm::vec3(362.0f, 570.0f, -1666.0f) - strategy(glm::vec3(0.0f), 1.0f) },
            };

            if (!reference)
            {
                const std::string name = kind->Name;
                views = { { name + "_1_Carrier_EyeHeight", beside(chair, 4.5f, 1.5f, 1.7f), chair },
                          { name + "_1_Tower_EyeHeight", beside(tower, 12.0f, 20.0f, 1.7f), tower + up * (0.6f * static_cast<f32>(firstTower.Height)) },
                          { name + "_1_TowerHead", towerHead + glm::vec3(6.0f, 1.0f, 7.0f), towerHead - up * 0.6f },
                          { name + "_2_Line_25m", beside(valley, -12.0f, 19.0f, 6.0f), valley + up * 5.0f + glm::vec3(3.0f, 0, -20.0f) } };
            }

            ASSERT_NO_FATAL_FAILURE(TakePictures(*scene, device, vulkan, views, [&]()
                                                 {
                LiftVisuals::Present(*scene, lifts, shown, true);
                // The box stations give way to the station models; the labels are HUD.
                for (const u64 id : lifts.SharedOwners)
                {
                    auto owner = scene->TryGetEntityWithUUID(OloEngine::UUID(id));
                    if (reference && owner && owner->GetName() == "Bullwheels and signals")
                        owner->GetComponent<InstancedMeshComponent>().MeshSource = nullptr;
                }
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
                } }));
        }

        // The player's clearing is recorded but not drawn on the full mountain yet (#1855), so the terrain is asked itself.
        // Called before every frame: the terrain's data is made with the first.
        void ClearForest(Scene& scene, std::span<const ForestCorridor> corridors)
        {
            for (const auto entity : scene.GetAllEntitiesWith<TerrainComponent, TransformComponent>())
            {
                Entity ground{ entity, &scene };
                Ref<TerrainData> data = ground.GetComponent<TerrainComponent>().m_TerrainData;
                if (!data)
                    continue;
                const glm::vec3 absolute = scene.RebasedToAbsolute(ground.GetComponent<TransformComponent>().Translation);
                const glm::vec2 origin(absolute.x, absolute.z);
                std::vector<ForestCorridor> local(corridors.begin(), corridors.end());
                for (ForestCorridor& corridor : local)
                {
                    corridor.From -= origin;
                    corridor.To -= origin;
                }
                EXPECT_TRUE(data->SetForestClearings(local));
            }
        }

        // The valley's houses under snow, by day: what the owner judges them by. Each house stands on the
        // flattest spot near its place and keeps its own foundation. The plot is the valley floor 270 m east of the start
        // camera: 2.3 m of fall over 120 by 60 m, the levellest near the base, cleared of its trees.
        TEST(KestrelVillageInGame, StartValleyByDay)
        {
            const auto mode = Env::Get("OLO_KESTREL_INGAME");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_INGAME=vulkan or gl to capture the village in the start valley";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const bool vulkan = *mode == "vulkan";

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL village in the start valley"));
            auto scene = Scene::Create();
            ASSERT_NO_FATAL_FAILURE(OpenStartValley(*scene, 30'000'000));

            const auto clearTheVillage = [&]()
            { ClearForest(*scene, std::array{ ForestCorridor{ { 560.0f, -1600.0f }, { 730.0f, -1600.0f }, 80.0f }, ForestCorridor{ { 560.0f, -1560.0f }, { 730.0f, -1560.0f }, 80.0f } }); };

            const auto groundAt = [&](f32 x, f32 z)
            {
                const auto ground = C::GroundHeight(*scene, { x, z });
                EXPECT_TRUE(ground) << x << ", " << z;
                return ground.value_or(0.0f);
            };
            struct House
            {
                const char* Model;
                glm::vec2 Near;
                glm::vec2 Half; // of its footprint
                f32 Yaw;        // degrees
                glm::vec3 At{};
            };
            std::vector<House> houses{
                { "Farmhouse/FarmhouseLogSnow", { 572.0f, -1606.0f }, { 5.5f, 5.0f }, 8.0f },
                { "Farmhouse/FarmhouseRenderedSnow", { 596.0f, -1608.0f }, { 5.8f, 7.3f }, 0.0f },
                { "SkiSchool/SkiSchoolSnow", { 620.0f, -1607.0f }, { 7.6f, 5.6f }, 0.0f },
                { "Gasthof/GasthofSnow", { 647.0f, -1608.0f }, { 8.9f, 7.9f }, 0.0f },
                { "Church/ChurchSnow", { 675.0f, -1610.0f }, { 6.6f, 13.6f }, -6.0f },
                { "Farmhouse/FarmhouseBarnSnow", { 700.0f, -1605.0f }, { 6.6f, 9.4f }, -10.0f },
                { "HayBarn/HayBarnBoardsSnow", { 717.0f, -1612.0f }, { 4.3f, 3.7f }, 14.0f },
            };
            for (House& house : houses)
            {
                f32 best = 1.0e9f;
                for (f32 dx = -3.0f; dx <= 3.0f; dx += 1.0f)
                {
                    for (f32 dz = -4.0f; dz <= 4.0f; dz += 1.0f)
                    {
                        const glm::vec2 at = house.Near + glm::vec2(dx, dz);
                        f32 low = 1.0e9f, high = -1.0e9f;
                        for (const f32 sx : { -1.0f, 0.0f, 1.0f })
                        {
                            for (const f32 sz : { -1.0f, 0.0f, 1.0f })
                            {
                                const f32 ground = groundAt(at.x + sx * house.Half.x, at.y + sz * house.Half.y);
                                low = std::min(low, ground);
                                high = std::max(high, ground);
                            }
                        }
                        if (high - low < best)
                        {
                            best = high - low;
                            house.At = glm::vec3(at.x, groundAt(at.x, at.y), at.y);
                        }
                    }
                }
                std::cout << "[InGame] " << house.Model << " at " << house.At.x << ", " << house.At.y << ", " << house.At.z << ", the ground differs by "
                          << best << " m under it\n";
            }
            ASSERT_NO_FATAL_FAILURE(WaitForAClearMorning(*scene, houses[3].At, []()
                                                         { return true; }));
            for (const House& house : houses)
                ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, std::string("Assets/Models/Buildings/") + house.Model + ".gltf", house.At, glm::radians(house.Yaw)));

            const auto beside = [&](const House& house, f32 dx, f32 dz, f32 above)
            {
                const f32 x = house.At.x + dx, z = house.At.z + dz;
                return glm::vec3(x, groundAt(x, z) + above, z);
            };
            const auto strategy = [](glm::vec3 focus, f32 distance)
            { return focus + distance * glm::vec3(0.0f, std::sin(kStrategyPitch), std::cos(kStrategyPitch)); };
            const auto up = [](const House& house, f32 dx, f32 above, f32 dz = 0.0f)
            { return house.At + glm::vec3(dx, above, dz); };
            const House &log = houses[0], &rendered = houses[1], &school = houses[2], &gasthof = houses[3], &church = houses[4], &farm = houses[5];
            std::vector<View> views{
                { "Village_1_FromTheMeadow", beside(gasthof, -30.0f, 58.0f, 7.0f), up(gasthof, 2.0f, 5.0f) },
                { "Village_2_StrategyCamera", strategy(gasthof.At, 130.0f), gasthof.At },
                { "Gasthof_1_AcrossTheStreet", beside(gasthof, -13.0f, 24.0f, 1.7f), up(gasthof, 0.0f, 5.4f) },
                { "Gasthof_2_Entrance", beside(gasthof, 2.4f, 11.5f, 1.7f), up(gasthof, -0.3f, 1.8f, 6.0f) },
                { "Gasthof_3_BayWindow", beside(gasthof, -9.0f, 13.5f, 3.6f), up(gasthof, -4.2f, 5.6f, 6.0f) },
                { "SkiSchool_1_AcrossTheStreet", beside(school, -7.0f, 17.0f, 1.7f), up(school, 0.0f, 3.0f) },
                { "SkiSchool_2_Door", beside(school, -4.2f, 10.0f, 1.7f), up(school, -4.2f, 1.6f, 5.0f) },
                { "Church_1_FromTheGround", beside(church, -14.0f, 34.0f, 1.7f), up(church, 0.0f, 12.5f) },
                { "Church_2_Door", beside(church, 3.4f, 17.5f, 1.7f), up(church, 0.0f, 2.4f, 10.0f) },
                { "Church_3_From60m", beside(church, -30.0f, 52.0f, 13.0f), up(church, 0.0f, 10.0f) },
                { "Farmhouse_1_Rendered", beside(rendered, -8.5f, 16.0f, 1.7f), up(rendered, 0.0f, 3.2f) },
                { "Farmhouse_2_Log", beside(log, 11.0f, 12.0f, 1.8f), up(log, 0.0f, 3.2f) },
                { "Farmhouse_3_WithBarn", beside(farm, 13.0f, 16.0f, 4.6f), up(farm, 0.0f, 3.0f) },
                { "Farmhouse_4_BarnDoorstep", beside(farm, 1.0f, 13.0f, 1.7f), up(farm, -1.4f, 1.7f, 7.0f) },
            };
            // Pictures to lay beside a Blender render of the same model: the camera in the house's own space, its lens and the
            // direction to the sun go into the log, for a render with exactly these (scratch, not part of the tools).
            const auto pair = [&](const char* name, const House& house, glm::vec3 eye, glm::vec3 target, f32 fov)
            {
                if (eye.y < 5.0f) // a person's eyes, above the ground where they stand
                    eye.y += groundAt(house.At.x + eye.x, house.At.z + eye.z) - house.At.y;
                views.push_back({ name, house.At + eye, house.At + target, fov });
                std::cout << "[InGame] pair " << name << " " << house.Model << " eye " << eye.x << ' ' << eye.y << ' ' << eye.z << " target " << target.x
                          << ' ' << target.y << ' ' << target.z << " fov " << fov << '\n';
            };
            pair("Pair_SkiSchool", school, { -6.5f, 1.7f, 15.5f }, { 0.3f, 2.7f, 0.0f }, 44.0f);
            pair("Pair_Gasthof", gasthof, { -12.0f, 1.8f, 22.0f }, { 0.3f, 5.6f, 0.0f }, 48.0f);
            pair("Pair_GasthofDoor", gasthof, { 2.2f, 1.7f, 9.8f }, { -0.3f, 1.45f, 4.9f }, 46.0f);
            pair("Pair_GasthofGameDistance", gasthof, strategy(glm::vec3(0.0f), 80.0f), { 0.0f, 0.0f, 0.0f }, 45.0f);
            ASSERT_NO_FATAL_FAILURE(TakePictures(*scene, device, vulkan, views, clearTheVillage));
            // After the pictures: the clock turns the light only when a frame is drawn; before that the scene's authored one stands here.
            for (const auto entity : scene->GetAllEntitiesWith<DirectionalLightComponent>())
            {
                const auto& sun = Entity{ entity, scene.Raw() }.GetComponent<DirectionalLightComponent>();
                std::cout << "[InGame] light towards " << sun.m_Direction.x << ' ' << sun.m_Direction.y << ' ' << sun.m_Direction.z << " intensity "
                          << sun.m_Intensity << " color " << sun.m_Color.r << ' ' << sun.m_Color.g << ' ' << sun.m_Color.b << '\n';
            }
        }

        // The lifts with their station models under snow, and the slopes' machines, signs and furniture, seen with the
        // cameras of their Blender pictures (D:/Presentations/Kestrel-assets/slopes), so that the two can lie side by side.
        // One scene per process: OLO_KESTREL_INGAME_SCENE is rope_tow, t_bar, single_chair, double_chair or, without it, scenery.
        // The game draws towers, rope and carriers itself; the station models are this test's own until #2175 draws them,
        // with the rope at the height of their wheels (Assets/Models/Lifts/README.md).
        struct LiftScene
        {
            std::string_view Key;
            std::string_view Type;
            f32 Corridor;
            f32 Wheel;
            const char* Valley;
            const char* Top;
            glm::vec2 End;        // of the line; it begins at kLiftBottom
            View AtValley, AtTop; // in the station's own space; the eye's height is above the ground under it
        };
        const std::array<LiftScene, 4> kLiftScenes{ {
            { "rope_tow", "kestrel.lift.rope_tow", 2.0f, 1.0f, "RopeTow/RopeTowDriveSnow", "RopeTow/RopeTowReturnSnow", { 367.0f, -1894.0f }, { "RopeTow_Drive", { -3.5f, 1.70f, 4.3f }, { 0.10f, 1.12f, -0.9f }, 44.0f }, { "RopeTow_Return", { 4.0f, 1.75f, -4.6f }, { 0.2f, 1.1f, 0.8f }, 48.0f } },
            { "t_bar", "kestrel.lift.t_bar", 3.0f, 5.0f, "TBar/TBarValleyStationSnow", "TBar/TBarTopStationSnow", { 438.0f, -2268.0f }, { "TBar_Valley", { 6.6f, 1.75f, 8.2f }, { 0.2f, 3.2f, 0.3f }, 50.0f }, { "TBar_Top", { 6.4f, 1.75f, -8.6f }, { 0.0f, 3.2f, 0.4f }, 50.0f } },
            { "single_chair", "kestrel.lift.single_chair", 3.0f, 3.2f, "SingleChair/SingleChairValleyStationSnow", "SingleChair/SingleChairTopStationSnow", { 438.0f, -2268.0f }, { "SingleChair_Valley", { 4.6f, 1.75f, 7.0f }, { -0.8f, 2.0f, 0.4f }, 48.0f }, { "SingleChair_Top", { -4.4f, 1.75f, -7.2f }, { 0.5f, 2.0f, -0.3f }, 48.0f } },
            { "double_chair", "kestrel.lift.double_chair", 3.5f, 3.6f, "DoubleChair/DoubleChairValleyStationSnow", "DoubleChair/DoubleChairTopStationSnow", { 438.0f, -2268.0f }, { "DoubleChair_Valley", { 5.2f, 1.8f, 11.0f }, { 0.0f, 2.7f, 1.2f }, 44.0f }, { "DoubleChair_Top", { -5.0f, 1.8f, -10.8f }, { 0.4f, 2.7f, -1.2f }, 44.0f } },
        } };

        // A spot of the valley with its own axes, as a Blender scene has them.
        struct Spot
        {
            const Scene* World = nullptr;
            glm::vec2 At{};
            f32 Yaw = 0.0f; // radians

            glm::vec2 Plan(f32 x, f32 z) const
            {
                return At + glm::vec2(x * std::cos(Yaw) + z * std::sin(Yaw), -x * std::sin(Yaw) + z * std::cos(Yaw));
            }
            glm::vec3 Point(f32 x, f32 z, f32 above = 0.0f) const
            {
                const glm::vec2 at = Plan(x, z);
                const auto ground = C::GroundHeight(*World, at);
                EXPECT_TRUE(ground) << at.x << ", " << at.y;
                return { at.x, ground.value_or(0.0f) + above, at.y };
            }
            View Seen(const std::string& name, glm::vec3 eye, glm::vec3 target, f32 fov) const
            {
                return { name, Point(eye.x, eye.z, eye.y), Point(target.x, target.z, target.y), fov };
            }
        };

        // `tilted` lays a loose thing on the hill, as a groomer or a deck chair stands; a post or a hut stays upright.
        void PlaceAt(Scene& scene, EditorAssetManager& assets, const Spot& spot, const std::string& model, f32 x, f32 z, f32 yawDegrees, bool tilted = false)
        {
            const glm::vec3 at = spot.Point(x, z);
            const f32 yaw = spot.Yaw + glm::radians(yawDegrees);
            const auto handle = assets.GetAssetHandleFromFilePath("Assets/Models/" + model + ".gltf");
            ASSERT_NE(static_cast<u64>(handle), 0u) << model;
            const auto source = AssetManager::GetAsset<MeshSource>(handle);
            ASSERT_TRUE(source) << model;
            auto entity = scene.CreateEntity(std::filesystem::path(model).filename().string());
            glm::quat rotation = glm::angleAxis(yaw, glm::vec3(0, 1, 0));
            if (tilted)
            {
                constexpr f32 reach = 0.8f;
                const glm::vec3 across = spot.Point(x + reach, z) - spot.Point(x - reach, z);
                const glm::vec3 along = spot.Point(x, z + reach) - spot.Point(x, z - reach);
                const glm::vec3 normal = glm::normalize(glm::cross(along, across));
                const glm::vec3 axis = glm::cross(glm::vec3(0, 1, 0), normal);
                if (const f32 sine = glm::length(axis); sine > 1.0e-5f)
                    rotation = glm::angleAxis(std::asin(std::min(sine, 1.0f)), axis / sine) * rotation;
            }
            auto& transform = entity.GetComponent<TransformComponent>();
            transform.Translation = scene.AbsoluteToRebased(at);
            transform.SetRotation(rotation);
            entity.AddComponent<MeshComponent>(source);
            (void)ModelImporter::EnsureAutoLODGroup(entity);
        }

        TEST(KestrelSlopesInGame, StartValleyByDay)
        {
            const auto mode = Env::Get("OLO_KESTREL_INGAME");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_INGAME=vulkan or gl to capture the slopes' assets in the start valley";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const bool vulkan = *mode == "vulkan";
            const std::string wanted = Env::Get("OLO_KESTREL_INGAME_SCENE").value_or("scenery");
            const auto kind = std::ranges::find(kLiftScenes, std::string_view(wanted), &LiftScene::Key);
            ASSERT_TRUE(kind != kLiftScenes.end() || wanted == "scenery") << wanted;

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL slopes in the start valley"));
            auto scene = Scene::Create();
            ASSERT_NO_FATAL_FAILURE(OpenStartValley(*scene, 30'000'000));
            const auto strategy = [](glm::vec3 focus, f32 distance)
            { return focus + distance * glm::vec3(0.0f, std::sin(kStrategyPitch), std::cos(kStrategyPitch)); };
            std::vector<View> views;

            if (kind == kLiftScenes.end())
            {
                // Terrace and yard on ground of less than 2 degrees, as far as the height map knows; signs, groomer and snow gun on the hill, 7 to 9
                // degrees, which rises towards -Z.
                const Spot terrace{ scene.Raw(), { 382.0f, -1751.0f }, 0.0f };
                const Spot yard{ scene.Raw(), { 416.0f, -1710.0f }, 0.0f };
                const Spot piste{ scene.Raw(), { 404.0f, -1822.0f }, -glm::half_pi<f32>() };
                const Spot groomer{ scene.Raw(), { 436.0f, -1806.0f }, glm::pi<f32>() };
                const Spot guns{ scene.Raw(), { 418.0f, -1796.0f }, glm::pi<f32>() };
                ASSERT_NO_FATAL_FAILURE(WaitForAClearMorning(*scene, terrace.Point(0, 0), []()
                                                             { return true; }));

                struct Thing
                {
                    const Spot& On;
                    const char* Model;
                    f32 X, Z, Yaw;
                    bool Tilted = false;
                };
                const Thing things[] = {
                    { terrace, "Buildings/SkiSchool/SkiSchoolSnow", 0.0f, -8.5f, 0.0f },
                    { terrace, "Props/TerraceTable/TerraceTableLaid", -2.6f, 1.0f, 12.0f, true },
                    { terrace, "Props/TerraceTable/TerraceTable", 1.2f, 0.2f, -6.0f, true },
                    { terrace, "Props/DeckChair/DeckChairRed", -4.6f, 4.6f, -18.0f, true },
                    { terrace, "Props/DeckChair/DeckChairBlue", -3.4f, 5.0f, -4.0f, true },
                    { terrace, "Props/DeckChair/DeckChairGreen", -2.1f, 4.9f, 10.0f, true },
                    { terrace, "Props/Bench/BenchSnow", 5.4f, 0.6f, -28.0f },
                    { terrace, "Props/Bench/LogBenchSnow", 5.6f, 5.0f, -60.0f },
                    { terrace, "Props/SkisInSnow/SkisGroup", 3.6f, 3.6f, -10.0f },
                    { terrace, "Props/SkisInSnow/SkisHickory", 1.7f, 4.6f, 14.0f },
                    { terrace, "Props/SkisInSnow/SkisBlack", 0.6f, 5.2f, -8.0f },
                    { terrace, "Props/Flagpole/Flagpole", -6.8f, 1.5f, 8.0f },
                    { terrace, "Props/WoodenSled/WoodenSled", 2.9f, 6.2f, 35.0f, true },
                    { yard, "Buildings/FirstAidHut/FirstAidHutSnow", -6.4f, -1.0f, 62.0f },
                    { yard, "Props/LampPost/LampPostSnow", 3.9f, 3.6f, -90.0f },
                    { yard, "Props/LampPost/LampPostCastSnow", -1.2f, -7.4f, 78.0f },
                    { yard, "Props/Loudspeaker/LoudspeakerPoleSnow", 4.6f, -9.6f, -20.0f },
                    { yard, "Props/Firewood/FirewoodStackSnow", -2.6f, -3.7f, 28.0f },
                    { yard, "Props/Firewood/ChoppingBlockSnow", -1.5f, -0.6f, 20.0f },
                    { yard, "Props/Barrels/BarrelGroupSnow", -4.2f, 3.6f, 40.0f },
                    { yard, "Props/MilkCans/MilkCanStandSnow", 5.1f, -0.4f, -62.0f },
                    { yard, "Props/RescueSled/RescueSledPacked", -0.6f, 3.6f, 40.0f, true },
                    { yard, "Props/WoodenSled/WoodenSledHorned", 1.6f, 1.4f, -25.0f, true },
                    { piste, "Piste/PisteMarker/PisteMarkerRedSnow", -2.5f, 15.5f, 90.0f },
                    { piste, "Piste/Signpost/SignpostSnow", 3.0f, 8.6f, 78.0f },
                    { piste, "Piste/ClosedRope/ClosedRopeSnow", -4.0f, 11.4f, 90.0f },
                    { piste, "Piste/AvalancheBoard/AvalancheBoardHighSnow", -5.2f, 14.4f, 78.0f },
                    { piste, "Piste/AvalancheFlag/AvalancheFlagSnow", -7.4f, 15.6f, 70.0f },
                    { piste, "Piste/EdgePole/EdgePoleRed", -1.0f, 7.2f, 90.0f },
                    { piste, "Piste/EdgePole/EdgePoleRed", -8.0f, 7.2f, 90.0f },
                    { groomer, "Machines/Groomer/GroomerSnow", 0.0f, 0.0f, 0.0f, true },
                    { groomer, "Machines/Groomer/GroomerDragSnow", 0.0f, -3.43f, 0.0f, true },
                    { guns, "Machines/Hydrant/HydrantSnow", 0.0f, 0.0f, 0.0f },
                    { guns, "Machines/Hydrant/HoseRunSnow", 0.0f, 2.35f, 0.0f, true },
                    { guns, "Machines/SnowGun/SnowGunIced", 2.6f, 3.4f, 150.0f, true },
                };
                for (const Thing& thing : things)
                    ASSERT_NO_FATAL_FAILURE(PlaceAt(*scene, *device.Assets, thing.On, thing.Model, thing.X, thing.Z, thing.Yaw, thing.Tilted));

                views = {
                    terrace.Seen("Terrace_All", { 3.6f, 2.5f, 11.2f }, { -0.6f, 1.1f, 0.4f }, 46.0f),
                    terrace.Seen("Terrace_DeckChairs", { -6.3f, 1.65f, 7.6f }, { -1.2f, 0.6f, 1.6f }, 48.0f),
                    yard.Seen("Yard_All", { 2.2f, 2.2f, 12.4f }, { 0.6f, 1.9f, -4.0f }, 48.0f),
                    yard.Seen("Yard", { 1.8f, 1.7f, 5.6f }, { -3.2f, 0.5f, -1.0f }, 50.0f),
                    piste.Seen("Signs", { 8.2f, 1.75f, 10.4f }, { -3.0f, 1.0f, 12.2f }, 44.0f),
                    groomer.Seen("Groomer", { 4.55f, 1.55f, 3.45f }, { 0.0f, 0.98f, -0.25f }, 40.0f),
                    groomer.Seen("Groomer_Front", { 2.1f, 1.15f, 3.3f }, { 0.72f, 0.52f, 1.35f }, 40.0f),
                    groomer.Seen("Groomer_Cab", { 1.75f, 1.75f, 1.95f }, { 0.15f, 1.45f, -0.2f }, 52.0f),
                    groomer.Seen("Groomer_Back", { -3.7f, 1.95f, -7.6f }, { 0.1f, 0.55f, -2.2f }, 42.0f),
                    guns.Seen("Hydrant", { 1.15f, 1.62f, 2.15f }, { 0.0f, 0.92f, 0.0f }, 46.0f),
                    guns.Seen("SnowGun", { 0.9f, 1.55f, 5.3f }, { 2.55f, 0.75f, 3.5f }, 44.0f),
                    { "Terrace_StrategyCamera", strategy(terrace.Point(0, 0), 70.0f), terrace.Point(0, 0) },
                    { "Groomer_StrategyCamera", strategy(groomer.Point(0, 0), 50.0f), groomer.Point(0, 0) },
                };
                ASSERT_NO_FATAL_FAILURE(TakePictures(*scene, device, vulkan, views, [&]()
                                                     { ClearForest(*scene, std::array{ ForestCorridor{ { 382.0f, -1770.0f }, { 382.0f, -1720.0f }, 50.0f },
                                                                                       ForestCorridor{ { 416.0f, -1722.0f }, { 416.0f, -1692.0f }, 36.0f },
                                                                                       ForestCorridor{ { 396.0f, -1812.0f }, { 446.0f, -1812.0f }, 50.0f } }); }));
                return;
            }

            // Build the lift as a player would: research, place, test, open.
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
            auto line = Shaped(*scene, C::Kind::Lift, kind->Type, { kLiftBottom, kind->End }, kind->Corridor);
            const auto quote = C::QuotePlacement(*scene, line);
            ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
            line.Uses = quote.Required;
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, LiftTool::kBuildCommand, line));
            const u64 lift = C::Find(*scene)->Records.Last().Id;
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kTest, C::ObjectCommand{ lift }));
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + C::Find(*scene)->TestDurationSeconds, 0));
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ lift }));
            const Spot bottom{ scene.Raw(), kLiftBottom, 0.0f };
            ASSERT_NO_FATAL_FAILURE(WaitForAClearMorning(*scene, bottom.Point(0, 0), [&]()
                                                         {
                const auto* lifts = Lifts::Find(*scene);
                return lifts && lifts->Operated.Num() == 1 && Lifts::StatusOf(*scene, lifts->Operated[0]).State == Lifts::LiftState::Running; }));
            for (auto& record : WritableSite(*scene).Records)
            {
                if (record.Id != lift)
                    continue;
                record.Supports[0].Height = kind->Wheel;
                record.Supports.Last().Height = kind->Wheel;
            }
            const auto layout = C::LiftLineOf(*scene, lift);
            ASSERT_TRUE(layout);
            ASSERT_GE(layout->Supports.Num(), 3);
            const auto heading = static_cast<f32>(layout->Heading());
            const auto spotOf = [&](const LiftLine::Support& support)
            {
                const auto at = layout->PointAt(support.Distance);
                return Spot{ scene.Raw(), { static_cast<f32>(at.x), static_cast<f32>(at.y) }, heading };
            };
            const Spot valley = spotOf(layout->Supports[0]), top = spotOf(layout->Supports.Last()), tower = spotOf(layout->Supports[1]);
            ASSERT_NO_FATAL_FAILURE(PlaceAt(*scene, *device.Assets, valley, std::string("Lifts/") + kind->Valley, 0, 0, 0));
            ASSERT_NO_FATAL_FAILURE(PlaceAt(*scene, *device.Assets, top, std::string("Lifts/") + kind->Top, 0, 0, 0));

            // One instant for every frame. A carrier near the valley station, where the rope still runs low.
            const auto shown = static_cast<f64>(Clock::Now(*scene)) + 1.0;
            LiftVisuals::World lifts;
            LiftVisuals::Present(*scene, lifts, shown, true);
            ASSERT_EQ(lifts.Lines.size(), 1u);
            const std::string name = kind->AtValley.Name.substr(0, kind->AtValley.Name.find('_'));
            const f32 towerTop = static_cast<f32>(layout->Supports[1].Height);
            views = { valley.Seen(kind->AtValley.Name, kind->AtValley.Eye, kind->AtValley.Target, kind->AtValley.FovDegrees),
                      top.Seen(kind->AtTop.Name, kind->AtTop.Eye, kind->AtTop.Target, kind->AtTop.FovDegrees),
                      valley.Seen(name + "_UpTheLine", { -7.5f, 2.4f, -9.0f }, { 0.5f, 3.0f, 12.0f }, 50.0f),
                      tower.Seen(name + "_Tower", { 9.0f, 1.7f, -11.0f }, { 0.0f, 0.6f * towerTop, 0.0f }, 50.0f),
                      { name + "_StrategyCamera", strategy(valley.Point(0, 0), 70.0f), valley.Point(0, 0) } };
            glm::vec3 carrier(0.0f);
            f32 nearest = 1.0e9f;
            for (const auto& grip : lifts.Lines.begin()->second.Grips)
            {
                const f32 along = glm::distance(glm::vec2(grip[3].x, grip[3].z), valley.At);
                if (along > 9.0f && along < nearest)
                {
                    nearest = along;
                    carrier = glm::vec3(grip[3]);
                }
            }
            if (nearest < 60.0f && kind->Key != "rope_tow")
            {
                const glm::vec3 seat = carrier - glm::vec3(0.0f, 1.2f, 0.0f);
                views.push_back({ name + "_Carrier", seat + glm::vec3(3.4f, 0.4f, 2.0f), seat, 44.0f });
            }
            // The game is to clear and level the ground of a station (#2157); until then the test clears it.
            const glm::vec2 along = glm::normalize(kind->End - kLiftBottom);
            ASSERT_NO_FATAL_FAILURE(TakePictures(*scene, device, vulkan, views, [&]()
                                                 {
                ClearForest(*scene, std::array{ ForestCorridor{ kLiftBottom, kind->End, 16.0f }, ForestCorridor{ kind->End - 14.0f * along, kind->End + 12.0f * along, 32.0f } });
                LiftVisuals::Present(*scene, lifts, shown, true);
                // The game's box stations give way to the models; the labels are HUD.
                for (const u64 id : lifts.SharedOwners)
                {
                    auto owner = scene->TryGetEntityWithUUID(OloEngine::UUID(id));
                    if (owner && owner->GetName() == "Bullwheels and signals")
                        owner->GetComponent<InstancedMeshComponent>().MeshSource = nullptr;
                }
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
                } }));
        }
    } // namespace
} // namespace Kestrel::Tests
