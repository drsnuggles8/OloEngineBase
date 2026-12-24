// OLO_TEST_LAYER: L6

// What the guests on screen cost in memory (#1748): a resort with all four lifts, a run at each, their
// attendants and the ski patrol, watched for ten minutes at the watch speed. A measurement, not a check: it
// prints a line a minute. A clip counts once for each body that has shown it.
//
//     set OLO_CROWD_MEMORY=vulkan             (or gl; or world: builds the resort and stops, needs no graphics card)
//     set OLO_CROWD_MEMORY_MINUTES=10
//     set OLO_CROWD_PATH=clips                (the path before the pose store; unset draws with the store)
//     set OLO_CROWD_NEAR_POSE_BUDGET_MB=1024  (what the near guests' posed vertices may hold; clips only)
//     build-cached\GameModule\KestrelProject\Release\Kestrel-Tests.exe --gtest_filter=KestrelCrowdMemory.*
//
// The bodies are those of Assets/Models/Skier/Movement.json. Windowless.

#include "OloEnginePCH.h"

#include "KestrelFilmTestSupport.h"
#include "Kestrel/Network/KestrelTrailFit.h"
#include "Kestrel/Network/KestrelTrailTool.h"
#include "Kestrel/Patrol/KestrelPatrol.h"
#include "Kestrel/Presentation/GuestMotion.h"

#include "OloEngine/Core/Environment.h"
#include "OloEngine/Memory/PlatformMemoryBackend.h"
#include "OloEngine/Renderer/Crowd/CrowdRenderer.h"
#include "OloEngine/Renderer/Debug/RendererMemoryTracker.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace Kestrel::Tests
{
    namespace
    {
        using namespace Film;

        constexpr glm::vec2 kBottom{ 341.0f, -1791.0f }; // the lift film's slope
        constexpr glm::vec2 kTop{ 372.0f, -1914.0f };
        constexpr u32 kGuestsPerLift = 150;
        constexpr f32 kStep = 0.2f;
        constexpr std::array<u16, 4> kSkills{ 100, 400, 700, 900 };

        struct LiftKind
        {
            std::string_view Type;
            f32 Corridor;
        };
        constexpr std::array<LiftKind, 4> kLifts{ {
            { "kestrel.lift.t_bar", 3.0f },
            { "kestrel.lift.single_chair", 3.0f },
            { "kestrel.lift.double_chair", 3.5f },
            { "kestrel.lift.rope_tow", 2.0f },
        } };

        PisteNetwork::Point Clicked(glm::vec2 at)
        {
            return { static_cast<i32>(std::lround(100.0f * at.x)), static_cast<i32>(std::lround(100.0f * at.y)) };
        }

        // A run back down beside the lift, on the first side and at the first distance the ground allows, rated by
        // its own slope; false with the last reason if none can lie there.
        bool OpenRun(Scene& scene, const LiftTool::Built& lift, glm::vec2 bottom, glm::vec2 top, std::string& refused)
        {
            const glm::vec2 up = glm::normalize(top - bottom);
            for (const f32 distance : { 28.0f, -28.0f, 40.0f, -40.0f, 55.0f, -55.0f, 75.0f, -75.0f })
            {
                const glm::vec2 aside = distance * glm::vec2(up.y, -up.x);
                PisteNetwork::TrailCommand drawn;
                drawn.Work = ContentRef::FromId("kestrel.work.trail");
                drawn.Advertised = ContentRef::FromId("kestrel.piste_rule.eu_blue");
                drawn.Flags = PisteNetwork::kSmoothTrail | PisteNetwork::kChooseRating;
                drawn.From = lift.Top;
                drawn.To = lift.Bottom;
                drawn.Count = 4;
                drawn.Points[0] = Clicked(top);
                drawn.Points[1] = Clicked(top + aside + 2.0f * up);
                drawn.Points[2] = Clicked(bottom + aside - 2.0f * up);
                drawn.Points[3] = Clicked(bottom);
                std::fill_n(drawn.WidthsCm.begin(), drawn.Count, 1'200u);
                std::ranges::copy(std::string_view("Memory run"), drawn.Name.begin());
                const auto fit = PisteNetwork::FitTrail(scene, drawn);
                if (!fit.Quote.Verdict.Accepted)
                {
                    refused = fit.Quote.Verdict.Reason;
                    continue;
                }
                Apply(scene, PisteNetwork::kBuildTrail, fit.Sketch);
                Apply(scene, C::kOpen, C::ObjectCommand{ C::Find(scene)->Records.Last().Id });
                std::cout << "[CrowdMemory] a run rated " << fit.Quote.Assessed << ", " << fit.Quote.Gradient << " % at the steepest\n";
                return true;
            }
            return false;
        }

        // Each lift takes the first line of the valley where it and a run beside it can lie.
        void BuildResort(Scene& scene, std::vector<u64>& records)
        {
            const glm::vec2 up = glm::normalize(kTop - kBottom);
            const glm::vec2 along(up.y, -up.x);
            sizet next = 0;
            std::string refused;
            for (i32 place = 0; place < 1'200 && next < kLifts.size(); ++place)
            {
                const LiftKind& kind = kLifts[next];
                const i32 step = place / 12;
                const f32 offset = 20.0f * static_cast<f32>(step % 2 == 0 ? step / 2 : -(step + 1) / 2);
                const f32 back = 60.0f * static_cast<f32>(place % 3 - 1);
                const f32 turn = glm::radians(std::array<f32, 4>{ 0.0f, 25.0f, -25.0f, 180.0f }[static_cast<sizet>(place / 3 % 4)]);
                const glm::vec2 way(std::cos(turn) * up.x - std::sin(turn) * up.y, std::sin(turn) * up.x + std::cos(turn) * up.y);
                const glm::vec2 bottom = kBottom + offset * along + back * up, top = bottom + glm::distance(kTop, kBottom) * way;
                auto line = Shaped(scene, C::Kind::Lift, kind.Type, { bottom, top }, kind.Corridor);
                const auto quote = C::QuotePlacement(scene, line);
                if (!quote.Verdict.Accepted)
                    continue;
                line.Uses = quote.Required;
                ASSERT_NO_FATAL_FAILURE(Apply(scene, LiftTool::kBuildCommand, line));
                const u64 record = C::Find(scene)->Records.Last().Id;
                const auto built = LiftTool::FindBuilt(scene, record);
                ASSERT_TRUE(built);
                std::string why;
                const bool runs = OpenRun(scene, *built, bottom, top, why);
                ASSERT_FALSE(::testing::Test::HasFatalFailure());
                if (!runs)
                {
                    refused += std::format("no run beside {} at {} m: {}\n", kind.Type, offset, why);
                    ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kUndo, C::ObjectCommand{}));
                    continue;
                }
                ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kTest, C::ObjectCommand{ record }));
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(scene, Clock::Now(scene) + C::Find(scene)->TestDurationSeconds, 0));
                ASSERT_NO_FATAL_FAILURE(Apply(scene, C::kOpen, C::ObjectCommand{ record }));
                records.push_back(record);
                std::cout << "[CrowdMemory] " << kind.Type << " at " << offset << " m\n";
                ++next;
            }
            ASSERT_EQ(next, kLifts.size()) << refused;
        }

        // Everybody waits at a lift since a while; then the clock runs until the first of them are back down.
        void FillLifts(Scene& scene, std::span<const u64> records, u64 seconds)
        {
            const u64 now = Clock::Now(scene);
            auto& guests = Guests::Ensure(scene);
            guests.Present.Reset();
            guests.Active = {};
            guests.MoodSum = 0;
            u32 serial = 0;
            for (const u64 record : records)
            {
                const auto built = LiftTool::FindBuilt(scene, record);
                ASSERT_TRUE(built);
                for (u32 i = 0; i < kGuestsPerLift; ++i)
                {
                    Guests::Guest guest;
                    guest.Id = Lifts::kGuestRiderBit | ++serial;
                    guest.Act = Guests::Activity::WithLift;
                    guest.Home = built->Bottom;
                    guest.Where = built->Segment;
                    guest.Since = now - 600;
                    guest.StaminaSeconds = 6 * 3'600;
                    guest.Mood = 1'000;
                    guest.Skill = kSkills[i % kSkills.size()];
                    guest.Lateral = static_cast<i8>(static_cast<i32>(37 * i % 161) - 80);
                    ASSERT_TRUE(Lifts::Join(scene, built->Segment, guest.Id, Guests::LiftSkillOf(guest.Skill)));
                    guests.MoodSum += guest.Mood;
                    guests.Present.Add(guest);
                }
            }
            guests.NextSerial = serial + 1;
            guests.Active[static_cast<u32>(Guests::Activity::WithLift)] = serial;
            ++guests.Revision;
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(scene, now + seconds, 0));
            ASSERT_NO_FATAL_FAILURE(Apply(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
            ASSERT_NO_FATAL_FAILURE(Apply(scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ 0, 0 }));
        }

        void Report(const Scene& scene, f64 minute, u64 batchesBefore)
        {
            constexpr f64 mib = 1024.0 * 1024.0;
            const auto report = RendererMemoryTracker::GetInstance().BuildReport();
            u64 live = 0, peak = 0;
            for (const auto& row : report.Owners)
            {
                if (row.Owner.ToView().contains("Crowd"))
                {
                    // With replaced buffers still in flight, and on Vulkan the slices of the heaps' shared pages.
                    live += row.GpuLiveBytes + row.GpuRetiringBytes + row.GpuSuballocatedBytes;
                    peak += row.GpuPeakBytes;
                }
            }
            u32 drawn = 0;
            for (const auto& body : GuestCrowd::Members(scene))
                drawn += static_cast<u32>(body.size());
            PlatformMemoryBackend::BackendStats process;
            PlatformMemoryBackend::QueryStats(process);
            std::cout << std::format("[CrowdMemory] minute {:.1f} drawn {} bodies {} clips {} | card: crowd {:.0f} MiB (peak {:.0f}), everything {:.0f} | "
                                     "main memory: near copies {:.0f} of {:.0f} MiB, process {:.0f} (peak {:.0f})\n",
                                     minute, drawn, GuestMotion::Active().Bodies.size(), CrowdRenderer::GetBatchBuildCount() - batchesBefore, live / mib, peak / mib,
                                     report.Gpu.LiveBytes / mib, CrowdRenderer::GetNearPoseBytes() / mib, CrowdRenderer::GetNearPoseBudget() / mib,
                                     process.UsedPhysical / mib, process.PeakUsedPhysical / mib)
                      << std::flush;
        }

        TEST(KestrelCrowdMemory, FourLiftsWatchedForTenMinutes)
        {
            const auto mode = Env::Get("OLO_CROWD_MEMORY");
            if (!mode || mode->empty())
                GTEST_SKIP() << "Set OLO_CROWD_MEMORY=vulkan or gl to measure the crowd's memory";
            ASSERT_TRUE(*mode == "vulkan" || *mode == "gl" || *mode == "world") << *mode;
            const u32 minutes = static_cast<u32>(std::clamp(std::stoi(Env::Get("OLO_CROWD_MEMORY_MINUTES").value_or("10")), 1, 60));

            VisualCaptureDevice device;
            if (*mode != "world")
                ASSERT_NO_FATAL_FAILURE(device.Start(*mode == "vulkan", "KESTREL crowd memory"));
            Ref<Scene> scene;
            ASSERT_NO_FATAL_FAILURE(OpenValley(scene));
            std::vector<u64> records;
            ASSERT_NO_FATAL_FAILURE(BuildResort(*scene, records));
            ASSERT_NO_FATAL_FAILURE(Apply(*scene, Patrol::kSetPatrolCommand, Patrol::SetPatrolCommand{ 1, 0, 0, 0 }));
            ASSERT_NO_FATAL_FAILURE(AdvanceToAWinterDay(*scene, 55, 11));
            ASSERT_NO_FATAL_FAILURE(FillLifts(*scene, records, 120));
            std::cout << "[CrowdMemory] guests " << Guests::Find(*scene)->Present.Num() << " lifts " << Lifts::Find(*scene)->Operated.Num() << '\n';
            if (*mode == "world")
                return;

            const u64 batches = CrowdRenderer::GetBatchBuildCount();
            StartPicture(*scene);
            Entity camera = scene->GetPrimaryCameraEntity();
            ASSERT_TRUE(camera);
            GuestCrowd::Present(*scene, 0.0f, true);
            ASSERT_NE(GuestCrowd::LiftFrame(*scene), nullptr);
            const auto look = [&]()
            {
                const auto& cable = GuestCrowd::LiftFrame(*scene)->Lines.at(records.front());
                const auto& stand = cable.Stations[0];
                const glm::vec3 foot = stand.PointAt({ { 0.0f, 0.0f, 0.0f }, 0.0f, 0.0f }, cable.Yaw);
                Aim(*scene, camera, foot + glm::vec3(20.0f, 14.0f, 25.0f), foot + glm::vec3(0.0f, 6.0f, -20.0f));
            };
            GuestCrowd::Present(*scene, 0.0f, true);
            look();
            Clock::Find(*scene)->Pacing.Speed = Clock::kWatchSpeed;
            const u32 framesPerMinute = static_cast<u32>(std::lround(60.0f / kStep));
            for (u32 frame = 1; frame <= minutes * framesPerMinute; ++frame)
            {
                ASSERT_NO_FATAL_FAILURE(device.Frame([&]()
                                                     {
                    Show(*scene, kStep);
                    scene->OnUpdateRuntime(Timestep{ kStep }); }));
                if (frame == framesPerMinute / 4 || frame % framesPerMinute == 0)
                    Report(*scene, static_cast<f64>(frame) / framesPerMinute, batches);
            }
            EXPECT_GT(CrowdRenderer::GetBatchBuildCount() - batches, 20u) << "control: several clips were shown";
        }
    } // namespace
} // namespace Kestrel::Tests
