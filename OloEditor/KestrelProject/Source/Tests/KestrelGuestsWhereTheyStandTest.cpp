// OLO_TEST_LAYER: Functional

#include "OloEnginePCH.h"

// Playtest findings 15, 12, 16, 7, 5, 14 ("GUESTS WHERE THEY STAND"):
// - 15: people stand ON the drawn road/bank snow, never sunk to the neck; coaches stop for people on the road.
// - 16: ski lessons stay off roads and pistes on a level place beside the school.
// - 7: no drawn guest teleports from the end of a piste to a lift at watch speed or any other speed.
// - 5, 14: measure and verify top-of-lift breaks, mid-run rests (#2358 points 1 & 2), and lift fatigue.

#include "KestrelGuestFlowTestSupport.h"
#include "KestrelOpeningResort.h"
#include "KestrelTestSupport.h"

#include "Kestrel/Arrival/KestrelArrival.h"
#include "Kestrel/Construction/KestrelConstruction.h"
#include "Kestrel/Construction/KestrelConstructionGround.h"
#include "Kestrel/Content/KestrelContent.h"
#include "Kestrel/Guests/KestrelEnergy.h"
#include "Kestrel/Guests/KestrelGuests.h"
#include "Kestrel/KestrelModule.h"
#include "Kestrel/Lifts/KestrelLiftTool.h"
#include "Kestrel/Lifts/KestrelLifts.h"
#include "Kestrel/Network/KestrelPisteNetwork.h"
#include "Kestrel/Presentation/GuestCrowd.h"
#include "Kestrel/Presentation/LiftBoarding.h"
#include "Kestrel/Presentation/OverlayPlacement.h"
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
#include <stdexcept>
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
            SaveGameHeader header;
            if (!SaveGameFile::ReadHeader(source, header))
                throw std::runtime_error("the owner's save is there but its header cannot be read");
            if (header.GameModuleSaveVersion < kOldestSaveVersion || header.GameModuleSaveVersion > kSaveVersion)
            {
                std::cout << "The owner's save has version " << header.GameModuleSaveVersion << ", which this build refuses: not played.\n";
                return nullptr;
            }
            const auto copyDir = FreshTempDir("owner-save-copy");
            const auto copyPath = copyDir / "save_resort-1_1.olosave";
            std::filesystem::copy_file(source, copyPath, std::filesystem::copy_options::overwrite_existing);

            std::vector<u8> uncompressed;
            if (!SaveGameFile::ReadPayload(copyPath, uncompressed))
                throw std::runtime_error("the owner's save is there but cannot be read");

            ResetWaterSystems();
            auto scene = Scene::Create();
            scene->SetRenderingEnabled(false);
            scene->PinGameContent();
            if (!SaveGameSerializer::RestoreSceneState(*scene, uncompressed))
                throw std::runtime_error("the owner's save is there but does not load");
            auto& clock = Clock::Ensure(*scene);
            clock.StepBudgetMicroseconds = 0;
            scene->OnUpdateRuntime(Timestep{ 0.0f });
            return scene;
        }

        // At half past nine on the first open day of a new resort with two tows side by side.
        Ref<Scene> BusyNewResort()
        {
            OpeningResort resort(OfferedWinters(1).at(0), 2, 50'000'000);
            resort.AdvanceToFirstOpenDay();
            resort.AdvanceTo(resort.Day * kSecondsPerDay + 9 * 3'600 + 1'800);
            return resort.Valley;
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

        // Somebody stands in the middle of the lane, well before the turning circle, until a minute after it should have come by, and then goes.
        const glm::vec3 person = valley.Drive.At(std::max(valley.StandsAt - 80.0f, 60.0f)).Position;
        const auto config = Clock::ConfigOf(*Clock::Find(*scene));
        const auto run = Arrival::NextEntering(Clock::Now(*scene), config);
        ASSERT_TRUE(run.has_value());
        struct Passage
        {
            f32 Nearest = std::numeric_limits<f32>::max(); // while somebody stands there, metres from the coach's side
            bool DroveOn = false;                          // past that place, once nobody did
            f32 Fastest = 0.0f;
        };
        const auto drive = [&](bool stops)
        {
            Passage passage;
            std::map<std::pair<u64, u32>, f32> before;
            constexpr f64 kStep = 0.1;
            const f64 from = static_cast<f64>(run->Enters());
            const f64 goes = from + Arrival::Tuning::kRideSeconds + 60.0;
            for (f64 now = from; now < goes + 240.0; now += kStep)
            {
                TArray<ValleyVisuals::Coach> coaches;
                ValleyVisuals::PlaceCoaches(valley, Guests::Find(*scene), config, now, coaches);
                const bool there = now < goes;
                if (stops)
                    ValleyVisuals::HoldCoachesForPeople(valley, now, there ? std::span(&person, 1) : std::span<const glm::vec3>{}, coaches);
                for (const auto& coach : coaches)
                {
                    const glm::vec2 offset(person.x - coach.At.Position.x, person.z - coach.At.Position.z), ahead(std::sin(coach.At.Yaw), std::cos(coach.At.Yaw));
                    const f32 along = glm::dot(offset, ahead), across = std::abs(glm::dot(offset, glm::vec2(ahead.y, -ahead.x)));
                    if (there && !coach.Hidden)
                        passage.Nearest = std::min(passage.Nearest, std::max(std::abs(along) - 4.3f, across - 1.35f)); // half a coach
                    passage.DroveOn |= !there && coach.Along > valley.StandsAt - 1.0f;
                    const auto [was, first] = before.try_emplace({ coach.Run, coach.Index }, coach.Along);
                    if (!first)
                        passage.Fastest = std::max(passage.Fastest, static_cast<f32>((coach.Along - was->second) / kStep));
                    was->second = coach.Along;
                }
            }
            return passage;
        };
        const auto through = drive(false), held = drive(true);
        std::cout << "[CoachSafety] " << through.Nearest << " m without, " << held.Nearest << " m with the stop, at most " << held.Fastest << " m/s\n";
        EXPECT_LT(through.Nearest, 0.0f) << "control: it would have driven through them";
        EXPECT_GT(held.Nearest, 0.5f) << "a coach drove through somebody on the road";
        EXPECT_LT(held.Nearest, 6.0f) << "control: it came up to them";
        EXPECT_TRUE(held.DroveOn) << "and waits no longer than they stand there";
        EXPECT_LT(held.Fastest, 20.0f) << "nor does it leap to where it would have been";
    }

    // Somebody on the road from before the coach comes until `goes`. The coach stops, drives on from where it is at any
    // speed of the picture, and who sits in it gets out where it stops.
    TEST(KestrelGuestsWhereTheyStand, AHeldCoachDrivesOnFromWhereItIsWithEverybodyInIt)
    {
        auto scene = OpenStartScene();
        ASSERT_TRUE(scene);
        ValleyVisuals::World valley;
        ValleyVisuals::Refresh(*scene, valley);
        ASSERT_FALSE(valley.Drive.Points.IsEmpty());
        const auto config = Clock::ConfigOf(*Clock::Find(*scene));
        const auto run = Arrival::NextEntering(Clock::Now(*scene), config);
        ASSERT_TRUE(run.has_value());
        KestrelGuestsComponent guests;
        guests.Coaches.Add(Guests::CoachRun{ run->At, 29, 0, 1 });
        Guests::Guest rider;
        rider.Id = Lifts::kGuestRiderBit | 1'000;
        rider.Act = Guests::Activity::Waiting;
        rider.About = Guests::Errand::Skis;
        rider.Where = Arrival::Pack(Arrival::Places::kStop);
        rider.Since = run->At + 20;
        rider.WakeAt = rider.Since + Arrival::Tuning::kSkisSeconds;
        auto walker = rider;
        walker.Act = Guests::Activity::Walking;
        walker.About = Guests::Errand::Station;
        walker.Destination = Arrival::Pack({ Arrival::Places::kStop.X + 12'000, Arrival::Places::kStop.Z });
        walker.Since = rider.WakeAt;
        walker.WakeAt = walker.Since + 120;
        ValleyVisuals::LayWay(*scene, valley, walker);
        ASSERT_TRUE(valley.Ways.contains({ walker.Where, walker.Destination }));
        constexpr f64 kStep = 0.1;
        const auto place = [&](f64 now, TArray<ValleyVisuals::Coach>& coaches)
        {
            ValleyVisuals::PlaceCoaches(valley, &guests, config, now, coaches);
            return std::ranges::find(coaches, run->At, &ValleyVisuals::Coach::Run);
        };
        const glm::vec3 person = valley.Drive.At(std::max(valley.StandsAt - 80.0f, 60.0f)).Position;
        // Until it is past its time at the stop, and until it should long have gone.
        for (const f64 goes : { static_cast<f64>(rider.Since) + 30.0, static_cast<f64>(run->Gone()) + 20.0 })
        {
            SCOPED_TRACE(goes - static_cast<f64>(run->At));
            valley.CoachesWere.Reset();
            valley.CoachAt = -1.0;
            std::optional<f32> before;
            bool seen = false, out = false, early = false, vanished = false, opened = false;
            f32 fastest = 0.0f;
            for (f64 now = static_cast<f64>(run->Enters()); now < goes + 240.0; now += kStep)
            {
                TArray<ValleyVisuals::Coach> coaches, again;
                const std::span<const glm::vec3> people = now < goes ? std::span(&person, 1) : std::span<const glm::vec3>{};
                (void)place(now, coaches);
                ValleyVisuals::HoldCoachesForPeople(valley, now, people, coaches);
                const auto coach = std::ranges::find(coaches, run->At, &ValleyVisuals::Coach::Run);
                // The same moment drawn again, as in a paused game: nothing has moved.
                (void)place(now, again);
                ValleyVisuals::HoldCoachesForPeople(valley, now, people, again);
                const auto same = std::ranges::find(again, run->At, &ValleyVisuals::Coach::Run);
                ASSERT_EQ(coach == coaches.end(), same == again.end());
                if (coach == coaches.end() || coach->Hidden)
                {
                    vanished |= before && *before < valley.Drive.Length() - 40.0f && seen;
                    before.reset();
                    continue;
                }
                ASSERT_NEAR(same->Along, coach->Along, 0.01f) << "it leapt while the clock stood";
                seen = true;
                if (before)
                {
                    ASSERT_GE(coach->Along, *before - 0.01f) << "it drove back";
                    fastest = std::max(fastest, (coach->Along - *before) / static_cast<f32>(kStep));
                }
                before = coach->Along;
                // A minute later the simulation has it walk to its lift.
                auto guest = rider;
                if (now >= static_cast<f64>(rider.WakeAt))
                {
                    guest = walker;
                    if (now >= static_cast<f64>(walker.WakeAt))
                        guest.WakeAt = static_cast<u64>(now) + 1; // whatever it does by then, it comes out of the coach
                }
                opened |= coach->Door > 0.99f && coach->Along > valley.StandsAt - 0.5f && coach->Along < valley.StandsAt + 0.5f;
                const auto figure = ValleyVisuals::Person(valley, guest, now, { .From = static_cast<f64>(rider.Since), .AtOnce = true, .Coaches = { coaches.GetData(), static_cast<sizet>(coaches.Num()) }, .Calendar = config });
                early |= figure && coach->Along < valley.StandsAt - 0.5f;
                if (figure && !out)
                {
                    out = true;
                    EXPECT_LT(glm::distance(figure->At.Position, coach->At.Position), 8.0f) << "gets out of it";
                }
            }
            EXPECT_TRUE(seen);
            EXPECT_FALSE(vanished) << "it was gone in the middle of the road";
            EXPECT_LT(fastest, 20.0f);
            EXPECT_FALSE(early) << "somebody stood at the stop before the coach was there";
            EXPECT_TRUE(opened) << "it stopped, however late";
            EXPECT_TRUE(out) << "control: it got out as soon as it could";
        }

        // However long nobody looked: whoever still stands there still holds it.
        valley.CoachesWere.Reset();
        valley.CoachAt = -1.0;
        f64 when = static_cast<f64>(run->Enters());
        for (const f64 gap : { 0.1, 30.0 })
        {
            TArray<ValleyVisuals::Coach> coaches;
            for (const f64 until = gap < 1.0 ? static_cast<f64>(run->At) - 1.0 : when + 1.5 * gap; when < until; when += gap)
            {
                (void)place(when, coaches);
                ValleyVisuals::HoldCoachesForPeople(valley, when, { &person, 1 }, coaches);
            }
            ASSERT_FALSE(coaches.IsEmpty());
            EXPECT_LT(coaches[0].Along, valley.StandsAt - 80.0f) << "gaps of " << gap << " s";
        }

        // Whoever is beside its back neither stops it nor pushes it.
        valley.CoachesWere.Reset();
        valley.CoachAt = -1.0;
        for (f64 now = static_cast<f64>(run->Enters()); now < static_cast<f64>(run->At); now += kStep)
        {
            TArray<ValleyVisuals::Coach> coaches;
            const auto coach = place(now, coaches);
            ASSERT_NE(coach, coaches.end());
            const f32 timetable = coach->Along;
            const glm::vec3 beside = valley.Drive.At(timetable - 3.0f).Position;
            ValleyVisuals::HoldCoachesForPeople(valley, now, { &beside, 1 }, coaches);
            ASSERT_NEAR(coaches[0].Along, timetable, 0.02f) << now - static_cast<f64>(run->At);
        }
    }

    // Those of one coach take their skis from four places, however many coaches have come.
    TEST(KestrelGuestsWhereTheyStand, APlaceAtTheRackGoesByTheNumberInTheCoach)
    {
        auto scene = OpenStartScene();
        ASSERT_TRUE(scene);
        ValleyVisuals::World valley;
        ValleyVisuals::Refresh(*scene, valley);
        const auto config = Clock::ConfigOf(*Clock::Find(*scene));
        const auto run = Arrival::NextEntering(Clock::Now(*scene), config);
        ASSERT_TRUE(run.has_value());
        for (const u32 count : { 1u, 2u, 4u })
        {
            SCOPED_TRACE(count);
            KestrelGuestsComponent guests;
            guests.Coaches.Add(Guests::CoachRun{ run->At, 29 * count, 0, count });
            std::vector<glm::vec3> places;
            for (u64 i = 0; i < 4; ++i)
            {
                Guests::Guest rider;
                rider.Id = Lifts::kGuestRiderBit | (1'000 + i * count);
                rider.Act = Guests::Activity::Waiting;
                rider.About = Guests::Errand::Skis;
                rider.Where = Arrival::Pack(Arrival::Places::kStop);
                rider.Since = run->At + 20;
                rider.WakeAt = rider.Since + Arrival::Tuning::kSkisSeconds;
                for (f64 now = static_cast<f64>(rider.Since); now < static_cast<f64>(rider.WakeAt) && places.size() == i; now += 0.1)
                {
                    TArray<ValleyVisuals::Coach> coaches;
                    ValleyVisuals::PlaceCoaches(valley, &guests, config, now, coaches);
                    const auto figure = ValleyVisuals::Person(valley, rider, now, { .From = static_cast<f64>(rider.Since), .AtOnce = true, .Coaches = { coaches.GetData(), static_cast<sizet>(coaches.Num()) }, .Calendar = config });
                    if (figure && figure->Pose == ValleyVisuals::Look::TakeSkis)
                        places.push_back(figure->At.Position);
                }
                ASSERT_EQ(places.size(), i + 1);
                for (u64 k = 0; k < i; ++k)
                    EXPECT_GT(glm::distance(places[i], places[k]), 0.5f) << i << " and " << k;
            }
        }
    }

    // No queue is laid past the edge of the land.
    TEST(KestrelGuestsWhereTheyStand, TheLandEndsWhereTheParcelEnds)
    {
        auto scene = OpenStartScene();
        ASSERT_TRUE(scene);
        Overlays::ParcelTerrain parcel;
        std::string reason;
        ASSERT_TRUE(Overlays::FindParcelTerrain(*scene, parcel, reason)) << reason;
        ValleyVisuals::World valley; // no road
        TArray<LiftBoarding::KeepOut> keepOut;
        ValleyVisuals::CollectKeepOuts(*scene, valley, keepOut);
        const glm::mat4 toWorld = glm::inverse(parcel.WorldToLocal);
        const auto stands = [&](f32 x, f32 z)
        {
            const glm::vec3 at = scene->RebasedToAbsolute(glm::vec3(toWorld * glm::vec4(x, 0.0f, z, 1.0f)));
            return std::ranges::none_of(keepOut, [&](const LiftBoarding::KeepOut& one)
                                        { return one.Road && one.Contains({ at.x, at.z }); });
        };
        for (const f32 share : { 0.1f, 0.5f, 0.9f })
        {
            const glm::vec2 here = share * parcel.Extent;
            EXPECT_TRUE(stands(here.x, 2.0f) && stands(here.x, parcel.Extent.y - 2.0f) && stands(2.0f, here.y) && stands(parcel.Extent.x - 2.0f, here.y)) << share;
            EXPECT_FALSE(stands(here.x, -2.0f) || stands(here.x, parcel.Extent.y + 2.0f) || stands(-2.0f, here.y) || stands(parcel.Extent.x + 2.0f, here.y)) << share;
        }
    }

    // Where the road is bare there is no bank to stand on.
    TEST(KestrelGuestsWhereTheyStand, WithoutSnowNobodyStandsOnABank)
    {
        auto scene = OpenStartScene();
        ASSERT_TRUE(scene);
        ValleyVisuals::World valley;
        ValleyVisuals::Refresh(*scene, valley);
        f32 snowy = 0.0f, bare = 0.0f;
        for (const bool banked : { true, false })
        {
            valley.Banked.Reset();
            for (i32 i = 0; i < valley.Road.Points.Num(); ++i)
                valley.Banked.Add(banked);
            for (f32 along = 80.0f; along < valley.StopAlong - 60.0f; along += 5.0f)
            {
                const auto at = valley.Road.At(along);
                const glm::vec2 beside = glm::vec2(at.Position.x, at.Position.z) + 3.6f * glm::normalize(glm::vec2(at.Forward.z, -at.Forward.x));
                // Ground as high as the road: all that is over it is the bank.
                (banked ? snowy : bare) = std::max(banked ? snowy : bare, ValleyVisuals::SurfaceRise(valley, beside, at.Position.y));
            }
        }
        EXPECT_GT(snowy, 0.35f) << "control";
        EXPECT_LT(bare, 0.15f);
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
        // Short pieces, and straight ones whose ends are both far away.
        for (const f32 half : { 60.0f, 400.0f })
        {
            SCOPED_TRACE(half);
            const std::array<LiftBoarding::KeepOut, 2> keepOut{ {
                { { 122.0f, 100.0f - half }, { 122.0f, 100.0f + half }, 5.0f }, // road on +X side
                { { 78.0f, 100.0f - half }, { 78.0f, 100.0f + half }, 6.0f },   // piste on -X side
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
    }

    // Points 15 and 12: whoever stands still, in a queue or on a break, stands neither on the road nor on a piste.
    static void CheckNobodyStandsOnARoadOrAPiste(Ref<Scene> scene)
    {
        TArray<LiftBoarding::KeepOut> keepOut;
        {
            ValleyVisuals::World valley;
            ValleyVisuals::Refresh(*scene, valley);
            ValleyVisuals::CollectKeepOuts(*scene, valley, keepOut);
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
            for (const auto& [id, line] : GuestCrowd::LiftFrame(*scene)->Lines)
            {
                longest = std::max(longest, line.Queue);
                for (f32 back = 0.0f; back < std::min(line.Bottom.Queue.Length(), LiftBoarding::kQueueRoom); back += 2.0f)
                {
                    const auto point = line.Bottom.Queue.At(back);
                    EXPECT_LT(glm::distance(line.Stations[0].Ground.Within({ point.At.x, point.At.z }), { point.At.x, point.At.z }), 0.01f) << "the snow is not known under the queue of " << id;
                }
            }
            std::ofstream file;
            if (map)
            {
                file.open(std::format("{}-{}.csv", map, round));
                for (const auto& one : keepOut)
                    file << std::format("keep,{},{},{},{},{},{}\n", one.A.x, one.A.y, one.B.x, one.B.y, one.HalfWidth, one.Road ? 1 : 0);
                for (const auto& [id, line] : GuestCrowd::LiftFrame(*scene)->Lines)
                {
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
    TEST(KestrelGuestsWhereTheyStand, NobodyStandsOnARoadOrAPiste)
    {
        CheckNobodyStandsOnARoadOrAPiste(BusyNewResort());
    }
    TEST(KestrelGuestsWhereTheyStand, NobodyStandsOnARoadOrAPisteInTheOwnersSave)
    {
        const auto scene = LoadOwnerSaveCopy();
        if (!scene)
            GTEST_SKIP() << "no playtest save that this build reads";
        CheckNobodyStandsOnARoadOrAPiste(scene);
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

    // Points 5 & 14: how many guests rest at the top, and what the ride took out of those: most ski off at once, and
    // holding on to a tow tires.
    static void CheckTopOfLiftBreaks(Ref<Scene> scene)
    {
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
        std::cout << "[TopOfLift] now=" << Clock::Now(*scene) << " onMountain=" << onMountain
                  << " looking=" << looking << " (" << std::format("{:.1f}", lookingPct) << "%)"
                  << " queueBreak=" << queueWait << " skiing=" << skiing << " withLift=" << withLift
                  << " resting=" << resting << " learning=" << learning << " onTheWay=" << onTheWay
                  << " avgFatigue=" << (onMountain ? fatigueSum / onMountain : 0) << "\n";

        // Simulate 1 hour forward and count how many lift deliveries immediately ski off vs stop (Halt::Looking),
        // and measure what a ride takes out of them (of those who still stand at the top, so that no run is in it).
        // A wait in the queue is a rest and is counted with the ride, at the top: an hour of it in the afternoon gives back
        // more than a tow takes. So what a ride took is what is missing compared with that rest alone.
        struct Before
        {
            u32 Spent = 0;
            u16 Rides = 0;
            bool WithLift = false;
            u64 Since = 0;
        };
        std::map<u64, Before> prevState;
        const auto keep = [&](const Guests::Guest& g)
        { prevState[g.Id] = { g.Day.Spent, g.Rides, g.Act == Guests::Activity::WithLift, g.Since }; };
        for (const auto& g : guests->Present)
            keep(g);
        const auto content = Content::ForScene(*scene);

        u32 deliveries = 0, stoppedAtTop = 0;
        i64 spentSum = 0;
        u32 spentSamples = 0;
        u64 waited = 0;
        const u64 end = Clock::Now(*scene) + 3'600;
        while (Clock::Now(*scene) < end)
        {
            ASSERT_NO_FATAL_FAILURE(AdvanceTo(*scene, Clock::Now(*scene) + 60));
            for (const auto& g : Guests::Find(*scene)->Present)
            {
                auto it = prevState.find(g.Id);
                if (it != prevState.end() && g.Rides > it->second.Rides)
                {
                    ++deliveries;
                    if (g.Act == Guests::Activity::Deciding && g.Day.Standing == Guests::Halt::Looking)
                    {
                        ++stoppedAtTop;
                        const auto& operated = Lifts::Find(*scene)->Operated;
                        const auto lift = std::ranges::find(operated, g.Recent[0], &Lifts::Lift::Id);
                        const auto* effort = lift == operated.end() ? nullptr : Guests::Energy::EffortOf(lift->Type.ToView());
                        if (!it->second.WithLift || !effort || effort->RestHalfSeconds != 0)
                        {
                            keep(g);
                            continue;
                        }
                        const auto machine = Lifts::MachineOf(*content->Find(lift->Type.ToView()));
                        ASSERT_TRUE(machine);
                        const u64 both = g.Since - std::min(it->second.Since, g.Since);
                        const u64 wait = both - std::min<u64>(Lifts::RideSeconds(*machine, lift->LengthMetres), both);
                        const u32 rested = Guests::Energy::Rest(it->second.Spent, Guests::Energy::Floor(g.Day.Fatigue, g.StaminaSeconds), wait, Guests::Energy::kMoveHalf);
                        spentSum += static_cast<i64>(g.Day.Spent) - static_cast<i64>(rested);
                        waited += wait;
                        ++spentSamples;
                    }
                }
                keep(g);
            }
        }
        const f64 stopShare = deliveries ? 100.0 * static_cast<f64>(stoppedAtTop) / static_cast<f64>(deliveries) : 0.0;
        const f64 spentByRide = spentSamples ? static_cast<f64>(spentSum) / static_cast<f64>(spentSamples) : 0.0;
        std::cout << "[TopOfLift1h] deliveries=" << deliveries << " stoppedAtTop=" << stoppedAtTop
                  << " (" << std::format("{:.1f}", stopShare) << "%)"
                  << " strengthUsedByARide=" << std::format("{:.1f}", spentByRide) << " of " << spentSamples << " after " << (spentSamples ? waited / spentSamples : 0) << " s in the queue\n";

        EXPECT_GT(deliveries, 50u) << "control: guests rode lifts";
        EXPECT_LT(stopShare, 40.0) << "most guests should ski off at once instead of stopping at the top";
        EXPECT_GE(spentSamples, 5u) << "control: some held on to a lift";
        EXPECT_GT(spentByRide, 0.01 * Guests::Energy::kFull) << "holding on costs strength";
        EXPECT_GT(stopShare, 5.0) << "some do stop";
    }
    TEST(KestrelGuestsWhereTheyStand, TopOfLiftBreakShareAndLiftFatigue)
    {
        CheckTopOfLiftBreaks(BusyNewResort());
    }
    TEST(KestrelGuestsWhereTheyStand, TopOfLiftBreakShareAndLiftFatigueInTheOwnersSave)
    {
        const auto scene = LoadOwnerSaveCopy();
        if (!scene)
            GTEST_SKIP() << "no playtest save that this build reads";
        CheckTopOfLiftBreaks(scene);
    }

    // #2358 point 2: on a long run, tired/weaker guests take breathers at the edge of the run
    // clearly more often than strong/fresh guests, and their panel says "Takes a breather beside the run".
    static void CheckMidRunBreathers(Ref<Scene> scene)
    {
        // Five hours, so that enough of them stop to compare: guests are skiing runs and taking breathers.
        u32 breatherEvents = 0;
        u32 weakBreathers = 0, strongBreathers = 0, weakSkiers = 0, strongSkiers = 0;
        u32 panelMatched = 0;
        u32 edgeVerified = 0, drawn = 0;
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
                                ++drawn;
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
        EXPECT_EQ(drawn, breatherEvents) << "each of them is drawn";
        EXPECT_GT(edgeVerified, 0u) << "control: and on a run wide enough to tell its edge from its middle";
        EXPECT_EQ(panelMatched, breatherEvents) << "panel says 'Takes a breather beside the run'";
        ASSERT_GT(strongSkiers, 200u) << "control: strong skiers were out";
        // Of those on a run at any moment.
        EXPECT_GT(static_cast<f64>(weakBreathers) * strongSkiers, 1.5 * static_cast<f64>(strongBreathers) * weakSkiers) << "less-skilled/weaker guests stop more often than experts";
    }
    TEST(KestrelGuestsWhereTheyStand, MidRunBreathersHappenAtEdgeAndDependOnFatigueAndSkill)
    {
        CheckMidRunBreathers(BusyNewResort());
    }
    TEST(KestrelGuestsWhereTheyStand, MidRunBreathersInTheOwnersSave)
    {
        const auto scene = LoadOwnerSaveCopy();
        if (!scene)
            GTEST_SKIP() << "no playtest save that this build reads";
        CheckMidRunBreathers(scene);
    }
} // namespace Kestrel::Tests
