// OLO_TEST_LAYER: L6

// The three reference assets of #2147 as the game shows them: the ticket office (plain and
// under snow), the single chairlift and the ski racks in KestrelStart.olo's own valley, with its
// terrain, conifers, sky, late-morning winter sun and the default graphics preset. For the owner's
// judgement of the assets, and for how they meet level and sloping ground, so the frames are
// written as rendered.
// Run in its own process with OLO_KESTREL_INGAME=vulkan or gl.
// Writes PNGs into git-ignored OloEditor/assets/tests/visual/ingame/.
// OLO_KESTREL_INGAME_LIFT=rope_tow, t_bar or double_chair builds that lift instead (#2150) and takes only
// its views, on either backend.
//
// The lifts, one from level ground and a short one of the same type on the slope (#2175), and the
// ticket offices are built through the player's commands, and the game places and draws the lifts'
// stations. This test's own are the snow-covered office and the racks, which nothing in the game places.
//
// KestrelPairs, at the end, is the game's half of the Blender pairs (#2215).
// KestrelRoofsInGame places buildings as the player does and shows them as the game draws them in the snow (#2165).
// KestrelVillageInGame is the second case: ski school, Gasthof, church, farmhouses and a hay barn under snow in
// the same valley, which the game does not place yet. It reads the same variable; run one case at a time.
//
// The base lies in the mountain's shadow around noon until late February: on 7 March at 11:00 the
// sun stands 35 degrees high, 17 above the ridge.

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Presentation/LiftVisuals.h"
#include "Kestrel/Presentation/WinterLook.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/FirstDescent.h"
#include "Kestrel/Snow/KestrelSnowpack.h"
#include "Kestrel/Snow/KestrelSnowpackComponent.h"
#include "Kestrel/Weather/KestrelWeather.h"
#include "Kestrel/Weather/KestrelWeatherComponent.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/MeshSource.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Renderer/RenderingPath.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/ModelImporter.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"
#include "OloEngine/Terrain/Foliage/Forest.h"
#include "OloEngine/Terrain/TerrainData.h"

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <span>
#include <sstream>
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
        constexpr glm::vec2 kLiftTop{ 438.0f, -2268.0f }; // level enough for a station's pad (#2157)
        // Level ground on the valley floor, a few steps from the lift.
        constexpr glm::vec2 kOffice{ 363.0f, -1774.0f };
        constexpr glm::vec2 kSnowyOffice{ 381.0f, -1774.0f };
        // The slope above them, about 9 degrees: half of what the game lets a building stand on.
        constexpr glm::vec2 kSlopeOffice{ 372.0f, -1822.0f };
        constexpr glm::vec2 kSlopeSnowyOffice{ 390.0f, -1822.0f };
        // A second lift, 60 m beside the first: the first one's top station stands among trees.
        constexpr glm::vec2 kSlopeBottom{ 430.0f, -1822.0f };
        constexpr glm::vec2 kSlopeTop{ 451.0f, -1970.0f };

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
            f32 Corridor;       // LiftTypes.olocontent, CorridorHalfWidthMetres
            glm::vec2 Top;      // of the line from level ground, which begins at kLiftBottom
            glm::vec2 SlopeTop; // of the second one, which begins at kSlopeBottom
            f32 LooksAt;        // metres below the grip: the middle of what a rider sits on or holds
        };
        // A rope tow is a short lift for a gentle slope.
        constexpr std::array<LiftKind, 4> kLiftKinds{ {
            { "single_chair", "SingleChair", "kestrel.lift.single_chair", 3.0f, kLiftTop, kSlopeTop, 1.2f },
            { "t_bar", "TBar", "kestrel.lift.t_bar", 3.0f, kLiftTop, kSlopeTop, 1.2f },
            { "double_chair", "DoubleChair", "kestrel.lift.double_chair", 3.5f, kLiftTop, kSlopeTop, 1.2f },
            { "rope_tow", "RopeTow", "kestrel.lift.rope_tow", 2.0f, { 367.0f, -1894.0f }, { 407.0f, -1890.0f }, 0.2f }, // farther up that slope it is too steep for it
        } };

        KestrelConstructionComponent& WritableSite(Scene& scene)
        {
            auto sites = scene.GetAllEntitiesWith<KestrelConstructionComponent>();
            return sites.get<KestrelConstructionComponent>(*sites.begin());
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
                                                             WinterLook::Present(scene, 1.0f / 60.0f); // the simulation's snow on the ground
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
            ASSERT_NO_FATAL_FAILURE(build(kLiftBottom, kind->Top, lift));
            ASSERT_NO_FATAL_FAILURE(build(kSlopeBottom, kind->SlopeTop, slopeLift));
            std::array<glm::vec3, 4> offices{};
            const std::array sites{ kOffice, kSnowyOffice, kSlopeOffice, kSlopeSnowyOffice };
            const auto* office = content->Database->Find("kestrel.building.ticket_office");
            ASSERT_NE(office, nullptr);
            for (sizet i = 0; i < sites.size(); ++i)
            {
                // The price includes the ground's levelling (#2157), which keeps off a lift's: a few metres farther then.
                C::PlacementCommand placed;
                C::PlacementQuote quote;
                for (f32 farther = 0.0f; farther <= 16.0f && (farther <= 0.0f || !quote.Verdict.Accepted); farther += 2.0f)
                {
                    placed = C::BuildingAt(ContentRef::FromId("kestrel.building.ticket_office"), office->GetInteger("Cost").value(), sites[i].x, sites[i].y + farther);
                    quote = C::QuotePlacement(*scene, placed);
                }
                ASSERT_TRUE(quote.Verdict.Accepted) << quote.Verdict.Reason;
                placed.QuotedCost = quote.Cost;
                placed.Uses = quote.Required;
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kPlace, placed));
                const auto& record = C::Find(*scene)->Records.Last();
                offices[i] = record.Center - glm::vec3(0.0f, record.Size.y * 0.5f, 0.0f);
            }
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + C::Find(*scene)->TestDurationSeconds, 0));
            for (const u64 record : { lift, slopeLift })
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ record }));

            // The first clear morning from late winter on, with the lift running.
            const auto running = [&]()
            {
                const auto* lifts = Lifts::Find(*scene);
                return lifts && lifts->Operated.Num() == 2 && std::ranges::all_of(lifts->Operated, [&](const auto& operated)
                                                                                  { return Lifts::StatusOf(*scene, operated).State == Lifts::LiftState::Running; });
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
                const glm::vec2 up(glm::normalize(kind->SlopeTop - kSlopeBottom));
                // Beyond the ground that was levelled for it (#2157).
                const f32 fall = groundAt(slope[end].x + 14.0f * up.x, slope[end].z + 14.0f * up.y) - groundAt(slope[end].x - 14.0f * up.x, slope[end].z - 14.0f * up.y);
                std::cout << "[InGame] slope " << (end == 0 ? "valley" : "top") << " station at " << slope[end].x << ", " << slope[end].z << ", ground " << slope[end].y
                          << ", falls " << fall << " m in 28\n";
                if (end == 0)
                    EXPECT_GT(fall, 2.0f) << "this is the picture of a station on a slope";
            }
            glm::vec3 chair(0.0f);
            f32 nearest = 1.0e9f;
            for (const auto& grip : lifts.Lines.at(lift).Grips)
            {
                const f32 along = glm::distance(glm::vec2(grip[3].x, grip[3].z), glm::vec2(valley.x, valley.z));
                if (along > 9.0f && along < nearest)
                {
                    nearest = along;
                    chair = glm::vec3(grip[3]) - glm::vec3(0.0f, kind->LooksAt, 0.0f);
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
                { "StartCamera", FirstDescent::kOverlook, FirstDescent::OverlookTarget() },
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

            ASSERT_NO_FATAL_FAILURE(TakePictures(*scene, device, vulkan, views, [&]()
                                                 {
                LiftVisuals::Present(*scene, lifts, shown, true);
                // The symbols are HUD.
                for (const auto& [id, cable] : lifts.Lines)
                {
                    auto entity = scene->TryGetEntityWithUUID(OloEngine::UUID(cable.Symbol));
                    if (!entity)
                        continue;
                    entity->GetComponent<UIImageComponent>().m_IconName.clear();
                    entity->GetComponent<UIPanelComponent>() = {};
                    entity->GetComponent<UIPanelComponent>().m_BackgroundColor.a = 0.0f;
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

        // The village's plot without its trees, before every frame.
        void ClearTheVillagePlot(Scene& scene)
        {
            ClearForest(scene, std::array{ ForestCorridor{ { 560.0f, -1600.0f }, { 730.0f, -1600.0f }, 80.0f }, ForestCorridor{ { 560.0f, -1560.0f }, { 730.0f, -1560.0f }, 80.0f } });
        }

        // The valley's houses under snow, by day: what the owner judges them by. Each house stands on the
        // flattest spot near its place and keeps its own foundation. The plot is the valley floor 270 m east of the start
        // camera: 2.3 m of fall over 120 by 60 m, the levellest near the base, cleared of its trees.
        // The restaurant, a hut and a ticket office on the slope, on the ground the game levels for them.
        TEST(KestrelRoofsInGame, PlacedBuildingsCarryTheSnowThatLies)
        {
            const auto mode = Env::Get("OLO_KESTREL_INGAME");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_INGAME=vulkan or gl to capture buildings in the snow";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const bool vulkan = *mode == "vulkan";
            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL snow on the roofs"));
            auto scene = Scene::Create();
            ASSERT_NO_FATAL_FAILURE(OpenStartValley(*scene, 30'000'000));

            struct Building
            {
                const char* Id;
                const char* Name;
                glm::vec2 At;
                u64 Record = 0;
                glm::vec3 Foot{ 0.0f };
                glm::vec3 Size{ 0.0f };
            };
            std::array<Building, 3> buildings{ { { "kestrel.building.restaurant", "Restaurant", { 372.0f, -1816.0f } },
                                                 { "kestrel.building.ticket_office", "TicketOffice", { 400.0f, -1822.0f } },
                                                 { "kestrel.building.hut", "Hut", { 420.0f, -1826.0f } } } };
            for (Building& building : buildings)
            {
                C::PlacementCommand command;
                C::PlacementQuote quote;
                for (f32 farther = 0.0f; farther <= 24.0f && (farther <= 0.0f || !quote.Verdict.Accepted); farther += 3.0f)
                {
                    command = C::BuildingAt(ContentRef::FromId(building.Id), 0, building.At.x, building.At.y + farther);
                    quote = C::QuotePlacement(*scene, command);
                }
                ASSERT_TRUE(quote.Verdict.Accepted) << building.Name << ": " << quote.Verdict.Reason;
                command.QuotedCost = quote.Cost;
                command.Uses = quote.Required;
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kPlace, command));
                const auto& record = C::Find(*scene)->Records.Last();
                building.Record = record.Id;
                building.Size = record.Size;
                building.Foot = record.Center - glm::vec3(0.0f, record.Size.y * 0.5f, 0.0f);
                std::cout << "[Roofs] " << building.Name << " at " << building.Foot.x << ", " << building.Foot.y << ", " << building.Foot.z << '\n';
            }
            ASSERT_NO_FATAL_FAILURE(WaitForAClearMorning(*scene, buildings[0].Foot, [&]
                                                         { return Snow::DepthAt(*scene, { buildings[0].Foot.x, buildings[0].Foot.z }) > 0.3f; }));

            // What it costs to draw them for the first time, with both models of each, and to change the roofs.
            const auto draw = [&](const char* what, bool roof)
            {
                const auto begin = std::chrono::steady_clock::now();
                C::DrawBuildings(*scene);
                std::cout << "[Roofs] " << what << ": " << std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begin).count() << " ms\n";
                for (const Building& building : buildings)
                    EXPECT_EQ(C::HasRoofSnow(*scene, building.Record), std::optional(roof)) << building.Name;
            };
            const auto setSky = [&](f32 cloud, f32 millimetres)
            {
                auto& today = Weather::Find(*scene)->Today;
                for (auto* sky : { &today.Station, &today.Summit })
                {
                    sky->TemperatureC = -6.0f;
                    sky->PrecipitationMm = millimetres;
                    sky->CloudFraction = cloud;
                    sky->WindMetresPerSecond = 1.0f;
                }
                today.PrecipitationStartHour = static_cast<u32>(Clock::Now(*scene) % kDay / 3'600);
                today.PrecipitationHours = 2;
            };
            const auto passAnHour = [&]
            { ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, (Clock::Now(*scene) / 3'600 + 1) * 3'600, 0)); };
            // The shown sun follows a time jump at a capped pace, and the weather blends in.
            const auto settle = [&]
            {
                for (int i = 0; i < 12; ++i)
                    scene->OnUpdateRuntime(Timestep{ 1.0f });
            };
            draw("the first of each kind, with both models", true);
            // A thaw took everything; then it snows while the scene runs.
            for (auto& cell : Snow::Find(*scene)->Grid.Cells())
                cell.Snow = {};
            setSky(0.05f, 0.0f);
            ASSERT_NO_FATAL_FAILURE(passAnHour());
            draw("an hour later on bare ground", false);
            settle();

            const auto beside = [&](glm::vec3 at, f32 dx, f32 dz, f32 above)
            {
                const auto ground = C::GroundHeight(*scene, { at.x + dx, at.z + dz });
                EXPECT_TRUE(ground);
                return glm::vec3(at.x + dx, ground.value_or(at.y) + above, at.z + dz);
            };
            std::vector<View> views;
            const glm::vec3 up(0, 1, 0);
            for (const Building& building : buildings)
            {
                const std::string name = std::string("Roof_") + building.Name;
                const f32 w = building.Size.x * 0.5f, d = building.Size.z * 0.5f, h = building.Size.y;
                const f32 away = building.Size.x + 6.0f;
                views.push_back({ name + "_1_Near", beside(building.Foot, w * 0.7f + 5.0f, d + away * 0.7f, 1.7f), building.Foot + up * (h * 0.45f) });
                // The heap of snow at its foot, along the walls that stand across the slope.
                views.push_back({ name + "_2_Foot", beside(building.Foot, w + 5.0f, d + 1.0f, 1.5f), building.Foot + glm::vec3(w * 0.4f, 0.5f, -d * 0.2f) });
                views.push_back({ name + "_3_Uphill", beside(building.Foot, -w - 6.0f, -d - 6.0f, 2.5f), building.Foot + up * (h * 0.3f) });
                views.push_back({ name + "_4_Strategy", building.Foot + 80.0f * glm::vec3(0.0f, std::sin(kStrategyPitch), std::cos(kStrategyPitch)), building.Foot });
            }
            const glm::vec3 middle = (buildings[0].Foot + buildings[2].Foot) * 0.5f;
            views.push_back({ "Roof_All_Strategy", middle + 130.0f * glm::vec3(0.0f, std::sin(kStrategyPitch), std::cos(kStrategyPitch)), middle });
            const std::vector<View> before{ { "Roof_Restaurant_0_BeforeTheSnowfall", views[0].Eye, views[0].Target } };
            ASSERT_NO_FATAL_FAILURE(TakePictures(*scene, device, vulkan, before, [] {}));
            scene->SetRenderingEnabled(false);
            setSky(1.0f, 60.0f);
            for (int hour = 0; hour < 2; ++hour)
                ASSERT_NO_FATAL_FAILURE(passAnHour());
            std::cout << "[Roofs] " << Snow::DepthAt(*scene, { buildings[0].Foot.x, buildings[0].Foot.z }) << " m fell in two hours\n";
            draw("after the snowfall", true);
            setSky(0.05f, 0.0f);
            settle();
            ASSERT_NO_FATAL_FAILURE(TakePictures(*scene, device, vulkan, views, [] {}));
        }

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
            ASSERT_NO_FATAL_FAILURE(TakePictures(*scene, device, vulkan, views, [&]()
                                                 { ClearTheVillagePlot(*scene); }));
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
        // One scene per process: OLO_KESTREL_INGAME_SCENE is rope_tow, t_bar, single_chair, double_chair, buildings or,
        // without it, scenery. buildings has the models nothing in the game places yet (#2292): rental, workshop, lookout and the small things.
        // The game draws the whole lift, its stations too (#2175); it has no snow variant of them yet.
        struct LiftScene
        {
            std::string_view Key;
            std::string_view Type;
            f32 Corridor;
            glm::vec2 End;        // of the line; it begins at kLiftBottom
            View AtValley, AtTop; // in the station's own space; the eye's height is above the ground under it
        };
        const std::array<LiftScene, 4> kLiftScenes{ {
            { "rope_tow", "kestrel.lift.rope_tow", 2.0f, { 367.0f, -1894.0f }, { "RopeTow_Drive", { -3.5f, 1.70f, 4.3f }, { 0.10f, 1.12f, -0.9f }, 44.0f }, { "RopeTow_Return", { 4.0f, 1.75f, -4.6f }, { 0.2f, 1.1f, 0.8f }, 48.0f } },
            { "t_bar", "kestrel.lift.t_bar", 3.0f, { 438.0f, -2268.0f }, { "TBar_Valley", { 6.6f, 1.75f, 8.2f }, { 0.2f, 3.2f, 0.3f }, 50.0f }, { "TBar_Top", { 6.4f, 1.75f, -8.6f }, { 0.0f, 3.2f, 0.4f }, 50.0f } },
            { "single_chair", "kestrel.lift.single_chair", 3.0f, { 438.0f, -2268.0f }, { "SingleChair_Valley", { 4.6f, 1.75f, 7.0f }, { -0.8f, 2.0f, 0.4f }, 48.0f }, { "SingleChair_Top", { -4.4f, 1.75f, -7.2f }, { 0.5f, 2.0f, -0.3f }, 48.0f } },
            { "double_chair", "kestrel.lift.double_chair", 3.5f, { 438.0f, -2268.0f }, { "DoubleChair_Valley", { 5.2f, 1.8f, 11.0f }, { 0.0f, 2.7f, 1.2f }, 44.0f }, { "DoubleChair_Top", { -5.0f, 1.8f, -10.8f }, { 0.4f, 2.7f, -1.2f }, 44.0f } },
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
            ASSERT_TRUE(kind != kLiftScenes.end() || wanted == "scenery" || wanted == "buildings") << wanted;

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
                std::vector<Thing> things{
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
                if (wanted == "buildings")
                {
                    things = {
                        { terrace, "Buildings/SkiRental/SkiRentalSnow", 0.0f, -4.0f, 0.0f },
                        { terrace, "Props/SkiPair/SkiPairHickory", 5.7f, 1.6f, 20.0f },
                        { terrace, "Piste/MapBoard/MapBoardSnow", -8.4f, 1.4f, 24.0f },
                        { yard, "Buildings/Workshop/WorkshopSnow", 0.0f, -4.0f, 0.0f },
                        { groomer, "Buildings/SummitLookout/SummitLookoutSnow", 0.0f, 0.0f, 0.0f },
                        { piste, "Piste/RaceGate/RaceGateRed", -3.0f, 8.0f, 90.0f },
                        { piste, "Piste/RaceGate/RaceGateBlue", 0.0f, 13.0f, 90.0f },
                        { piste, "Piste/RaceGate/FinishBannerSnow", -4.0f, 19.0f, 90.0f },
                        { piste, "Piste/StrawBales/StrawWallSnow", 3.6f, 15.0f, 90.0f },
                    };
                }
                for (const Thing& thing : things)
                    ASSERT_NO_FATAL_FAILURE(PlaceAt(*scene, *device.Assets, thing.On, thing.Model, thing.X, thing.Z, thing.Yaw, thing.Tilted));

                if (wanted == "buildings")
                    views = {
                        terrace.Seen("SkiRental_Near", { 6.5f, 2.2f, 7.0f }, { 0.3f, 2.0f, -3.5f }, 44.0f),
                        terrace.Seen("SkiRental_Far", { 14.0f, 6.0f, 32.0f }, { 0.0f, 2.0f, -4.0f }, 44.0f),
                        terrace.Seen("MapBoard", { -6.0f, 1.7f, 5.6f }, { -8.4f, 1.4f, 1.4f }, 44.0f),
                        yard.Seen("Workshop_Near", { 7.5f, 2.6f, 8.0f }, { 0.0f, 2.0f, -4.0f }, 44.0f),
                        yard.Seen("Workshop_Far", { 14.0f, 6.0f, 32.0f }, { 0.0f, 2.0f, -4.0f }, 44.0f),
                        groomer.Seen("SummitLookout_Near", { 5.2f, 3.0f, 7.0f }, { 0.0f, 2.0f, -0.46f }, 44.0f),
                        groomer.Seen("SummitLookout_Far", { 12.0f, 5.0f, 30.0f }, { 0.0f, 2.0f, 0.0f }, 44.0f),
                        piste.Seen("RaceCourse", { 9.0f, 2.4f, 5.0f }, { -3.0f, 1.2f, 15.0f }, 48.0f),
                        { "SkiRental_StrategyCamera", strategy(terrace.Point(0, 0), 70.0f), terrace.Point(0, 0) },
                    };
                else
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

            // One instant for every frame. A carrier near the valley station, where the rope still runs low.
            const auto shown = static_cast<f64>(Clock::Now(*scene)) + 1.0;
            LiftVisuals::World lifts;
            LiftVisuals::Present(*scene, lifts, shown, true);
            ASSERT_EQ(lifts.Lines.size(), 1u);
            ASSERT_NO_FATAL_FAILURE(CheckLiftModels(*scene, lifts));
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
                // The symbols are HUD.
                for (const auto& [id, cable] : lifts.Lines)
                {
                    auto entity = scene->TryGetEntityWithUUID(OloEngine::UUID(cable.Symbol));
                    if (!entity)
                        continue;
                    entity->GetComponent<UIImageComponent>().m_IconName.clear();
                    entity->GetComponent<UIPanelComponent>() = {};
                    entity->GetComponent<UIPanelComponent>().m_BackgroundColor.a = 0.0f;
                } }));
        }

        // =============================================================================================================
        // The pairs of #2215: every subject of Tools/ArtPipeline/pairs.json alone on the village plot, at the hours and
        // under the skies the list names, with the camera, the ground and the sun it really had in a file beside the
        // pictures. pairs.py starts this, renders the same in Blender from that file and measures the difference
        // (docs/guides/kestrel-blender-pairs.md).
        //
        // OLO_KESTREL_PAIRS=vulkan or gl. OLO_KESTREL_PAIRS_ONLY=<part of a name>,... takes a selection; the others stay in
        // the file. OLO_KESTREL_PAIRS_PATH=Forward, ForwardPlus or Deferred and OLO_KESTREL_PAIRS_PRESET=High or Ultra
        // replace the scene's path and the project's preset, and stand in the pictures' names.
        // =============================================================================================================
        struct PairPicture
        {
            std::string Name;
            glm::vec3 Eye{};    // in the subject's space, the ground under the eye included
            glm::vec3 Target{}; // in the subject's space
            f32 Fov = 45.0f;    // vertical, degrees
        };

        glm::vec3 ReadVector(const nlohmann::json& node)
        {
            return { node.at(0).get<f32>(), node.at(1).get<f32>(), node.at(2).get<f32>() };
        }

        nlohmann::json WriteVector(glm::vec3 v)
        {
            return { v.x, v.y, v.z };
        }

        TEST(KestrelPairs, InTheStartValley)
        {
            const auto mode = Env::Get("OLO_KESTREL_PAIRS");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_KESTREL_PAIRS=vulkan or gl to take the game's half of the Blender pairs";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const bool vulkan = *mode == "vulkan";
            std::vector<std::string> only;
            {
                std::istringstream list(Env::Get("OLO_KESTREL_PAIRS_ONLY").value_or(""));
                for (std::string part; std::getline(list, part, ',');)
                    if (!part.empty())
                        only.push_back(part);
            }
            const auto wanted = [&](const std::string& name)
            {
                return only.empty() || std::ranges::any_of(only, [&](const std::string& part)
                                                           { return name.find(part) != std::string::npos; });
            };

            std::ifstream listFile(ProjectDirectory() / "Tools/ArtPipeline/pairs.json");
            ASSERT_TRUE(listFile) << "pairs.json is missing";
            const nlohmann::json list = nlohmann::json::parse(listFile);
            const f32 gameDistance = list.at("GameDistance").get<f32>();

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(vulkan, "KESTREL pairs in the start valley"));
            auto scene = Scene::Create();
            ASSERT_NO_FATAL_FAILURE(OpenStartValley(*scene, 30'000'000));

            const auto groundAt = [&](f32 x, f32 z)
            {
                const auto ground = C::GroundHeight(*scene, { x, z });
                EXPECT_TRUE(ground) << x << ", " << z;
                return ground.value_or(0.0f);
            };
            const f32 placeX = list.at("Place").at(0).get<f32>(), placeZ = list.at("Place").at(1).get<f32>();
            const glm::vec3 place(placeX, groundAt(placeX, placeZ), placeZ);

            // The subjects this tree has, with the pictures asked for. A model that is missing is said, not skipped quietly.
            struct Subject
            {
                std::string Name;
                std::string Model;
                Ref<MeshSource> Source; // kept, so that each light does not load it again
                std::vector<PairPicture> Pictures;
            };
            const auto lightName = [](const nlohmann::json& light)
            { return std::format("{:02}_{}", light.at(0).get<int>(), light.at(1).get<std::string>()); };
            std::vector<Subject> subjects;
            for (const auto& node : list.at("Subjects"))
            {
                Subject subject{ node.at("Name"), node.at("Model"), nullptr, {} };
                for (const char* camera : { "Door", "Street" })
                {
                    const auto& view = node.at(camera);
                    PairPicture picture{ subject.Name + "_" + camera, ReadVector(view.at("Eye")), ReadVector(view.at("Target")), view.at("Fov") };
                    if (picture.Eye.y < 5.0f) // a person's eyes, above the ground where they stand
                        picture.Eye.y += groundAt(place.x + picture.Eye.x, place.z + picture.Eye.z) - place.y;
                    subject.Pictures.push_back(picture);
                }
                subject.Pictures.push_back({ subject.Name + "_Game", gameDistance * glm::vec3(0.0f, std::sin(kStrategyPitch), std::cos(kStrategyPitch)), glm::vec3(0.0f), 45.0f });
                std::erase_if(subject.Pictures, [&](const PairPicture& picture)
                              { return std::ranges::none_of(list.at("Lights"), [&](const auto& light)
                                                            { return wanted(picture.Name + "_" + lightName(light)); }); });
                if (subject.Pictures.empty())
                    continue;
                if (!std::filesystem::exists(ProjectDirectory() / ("Assets/Models/" + subject.Model + ".gltf")))
                {
                    std::cout << "[Pairs] NOT IN THIS TREE: " << subject.Name << " (Assets/Models/" << subject.Model << ".gltf)\n";
                    continue;
                }
                subjects.push_back(std::move(subject));
            }
            ASSERT_FALSE(subjects.empty()) << "nothing to take";

            // The scene's own render settings, then the project's preset, both replaceable for the matrix.
            scene->SetGridVisible(false);
            scene->SetWorldAxisHelperVisible(false);
            scene->SetLightGizmosVisible(false);
            scene->SetIs3DModeEnabled(true);
            scene->OnViewportResize(kCaptureWidth, kCaptureHeight);
            Renderer3D::OnWindowResize(kCaptureWidth, kCaptureHeight);
            std::string suffix;
            if (const auto path = Env::Get("OLO_KESTREL_PAIRS_PATH"); path && !path->empty())
            {
                const auto parsed = TryParseRenderingPath(*path);
                ASSERT_TRUE(parsed) << *path;
                scene->SetRenderingPath(*parsed);
                suffix += "_" + *path;
            }
            auto tier = Project::GetActive()->GetConfig().QualityTiering;
            if (const auto preset = Env::Get("OLO_KESTREL_PAIRS_PRESET"); preset && !preset->empty())
            {
                tier = GetPresetSettings(QualityPresetFromString(*preset));
                ASSERT_EQ(std::string(QualityPresetToString(tier.Preset)), *preset);
                suffix += "_" + *preset;
            }
            SceneTransition::ApplySceneRenderSettings(*scene, &tier);
            suffix += vulkan ? "_Vulkan" : "_OpenGL";

            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/pairs";
            std::filesystem::create_directories(directory);
            const auto sidecar = directory / ("pairs" + suffix + ".json");
            nlohmann::json record = nlohmann::json::object();
            if (std::ifstream before(sidecar); before && !only.empty())
                record = nlohmann::json::parse(before);
            record["Backend"] = vulkan ? "Vulkan" : "OpenGL";
            record["Path"] = ToToken(Renderer3D::GetRendererSettings().Path);
            record["Preset"] = QualityPresetToString(tier.Preset);
            // The ground round the subject, relative to its foot: every metre near by, every ten metres further out.
            const auto grid = [&](f32 half, f32 step)
            {
                nlohmann::json rows = nlohmann::json::array();
                const int count = static_cast<int>(std::lround(2.0f * half / step)) + 1;
                for (int j = 0; j < count; ++j)
                {
                    nlohmann::json line = nlohmann::json::array();
                    for (int i = 0; i < count; ++i)
                    {
                        const f32 x = -half + static_cast<f32>(i) * step, z = -half + static_cast<f32>(j) * step;
                        line.push_back(std::round((groundAt(place.x + x, place.z + z) - place.y) * 1000.0f) / 1000.0f);
                    }
                    rows.push_back(std::move(line));
                }
                return nlohmann::json{ { "Half", half }, { "Step", step }, { "Rows", std::move(rows) } };
            };
            record["Ground"] = { grid(40.0f, 1.0f), grid(300.0f, 10.0f) };

            const auto takeAll = [&](const std::string& light, const std::string& date, f32 cloud)
            {
                Entity camera = scene->GetPrimaryCameraEntity();
                ASSERT_TRUE(camera);
                auto& lens = camera.GetComponent<CameraComponent>().Camera;
                for (Subject& subject : subjects)
                {
                    const std::string file = "Assets/Models/" + subject.Model + ".gltf";
                    std::vector<OloEngine::UUID> before;
                    for (const auto entity : scene->GetAllEntitiesWith<IDComponent>())
                        before.push_back(Entity{ entity, scene.Raw() }.GetUUID());
                    std::ranges::sort(before, {}, [](OloEngine::UUID id)
                                      { return static_cast<u64>(id); });
                    ASSERT_NO_FATAL_FAILURE(PlaceModel(*scene, *device.Assets, file, place, 0.0f));
                    subject.Source = AssetManager::GetAsset<MeshSource>(device.Assets->GetAssetHandleFromFilePath(file));
                    for (const PairPicture& picture : subject.Pictures)
                    {
                        const std::string name = picture.Name + "_" + light;
                        if (!wanted(name))
                            continue;
                        const glm::vec3 eye = place + picture.Eye, target = place + picture.Target;
                        lens.SetPerspectiveVerticalFOV(glm::radians(picture.Fov));
                        // The exposure follows the picture over seconds: twenty long steps first, so that it has arrived.
                        for (int i = 0; i < kWarmupFrames; ++i)
                        {
                            ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                                 {
                                auto& transform = camera.GetComponent<TransformComponent>();
                                transform.Translation = scene->AbsoluteToRebased(eye);
                                transform.SetRotation(glm::quatLookAt(glm::normalize(target - eye), glm::vec3(0, 1, 0)));
                                ClearTheVillagePlot(*scene);
                                scene->OnUpdateRuntime(Timestep{ i < 20 ? 0.2f : 1.0f / 60.0f }); }));
                        }
                        const std::string png = name + suffix + ".png";
                        const auto pixels = CaptureUIComposite(directory / png);
                        ASSERT_FALSE(pixels.empty()) << png;
                        const f64 luminance = MeanLuminance(pixels, 0, 0, kCaptureWidth, kCaptureHeight);
                        EXPECT_GT(luminance, 10.0) << png << " is black";
                        EXPECT_LT(luminance, 250.0) << png << " is blown out";

                        // The clock turns the light only when a frame is drawn, so it is read here.
                        nlohmann::json entry{ { "File", png }, { "Subject", subject.Name }, { "Model", subject.Model }, { "Eye", WriteVector(picture.Eye) }, { "Target", WriteVector(picture.Target) }, { "Fov", picture.Fov }, { "Light", light }, { "Date", date }, { "Cloud", cloud } };
                        for (const auto entity : scene->GetAllEntitiesWith<DirectionalLightComponent>())
                        {
                            const auto& sun = Entity{ entity, scene.Raw() }.GetComponent<DirectionalLightComponent>();
                            entry["Sun"] = { { "Towards", WriteVector(-sun.m_Direction) }, { "Intensity", sun.m_Intensity }, { "Color", WriteVector(sun.m_Color) } };
                            break;
                        }
                        record["Pictures"][name] = std::move(entry);
                        std::cout << "[Pairs] " << png << " mean " << luminance << '\n';
                        // After every picture: a run that is stopped leaves what it has.
                        std::ofstream(sidecar) << record.dump(1) << '\n';
                    }
                    std::vector<Entity> placed;
                    for (const auto entity : scene->GetAllEntitiesWith<IDComponent>())
                    {
                        Entity candidate{ entity, scene.Raw() };
                        if (!std::ranges::binary_search(before, static_cast<u64>(candidate.GetUUID()), {}, [](OloEngine::UUID id)
                                                        { return static_cast<u64>(id); }))
                            placed.push_back(candidate);
                    }
                    for (Entity entity : placed)
                        scene->DestroyEntity(entity);
                }
            };

            // One pass forward through the calendar, in the campaign's own weather: each light on the first day that has it.
            std::vector<nlohmann::json> open;
            for (const auto& light : list.at("Lights"))
            {
                if (std::ranges::any_of(subjects, [&](const Subject& subject)
                                        { return std::ranges::any_of(subject.Pictures, [&](const PairPicture& picture)
                                                                     { return wanted(picture.Name + "_" + lightName(light)); }); }))
                    open.push_back(light);
            }
            std::ranges::sort(open, {}, [](const nlohmann::json& light)
                              { return light.at(0).get<int>(); });
            for (u64 day = kFirstDay; day < kFirstDay + 40 && !open.empty(); ++day)
            {
                for (sizet i = 0; i < open.size();)
                {
                    const int hour = open[i].at(0).get<int>();
                    const u64 now = day * kDay + static_cast<u64>(hour) * 3600;
                    if (Clock::Now(*scene) < now)
                        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, now, 0));
                    const auto sky = Weather::Sample(*scene, place);
                    ASSERT_TRUE(sky);
                    const bool dry = Climate::Kind(*sky) == Climate::Precipitation::None;
                    const bool clear = open[i].at(1) == "clear";
                    ASSERT_TRUE(clear || open[i].at(1) == "overcast") << open[i].dump();
                    if (Clock::Now(*scene) != now || !dry || (clear ? sky->CloudFraction >= 0.2f : sky->CloudFraction <= 0.9f))
                    {
                        ++i;
                        continue;
                    }
                    scene->SetRenderingEnabled(true);
                    // The shown sun follows a time jump at a capped pace, and the weather blends in.
                    for (int step = 0; step < 12; ++step)
                    {
                        ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                             { scene->OnUpdateRuntime(Timestep{ 1.0f }); }));
                    }
                    ASSERT_FALSE(Clock::Ensure(*scene).Rate.SolarHandoff);
                    const auto date = Calendar::DateOf(Clock::Now(*scene), Clock::ConfigOf(Clock::Ensure(*scene)));
                    ASSERT_NO_FATAL_FAILURE(takeAll(lightName(open[i]), std::format("{}-{:02}-{:02}", date.Year, date.Month, date.Day), sky->CloudFraction));
                    scene->SetRenderingEnabled(false);
                    open.erase(open.begin() + static_cast<std::ptrdiff_t>(i));
                }
            }
            for (const auto& light : open)
                ADD_FAILURE() << "no such sky in 40 days: " << light.dump();
        }
    } // namespace
} // namespace Kestrel::Tests
