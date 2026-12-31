// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// Playtest findings 15, 12, 16, 7, 5, 14 ("GUESTS WHERE THEY STAND"):
// - 15: people stand ON the drawn road/bank snow, never sunk to the neck; coaches stop for people on the road.
// - 16: ski lessons stay off roads and pistes on a level place beside the school.
// - 7: no drawn guest teleports from the end of a piste to a lift at watch speed or any other speed.
// - 5, 14: measure and verify top-of-lift breaks, mid-run rests (#2358 points 1 & 2), and lift fatigue.

#include "KestrelGuestFlowTestSupport.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/LiftBoarding.h"
#include "Kestrel/Presentation/PeopleAt.h"
#include "Kestrel/Presentation/SkiClass.h"
#include "Kestrel/Presentation/ValleyVisuals.h"
#include "Kestrel/Simulation/FirstDescentLab.h"
#include "Kestrel/Simulation/KestrelWorld.h"
#include "Kestrel/SkiSchool/KestrelSkiSchool.h"
#include "Kestrel/Time/KestrelClockSystem.h"

#include "OloEngine/Project/GameModule/GameModuleHost.h"
#include "OloEngine/Project/GameModule/GameSceneState.h"
#include "OloEngine/SaveGame/SaveGameFile.h"
#include "OloEngine/SaveGame/SaveGameSerializer.h"
#include "OloEngine/Scene/SceneSerializer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace Kestrel::Tests
{
    using namespace OloEngine;

    namespace
    {
        Ref<Scene> OpenStartScene()
        {
            ResetWaterSystems();
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            EXPECT_TRUE(SceneSerializer(scene).Deserialize(ProjectDirectory() / "Assets/Scenes/KestrelStart.olo"));
            scene->PinGameContent();
            scene->PrepareNewGameWorld({ .Seed = std::nullopt, .Data = World::MidwinterStart() });
            GameModuleHost::GetActive()->StartWorld(*scene);
            World::OpenResort(*scene);
            auto& clock = Clock::Ensure(*scene);
            clock.StepBudgetMicroseconds = 0;
            clock.Pacing.Speed = 0;
            scene->OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            return scene;
        }

        // Loads a copy of the owner's playtest save if present in build-cached/review/night/evidence/Saves/.
        Ref<Scene> LoadOwnerSaveCopy()
        {
            const auto source = RepositoryRoot() / "build-cached/review/night/evidence/Saves/save_resort-1_1.olosave";
            if (!std::filesystem::exists(source))
                return nullptr;
            const auto copyDir = FreshTempDir("owner-save-copy");
            const auto copyPath = copyDir / "save_resort-1_1.olosave";
            std::filesystem::copy_file(source, copyPath, std::filesystem::copy_options::overwrite_existing);

            std::vector<u8> uncompressed;
            if (!SaveGameFile::ReadPayload(copyPath, uncompressed))
                return nullptr;

            ResetWaterSystems();
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            if (!SaveGameSerializer::RestoreSceneState(*scene, uncompressed))
                return nullptr;
            auto& clock = Clock::Ensure(*scene);
            clock.StepBudgetMicroseconds = 0;
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            return scene;
        }

        void AdvanceTo(Scene& scene, u64 when)
        {
            if (Clock::Now(scene) >= when)
                return;
            ASSERT_NO_FATAL_FAILURE(ApplyNow(scene, Clock::kAdvanceToCommand, AdvanceToCommand{ when, 0, 0 }));
            for (u32 i = 0; i < 40'000 && Clock::Now(scene) < when; ++i)
                scene.OnUpdateRuntime(Timestep{ 1.0f / 60.0f });
            ASSERT_EQ(Clock::Now(scene), when);
        }
    } // namespace

    // Point 15: people standing on or near the valley road bank stand ON the drawn road snow,
    // not on the raw terrain underneath it.
    TEST(KestrelGuestsWhereTheyStand, PeopleStandOnRoadBankSnow)
    {
        auto scene = OpenStartScene();
        ASSERT_TRUE(scene);
        const auto* site = Construction::Find(*scene);
        ASSERT_NE(site, nullptr);

        ValleyVisuals::World valley;
        ValleyVisuals::Refresh(*scene, valley);
        ASSERT_FALSE(valley.Road.Points.IsEmpty());

        // Find the point along the valley road where the road embankment rises highest above the raw terrain.
        f32 maxRise = 0.0f;
        glm::vec2 bankPoint{ 0.0f };
        f32 rawTerrainAtBank = 0.0f;
        f32 roadYAtBank = 0.0f;
        for (i32 i = 0; i < valley.Road.Points.Num(); ++i)
        {
            const glm::vec3& pt = valley.Road.Points[i];
            if (valley.Road.Along[i] < 50.0f || valley.Road.Along[i] > valley.StopAlong - 40.0f)
                continue;
            const auto h = Construction::ReadDrawnHeight(*scene, *site, { pt.x, pt.z });
            if (!h)
                continue;
            const f32 rise = pt.y + 0.14f - *h;
            if (rise > maxRise)
            {
                maxRise = rise;
                bankPoint = { pt.x, pt.z };
                rawTerrainAtBank = *h;
                roadYAtBank = pt.y + 0.14f;
            }
        }
        std::cout << "[RoadBank] maxRise=" << maxRise << " m at (" << bankPoint.x << ", " << bankPoint.y
                  << ") raw=" << rawTerrainAtBank << " roadY=" << roadYAtBank << "\n";
        ASSERT_GT(maxRise, 0.35f) << "control: KestrelStart road has an embankment on the hillside";

        // Now place a proxy at that point with Snow=1 and run GuestCrowd's ground query.
        GuestCrowd::Proxy proxy;
        proxy.Position = { bankPoint.x, rawTerrainAtBank, bankPoint.y };
        proxy.Snow = 1.0f;
        GuestCrowd::ProxyWorld world;
        GuestCrowd::Refresh(*scene, world);
        // Simulate what BuildMembers does via FollowGround (passing &world.Valley):
        const bool ok = Construction::WithDrawnHeights(*scene, *site, [&](const Construction::GroundHeightQuery& q)
                                                       { GuestCrowd::FollowGround(q, 1.0f, proxy, &world.Valley); })
                            .Accepted;
        ASSERT_TRUE(ok);
        // Without the road surface in FollowGround, proxy.Position.y stays at rawTerrainAtBank (~roadY - maxRise)!
        EXPECT_GE(proxy.Position.y, roadYAtBank - 0.15f)
            << "guest is sunk " << (roadYAtBank - proxy.Position.y) << " m below the road surface";
    }

    // Point 15: a coach stops for a person standing on the road and never drives through them.
    TEST(KestrelGuestsWhereTheyStand, CoachStopsForPersonOnTheRoad)
    {
        auto scene = OpenStartScene();
        ASSERT_TRUE(scene);
        ValleyVisuals::World valley;
        ValleyVisuals::Refresh(*scene, valley);
        ASSERT_FALSE(valley.Drive.Points.IsEmpty());

        // Pick a point on the incoming road well before the turning circle.
        const f32 along = std::max(valley.StandsAt - 80.0f, 60.0f);
        const auto onRoad = valley.Drive.At(along);
        // Advance to when the first morning coach is approaching that spot.
        const auto* clock = Clock::Find(*scene);
        const auto config = Clock::ConfigOf(*clock);
        const auto run = Arrival::NextEntering(Clock::Now(*scene), config);
        ASSERT_TRUE(run.has_value());
        const u64 approachTime = (run->Enters() + Arrival::Tuning::kRideSeconds / 2) / 60 * 60;
        ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, approachTime));

        // Put a guest standing right on the road at `onRoad.Position` by creating a Deciding guest at a node there.
        const u64 roadNode = 999'001;
        PisteNetwork::Node node;
        node.Key = roadNode;
        node.Position = { static_cast<i32>(std::llround(onRoad.Position.x * 100.0f)),
                          static_cast<i32>(std::llround(onRoad.Position.z * 100.0f)) };
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, PisteNetwork::kEditNode, node));

        auto& guests = Guests::Ensure(*scene);
        Guests::Guest g;
        g.Id = Lifts::kGuestRiderBit | guests.NextSerial++;
        g.Home = roadNode;
        g.Where = roadNode;
        g.Since = Clock::Now(*scene);
        g.WakeAt = g.Since + 3'600;
        g.Act = Guests::Activity::Deciding;
        g.Mood = 700;
        g.Skill = 500;
        g.StaminaSeconds = Guests::Tuning::kStaminaMax;
        guests.Present.Add(g);
        Guests::Recount(guests);

        // Step through the coach's passage at watch speed and verify no coach ever overlaps the guest!
        ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
        GuestCrowd::ProxyWorld world;
        GuestCrowd::Refresh(*scene, world);
        std::array<GuestCrowd::BodyClips, GuestCrowd::kMaxBodies> clips{};
        GuestCrowd::Frame prev, cur;
        f64 now = GuestCrowd::PresentationSeconds(*scene);
        f32 minClearance = std::numeric_limits<f32>::max();
        bool sawCoach = false;
        // Until one has come right up to that person, and long enough after for it to drive on if it did not stop.
        for (u32 step = 0, after = 0; step < 4'000 && after < 80; ++step, after += minClearance < 6.0f)
        {
            now += 0.25;
            GuestCrowd::BuildMembers(*scene, world, now, static_cast<f32>(step) * 0.25f, clips, prev, cur);
            // Find the guest's actual drawn position
            std::optional<glm::vec3> guestPos;
            for (const auto& body : cur.Members)
            {
                for (const auto& m : body)
                {
                    if (m.StableID == (g.Id & ~Lifts::kGuestRiderBit))
                        guestPos = scene->RebasedToAbsolute(glm::vec3(m.Transform[3]));
                }
            }
            ASSERT_TRUE(guestPos.has_value());
            for (const auto& coach : cur.Coaches)
            {
                if (coach.Hidden)
                    continue;
                sawCoach = true;
                const glm::vec2 diff(guestPos->x - coach.At.Position.x, guestPos->z - coach.At.Position.z);
                const glm::vec2 fwd(std::sin(coach.At.Yaw), std::cos(coach.At.Yaw));
                const glm::vec2 right(fwd.y, -fwd.x);
                const f32 alongCoach = std::abs(glm::dot(diff, fwd));
                const f32 acrossCoach = std::abs(glm::dot(diff, right));
                // Coach box is ~4.3m half-length x ~1.35m half-width.
                const f32 boxDist = std::max(alongCoach - 4.3f, acrossCoach - 1.35f);
                minClearance = std::min(minClearance, boxDist);
            }
            std::swap(prev, cur);
        }
        EXPECT_TRUE(sawCoach) << "control: a coach drove along the road";
        std::cout << "[CoachSafety] minClearance=" << minClearance << " m\n";
        EXPECT_LT(minClearance, 6.0f) << "control: a coach came up to that person";
        EXPECT_GT(minClearance, 0.2f) << "coach drove through the guest on the road!";
    }

    // Point 16: ski lessons stay off roads and pistes, on a level place beside the school.
    TEST(KestrelGuestsWhereTheyStand, SkiLessonsStayOffRoadsAndPistes)
    {
        SkiSchool::School school;
        school.Id = 42;
        school.Center = { 100.0f, 50.0f, 100.0f };
        school.Size = { 15.0f, 7.0f, 11.0f };
        const glm::vec2 stop{ 100.0f, 60.0f };
        // Gentle slope along +X, with a road running right through the default +X side and a piste on the -X side!
        const SkiClass::Ground ground = [](glm::vec2 at) -> std::optional<f32>
        { return 50.0f - 0.05f * at.x; };
        const std::array<LiftBoarding::KeepOut, 2> keepOut{ {
            { { 122.0f, 40.0f }, { 122.0f, 160.0f }, 5.0f }, // road on +X side
            { { 78.0f, 40.0f }, { 78.0f, 160.0f }, 6.0f },   // piste on -X side
        } };
        const auto meadow = SkiClass::LayOut(school, 24, stop, ground, keepOut);
        ASSERT_EQ(meadow.Lanes.Num(), 24);
        for (i32 i = 0; i < meadow.Lanes.Num(); ++i)
        {
            for (const glm::vec3& pt : meadow.Lanes[i])
            {
                const glm::vec2 p2(pt.x, pt.z);
                for (const auto& k : keepOut)
                    EXPECT_FALSE(k.Contains(p2, 0.5f)) << "pupil lane " << i << " landed on road/piste at (" << p2.x << ", " << p2.y << ")";
            }
        }
        for (i32 g = 0; g < meadow.Teachers.Num(); ++g)
        {
            const glm::vec2 t2(meadow.Teachers[g].x, meadow.Teachers[g].z);
            for (const auto& k : keepOut)
                EXPECT_FALSE(k.Contains(t2, 0.5f)) << "instructor " << g << " landed on road/piste";
        }
    }

    // Points 15 and 12: whoever stands still, in a queue or on a break, stands neither on the road nor on a piste.
    TEST(KestrelGuestsWhereTheyStand, NobodyStandsOnARoadOrAPiste)
    {
        auto scene = LoadOwnerSaveCopy();
        if (!scene)
            GTEST_SKIP() << "owner playtest save not present";
        TArray<LiftBoarding::KeepOut> keepOut;
        {
            ValleyVisuals::World valley;
            ValleyVisuals::Refresh(*scene, valley);
            ValleyVisuals::CollectKeepOuts(*scene, &valley, keepOut);
        }
        ASSERT_GT(keepOut.Num(), 0);
        const auto positions = [&]
        {
            std::map<u64, glm::vec3> at;
            for (const auto& body : GuestCrowd::Members(*scene))
            {
                for (const auto& member : body)
                    at[member.StableID] = scene->RebasedToAbsolute(glm::vec3(member.Transform[3]));
            }
            return at;
        };
        u32 stood = 0, queued = 0, onRoad = 0, onPiste = 0, longest = 0;
        std::map<std::string, u32> who;
        const char* map = std::getenv("OLO_KESTREL_STANDING_MAP");
        for (u32 round = 0; round < 12; ++round)
        {
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + 900));
            ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ Clock::kWatchSpeed, 0 }));
            for (u32 i = 0; i < 8; ++i)
            {
                scene->OnUpdateRuntime(Timestep{ 0.25f });
                GuestCrowd::Present(*scene, 0.25f, false);
            }
            const auto before = positions();
            const f64 then = GuestCrowd::PresentationSeconds(*scene);
            for (u32 i = 0; i < 8; ++i)
            {
                scene->OnUpdateRuntime(Timestep{ 0.25f });
                GuestCrowd::Present(*scene, 0.25f, false);
            }
            const f64 passed = GuestCrowd::PresentationSeconds(*scene) - then;
            ASSERT_GT(passed, 0.0);
            std::ofstream file;
            if (map)
            {
                file.open(std::format("{}-{}.csv", map, round));
                for (const auto& one : keepOut)
                    file << std::format("keep,{},{},{},{},{},{}\n", one.A.x, one.A.y, one.B.x, one.B.y, one.HalfWidth, one.Road ? 1 : 0);
                for (const auto& [id, line] : GuestCrowd::LiftFrame(*scene)->Lines)
                {
                    longest = std::max(longest, line.Queue);
                    for (const auto& point : std::span(line.Bottom.Queue.Points).first(line.Bottom.Queue.Count))
                    {
                        const auto at = line.Stations[0].PointAt({ point.At }, line.Yaw);
                        file << std::format("queue,{},{},{},{},{}\n", id, at.x, at.z, line.Queue, line.Bottom.Cramped ? 1 : 0);
                    }
                }
            }
            for (const auto& [stable, at] : positions())
            {
                const auto was = before.find(stable);
                const auto* guest = GuestCrowd::GuestShown(*scene, Lifts::kGuestRiderBit | stable);
                if (was == before.end() || !guest || glm::distance(was->second, at) > 0.2 * passed)
                    continue;
                if (guest->Act != Guests::Activity::WithLift && guest->Act != Guests::Activity::Deciding)
                    continue;
                // Whoever's run has just ended is still on its way from there to the queue.
                if (guest->Act == Guests::Activity::WithLift && GuestCrowd::PresentationSeconds(*scene) < static_cast<f64>(guest->Since) + 30.0)
                    continue;
                ++stood;
                queued += guest->Act == Guests::Activity::WithLift;
                const glm::vec2 here(at.x, at.z);
                bool road = false, piste = false;
                for (const auto& one : keepOut)
                {
                    // On the road itself, or on the prepared snow: a ski's width over the edge is not in the way.
                    if (one.Contains(here, one.Road ? -1.5f : -0.8f))
                        (one.Road ? road : piste) = true;
                }
                if (file.is_open())
                    file << std::format("guest,{},{},{},{},{},{}\n", stable, at.x, at.z, static_cast<u32>(guest->Act), static_cast<u32>(guest->Day.Standing), road || piste ? 1 : 0);
                onRoad += road;
                onPiste += piste;
                if (road || piste)
                    ++who[std::format("{} act {} halt {} at {} guest {}", road ? "road" : "piste", static_cast<u32>(guest->Act), static_cast<u32>(guest->Day.Standing), guest->Where, stable)];
            }
        }
        std::cout << "[Standing] stood=" << stood << " queued=" << queued << " longest queue=" << longest << " onRoad=" << onRoad << " onPiste=" << onPiste << "\n";
        for (const auto& [what, count] : who)
            std::cout << "  " << what << ": " << count << "\n";
        EXPECT_GT(queued, 100u) << "control: there were queues";
        EXPECT_EQ(onRoad, 0u);
        EXPECT_EQ(onPiste, 0u);
    }

    // Point 7: follow every drawn guest over several hours at watch speed and all other speeds
    // and report any move faster than physically possible.
    TEST(KestrelGuestsWhereTheyStand, NoGuestTeleportsFromPisteToLiftAtAnySpeed)
    {
        // First test on First Descent across all speeds, and also on the owner's save if present.
        const auto checkWorld = [](Ref<Scene> scene, const char* label, u32 speed, u32 steps, f32 realDt)
        {
            SCOPED_TRACE(std::string(label) + " speed=" + std::to_string(speed));
            ASSERT_NO_FATAL_FAILURE(ApplyNow(*scene, Clock::kSetSpeedCommand, SetSimulationSpeedCommand{ speed, 0 }));
            GuestCrowd::Present(*scene, realDt, false);

            struct Prev
            {
                glm::vec3 Pos;
                f64 SimTime;
                Guests::Activity Act;
                u64 Where;
            };
            std::map<u64, Prev> last;
            u32 jumps = 0;
            f32 worstSpeed = 0.0f;
            std::string worstReport;
            u32 totalSamples = 0;
            f32 fastestToLift = 0.0f;
            std::array<u32, 12> toLift{}; // steps by speed, two metres a second each

            for (u32 step = 0; step < steps; ++step)
            {
                scene->OnUpdateRuntime(Timestep{ realDt });
                GuestCrowd::Present(*scene, realDt, false);
                const f64 simNow = GuestCrowd::PresentationSeconds(*scene);
                const auto* frame = GuestCrowd::LiftFrame(*scene);
                const auto* riders = frame ? &frame->Riders : nullptr;
                for (const auto& body : GuestCrowd::Members(*scene))
                {
                    for (const auto& m : body)
                    {
                        if (m.StableID >= GuestCrowd::kAttendantIds)
                            continue;
                        const u64 gid = Lifts::kGuestRiderBit | m.StableID;
                        const auto* g = GuestCrowd::GuestShown(*scene, gid);
                        const glm::vec3 pos = scene->RebasedToAbsolute(glm::vec3(m.Transform[3]));
                        const Guests::Activity act = g ? g->Act : Guests::Activity::Departed;
                        const u64 where = g ? g->Where : 0;
                        auto it = last.find(m.StableID);
                        if (it != last.end())
                        {
                            const f64 dt = simNow - it->second.SimTime;
                            if (dt > 1e-4)
                            {
                                const f32 dist = glm::distance(pos, it->second.Pos);
                                const f32 speedMps = dist / static_cast<f32>(dt);
                                ++totalSamples;
                                // On its own skis from the end of a run into the queue: at a glide, not at the speed of a run.
                                if (act == Guests::Activity::WithLift && it->second.Act == Guests::Activity::WithLift && riders && !riders->contains(gid) && speedMps > 0.5f)
                                {
                                    fastestToLift = std::max(fastestToLift, speedMps);
                                    ++toLift[std::min<sizet>(static_cast<sizet>(speedMps / 2.0f), toLift.size() - 1)];
                                }
                                // Fastest skiing is ~14.5 m/s; anything > 22 m/s over > 2m is a jump/teleport.
                                if (dist > 2.0f && speedMps > 22.0f)
                                {
                                    ++jumps;
                                    if (speedMps > worstSpeed)
                                    {
                                        worstSpeed = speedMps;
                                        worstReport = std::format(
                                            "guest {} moved {:.2f} m in {:.3f} sim-s ({:.1f} m/s) act {}->{} where {}->{} from ({:.1f},{:.1f},{:.1f}) to ({:.1f},{:.1f},{:.1f})",
                                            m.StableID, dist, dt, speedMps, static_cast<u32>(it->second.Act), static_cast<u32>(act),
                                            it->second.Where, where, it->second.Pos.x, it->second.Pos.y, it->second.Pos.z, pos.x, pos.y, pos.z);
                                    }
                                }
                            }
                            it->second = { pos, simNow, act, where };
                        }
                        else
                        {
                            last.emplace(m.StableID, Prev{ pos, simNow, act, where });
                        }
                    }
                }
            }
            std::cout << "[JumpCheck " << label << " speed=" << speed << "] samples=" << totalSamples
                      << " jumps=" << jumps << " worstSpeed=" << worstSpeed << " m/s";
            if (!worstReport.empty())
                std::cout << " | " << worstReport;
            std::cout << " | to the lift, fastest " << fastestToLift << " m/s, by speed";
            for (const u32 count : toLift)
                std::cout << " " << count;
            std::cout << "\n";
            EXPECT_GT(totalSamples, 100u) << "control: guests were followed";
            EXPECT_EQ(jumps, 0u) << worstReport;
        };

        // Check owner's save at watch speed and speed 1, 2, 3, 4 (advanced to 09:30 when pistes & lifts are busy!).
        if (auto save = LoadOwnerSaveCopy())
        {
            const u64 busy = Clock::Now(*save) + 3'600;
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*save, busy));
            checkWorld(save, "owner-save", Clock::kWatchSpeed, 1'200, 0.25f);
            for (const u32 spd : { 1u, 2u, 3u, 4u })
            {
                auto copy = LoadOwnerSaveCopy();
                ASSERT_TRUE(copy);
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*copy, busy));
                checkWorld(copy, "owner-save", spd, 300, 0.1f);
            }
        }
        else
        {
            // Fallback to FirstDescent if save is not present (e.g. CI).
            for (const u32 spd : { Clock::kWatchSpeed, 1u, 2u, 3u, 4u })
            {
                Ref<Scene> world;
                ASSERT_NO_FATAL_FAILURE(BuildFirstDescent(world));
                CoverWithSnow(*world);
                Clock::Find(*world)->StepBudgetMicroseconds = 0;
                const auto* site = Construction::Find(*world);
                const auto built = LiftTool::FindBuilt(*world, site->Records[0].Id);
                ASSERT_TRUE(built);
                ASSERT_NO_FATAL_FAILURE(ApplyNow(*world, Lifts::kSatisfyStaffingCommand, Lifts::SatisfyStaffingCommand{ 1, 0 }));
                ASSERT_NO_FATAL_FAILURE(ApplyNow(*world, Construction::kTest, Construction::ObjectCommand{ built->Record }));
                const u64 ready = Clock::Now(*world) + site->TestDurationSeconds;
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*world, (ready + 59) / 60 * 60));
                for (const u64 obj : { built->Record, site->Records[1].Id })
                    ASSERT_NO_FATAL_FAILURE(ApplyNow(*world, Construction::kOpen, Construction::ObjectCommand{ obj }));
                auto& guests = Guests::Ensure(*world);
                guests.Sources.Add({ built->Bottom, 1'500, 40, 30, 0 });
                ++guests.Revision;
                ASSERT_NO_FATAL_FAILURE(AdvanceTo(*world, (9 * 60 + 30) * 60));
                checkWorld(world, "first-descent", spd, spd == Clock::kWatchSpeed ? 600 : 300, spd == Clock::kWatchSpeed ? 0.25f : 0.1f);
            }
        }
    }

    // Points 5 & 14: measure from the owner's save how many guests rest at the top and why,
    // and check that after our fix most ski off at once and lift rides do not tire guests.
    TEST(KestrelGuestsWhereTheyStand, TopOfLiftBreakShareAndLiftFatigue)
    {
        auto scene = LoadOwnerSaveCopy();
        if (!scene)
            GTEST_SKIP() << "owner playtest save not present";

        const auto* guests = Guests::Find(*scene);
        ASSERT_NE(guests, nullptr);
        u32 onMountain = 0, looking = 0, queueWait = 0, skiing = 0, withLift = 0, resting = 0, learning = 0, onTheWay = 0;
        u64 fatigueSum = 0;
        for (const auto& g : guests->Present)
        {
            if (g.Act == Guests::Activity::Departed)
                continue;
            if (g.Act == Guests::Activity::Travelling || g.Act == Guests::Activity::Walking ||
                g.Act == Guests::Activity::Waiting || g.Act == Guests::Activity::Brought)
            {
                ++onTheWay;
                continue;
            }
            ++onMountain;
            fatigueSum += g.Day.Fatigue;
            if (g.Act == Guests::Activity::Deciding && g.Day.Standing == Guests::Halt::Looking)
                ++looking;
            else if (g.Act == Guests::Activity::Deciding && g.Day.Standing == Guests::Halt::Queue)
                ++queueWait;
            else if (g.Act == Guests::Activity::Skiing)
                ++skiing;
            else if (g.Act == Guests::Activity::WithLift)
                ++withLift;
            else if (g.Act == Guests::Activity::Resting)
                ++resting;
            else if (g.Act == Guests::Activity::Learning)
                ++learning;
        }
        const f64 lookingPct = onMountain ? 100.0 * static_cast<f64>(looking) / static_cast<f64>(onMountain) : 0.0;
        std::cout << "[OwnerSaveSnapshot] now=" << Clock::Now(*scene) << " onMountain=" << onMountain
                  << " looking=" << looking << " (" << std::format("{:.1f}", lookingPct) << "%)"
                  << " queueBreak=" << queueWait << " skiing=" << skiing << " withLift=" << withLift
                  << " resting=" << resting << " learning=" << learning << " onTheWay=" << onTheWay
                  << " avgFatigue=" << (onMountain ? fatigueSum / onMountain : 0) << "\n";

        // Simulate 1 hour forward and count how many lift deliveries immediately ski off vs stop (Halt::Looking),
        // and measure average fatigue change across lift rides (comparing fatigue when still Deciding/Looking
        // at the top so post-ride skiing fatigue isn't mixed in).
        std::map<u64, std::pair<u32, u16>> prevState; // guest -> (Fatigue, Rides)
        for (const auto& g : guests->Present)
            prevState[g.Id] = { g.Day.Fatigue, g.Rides };

        u32 deliveries = 0, stoppedAtTop = 0;
        i64 liftFatigueDeltaSum = 0;
        u32 liftFatigueSamples = 0;
        const u64 end = Clock::Now(*scene) + 3'600;
        while (Clock::Now(*scene) < end)
        {
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + 60));
            for (const auto& g : Guests::Find(*scene)->Present)
            {
                auto it = prevState.find(g.Id);
                if (it != prevState.end() && g.Rides > it->second.second)
                {
                    ++deliveries;
                    if (g.Act == Guests::Activity::Deciding && g.Day.Standing == Guests::Halt::Looking)
                    {
                        ++stoppedAtTop;
                        liftFatigueDeltaSum += static_cast<i64>(g.Day.Fatigue) - static_cast<i64>(it->second.first);
                        ++liftFatigueSamples;
                    }
                }
                prevState[g.Id] = { g.Day.Fatigue, g.Rides };
            }
        }
        const f64 stopShare = deliveries ? 100.0 * static_cast<f64>(stoppedAtTop) / static_cast<f64>(deliveries) : 0.0;
        const f64 avgLiftFatigue = liftFatigueSamples ? static_cast<f64>(liftFatigueDeltaSum) / static_cast<f64>(liftFatigueSamples) : 0.0;
        std::cout << "[OwnerSave1h] deliveries=" << deliveries << " stoppedAtTop=" << stoppedAtTop
                  << " (" << std::format("{:.1f}", stopShare) << "%)"
                  << " avgFatigueDeltaAcrossRide=" << std::format("{:.1f}", avgLiftFatigue) << "\n";

        EXPECT_GT(deliveries, 50u) << "control: guests rode lifts";
        EXPECT_LT(stopShare, 40.0) << "most guests should ski off at once instead of stopping at the top";
        EXPECT_LE(avgLiftFatigue, 1.0) << "lift rides should not exhaust guests";
    }

    // #2358 point 2: on a long run, tired/weaker guests take breathers at the edge of the run
    // clearly more often than strong/fresh guests, and their panel says "Takes a breather beside the run".
    TEST(KestrelGuestsWhereTheyStand, MidRunBreathersHappenAtEdgeAndDependOnFatigueAndSkill)
    {
        auto scene = LoadOwnerSaveCopy();
        if (!scene)
            GTEST_SKIP() << "owner playtest save not present";

        // Five hours, so that enough of them stop to compare: guests are skiing runs and taking breathers.
        u32 breatherEvents = 0;
        u32 weakBreathers = 0, strongBreathers = 0, weakSkiers = 0, strongSkiers = 0;
        u32 panelMatched = 0;
        u32 edgeVerified = 0;
        const u64 end = Clock::Now(*scene) + 5 * 3'600;
        while (Clock::Now(*scene) < end)
        {
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + 60));
            GuestCrowd::Present(*scene, 1.0f / 60.0f, false);
            const auto* guests = Guests::Find(*scene);
            const auto* net = PisteNetwork::Find(*scene);
            ASSERT_NE(guests, nullptr);
            ASSERT_NE(net, nullptr);
            for (const auto& g : guests->Present)
            {
                if (g.Act != Guests::Activity::Skiing)
                    continue;
                weakSkiers += g.Skill < 450;
                strongSkiers += g.Skill >= 650;
                if (g.Day.Standing == Guests::Halt::Breather)
                {
                    // The picture may be ahead of the record: it is over there already.
                    if (const auto* shown = GuestCrowd::GuestShown(*scene, g.Id); !shown || shown->Day.Standing != Guests::Halt::Breather)
                        continue;
                    ++breatherEvents;
                    if (g.Skill < 450)
                        ++weakBreathers;
                    else if (g.Skill >= 650)
                        ++strongBreathers;
                    const u64 stable = g.Id & ~Lifts::kGuestRiderBit;
                    if (PeopleAt::Describe(*scene, stable).ends_with("\nTakes a breather beside the run"))
                        ++panelMatched;
                    else
                        std::cout << "[MidRunBreathers] guest " << stable << ": " << PeopleAt::Describe(*scene, stable) << "\n";
                    // Verify drawn position is near the edge of the run, never the middle.
                    const auto corIt = net->GetCorridors().find(g.Where);
                    if (corIt != net->GetCorridors().end() && corIt->second.Samples.Num() >= 2)
                    {
                        for (const auto& body : GuestCrowd::Members(*scene))
                        {
                            for (const auto& m : body)
                            {
                                if (m.StableID != stable)
                                    continue;
                                const glm::vec3 pos = scene->RebasedToAbsolute(glm::vec3(m.Transform[3]));
                                f32 minCenterDist = std::numeric_limits<f32>::max();
                                f32 halfWAtMin = 0.0f;
                                for (const auto& s : corIt->second.Samples)
                                {
                                    const f32 d = glm::distance(glm::vec2(pos.x, pos.z),
                                                                glm::vec2(static_cast<f32>(s.Position.X) * 0.01f, static_cast<f32>(s.Position.Z) * 0.01f));
                                    if (d < minCenterDist)
                                    {
                                        minCenterDist = d;
                                        halfWAtMin = static_cast<f32>(s.Width) * 0.005f;
                                    }
                                }
                                if (halfWAtMin > 4.0f)
                                {
                                    EXPECT_GT(minCenterDist, 0.45f * halfWAtMin) << "breather must be at the edge, not middle";
                                    ++edgeVerified;
                                }
                            }
                        }
                    }
                }
            }
        }
        std::cout << "[MidRunBreathers] events=" << breatherEvents << " weak=" << weakBreathers
                  << " of " << weakSkiers << " strong=" << strongBreathers << " of " << strongSkiers << " panelMatched=" << panelMatched << " edgeVerified=" << edgeVerified << "\n";
        EXPECT_GT(breatherEvents, 5u) << "some guests take mid-run breathers on long runs";
        EXPECT_EQ(panelMatched, breatherEvents) << "panel says 'Takes a breather beside the run'";
        ASSERT_GT(strongSkiers, 200u) << "control: strong skiers were out";
        // Of those on a run at any moment.
        EXPECT_GT(static_cast<f64>(weakBreathers) * strongSkiers, 1.5 * static_cast<f64>(strongBreathers) * weakSkiers) << "less-skilled/weaker guests stop more often than experts";
    }
} // namespace Kestrel::Tests
