// OLO_TEST_LAYER: L6

// People at a lift's two stations, filmed at eye height in KestrelStart.olo's valley (#2175): the
// queue, boarding, getting off, the attendant and the station itself. For the owner's judgement, so
// the test says what it filmed and never that it looks right.
//
//     set OLO_LIFT_FILM=vulkan                (or gl)
//     set OLO_LIFT_FILM_LIFT=t_bar            (or rope_tow, single_chair, double_chair)
//     set OLO_LIFT_FILM_STATION=valley        (or top)
//     build-cached\GameModule\KestrelProject\Release\Kestrel-Tests.exe --gtest_filter=KestrelLiftFilm.*
//
// Windowless, one station of one lift a process: both processes play the same minutes, so who is filmed
// getting on is filmed getting off. The clock runs at the game's own watch speed (#2182), one simulated
// second a second, as the player who picks it sees it. The line is full of riders when the film begins,
// and a piste takes them back down. Frames go to the git-ignored
// OloEditor/assets/tests/visual/liftfilm/<lift>_<backend>/{valley,top}_NNNN.jpg, ten a second:
//
//     ffmpeg -framerate 10 -i valley_%04d.jpg -pix_fmt yuv420p valley.mp4

#include "OloEnginePCH.h"

#include "KestrelConstructionTestSupport.h"
#include "KestrelVisualCapture.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Research/KestrelResearch.h"
#include "Kestrel/Simulation/FirstDescent.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Renderer/Renderer3D.h"
#include "OloEngine/Scene/Components.h"
#include "OloEngine/Scene/SceneSerializer.h"
#include "OloEngine/Scene/SceneTransition.h"

#include <glm/gtc/quaternion.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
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

        constexpr u64 kDay = 24 * 3600;
        constexpr glm::vec2 kLiftBottom{ 341.0f, -1791.0f };
        constexpr glm::vec2 kLiftTop{ 372.0f, -1914.0f }; // short: who is filmed getting on is filmed getting off
        constexpr f32 kPisteAside = 28.0f;                // 22 % at the steepest; at 39 m it would be 31 and too much for a blue run
        constexpr u32 kGuests = 120;
        constexpr f32 kStep = 0.1f;
        constexpr u32 kFrames = 2'000;    // 200 s: 20 people on the slowest type, some of whom miss a seat
        constexpr u64 kFillSeconds = 120; // the slowest ride and more, so the first frame has people getting off
        constexpr int kWarmupFrames = 90;

        struct Filmed
        {
            std::string_view Key;
            std::string_view Type;
            f32 Corridor; // LiftTypes.olocontent, CorridorHalfWidthMetres
        };
        constexpr std::array<Filmed, 4> kLifts{ {
            { "t_bar", "kestrel.lift.t_bar", 3.0f },
            { "single_chair", "kestrel.lift.single_chair", 3.0f },
            { "double_chair", "kestrel.lift.double_chair", 3.5f },
            { "rope_tow", "kestrel.lift.rope_tow", 2.0f },
        } };

        // Half the size, as a JPEG: a film of one station is 2,000 frames.
        void SaveFrame(const std::filesystem::path& file, const std::vector<u8>& pixels)
        {
            constexpr u32 width = kCaptureWidth / 2;
            constexpr u32 height = kCaptureHeight / 2;
            std::vector<u8> half(static_cast<sizet>(width) * height * 3);
            for (u32 y = 0; y < height; ++y)
            {
                for (u32 x = 0; x < width; ++x)
                {
                    for (u32 channel = 0; channel < 3; ++channel)
                    {
                        const auto at = [&](u32 px, u32 py)
                        { return static_cast<u32>(pixels[(static_cast<sizet>(py) * kCaptureWidth + px) * 4 + channel]); };
                        const u32 sum = at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1);
                        half[(static_cast<sizet>(y) * width + x) * 3 + channel] = static_cast<u8>(sum / 4);
                    }
                }
            }
            ASSERT_NE(stbi_write_jpg(file.string().c_str(), width, height, 3, half.data(), 88), 0) << file;
        }

        TEST(KestrelLiftFilm, PeopleGetOnAndOffAtEyeHeight)
        {
            const auto mode = Env::Get("OLO_LIFT_FILM");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_LIFT_FILM=vulkan or gl to film a lift's stations";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl") << *mode;
            const std::string wanted = Env::Get("OLO_LIFT_FILM_LIFT").value_or("t_bar");
            const auto kind = std::ranges::find(kLifts, std::string_view(wanted), &Filmed::Key);
            ASSERT_NE(kind, kLifts.end()) << wanted;
            const std::string station = Env::Get("OLO_LIFT_FILM_STATION").value_or("valley");
            ASSERT_TRUE(station == "valley" || station == "top") << station;
            const i32 end = station == "valley" ? 0 : 1;

            VisualCaptureDevice device;
            ASSERT_NO_FATAL_FAILURE(device.Start(*mode == "vulkan", "KESTREL lift film"));
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            ASSERT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            TArray<Entity> canvases;
            for (const auto entity : scene->GetAllEntitiesWith<UICanvasComponent>())
                canvases.Add(Entity{ entity, scene.Raw() });
            for (Entity canvas : canvases)
                scene->DestroyEntity(canvas);
            auto sites = scene->GetAllEntitiesWith<KestrelConstructionComponent>();
            ASSERT_NE(sites.begin(), sites.end());
            sites.get<KestrelConstructionComponent>(*sites.begin()).OpeningCapital = 30'000'000;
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

            // As a player builds it, with the operator the lift hires.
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
            const u64 record = C::Find(*scene)->Records.Last().Id;
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kTest, C::ObjectCommand{ record }));
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + C::Find(*scene)->TestDurationSeconds, 0));
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ record }));
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, 55 * kDay + 11 * 3600, 0));
            for (int i = 0; i < 12; ++i)
                scene->OnUpdateRuntime(Timestep{ 1.0f }); // the shown sun follows a time jump at a capped pace

            // The piste back down, around the foot of the lift, as First Descent has it.
            const auto built = LiftTool::FindBuilt(*scene, record);
            ASSERT_TRUE(built);
            {
                const auto point = [](glm::vec2 at)
                { return PisteNetwork::Point{ static_cast<i32>(std::lround(100.0f * at.x)), static_cast<i32>(std::lround(100.0f * at.y)) }; };
                // It has to leave each station away from the lift's own line: square to it, and a little outwards.
                const glm::vec2 up = glm::normalize(kLiftTop - kLiftBottom);
                const glm::vec2 aside = kPisteAside * glm::vec2(up.y, -up.x); // the side people get off on
                PisteNetwork::TrailCommand piste;
                piste.Work = ContentRef::FromId("kestrel.work.trail");
                piste.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_blue");
                piste.From = built->Top;
                piste.To = built->Bottom;
                piste.Count = 4;
                piste.Points[0] = point(kLiftTop);
                piste.Points[1] = point(kLiftTop + aside + 2.0f * up);
                piste.Points[2] = point(kLiftBottom + aside - 2.0f * up);
                piste.Points[3] = point(kLiftBottom);
                std::fill_n(piste.WidthsCm.begin(), piste.Count, 1'200u);
                std::ranges::copy(std::string_view("Film piste"), piste.Name.begin());
                const auto priced = C::GetTrailPreview(*scene, piste);
                ASSERT_TRUE(priced.Verdict.Accepted) << priced.Verdict.Reason;
                piste.QuotedCost = priced.Cost;
                piste.TerrainSource = priced.Required.TerrainSource;
                piste.ForestSource = priced.Required.ForestSource;
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, PisteNetwork::kBuildTrail, piste));
                ASSERT_NO_FATAL_FAILURE(Apply(*scene, C::kOpen, C::ObjectCommand{ C::Find(*scene)->Records.Last().Id }));
            }

            // Its queue: guests of every skill, waiting since a while.
            const u64 now = Clock::Now(*scene);
            ASSERT_EQ(Lifts::Find(*scene)->Operated.Num(), 1);
            const u64 segment = Lifts::Find(*scene)->Operated[0].Id;
            auto& guests = Guests::Ensure(*scene);
            guests.Present.Reset();
            guests.Active = {};
            guests.MoodSum = 0;
            for (u32 i = 0; i < kGuests; ++i)
            {
                Guests::Guest guest;
                guest.Id = Lifts::kGuestRiderBit | (i + 1);
                guest.Act = Guests::Activity::WithLift;
                guest.Home = built->Bottom;
                guest.Where = segment;
                guest.Since = now - 600;
                guest.StaminaSeconds = 3'600;
                guest.Mood = 1'000;
                guest.Skill = static_cast<u16>(100 + 300 * (i % 3));
                ASSERT_TRUE(Lifts::Join(*scene, segment, guest.Id, static_cast<Lifts::Skill>(i % 3)));
                guests.MoodSum += guest.Mood;
                guests.Present.Add(guest);
            }
            guests.NextSerial = kGuests + 1;
            guests.Active[static_cast<u32>(Guests::Activity::WithLift)] = kGuests;
            ++guests.Revision;
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, now + kFillSeconds, 0));
            // The watch speed as the player picks it, paused while the picture settles.
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 }));
            ASSERT_TRUE(Clock::IsWatching(clock));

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

            const auto hideLabels = [&]()
            {
                for (const auto& [id, cable] : GuestCrowd::LiftFrame(*scene)->Lines)
                {
                    for (const u64 label : cable.Labels)
                    {
                        if (auto entity = scene->TryGetEntityWithUUID(OloEngine::UUID(label)))
                        {
                            entity->GetComponent<UITextComponent>().m_Text.clear();
                            entity->GetComponent<UIPanelComponent>().m_BackgroundColor.a = 0.0f;
                        }
                    }
                }
            };
            const auto directory = ProjectDirectory().parent_path() / "assets/tests/visual/liftfilm" / std::format("{}_{}", kind->Key, *mode);
            std::filesystem::create_directories(directory);

            GuestCrowd::Present(*scene, 0.0f, true);
            ASSERT_NE(GuestCrowd::LiftFrame(*scene), nullptr);
            const auto look = [&]()
            {
                const auto& cable = GuestCrowd::LiftFrame(*scene)->Lines.at(record);
                const auto& stand = cable.Stations[static_cast<sizet>(end)];
                const auto point = [&](f32 x, f32 z, f32 above)
                { return stand.PointAt({ { x, 0.0f, z }, 0.0f, 0.0f }, cable.Yaw) + glm::vec3(0.0f, above, 0.0f); };
                // Standing on the snow to the side the riders use, a little ahead of them.
                const glm::vec3 eye = end == 0 ? point(cable.Bottom.Mark.x + 7.0f, cable.Bottom.Mark.z + 5.5f, 1.7f)
                                               : point(cable.Top.Clear.x + 5.0f, cable.Top.Clear.z - 5.5f, 1.7f);
                const glm::vec3 target = end == 0 ? point(cable.Bottom.Mark.x - 0.5f, cable.Bottom.Mark.z - 2.0f, 1.3f + cable.Bottom.Mark.y)
                                                  : point(cable.Top.HalfGauge, -1.0f, 1.5f);
                auto& transform = camera.GetComponent<TransformComponent>();
                transform.Translation = scene->AbsoluteToRebased(eye);
                transform.SetRotation(glm::quatLookAt(glm::normalize(target - eye), glm::vec3(0, 1, 0)));
            };
            GuestCrowd::Present(*scene, 0.0f, true);
            look();
            for (int i = 0; i < kWarmupFrames; ++i)
            {
                ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                     {
                    GuestCrowd::Present(*scene, 0.0f, true);
                    hideLabels();
                    scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f }); }));
            }
            // Resumed without a command: applying one updates the scene, which now renders, outside a frame.
            clock.Pacing.Speed = Clock::kWatchSpeed;
            ASSERT_TRUE(Clock::IsWatching(clock));
            ASSERT_NO_FATAL_FAILURE(CheckLiftModels(*scene, *GuestCrowd::LiftFrame(*scene)));
            const f64 first = GuestCrowd::PresentationSeconds(*scene);
            std::set<u64> before, boarded, off;
            for (u32 i = 0; i < kFrames; ++i)
            {
                ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                     {
                    GuestCrowd::Present(*scene, kStep, true);
                    hideLabels();
                    scene->OnUpdateRuntime(Timestep{ kStep }); }));
                for (const auto& [id, pose] : GuestCrowd::LiftFrame(*scene)->Riders)
                {
                    if (i == 0)
                        (pose.Grip >= 0 ? before : off).insert(id);
                    else if (pose.Grip < 0)
                        off.insert(id);
                    else if (!before.contains(id))
                        boarded.insert(id);
                }
                const auto pixels = ReadUIComposite();
                ASSERT_FALSE(pixels.empty());
                ASSERT_NO_FATAL_FAILURE(SaveFrame(directory / std::format("{}_{:04}.jpg", station, i), pixels));
            }
            std::cout << "[LiftFilm] " << (directory / station).string() << " frames=" << kFrames << " got_on=" << boarded.size() << " got_off=" << off.size()
                      << " attendants=" << GuestCrowd::LiftFrame(*scene)->Attendants.Num() << " looks_ahead=" << GuestCrowd::LookAheadRuns(*scene) << '\n';
            EXPECT_NEAR(GuestCrowd::PresentationSeconds(*scene) - first, kFrames * static_cast<f64>(kStep), 0.2) << "a second is a second";
            EXPECT_GE(GuestCrowd::LookAheadRuns(*scene), 3u) << "the film shows what the watch speed shows";
            EXPECT_GE(boarded.size(), 20u);
            EXPECT_GE(off.size(), 20u);
        }
    } // namespace
} // namespace Kestrel::Tests
